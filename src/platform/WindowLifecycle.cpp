#include "cg/platform/Startup.hpp"
#include "cg/ui/WindowRuntime.hpp"
#include "cg/platform/LegacyWindow.hpp"
#include "WindowProcedureState.hpp"
#include "SessionWindow.hpp"
#include "StartupNative.hpp"
#include "AssistantWindow.hpp"
#include "ExternalChatWindow.hpp"
#include "PanelWindow.hpp"
#include "ClientShutdown.hpp"
#include "cg/platform/LegacyCursor.hpp"
#include "cg/platform/MainLoop.hpp"
#include "cg/render/SdlPresenter.hpp"
#include "cg/session/ClientHost.hpp"
#include "../world/BattleState.hpp"
#include "../ui/WindowComponentHost.hpp"
#include "../ui/WindowExtension.hpp"
#include "cg/render/RendererResources.hpp"

#include <Windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cwchar>
#include <deque>
#include <iterator>
#include <string>
#include <utility>

#include "cg/core/vm.h"

// 分辨率切换后重排已打开窗口（实现在 ui/WindowPrototypes.cpp）。
namespace cg::ui {
void ReapplyWindowLayout(session::ClientSession& session);
}
// 角色布局存档 WinSaveDate 的读写（实现在 ui/WindowRuntime.cpp 的 cg::ui::detail 里）。
// 布局按 <宽>x<高> 分目录存，切换分辨率必须换目录，否则坐标会串档。
namespace cg::ui::detail {
std::int32_t WindowRuntime_SaveSettings(session::ClientSession& session);
void WindowRuntime_RetargetSettingsToResolution(session::ClientSession& session, int width, int height);
}

// 直接派发场景状态事件（实现在 script/LuaUI.cpp），让 Lua 窗口按新客户区重算位置。
namespace cg::script {
void LuaProcessWinMgrSceneStateChanged(session::ClientSession& session, int type, int state);
}

// 分辨率切换诊断日志，落在工作目录 Log 下便于出问题后取证。
static void ResolutionLog(const char* const format, ...)
{
    std::FILE* const file = std::fopen("Log\\resolution.log", "a");
    if (file == nullptr) return;
    std::va_list arguments;
    va_start(arguments, format);
    std::vfprintf(file, format, arguments);
    va_end(arguments);
    std::fclose(file);
}

namespace cg::platform {

// 消息分发只标脏，避免从窗口回调重入正在工作的 SDL 呈现器。
static bool gWindowRepaintPending = false;
static UINT gAppliedWindowDpi = 0;

// 标准系统标题栏：WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX，尺寸固定不可拉伸。
static constexpr DWORD kWindowStyle = 0x00CA0000;

static UINT WindowDpi(HWND window) noexcept
{
    const UINT dpi = window != nullptr ? GetDpiForWindow(window) : GetDpiForSystem();
    return dpi != 0 ? dpi : USER_DEFAULT_SCREEN_DPI;
}

// 系统菜单里的工具项：本分支没有 F5 热键，两个外置窗都从这里开合。
constexpr UINT kCommandPanel = 0xE100;
constexpr UINT kCommandAssistant = 0xE101;
constexpr UINT kCommandChat = 0xE102;
constexpr UINT kCommandHideGameChat = 0xE103;

static void UpdateToolMenuChecks(HWND window) noexcept
{
    const HMENU menu = GetSystemMenu(window, FALSE);
    if (menu == nullptr) return;
    CheckMenuItem(menu, kCommandPanel,
        MF_BYCOMMAND | (PanelWindowVisible() ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, kCommandAssistant,
        MF_BYCOMMAND | (AssistantWindowVisible() ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, kCommandChat,
        MF_BYCOMMAND | (ExternalChatWindowVisible() ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, kCommandHideGameChat,
        MF_BYCOMMAND | (ExternalChatSuppressesGameChat() ? MF_CHECKED : MF_UNCHECKED));
}

static void AppendToolMenu(HWND window)
{
    const HMENU menu = GetSystemMenu(window, FALSE);
    if (menu == nullptr) return;
    if (GetMenuState(menu, kCommandAssistant, MF_BYCOMMAND) != static_cast<UINT>(-1)) return;
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCommandPanel, L"工具面板(&P)");
    AppendMenuW(menu, MF_STRING, kCommandAssistant, L"瞬移内挂(&T)");
    AppendMenuW(menu, MF_STRING, kCommandChat, L"游戏聊天(&C)");
    AppendMenuW(menu, MF_STRING, kCommandHideGameChat, L"隐藏游戏内聊天(&H)");
    UpdateToolMenuChecks(window);
}

static int Scale(const int value, const UINT dpi) noexcept
{
    return MulDiv(value, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

// 优先使用按 DPI 计算的边框度量；旧系统退回 96 DPI 度量。
static BOOL AdjustFrameRect(RECT* rectangle, const UINT dpi) noexcept
{
    using AdjustForDpi = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
    static const AdjustForDpi adjustForDpi = [] {
        const HMODULE module = GetModuleHandleW(L"user32.dll");
        return module != nullptr
            ? reinterpret_cast<AdjustForDpi>(GetProcAddress(module, "AdjustWindowRectExForDpi")) : nullptr;
    }();
    if (adjustForDpi != nullptr) return adjustForDpi(rectangle, kWindowStyle, FALSE, 0, dpi);
    return AdjustWindowRectEx(rectangle, kWindowStyle, FALSE, 0);
}

static RECT SessionOuterRect(const UINT dpi) noexcept
{
    const SIZE game = SessionGameSize(dpi);
    RECT rectangle {0, 0, game.cx, game.cy};
    AdjustSessionWindowRect(rectangle, dpi);
    return rectangle;
}

// Win11 的 DWM 给顶层窗口附了约 7px 不可见的阴影/拉伸边距，GetWindowRect 会把这圈算进去，
// 于是窗口放在 (0,0) 时可见边框实际内缩约 8px。这里按可见边框（EXTENDED_FRAME_BOUNDS）
// 反算窗口位置，让可见边框落在指定点上，保持原分支"紧贴桌面左上角"的观感。
static void AlignVisibleFrameTo(HWND window, const int x, const int y) noexcept
{
    using GetWindowAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPVOID, DWORD);
    static const GetWindowAttribute getAttribute = [] {
        const HMODULE module = LoadLibraryW(L"dwmapi.dll");
        return module != nullptr
            ? reinterpret_cast<GetWindowAttribute>(GetProcAddress(module, "DwmGetWindowAttribute")) : nullptr;
    }();
    constexpr DWORD kExtendedFrameBounds = 9;
    RECT outer {};
    if (!GetWindowRect(window, &outer)) return;
    RECT visible = outer;
    if (getAttribute != nullptr) {
        RECT bounds {};
        if (SUCCEEDED(getAttribute(window, kExtendedFrameBounds, &bounds, sizeof(bounds)))
            && !IsRectEmpty(&bounds)) {
            visible = bounds;
        }
    }
    const int dx = visible.left - outer.left;
    const int dy = visible.top - outer.top;
    if (dx == 0 && dy == 0) return;
    SetWindowPos(window, nullptr, x - dx, y - dy, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static void ApplyWindowDpi(HWND window, UINT dpi, const RECT* suggested);

// ── 绘图设定侧栏的三档分辨率与切换请求（照搬上一版实现）────────────────────
namespace {

// 顺序与翻页方向一致。
struct GameResolution {
    int width;
    int height;
};
constexpr GameResolution kGameResolutions[3] {
    {640, 480}, {800, 600}, {960, 720},
};

constexpr const wchar_t* kResolutionPreferencePath = L"data\\resolution.cfg";

// 主循环消费的待切换请求；0 表示没有请求。绘制回调里只登记，不重建呈现器。
int gPendingResolutionWidth = 0;
int gPendingResolutionHeight = 0;

int ResolutionIndexOf(const int width, const int height)
{
    for (int index = 0; index < 3; ++index) {
        if (kGameResolutions[index].width == width && kGameResolutions[index].height == height) {
            return index;
        }
    }
    return -1;
}

} // namespace

void SaveResolutionPreference(const int width, const int height)
{
    std::FILE* const stream = _wfopen(kResolutionPreferencePath, L"wb");
    if (stream == nullptr) return;
    std::fprintf(stream, "%d %d\n", width, height);
    std::fclose(stream);
}

bool LoadResolutionPreference(int& width, int& height)
{
    std::FILE* const stream = _wfopen(kResolutionPreferencePath, L"rb");
    if (stream == nullptr) return false;
    int savedWidth = 0;
    int savedHeight = 0;
    const bool parsed = std::fscanf(stream, "%d %d", &savedWidth, &savedHeight) == 2;
    std::fclose(stream);
    if (!parsed || ResolutionIndexOf(savedWidth, savedHeight) < 0) return false;
    width = savedWidth;
    height = savedHeight;
    return true;
}

// 当前分辨率档位；不在三档内时返回 -1。
int CurrentGameResolutionIndex()
{
    return ResolutionIndexOf(gWindowWidth, gWindowHeight);
}

// 绘图设定侧栏箭头调用；实际切换在主循环开头执行，避免在绘制回调里重建呈现器。
void RequestGameResolution(const int width, const int height)
{
    if (ResolutionIndexOf(width, height) < 0) return;
    gPendingResolutionWidth = width;
    gPendingResolutionHeight = height;
}

static bool ApplyRequestedResolution(session::ClientSession& session)
{
    const int width = std::exchange(gPendingResolutionWidth, 0);
    const int height = std::exchange(gPendingResolutionHeight, 0);
    if (width <= 0 || height <= 0) return false;
    if (width == gWindowWidth && height == gWindowHeight) return true;
    // 连点保护：重建呈现器很重，350ms 内重复请求直接丢弃，避免半帧重建留下白屏。
    static ULONGLONG lastApplyTick = 0;
    const ULONGLONG nowTick = GetTickCount64();
    if (lastApplyTick != 0 && nowTick - lastApplyTick < 350) {
        ResolutionLog("[resolution] drop %dx%d (too fast, %llu ms)\n", width, height,
                      nowTick - lastApplyTick);
        return true;
    }
    lastApplyTick = nowTick;
    const int previousWidth = gWindowWidth;
    const int previousHeight = gWindowHeight;
    // 先把旧尺寸的布局按旧目录落盘，再换尺寸；否则客户端仍按旧路径保存，
    // 新尺寸的坐标会被写进旧尺寸的 WinSaveDate，下次按旧尺寸启动时窗口全错位。
    static_cast<void>(ui::detail::WindowRuntime_SaveSettings(session));
    gWindowWidth = width;
    gWindowHeight = height;
    SaveResolutionPreference(width, height);
    ui::ReapplyWindowLayout(session);
    world::CenterBattleLayoutToWindow(session);
    const auto window = reinterpret_cast<HWND>(gLegacyWindow);
    if (window != nullptr) {
        const RECT rect = SessionOuterRect(WindowDpi(window));
        SetWindowPos(window, HWND_NOTOPMOST, gStartX, gStartY,
                     rect.right - rect.left, rect.bottom - rect.top,
                     SWP_FRAMECHANGED | SWP_NOZORDER);
        // 换成新客户区后重新把可见边框对齐到启动坐标。
        AlignVisibleFrameTo(window, gStartX, gStartY);
    }
    render::RebuildRenderer_466B80(session);
    // lua 侧（右边栏/高级功能按钮/拓展栏/各项功能面板）的 x 是创建时按 CONST.Screen.Width 算一次的，
    // 切换分辨率后没人叫它们重算，右贴边的窗体就停在旧右边界上。这里把「右边缘原本贴着旧右边界」
    // 的脚本窗体统一平移到新右边界，再让下面的场景事件把其余布局跑一遍。
    {
        const int delta = width - previousWidth;
        auto& extension = session.UiFrame().extension;
        for (auto& entry : extension.windows) {
            if (!entry) continue;
            auto& scriptWindow = entry->window;
            if ((scriptWindow.state & cg::ui::component_detail::WIN_STATE_CLOSE) != 0 || scriptWindow.scriptHidden) continue;
            if (scriptWindow.width <= 0) continue;
            const int right = scriptWindow.x + scriptWindow.width;
            if (right < previousWidth - 2 || right > previousWidth + 2) continue;
            scriptWindow.x += delta;
            ResolutionLog("[resolution] dock-right window id=%d x=%d right=%d\n",
                          scriptWindow.id, scriptWindow.x, scriptWindow.x + scriptWindow.width);
        }
    }
    // 浮窗吸附要等游戏窗尺寸落定后再算，否则仍按旧窗宽贴边。
    RelayoutPanelWindow();
    RelayoutExternalChatWindow();
    RelayoutAssistantWindow();
    // 让 Lua UI 重新按新客户区摆窗：立刻直发一次场景状态事件（不等下一帧的脏标记比较），
    // 拓展栏（高级功能）这类 x = CONST.Screen.Width - N 的窗口就会重算位置。
    // 注意不要手写 UiFrame().lastScene/lastSceneState：那两个字段归 Lua 场景状态机所有，
    // 从外面改写会让之后的登出/重登被判成「场景没变」，部分窗体重登后不再摆位甚至不显示。
    // 布局存档改挂到新尺寸目录：这一档存过就按它还原原生窗口，没存过就保留上面的默认重排。
    ui::detail::WindowRuntime_RetargetSettingsToResolution(session, width, height);
    // 原生窗口落点可能被上面的还原改过，浮窗吸附再算一次。
    RelayoutPanelWindow();
    RelayoutExternalChatWindow();
    RelayoutAssistantWindow();
    auto& worldScene = session.WorldScene();
    script::LuaProcessWinMgrSceneStateChanged(session, worldScene.sceneType, worldScene.sceneState);
    ResolutionLog("[resolution] %dx%d -> %dx%d scene=%d state=%d panel=%d\n",
                  previousWidth, previousHeight, width, height,
                  worldScene.sceneType, worldScene.sceneState,
                  PanelWindowVisible() ? 1 : 0);
    return true;
}

// 原465A30：改变系统桌面背景色；原颜色由启动链保存，ShutdownClient_457A40末尾恢复。
int SetWindowedDesktopColor()
{
    const INT element = COLOR_BACKGROUND;
    const COLORREF color = 0x00A4A0A0;
    return SetSysColors(1, &element, &color);
}

// 原 WndInit@0x4669F0；WO01固定窗口模式，保留创建及已有窗口的处理。
int InitializeWindow(session::ClientSession& session)
{
    // 首次创建窗口时应用已解析的尺寸，重建窗口复用布局。
    static bool layoutInitialized = false;
    if (!layoutInitialized) {
        // 启动尺寸只认登录器/命令行：给了 /width:/height: 就用它并记下这次选择；
        // 没给则保持默认 640x480。data\resolution.cfg 只作记录，不再反过来改变启动行为
        // （否则上次切到 960x720 会让之后每次登入登出都按大表面重建，明显变慢）。
        const bool fromCommandLine = std::wcsstr(gCommandLine.c_str(), L"/width:") != nullptr
            || std::wcsstr(gCommandLine.c_str(), L"/w:") != nullptr
            || std::wcsstr(gCommandLine.c_str(), L"/height:") != nullptr
            || std::wcsstr(gCommandLine.c_str(), L"/h:") != nullptr;
        if (fromCommandLine) {
            SaveResolutionPreference(gWindowWidth, gWindowHeight);
        }
        ResolutionLog("[resolution] start %dx%d fromCommandLine=%d\n",
                      gWindowWidth, gWindowHeight, fromCommandLine ? 1 : 0);
        ui::InitializeWindowLayout(session);
        layoutInitialized = true;
    }
    world::CenterBattleLayoutToWindow(session);
    const DWORD style = kWindowStyle;
    SetWindowedDesktopColor();
    const UINT dpi = gLegacyWindow != 0
        ? GetDpiForWindow(reinterpret_cast<HWND>(gLegacyWindow)) : GetDpiForSystem();
    const RECT rect = SessionOuterRect(dpi);

    if (gLegacyWindow) {
        // GWL_STYLE 的值仍是 32 位 LONG，不是需要 Ptr 宽化的窗口指针字段。
        SetWindowLongW(reinterpret_cast<HWND>(gLegacyWindow), GWL_STYLE, static_cast<LONG>(style));
        ShowWindow(reinterpret_cast<HWND>(gLegacyWindow), gShowCommand);
        SetWindowPos(
            reinterpret_cast<HWND>(gLegacyWindow), HWND_NOTOPMOST,
            gStartX, gStartY, rect.right - rect.left, rect.bottom - rect.top,
            SWP_FRAMECHANGED);
    } else {
        HWND window = CreateWindowExW(
            0, gWindowClassName, gWindowClassName, style,
            gStartX, gStartY, rect.right - rect.left, rect.bottom - rect.top,
            nullptr, nullptr, reinterpret_cast<HINSTANCE>(gInstance), nullptr);
        gLegacyWindow = reinterpret_cast<std::uintptr_t>(window);
    }

    const HWND created = reinterpret_cast<HWND>(gLegacyWindow);
    if (created != nullptr) {
        gAppliedWindowDpi = dpi;
        const UINT actualDpi = GetDpiForWindow(created);
        if (actualDpi != 0 && actualDpi != dpi) ApplyWindowDpi(created, actualDpi, nullptr);
        AppendToolMenu(created);
    }

    // 原 0x466B56 的公共尾部；已有窗口也必须再次 ShowWindow。
    ShowWindow(reinterpret_cast<HWND>(gLegacyWindow), gShowCommand);
    // DWM 阴影边距会让可见边框内缩，显示后再按可见边框对齐到 gStartX/gStartY。
    AlignVisibleFrameTo(reinterpret_cast<HWND>(gLegacyWindow), gStartX, gStartY);
    // 重登（窗口被重建）后把工具面板恢复成关之前的样子：原来开着就自动再开出来。
    RestorePanelWindowIfRequested();
    return UpdateWindow(reinterpret_cast<HWND>(gLegacyWindow));
}

// 原 0x466D50；移除并派发整个队列，遇到 WM_QUIT 立即返回零。
int PumpWindowMessages()
{
    // 绘图设定里的分辨率切换在这里落地：绘制回调只登记请求。
    if (gPendingResolutionWidth != 0) {
        if (auto* const session = session::GetClientHost().CurrentSession()) {
            static_cast<void>(ApplyRequestedResolution(*session));
        }
    }
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        if (message.message == WM_QUIT) {
            return 0;
        }
        if (message.message != WM_KEYDOWN
            || message.hwnd != reinterpret_cast<HWND>(gLegacyWindow)
            || RouteSessionKeyDown(static_cast<std::uint32_t>(message.wParam),
                static_cast<std::uint32_t>(message.lParam))) {
            TranslateMessage(&message);
        }
        DispatchMessageW(&message);
    }
    // SDL 3.4.8 的外部窗口过程可能直接消费 WM_DPICHANGED。
    const HWND window = reinterpret_cast<HWND>(gLegacyWindow);
    if (window != nullptr && !IsIconic(window)) {
        const UINT dpi = GetDpiForWindow(window);
        if (dpi != 0 && dpi != gAppliedWindowDpi) ApplyWindowDpi(window, dpi, nullptr);
    }
    if (std::exchange(gWindowRepaintPending, false)) {
        render::RepaintSessionWindow();
    }
    return 1;
}

UINT SessionGameDpi(HWND window) noexcept
{
    return gDpiScaling ? WindowDpi(window) : USER_DEFAULT_SCREEN_DPI;
}

SIZE SessionGameSize(const UINT windowDpi) noexcept
{
    if (!gDpiScaling) return {gWindowWidth, gWindowHeight};
    return {Scale(gWindowWidth, windowDpi), Scale(gWindowHeight, windowDpi)};
}

// 客户区尺寸换算为含系统标题栏与边框的窗口尺寸。
void AdjustSessionWindowRect(RECT& rectangle, const UINT dpi) noexcept
{
    RECT frame {0, 0, rectangle.right - rectangle.left, rectangle.bottom - rectangle.top};
    if (!AdjustFrameRect(&frame, dpi)) return;
    rectangle.right = rectangle.left + (frame.right - frame.left);
    rectangle.bottom = rectangle.top + (frame.bottom - frame.top);
}

RECT SessionGameRect(HWND window) noexcept
{
    RECT client {};
    if (!GetClientRect(window, &client)) return {};
    return client;
}

static void ApplyWindowDpi(HWND window, const UINT dpi, const RECT* suggested)
{
    const RECT rect = SessionOuterRect(dpi);
    const UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_FRAMECHANGED;
    if (SetWindowPos(window, nullptr, suggested ? suggested->left : 0, suggested ? suggested->top : 0,
            rect.right - rect.left, rect.bottom - rect.top, suggested ? flags : flags | SWP_NOMOVE)) {
        gAppliedWindowDpi = dpi;
    }
}

bool HandleSessionWindowMessage(HWND window, const UINT message, const WPARAM wParam, const LPARAM lParam, LRESULT& result)
{
    result = 0;
    switch (message) {
    case WM_ERASEBKGND:
        result = 1;
        return true;
    case WM_PAINT: {
        PAINTSTRUCT paint {};
        BeginPaint(window, &paint);
        EndPaint(window, &paint);
        if (!IsIconic(window)) gWindowRepaintPending = true;
        return true;
    }
    case WM_GETMINMAXINFO: {
        // 固定客户区：系统标题栏只提供最小化与关闭，不提供拉伸。
        const RECT rectangle = SessionOuterRect(WindowDpi(window));
        auto& limits = *reinterpret_cast<MINMAXINFO*>(lParam);
        limits.ptMinTrackSize = {rectangle.right - rectangle.left, rectangle.bottom - rectangle.top};
        limits.ptMaxTrackSize = limits.ptMinTrackSize;
        return true;
    }
    case WM_DPICHANGED:
        ApplyWindowDpi(window, LOWORD(wParam), reinterpret_cast<const RECT*>(lParam));
        return true;
    case WM_SIZE:
        // 游戏窗尺寸/分辨率变化后把工具面板重新吸附回画面右缘；面板没开时是空操作。
        RelayoutPanelWindow();
        return false;
    case WM_SYSCOMMAND: {
        const UINT command = wParam & 0xFFF0u;
        if (command == SC_MAXIMIZE || command == SC_SIZE) return true;
        if (command == kCommandPanel) {
            TogglePanelWindow();
            UpdateToolMenuChecks(window);
            return true;
        }
        if (command == kCommandAssistant) {
            ToggleAssistantWindow();
            UpdateToolMenuChecks(window);
            return true;
        }
        if (command == kCommandChat) {
            ToggleExternalChatWindow();
            UpdateToolMenuChecks(window);
            return true;
        }
        if (command == kCommandHideGameChat) {
            ToggleExternalGameChatHidden();
            UpdateToolMenuChecks(window);
            return true;
        }
        return false;
    }
    case WM_INITMENU:
        UpdateToolMenuChecks(window);
        return false;
    case WM_NCDESTROY:
        ShutdownSessionWindow();
        return false;
    default:
        return false;
    }
}

namespace session_window_detail {

enum class CommandKind { None, Select, Close };
struct Command {
    CommandKind kind = CommandKind::None;
    std::uint64_t id = 0;
    bool operator==(const Command&) const = default;
};

static std::deque<Command> gCommands;

static bool Queue(const Command command)
{
    try {
        gCommands.push_back(command);
        return true;
    } catch (...) {
        ShowWideMessage(L"无法提交会话操作。", L"确认", MB_OK | MB_ICONERROR);
        return false;
    }
}

} // namespace session_window_detail

bool RequestSessionActivation(const std::uint64_t sessionId)
{
    using namespace session_window_detail;
    for (auto& entry : session::GetClientHost().Sessions()) {
        if (entry.id != sessionId) continue;
        if (!entry.initialized || entry.session.Lua().shuttingDown) return false;
        // 不略过当前项：队列中先前的选择可能在本请求之前切往其他会话。
        return Queue({CommandKind::Select, sessionId});
    }
    return false;
}

bool ProcessSessionWindowCommands()
{
    using namespace session_window_detail;
    auto& host = session::GetClientHost();
    // 激活事件回调可以再次请求切换；新请求留到下一帧，避免同帧反复派发。
    const auto commandCount = gCommands.size();
    for (std::size_t i = 0; i < commandCount && !gCommands.empty(); ++i) {
        const Command command = gCommands.front();
        gCommands.pop_front();
        auto entry = std::find_if(host.Sessions().begin(), host.Sessions().end(),
            [&](const auto& item) { return item.id == command.id && item.initialized; });
        if (entry == host.Sessions().end()) continue;
        if (command.kind == CommandKind::Select) {
            if (!host.SelectSession(command.id)) {
                ShowWideMessage(L"切换会话失败，已保留原会话。", L"确认", MB_OK | MB_ICONERROR);
            }
        } else if (command.kind == CommandKind::Close) {
            if (host.CurrentId() == command.id && host.SessionCount() > 1) {
                auto adjacent = std::next(entry);
                if (adjacent == host.Sessions().end()) adjacent = std::prev(entry);
                if (!host.SelectSession(adjacent->id)) {
                    ShowWideMessage(L"无法切换相邻会话，本次未关闭。", L"确认", MB_OK | MB_ICONERROR);
                    continue;
                }
            }
            ShutdownSessionRuntime(entry->session, true);
            static_cast<void>(host.RemoveSession(command.id));
            if (host.SessionCount() == 0) return false;
        }
    }
    return true;
}

void RefreshSessionWindow()
{
    VM_LIGHT_START
    const HWND window = reinterpret_cast<HWND>(gLegacyWindow);
    if (window != nullptr) {
        std::wstring title = L"CG2D RE";
        if (const auto* current = session::GetClientHost().CurrentSession()) {
            title += L" - ";
            title += session::GetClientHost().CurrentLabel();
            if (current->Disconnected()) title += L" [断线]";
        }
        SetWindowTextW(window, title.c_str());
        UpdateSystemCursorLocation(IsPointerInGameClient());
    }
    VM_LIGHT_END
}

void ShutdownSessionWindow() noexcept
{
    session_window_detail::gCommands.clear();
    DestroyPanelWindow();
    SetSystemCursorVisible(true);
}

} // namespace cg::platform
