// cg2d_re 登录器集成示例
// 适用：26.12@8e355db9 / x64 / Win10+
// 目标框架：net48、net8.0-windows 均可（net48 的 net5 以上特性已避开）
// 用法见 docs\cg2d_re-登录器集成示例.md

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;

namespace CgLauncher
{
    /// <summary>单个客户端会话的自动登录参数。</summary>
    public sealed class CgSessionOptions
    {
        public int Group;                 // 0=首窗，1..N=额外会话（组号从 1 连续排）
        public string Account = "";
        public string Password = "";
        public int ServerIndex = 0;       // cgmsv.yml 里 Servers[].Index
        public int CharacterSlot = 0;     // 仅 0 或 1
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
        public bool EnableNoDelay = true; // true=不写 nodelay（TCP_NODELAY 默认开）
        public bool SoundOff = false;
        public bool MusicOff = false;
        public string DataFolder = "";    // 留空=默认 data；多进程隔离存档时用
        public List<CgSessionOptions> Sessions = new List<CgSessionOptions> { new CgSessionOptions() };
    }

    public static class CgLauncherClient
    {
        const string ExeName = "cg2d_re";

        /// <summary>拼命令行。自动登录值统一加双引号，避免空格与空值歧义。</summary>
        public static string BuildArguments(CgLaunchOptions o)
        {
            var sb = new StringBuilder(1024);
            if (o.Width  > 0) sb.Append("/width:").Append(o.Width).Append(' ');
            if (o.Height > 0) sb.Append("/height:").Append(o.Height).Append(' ');
            if (o.WinX >= 0 && o.WinY >= 0)
                sb.Append("winpos:").Append(o.WinX).Append(',').Append(o.WinY).Append(' ');
            if (o.RenderMode != 1)
                sb.Append("3Ddevice:").Append(o.RenderMode).Append(' ');   // D 必须大写
            if (o.OnlyActive) sb.Append("onlyactive ");
            if (!o.EnableNoDelay) sb.Append("nodelay ");                   // 写上=关闭 TCP_NODELAY
            if (o.SoundOff) sb.Append("soundoff ");
            if (o.MusicOff) sb.Append("musicoff ");
            if (!string.IsNullOrEmpty(o.DataFolder))
                sb.Append("datafolder:").Append(o.DataFolder).Append(' ');

            foreach (var s in o.Sessions)
            {
                if (!s.AutoLogin) continue;
                if (string.IsNullOrEmpty(s.Account) || string.IsNullOrEmpty(s.Password)) continue;
                if (s.CharacterSlot < 0 || s.CharacterSlot > 1) continue;
                if (s.ServerIndex < 0) continue;
                sb.Append("/uu").Append(s.Group).Append(':').Append('"').Append(s.Account).Append("\" ");
                sb.Append("/pw").Append(s.Group).Append(':').Append('"').Append(s.Password).Append("\" ");
                sb.Append("/sv").Append(s.Group).Append(':').Append(s.ServerIndex).Append(' ');
                sb.Append("/cv").Append(s.Group).Append(':').Append(s.CharacterSlot).Append(' ');
            }
            return sb.ToString().TrimEnd();
        }

        /// <summary>
        /// 启动客户端。返回的是"交接父进程"：它会在几百毫秒内以退出码 0 结束，
        /// 真正的游戏窗口在它 CreateProcess 出来的同名子进程里。不要用它的 ExitCode 判断成败。
        /// </summary>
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
                WorkingDirectory = o.WorkDir,   // 子进程继承工作目录，必须设对
                UseShellExecute = false
            };
            return Process.Start(psi);
        }

        /// <summary>等真正的游戏进程出现。超时返回 false。</summary>
        public static bool WaitForClient(int timeoutMs = 8000)
        {
            var sw = Stopwatch.StartNew();
            while (sw.ElapsedMilliseconds < timeoutMs)
            {
                if (IsClientRunning()) return true;
                System.Threading.Thread.Sleep(150);
            }
            return false;
        }

        public static bool IsClientRunning()
        {
            return Process.GetProcessesByName(ExeName).Length > 0;
        }

        /// <summary>按名字结束所有客户端会话（用于登录器"全部关闭"）。</summary>
        public static void CloseAllClients()
        {
            foreach (var p in Process.GetProcessesByName(ExeName))
            {
                try { if (!p.CloseMainWindow()) p.Kill(); }
                catch { /* 已退出 */ }
                finally { p.Dispose(); }
            }
        }
    }

    /// <summary>线路表条目。Index 是唯一权威字段，其余只用于显示。</summary>
    public sealed class CgLine
    {
        public int Index;        // 0..799（40 组 × 20 线）
        public string Region = "";
        public string Name = ""; // 登录界面显示名，留空则客户端用"星系名 + 罗马数字 + 线"
        public string Host = "";
        public int Port;
    }

    /// <summary>cgmsv.yml 的定点修改：只动 ServerGroups / 两个渲染开关，其余原样保留。</summary>
    public static class CgConfig
    {
        /// <summary>Index → (星系 Id, 组内线号 1..20)。</summary>
        public static void Split(int index, out int regionId, out int lineNo)
        {
            regionId = index / 20;
            lineNo = index % 20 + 1;
        }

        /// <summary>替换 cgmsv.yml 的 ServerGroups 段（从段首行到下一个顶格行为止）。</summary>
        public static void ReplaceServerGroups(string ymlPath, string newBlock)
        {
            string text = File.ReadAllText(ymlPath, Encoding.UTF8);
            int start = FindLineStart(text, "ServerGroups");
            if (start < 0) throw new InvalidDataException("cgmsv.yml 里找不到顶格的 ServerGroups 段");
            int end = FindNextTopLevelLine(text, start + 1);
            text = text.Substring(0, start) + newBlock.TrimEnd() + Environment.NewLine + text.Substring(end);
            File.WriteAllText(ymlPath, text, new UTF8Encoding(false)); // 不带 BOM
        }

        /// <summary>生成 ServerGroups 段文本。</summary>
        public static string BuildServerGroups(IEnumerable<CgLine> lines,
                                               Func<int, string> regionName,
                                               Func<int, int> regionGraphic)
        {
            var sb = new StringBuilder("ServerGroups:");
            sb.Append(Environment.NewLine);
            foreach (var group in lines.GroupBy(l => l.Index / 20).OrderBy(g => g.Key))
            {
                sb.Append("  - Id: ").Append(group.Key).Append(Environment.NewLine);
                sb.Append("    Name: \"").Append(Escape(regionName(group.Key))).Append("\"").Append(Environment.NewLine);
                sb.Append("    Graphic: ").Append(regionGraphic(group.Key)).Append(Environment.NewLine);
                sb.Append("    Servers:").Append(Environment.NewLine);
                foreach (var line in group.OrderBy(l => l.Index))
                {
                    sb.Append("      - Index: ").Append(line.Index).Append(Environment.NewLine);
                    if (!string.IsNullOrEmpty(line.Name))
                        sb.Append("        Name: \"").Append(Escape(line.Name)).Append("\"").Append(Environment.NewLine);
                    sb.Append("        Host: \"").Append(Escape(line.Host)).Append("\"").Append(Environment.NewLine);
                    sb.Append("        Port: ").Append(line.Port).Append(Environment.NewLine);
                }
            }
            return sb.ToString();
        }

        /// <summary>DPI 缩放 / Anime4K 超分开关（写在 cgmsv.yml，重启生效）。</summary>
        public static void SetRenderToggles(string ymlPath, bool dpiScaling, bool anime4K)
        {
            string text = File.ReadAllText(ymlPath, Encoding.UTF8);
            text = Regex.Replace(text, @"(?m)^DpiScaling:.*$", "DpiScaling: " + (dpiScaling ? "true" : "false"));
            text = Regex.Replace(text, @"(?m)^Anime4K:.*$",    "Anime4K: "    + (anime4K ? "true" : "false"));
            File.WriteAllText(ymlPath, text, new UTF8Encoding(false));
        }

        static int FindLineStart(string text, string key)
        {
            string head = key + ":";
            if (text.StartsWith(head, StringComparison.Ordinal)) return 0;
            int index = text.IndexOf("\n" + head, StringComparison.Ordinal);
            return index < 0 ? -1 : index + 1;
        }

        static int FindNextTopLevelLine(string text, int from)
        {
            for (int i = from; i < text.Length; i++)
            {
                if (text[i] != '\n') continue;
                int next = i + 1;
                if (next < text.Length && !char.IsWhiteSpace(text[next])) return next;
            }
            return text.Length;
        }

        static string Escape(string s)
        {
            return (s ?? "").Replace("\\", "\\\\").Replace("\"", "\\\"");
        }
    }
}
