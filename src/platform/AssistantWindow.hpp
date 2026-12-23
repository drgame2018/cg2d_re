#pragma once

// 助手工具窗口：对应“魔力宝贝祝您游戏愉快！”的多标签面板（瞬移 / 攻略 / 生产 / 技能 / 设置）。
// 设计约束：
//  1. 只在窗口线程创建、刷新和销毁；
//  2. 瞬移只走服务端权威封包（tpxy），不在本地改坐标；
//  3. 真正的位移在定时回调里统一执行，避免在窗口消息里重入会话业务。
//  4. 本分支为独立窗：不并入工具面板，也不与外置聊天窗联动。

namespace cg::platform {

// 创建并显示；已存在时只在显示/隐藏之间切换。
void CreateAssistantWindow();

// 窗口自带的刷新节拍（WM_TIMER 内驱动，不依赖主循环）。
void UpdateAssistantWindow();

// 显示/隐藏切换；关闭按钮只隐藏，不销毁上下文。
void ToggleAssistantWindow();

// 销毁窗口及缓存（退出时调用）。
void DestroyAssistantWindow() noexcept;

// 助手窗口当前是否可见。
[[nodiscard]] bool AssistantWindowVisible() noexcept;

// 原生窗口句柄（void* 承载 HWND）。
[[nodiscard]] void* AssistantWindowNativeHandle() noexcept;

} // namespace cg::platform
