#pragma once

// 助手工具窗口：对应“魔力宝贝祝您游戏愉快！”的多标签面板（瞬移 / 攻略 / 生产 / 技能 / 设置）。
// 设计约束：
//  1. 只在窗口线程创建、刷新和销毁；
//  2. 瞬移只走服务端权威封包（tpxy），不在本地改坐标；
//  3. 真正的位移在定时回调里统一执行，避免在窗口消息里重入会话业务。
//  4. 可与外置聊天窗合并进「工具面板」（功能在上、聊天在下），也可单独成窗。

namespace cg::platform {

// 创建并显示为独立窗（贴游戏画面右缘）。
void CreateAssistantWindow();

// 作为工具面板的子窗创建（无标题栏，尺寸由面板排布决定）。
void CreateAssistantWindowChild(void* parentHandle);

// 窗口自带的刷新节拍（WM_TIMER 内驱动，不依赖主循环）。
void UpdateAssistantWindow();

void RelayoutAssistantWindow();

// 显示/隐藏切换；并在工具面板里参与“合并 / 只内挂 / 只聊天”三态。
void ToggleAssistantWindow();

// 从合并面板里摘出来：恢复独立窗样式并贴回游戏画面右缘。
void DetachAssistantWindowFromPanel() noexcept;

// 销毁窗口及缓存（退出时调用）。
void DestroyAssistantWindow() noexcept;

// 助手窗口当前是否可见。
[[nodiscard]] bool AssistantWindowVisible() noexcept;

// 原生窗口句柄（void* 承载 HWND）。
[[nodiscard]] void* AssistantWindowNativeHandle() noexcept;

} // namespace cg::platform
