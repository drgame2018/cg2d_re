#pragma once

// 工具面板：把「功能框（多标签助手）」与「游戏聊天」合并成一个窗口，功能在上、聊天在下。
// 设计约束：
//  1. 两个子窗仍是既有实现（AssistantWindow / ExternalChatWindow），面板只负责排布；
//  2. 启动时不创建，只有收到「.内挂」或系统菜单命令才建出来并显示；
//  3. 关闭按钮只隐藏，不销毁上下文，再次「.内挂」立刻恢复。

namespace cg::platform {

// 创建（若还没有）并显示面板。
void CreatePanelWindow();

// 面板排布：合并（功能上、聊天下）／只显示一块。
enum class PanelLayout { Both, AssistantOnly, ChatOnly };

// 只显示一块（另一块隐藏但保留状态），窗口样式/宽度/贴边与合并态完全一致。
void ShowPanelSingle(bool wantAssistant);

// 两块合并显示。
void ShowPanelBoth();

// 当前排布。
[[nodiscard]] PanelLayout PanelLayoutMode() noexcept;

// 显示/隐藏切换；面板不存在时先创建再显示。
void TogglePanelWindow();

// 分辨率/游戏窗尺寸变化后重新吸附到游戏画面右缘并重排两块。
void RelayoutPanelWindow();

// 销毁面板及其两个子窗。
void DestroyPanelWindow() noexcept;

// 会话重建后按关之前的状态恢复面板（原本关着就什么都不做）。
void RestorePanelWindowIfRequested();

// 拆开：把两个子窗还原成独立窗（不销毁），再只销毁面板容器。
void DetachPanelWindow() noexcept;

// 面板当前是否可见。
[[nodiscard]] bool PanelWindowVisible() noexcept;

// 原生句柄（void* 承载 HWND）。
[[nodiscard]] void* PanelWindowNativeHandle() noexcept;

// 取证：任何打开/关闭面板的入口都打一行到 panel_life.log（其它模块也可调用）。
void PanelTrace(const wchar_t* tag, long a = 0, long b = 0) noexcept;

} // namespace cg::platform