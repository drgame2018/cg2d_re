# moli.exe 复刻对照表（分支 `moli-port`）

> 阶段 0（规格）+ 阶段 1（接口骨架）。基线：`single-window` @ `cf6ae4e`（即 `run2` 构建）。
> 本分支不修改 `run`、`single-window` 的既有提交，只新增本文件和 `src/script/LuaUI.cpp` 中的骨架块。

## 1. 复刻目标与依据

| 项 | 内容 |
|---|---|
| 目标程序 | `H:\client\moli.exe`（10,768,896 B，未加壳，节名仅 `.text/.rdata/.data`） |
| 同源证据 | 内含构建路径 `D:\game\moli\moli8.2\bbscnmlbcom\cg2d_re\cg2d_re\3rd\SDL3\src\gpu\SDL_sysgpu.h`、类名字符串 `CG2D_RE_SessionTabTip`、日志串 `luaUI_debug.log`、`[LUA]` |
| 结论 | moli 是同一 `cg2d_re` 仓库的私有分支，复刻方式为「把私有增量补回本仓库」 |
| 接口规格来源 | `H:\client\luaUI\doc\*.lua`（57 KB，GBK）+ `H:\client\luaUI` 的**真实调用链**（本文件中每行的调用点为准） |

三档复刻的取舍：

| 档 | 含义 | 结论 |
|---|---|---|
| A 行为复刻 | 同功能、同 Lua 接口、同一套 luaUI 可跑 | **本分支采用** |
| B 二进制等价 | 与 moli.exe 逐字节一致 | 不可能：不同编译器/链接顺序，且无源码、无 PDB |
| C 只搬 luaUI 不改 C++ | 用本仓库 exe 配 moli 的 luaUI | 不可行：缺一个 API，模块经 `ModuleBase` 的 pcall 静默失败，整套面板不显示 |

## 2. 阶段计划

| 阶段 | 内容 | 交付判据 | 状态 |
|---|---|---|---|
| stage0-spec | 本对照表：接口/模块/协议清单 | 每项有 moli 侧证据与本仓库落点 | 完成 |
| stage1-api | 22 个 WinMgr 接口骨架（参数容错、返回安全默认值） | moli 那套 luaUI 能在本 exe 中整体加载出窗口 | 完成（见 §6） |
| stage2-behavior | 逐项接通真实行为：寻路探测、任务面板与标记、战斗指令、边栏对话框、兜包预览 | 各模块功能对照 moli 逐条等价 | 未开始 |
| stage3-luaui | `H:\client\luaUI` 迁入本仓库并纳入版本管理 | 26 个模块逐项比对 | 未开始 |

## 3. 接口缺口清单（22 项）

参数与返回取自 luaUI 的真实调用点；「stage1」为本分支骨架的当前行为。

| # | WinMgr 方法 | 参数（调用点实证） | 返回 | stage1 行为 | 主要调用模块 |
|---|---|---|---|---|---|
| 1 | `ProbeQuestPath` | `(fromX, fromY, x, y, npc)` | `boolean`，`== true` 才采纳 | 返回 `false` | falanQuestGuide |
| 2 | `SetQuestPanel` | `(state, floor, routeFloor, title, details, canRoute)`；`(0, 0, floor)` 清空 | 无 | 空实现 | mapQuestGuide |
| 3 | `InvalidateQuestPanelCatalog` | `()` | 无 | 空实现 | falanQuestGuide、mapQuestGuide、mapQuestSeriesRoute |
| 4 | `OpenInventory` | `(x, y, equipment, image[, version])` | `boolean` | 返回 `false` | 佣兵名册、佣兵装备预览 |
| 5 | `GameSetting` | `(key)` 读；`(key, value)` 写 | 读返回整数 | 会话内暂存，`renderMode` 缺省 1 | 战斗设置 |
| 6 | `IsInputActive` | `([true])` | `boolean` | 返回 `false` | 魔物收藏、战斗设置 |
| 7 | `FindNpcApproach` | `(x, y)` | `x, y` | 原样返回入参 | mapNpcNavigation、mapQuestSeriesRoute |
| 8 | `AutoBattleControl` | `('get')` / `('toggle')` / `('set', bool)` / `('custom')` | 整数、布尔、布尔、布尔 | 会话内开关，`custom` 返回 `false` | 战斗设置 |
| 9 | `BattleCommand` | `('attack'｜'repeat'｜'town'｜'server'｜…)` | `boolean` | 返回 `false` | 战斗设置 |
| 10 | `CloseSidebarDialog` | `(id)` | `boolean` | 返回 `false` | 右边栏 |
| 11 | `OnSidebarDialog` | `(function(id))` | 事件句柄（lua 侧 `ownEvent` 持有） | 注册成功，不派发 | 右边栏 |
| 12 | `ToggleExternalChat` | `()` | 无 | 空实现 | 右边栏 |
| 13 | `ToggleTeleportWindow` | `()` | 无 | 空实现 | 右边栏 |
| 14 | `IsKeyDown` | `(vk)` | `boolean` | **真实实现**：查本会话按键状态（同 `OnKeyPress` 数据源） | 战斗设置 |
| 15 | `MercenaryEquipmentHover` | `()` | `slot, page` | 返回 `nil, nil` | 佣兵名册、佣兵装备预览 |
| 16 | `SetOverheadTitle` | 见 moli 字符串，luaUI 未调用 | 无 | 空实现 | —（保留接口） |
| 17 | `SetQuestNpcMarker` | `(state, floor, x, y, image)`；`(0)` 清除 | 无 | 空实现 | mapQuestGuide |
| 18 | `SetQuestSelectionMarker` | `(state[, x, y, npc, kind])`；`(0)` 清除 | 无 | 空实现 | falanQuestGuide、mapQuestGuide |
| 19 | `AutoCopilotVia` | `(x, y, waypoints)` | `boolean` | 返回 `false` | map |
| 20 | `OpenForumTopic` | `(topic)` | `boolean` | 返回 `false` | loginNotice |
| 21 | `OpenQuestGuide` | `(route)` | `boolean` | 返回 `false` | 成就殿堂 |
| 22 | `GetTime` | `()` | 整数时间 | 转发本程序全局 `GetTime` | 翅膀培育、魔物收藏、签到 |

本仓库已有的同族接口（无需新增）：`AutoCopilot`、`StopCopilot`、`GetAutoCopliotState`、`GetAutoCopliotRoute`、`OnAutoBattleEvent`、`SendPacket`、`OnPacketRecv/OnPacketSend`、`CliSendMsg`、`PlaySe`、`LoadAndPlayBGM`、`PlayFixedBGM`、`Nr*` 编解码、`NewWindow/FindWindow/Focus/Close`。

## 4. luaUI 模块面

moli 侧 `ModuleConfig.lua` 启用 26 个模块：`combox`、`assetReceipt`、`loginNotice`、`error_msg`、`copilot`、`manage`、`血魔池`、`map`、`签到`、`拓展栏`、`战斗设置`、`战斗加速`、`魔物收藏`、`成就殿堂`、`佣兵名册`、`坐骑培育`、`图鉴fix`、`显示npc名字`、`右边栏`、`原生窗体吸附按钮`、`在线商城`、`形象衣橱`、`帧率显示`、`佣兵装备预览`、`翅膀培育`、`人物称号`。

`H:\client\luaUI` 相对本机 7.1 客户端备份（`luaUI.bak-20261222`）多 41 个文件，集中在：任务攻略数据（`falanQuest*`、`mapQuest*`、`questSeries*`、`mapNpc*`）、`战斗加速.lua`、`成就殿堂.lua`、`assetReceipt.lua`、`loginNotice.lua`、`equipmentTooltip.lua`。

## 5. 协议面（stage2 依赖）

| 协议 | 方向 | 驱动模块 | 备注 |
|---|---|---|---|
| `sidebar` | 双向 | 右边栏、成就殿堂 | 两个模块共用，不可废 |
| `CUSTOMXB` | 双向 | 右边栏、战斗设置 | 定制按钮/设置同步 |
| `questGuideReq` / `falanQuestState` | 双向 | mapQuestGuide、falanQuestGuide | 服务端已在回包（客户端日志有 `RecvPacket falanQuestState`） |
| `rsspd` / `BtSp` | 双向 | 战斗加速 | **服务端驱动**，客户端只发速度档、收确认，无 C++ 改动 |
| `mcol` | 发 | 魔物收藏 | 携带 `WinMgr.GetTime()` 时间戳 |

## 6. stage1 实现与验证

实现位置：`src/script/LuaUI.cpp` 的 `namespace moli_port` 块（`RegWinMgr` 之前）+ `RegWinMgr` 内的 22 条注册。

stage1 合同：接口存在、参数容错（缺参不抛错）、返回安全默认值、不改变既有 30 个接口的行为。

验证方法（不改动 7.1 客户端原目录）：

1. 用 `build-moli\Release\cg2d_re.exe` 替换测试副本里的客户端 exe；
2. 测试副本的 `luaUI` 用 `H:\client\luaUI`（moli 原版）；
3. 进游戏后检查：26 个模块是否全部加载（`manage` 模块窗口可列出）、右侧边栏、成就殿堂、佣兵名册、战斗设置窗口是否出现；
4. 已知 stage1 局限：任务攻略面板无内容（`SetQuestPanel` 空实现）、寻路按钮无效（`AutoCopilotVia`/`ProbeQuestPath` 返回 `false`）、战斗指令按钮无效（`BattleCommand`）。

## 7. 边界

- 不改 `run`、`single-window` 分支，不改 `H:\client`、`H:\Cg2d_re_FixCrossGate` 内的既有文件。
- 不追求二进制等价；不复刻未在 luaUI 调用链中出现的私有行为。
- 服务端侧（`H:\client\lua\autobattle*.lua`）本阶段不动，stage2 需要时单独评估。
