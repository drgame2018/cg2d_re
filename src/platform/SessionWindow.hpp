#pragma once

#include <Windows.h>
#include <cstdint>

struct SDL_Renderer;

namespace cg::platform {

// 客户区即游戏区域；系统标题栏与边框由 Windows 绘制。
UINT SessionGameDpi(HWND window) noexcept;
SIZE SessionGameSize(UINT windowDpi) noexcept;
bool ResizeSessionGameArea(HWND window, const RECT& bounds) noexcept;
void AdjustSessionWindowRect(RECT& rectangle, UINT dpi) noexcept;
RECT SessionGameRect(HWND window) noexcept;
bool HandleSessionWindowMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam, LRESULT& result);

// 接受已初始化且未关闭会话的激活请求；true仅表示入队，实际切换在帧边界进行。
bool RequestSessionActivation(std::uint64_t sessionId);
// 窗口回调只排队；主循环消息泵后、遍历会话前处理，最后一项关闭返回false。
bool ProcessSessionWindowCommands();
void RefreshSessionWindow();
void ShutdownSessionWindow() noexcept;

} // namespace cg::platform
