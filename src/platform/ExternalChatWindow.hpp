#pragma once

// 外置聊天窗口：把游戏内聊天记录、输入与颜色选择搬到独立窗体（贴游戏窗右侧），
// 并可勾选“隐藏游戏内聊天”接管游戏内聊天框。
// 设计约束：
//  1. 只在主线程（窗口线程）创建、刷新和销毁；
//  2. 消息来源仍是会话的 chatDisplay 环形表，不新增第二份协议状态；
//  3. 发送复用原 0x0050C940（SendPlayerChatInput_50C940）的完整门禁；
//  4. 隐藏游戏内聊天直接改 inputState 的两个标志，保证取消勾选能还原；
//  5. 可与内挂窗合并进「工具面板」（功能在上、聊天在下），也可单独成窗。

namespace cg::platform {

// 创建并显示为独立窗（贴内挂窗/游戏画面右侧）。
void CreateExternalChatWindow();

// 作为工具面板的子窗创建（无标题栏，尺寸由面板排布决定）。
void CreateExternalChatWindowChild(void* parentHandle);

// 窗口自带的刷新节拍（WM_TIMER 内驱动）：同步聊天记录、处理待发送文本、更新标题与颜色。
void UpdateExternalChatWindow();

void RelayoutExternalChatWindow();

// 显示/隐藏切换；并在工具面板里参与“合并 / 只内挂 / 只聊天”三态。
void ToggleExternalChatWindow();

// 从合并面板里摘出来：恢复独立窗样式并贴回游戏画面右缘。
void DetachExternalChatWindowFromPanel() noexcept;

// 销毁窗口及缓存（退出时调用）。
void DestroyExternalChatWindow() noexcept;

// 聊天区当前是否可见。
[[nodiscard]] bool ExternalChatWindowVisible() noexcept;

// 原生窗口句柄（void* 承载 HWND）。
[[nodiscard]] void* ExternalChatWindowNativeHandle() noexcept;

// 游戏内聊天是否应被抑制（勾选“隐藏游戏内聊天”后由绘制门禁读取）。
[[nodiscard]] bool ExternalChatSuppressesGameChat() noexcept;

// 切换游戏内聊天抑制状态，并同步菜单/复选框勾选。
void ToggleExternalGameChatHidden();

// 临时诊断：把聊天收发时的颜色/字体等关键值追加到 exe 同目录 chat_color_diag.log。
void ChatColorDiagLog(const wchar_t* tag, int first, int second, int third, const wchar_t* text);

// 临时诊断：把一条原始协议行按「可打印字符 + 十六进制」双份落盘。
void ChatColorDiagRaw(const char* raw, int length);

} // namespace cg::platform
