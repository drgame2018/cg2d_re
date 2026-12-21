# cg2d_re 登录器集成示例（C#）

配套文档：`cg2d_re-启动参数.md`
代码文件：`launcher-samples/CgLauncherClient.cs`（可直接编进你的登录器项目，`net48` / `net8.0-windows` 均可）
适用版本：`26.12@8e355db9`

---

## 1. 先定多开架构，再写代码

| 方案 | 做法 | 存档 | 适用 |
|---|---|---|---|
| **A. 单进程多会话（多会话版）** | 一次启动，命令行里带 `/uu0..` `/uu1..` `/uu2..`，客户端在**同一个进程、同一个窗口里**开多个会话（标题栏会话标签切换，不新开窗口） | 共用一份 `data\`，10 个物理槽 `data\0`…`data\9`（`LoginSavedState.cpp:41`） | 多会话版构建（`run\`） |
| B. 多进程 | 启 N 次 exe，每次只有 `/uu0..` | 都用 `data\0`，**会互相覆盖存档** | 单窗口版构建（`run2\`），或需要每号独立配置（各自 `datafolder:`） |

方案 B 想隔离存档必须给每个进程独立数据目录：

```
cg2d_re.exe datafolder:profile_01 /uu0:acc1 /pw0:... /sv0:0 /cv0:0
```

`datafolder:` 指向的目录里要有完整的 `data` 内容（从客户端 `data\` 复制一份，7.1 客户端只有 12 个文件，很便宜）。路径不能带空格。

多开上限：代码里没有硬编码会话数上限，`MainLoop.cpp:250` 按组号从小到大逐个 `CreateClientSession()`，失败就停。**组号要连续从 1 开始**，写 `/uu9:` 会先白建 9 个空会话（每个都吃显存），别跳号。

`single-window` 分支（产物 `run2\cg2d_re.exe`）已移除这段循环：一次启动只有 1 个会话 1 个窗口，`/uu1` 及以上组号直接忽略，自动登录只用 `/uu0`；多开靠多次启动，窗口用 `winpos:` 各自错开。

---

## 2. 启动封装（核心）

```csharp
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Text;

namespace CgLauncher
{
    /// <summary>单个客户端会话的启动参数。</summary>
    public sealed class CgSessionOptions
    {
        public int Group;                 // 0=首窗，1..N=额外会话
        public string Account = "";
        public string Password = "";
        public int ServerIndex = 0;       // cgmsv.yml 里的 Servers[].Index
        public int CharacterSlot = 0;     // 0 或 1
        public bool AutoLogin = true;
    }

    public sealed class CgLaunchOptions
    {
        public string ExePath = "";       // 例：D:\CG71\cg2d_re.exe
        public string WorkDir = "";       // 必填：客户端根目录（含 bin\ data\ cgmsv.yml）
        public int Width = 1280;
        public int Height = 960;
        public int WinX = 0, WinY = 0;    // 两个都要给，不能只给一个
        public int RenderMode = 1;        // 0..4
        public bool OnlyActive = false;
        public bool EnableNoDelay = true;// true=不写 nodelay（TCP_NODELAY 默认开）
        public bool SoundOff = false;
        public bool MusicOff = false;
        public string DataFolder = "";    // 留空=默认 data
        public List<CgSessionOptions> Sessions = new List<CgSessionOptions> { new CgSessionOptions() };
    }

    public static class CgLauncherClient
    {
        const string ExeName = "cg2d_re";

        /// <summary>拼命令行。所有值都带引号，避免空格与空值歧义。</summary>
        public static string BuildArguments(CgLaunchOptions o)
        {
            var sb = new StringBuilder(1024);
            if (o.Width  > 0) sb.Append("/width:").Append(o.Width).Append(' ');
            if (o.Height > 0) sb.Append("/height:").Append(o.Height).Append(' ');
            if (o.WinX >= 0 && o.WinY >= 0)
                sb.Append("winpos:").Append(o.WinX).Append(',').Append(o.WinY).Append(' ');
            if (o.RenderMode != 1)
                sb.Append("3Ddevice:").Append(o.RenderMode).Append(' ');   // 注意大写 D
            if (o.OnlyActive) sb.Append("onlyactive ");
            if (!o.EnableNoDelay) sb.Append("nodelay ");                   // 写上=关闭
            if (o.SoundOff) sb.Append("soundoff ");
            if (o.MusicOff) sb.Append("musicoff ");
            if (!string.IsNullOrEmpty(o.DataFolder))
                sb.Append("datafolder:").Append(o.DataFolder).Append(' ');

            foreach (var s in o.Sessions)
            {
                if (!s.AutoLogin) continue;
                if (string.IsNullOrEmpty(s.Account) || string.IsNullOrEmpty(s.Password)) continue;
                sb.Append("/uu").Append(s.Group).Append(':').Append('"').Append(s.Account).Append("\" ");
                sb.Append("/pw").Append(s.Group).Append(':').Append('"').Append(s.Password).Append("\" ");
                sb.Append("/sv").Append(s.Group).Append(':').Append(s.ServerIndex).Append(' ');
                sb.Append("/cv").Append(s.Group).Append(':').Append(s.CharacterSlot).Append(' ');
            }
            return sb.ToString().TrimEnd();
        }

        /// <summary>启动。返回的 Process 是"交接父进程"，它会很快以 0 退出，游戏窗口在同名子进程里。</summary>
        public static Process Launch(CgLaunchOptions o)
        {
            if (!File.Exists(o.ExePath)) throw new FileNotFoundException("找不到 cg2d_re.exe", o.ExePath);
            if (!Directory.Exists(o.WorkDir)) throw new DirectoryNotFoundException(o.WorkDir);
            if (!File.Exists(Path.Combine(o.WorkDir, "cgmsv.yml")))
                throw new FileNotFoundException("工作目录缺少 cgmsv.yml，客户端会静默退出", o.WorkDir);

            var psi = new ProcessStartInfo
            {
                FileName = o.ExePath,
                Arguments = BuildArguments(o),
                WorkingDirectory = o.WorkDir,   // 必须设：子进程继承工作目录
                UseShellExecute = false
            };
            return Process.Start(psi);
        }

        /// <summary>等真正的游戏进程出现（父进程退出是正常现象，不能当失败）。</summary>
        public static bool WaitForClient(int timeoutMs = 8000)
        {
            var sw = Stopwatch.StartNew();
            while (sw.ElapsedMilliseconds < timeoutMs)
            {
                if (Process.GetProcessesByName(ExeName).Length > 0) return true;
                System.Threading.Thread.Sleep(150);
            }
            return false;
        }

        public static bool IsClientRunning()
        {
            return Process.GetProcessesByName(ExeName).Length > 0;
        }
    }
}
```

调用示例（单进程三开、串排窗口）：

```csharp
var opt = new CgLaunchOptions {
    ExePath = @"D:\CG71\cg2d_re.exe",
    WorkDir = @"D:\CG71",
    Width = 1024, Height = 768,
    Sessions = {
        new CgSessionOptions { Group = 0, Account = "acc1", Password = "p1", ServerIndex = 20, CharacterSlot = 0 },
        new CgSessionOptions { Group = 1, Account = "acc2", Password = "p2", ServerIndex = 20, CharacterSlot = 0 },
        new CgSessionOptions { Group = 2, Account = "acc3", Password = "p3", ServerIndex = 21, CharacterSlot = 1 },
    }
};
CgLauncherClient.Launch(opt);          // 别拿返回值判断成功
if (!CgLauncherClient.WaitForClient()) // 真失败才走这里
    MessageBox.Show("客户端未起来：检查工作目录与 cgmsv.yml / bin 文件");
```

**坑位提示**

- `winpos:X,Y` 是进程级参数，只摆第一扇窗；后续会话窗口位置由客户端自己管理，想整齐排布得用第二套办法（每个号单独进程 + 各自 `winpos`）。
- `/pw` 在**父进程**存活的那几百毫秒里能被 `Win32_Process.CommandLine` 读到；子进程命令行只有 `/token ...`，密码已经进了共享内存。介意的话走"首启不带自动登录、让玩家手输"。
- 账号密码必须能转成 **GBK 且 < 51 字节**，中文账号没问题，超长会被静默丢弃（不报错，只是不自动登录）。
- 参数值里**不能以 `/` 开头**（会被当成缺值），密码首字符是 `/` 就老老实实手输。

---

## 3. 线路表 ↔ `cgmsv.yml` 的 Index 对齐

客户端**不从启动参数取服务器地址**，只读工作目录的 `cgmsv.yml`。所以登录器的线路表必须和它一一对应。

| 关系 | 规则 |
|---|---|
| Index 范围 | 0..799：40 个星系 × 每星系 20 条线（`LoginConnection.cpp:25` 的 800 条记录） |
| 星系 Id | `Index / 20`（整除），范围 0..39。`Id 0..24` 才在登录界面画按钮（`VisibleServerGroups = 25`）；`Id 25..39` 只能被自动登录和文字引用 |
| 组内线号 | `Index % 20 + 1`，即第 1..20 线 |
| 默认线路名 | `星系名 + 空格 + 罗马数字 + 线`，如 `卡莲 I线`、`卡莲 XX线` |
| Host / Port | Host 是主机名、IPv4 或不带方括号的 IPv6；Port 单独填，地址里保留一个 `0` 占位（老格式 `IP:编号:地址:端口`） |
| 可选 | `Name` 覆盖默认线路名；`Graphic` 覆盖按钮图号（默认 `星系Graphic + 2*线号`） |

登录器侧建议只维护一张扁平表，直接存 Index（`CgLine` 与换算函数已在 `CgLauncherClient.cs` 里）：

```csharp
int index = 21;
CgConfig.Split(index, out int regionId, out int lineNo);  // regionId = 1，lineNo = 2
```

示例映射（对应仓库默认 `cgmsv.yml`，你自己服按实际改）：

| Index | 星系 Id | 线号 | 默认显示名 | 说明 |
|---|---|---|---|---|
| 0 | 0 | 1 | 卡莲 I线 | 首条，`Host: taomoli` `Port: 0` 是示例值 |
| 5 | 0 | 6 | 卡莲 VI线 | 允许跳号 |
| 20 | 1 | 1 | 金牛座 I线 | `127.0.0.1:9030` |
| 21 | 1 | 2 | 金牛座 II线 | `127.0.0.1:9020` |
| 25..39 | 1 | 6..20 | — | 星系 1 的 6..20 线（Index 跳号，界面仍能画） |
| 40..799 | 2..39 | 1..20 | — | 星系 Id ≥ 25 不画按钮，只能靠 `/sv:` 自动登录直达 |

**自动登录的 `sv` 只认 Index**，不是"界面第几个按钮"，也不是行号。跳号时界面上没有的线也可能存在。

### 老登录器的 `data\argument.ini` 与它的关系

原版 `cg.exe` 的服务器/图档参数**不是命令行**，而是 `data\argument.ini` 这一个文本文件：老登录器启动前改写它，客户端启动时读。7.1 客户端里现成一份（1602 字节），内容形如：

```
updated graphicbin:66 graphicinfobin:66 animebin:4 animeinfobin:4 … IP:0:219.84.166.136:9013 IP:1:219.84.166.136:9023 IP:2:219.84.166.137:9013 …
```

| argument.ini 字段 | cg2d_re 里的等价物 |
|---|---|
| `graphicbin:` / `graphicinfobin:` / `animebin:` … | `cgmsv.yml` 的 `BinLoader` 各组的 `Graphic` / `GraphicInfo` / `Anime` / `AnimeInfo` |
| `IP:<编号>:<地址>:<端口>` | `ServerGroups[].Servers[]` 的 `Index` / `Host` / `Port`（编号原样当 `Index` 用） |

**cg2d_re 没有实现 `argument.ini`**（全仓库搜不到这个文件名，46 次提交历史里也没有），所以老登录器"改 argument.ini 传地址"的写法对它无效。两种可行替代：

1. 登录器改写 `cgmsv.yml` 的 `ServerGroups`（第 4 节 `CgConfig`），Index 沿用 argument.ini 的编号，其他内容不动；
2. 需要"完全兼容老登录器"就得给客户端加一个读 `data\argument.ini` 的兼容层——目前没做，要的话得改代码重新构建。

---

## 4. 登录器改线路：只替换 `ServerGroups` 段

不要整份重写 `cgmsv.yml`——`BinLoader`（图档组）、`Fonts`、`EffectHook` 丢了就是黑屏或错字。正确做法是**截段替换**，`CgConfig` 已实现（见 `launcher-samples/CgLauncherClient.cs`）：

```csharp
// 1) 线路表（Index 是唯一权威字段）
var lines = new List<CgLine> {
    new CgLine { Index = 20, Region = "金牛座", Name = "金牛座 I线", Host = "1.2.3.4", Port = 9030 },
    new CgLine { Index = 21, Region = "金牛座", Name = "金牛座 II线", Host = "1.2.3.4", Port = 9020 },
};

// 2) 生成 ServerGroups 段，只替换这一段
string block = CgConfig.BuildServerGroups(lines,
    id => lines.First(l => l.Index / 20 == id).Region,
    id => 30151);                                  // 星系按钮图号，沿用原表
CgConfig.ReplaceServerGroups(@"D:\CG71\cgmsv.yml", block);

// 3) 渲染开关（可选，重启生效）
CgConfig.SetRenderToggles(@"D:\CG71\cgmsv.yml", dpiScaling: true, anime4K: true);
```

`ReplaceServerGroups` 的切割规则：从顶格 `ServerGroups:` 行开始，到**下一条顶格行**（正常是 `Fonts:`）为止，中间整段换掉；缩进的注释会被一起替换，段外内容一字不动。写回用 `UTF8Encoding(false)`，别带 BOM。

---

## 5. 启动失败对照表

| 现象 | 原因 | 处理 |
|---|---|---|
| 双击/启动后**进程秒退**，`data\0..9` 被创建 | 工作目录不对或缺 `cgmsv.yml` | 设对 `WorkingDirectory`，确认 `cgmsv.yml` 在工作目录根 |
| 弹窗"图形索引文件开启失败：bin\GraphicInfo_v999.bin" | `BinLoader` 引用了 7.1 客户端没有的 v999 组 | 从 `cgmsv.yml` 删掉 `[A1]` 组（`run\cgmsv.yml` 已删） |
| 能到登录页，选线后连不上 | `Host`/`Port` 还是示例值（`taomoli`、`127.0.0.1`） | 换成自己服的地址 |
| 自动登录没反应，账号已填 | `/sv` 缺、`cv` 不是 0/1、账号密码超 51 字节 GBK、值以 `/` 开头 | 按第 2 节规则核对 |
| 只有第一个窗口自动登录 | 组号跳号，或 `uu/pw/sv/cv` 四个字段没配齐 | 组号从 1 连续排，四字段齐全 |
| 多开窗口重叠 | `winpos:` 只作用于主窗口 | 窗口位置交给客户端，或改多进程方案 |

---

## 6. 分发清单

放同一个目录（`WorkingDirectory` 就指这里）：

```
cg2d_re.exe        ← 构建产物
cgmsv.yml          ← 至少含 BinLoader + 你的 ServerGroups
bin\               ← 7.1 客户端图档
data\              ← 客户端数据（首次运行会自己建 data\0..9）
```

依赖只有系统 DLL（静态 `/MT`，无 vcruntime、无 SDL3.dll），x64，PE 子系统 6.00。Win7/8 未实测，按 Win10+ 交付。
