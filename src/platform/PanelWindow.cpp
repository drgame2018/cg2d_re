#include "PanelWindow.hpp"

#include "AssistantWindow.hpp"
#include "ExternalChatWindow.hpp"
#include "cg/platform/LegacyWindow.hpp"
#include "cg/platform/Startup.hpp"

#include <Windows.h>

#include <algorithm>

namespace cg::platform {
namespace {

constexpr wchar_t kPanelClass[] = L"CG2D_RE_Panel";
constexpr wchar_t kPanelTitle[] = L"魔力宝贝祝您游戏愉快！";

constexpr int kBaseWidth = 440;      // 96 DPI 下的初始客户区宽度。
constexpr int kBaseHeight = 600;     // 拿到游戏窗尺寸前的兜底高度。
constexpr int kTitleStrip = 24;      // 自绘标题条高度（无边框窗自带的一条）。
constexpr int kAssistantMin = 290;   // 功能框最小高度：刚好放下位置行、坐标行、模式行、状态栏与最小列表。
constexpr int kChatMin = 160;        // 聊天区最小高度。
constexpr int kChatPreferred = 300;  // 聊天区默认高度。
constexpr int kSplitter = 5;         // 分隔条厚度，用于拖动改高度。

HWND gPanel = nullptr;
UINT gDpi = USER_DEFAULT_SCREEN_DPI;
bool gClassRegistered = false;
int gChatHeight = 0;      // 0 表示还没被拖动过，按默认值算。
int gStripHeight = -1;    // 自绘标题条实际高度（= 游戏窗标题栏高度），-1 表示还没测过。
bool gDragging = false;

// 面板的三种排布：两块合并、只内挂、只聊天。单块模式下另一块只是隐藏（不销毁，
// 聊天记录和瞬移记录都还在），宽度/高度/贴边方式与合并态完全一致。
enum class Layout { Both, AssistantOnly, ChatOnly };
Layout gLayout = Layout::Both;
// 上次会话结束前面板是不是开着的；开着就记住那时的排布，重登/重开窗后自动恢复。
bool gRestoreRequested = false;
Layout gRestoreLayout = Layout::Both;
int gPaintCount = 0;   // 取证：WM_PAINT 次数
int gEraseCount = 0;   // 取证：WM_ERASEBKGND 次数
// 面板当前是否处于显示态：WM_SHOWWINDOW 维护。用来在 WM_DESTROY 时判断
// 「销毁前是开着还是关着」，避免面板被连带销毁后重登不再自动开出来。
bool gPanelShown = false;

int Scale(const int value) noexcept
{
    return MulDiv(value, static_cast<int>(gDpi), USER_DEFAULT_SCREEN_DPI);
}

// 首次显示留白的取证：把面板/两个子窗的矩形与显隐记一行到 panel_diag.log。
void PanelDiag(const wchar_t* const tag) noexcept
{
    const HANDLE file = CreateFileW(L"panel_diag.log", FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    wchar_t line[512] {};
    RECT window {};
    RECT client {};
    if (gPanel != nullptr) {
        GetWindowRect(gPanel, &window);
        GetClientRect(gPanel, &client);
    }
    int length = wsprintfW(line, L"[%s] win=(%ld,%ld)-(%ld,%ld) client=%ldx%ld layout=%d paint=%d erase=%d",
        tag, window.left, window.top, window.right, window.bottom,
        client.right, client.bottom, static_cast<int>(gLayout), gPaintCount, gEraseCount);
    const auto append = [&line, &length](const wchar_t* const name, void* const handle) {
        RECT rect {};
        if (handle != nullptr && GetWindowRect(static_cast<HWND>(handle), &rect) != FALSE) {
            length += wsprintfW(line + length, L" %s=(%ld,%ld)-(%ld,%ld)vis=%d",
                name, rect.left, rect.top, rect.right, rect.bottom,
                IsWindowVisible(static_cast<HWND>(handle)) != FALSE ? 1 : 0);
        } else {
            length += wsprintfW(line + length, L" %s=null", name);
        }
    };
    append(L"assist", AssistantWindowNativeHandle());
    append(L"chat", ExternalChatWindowNativeHandle());
    length += wsprintfW(line + length, L"\r\n");
    DWORD written = 0;
    static_cast<void>(WriteFile(file, line, static_cast<DWORD>(length * sizeof(wchar_t)), &written, nullptr));
    CloseHandle(file);
}

// 面板生命周期取证：创建/显示/隐藏/销毁/恢复各记一行到 panel_life.log，
// 带时间戳和当时的游戏窗矩形，用来定位「登出再进入面板不出现」。
void PanelLife(const wchar_t* const tag, const long a = 0, const long b = 0) noexcept
{
    const HANDLE file = CreateFileW(L"panel_life.log", FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME now {};
    GetLocalTime(&now);
    RECT window {};
    RECT game {};
    if (gPanel != nullptr && ::IsWindow(gPanel) != FALSE) GetWindowRect(gPanel, &window);
    const HWND owner = reinterpret_cast<HWND>(gLegacyWindow);
    if (owner != nullptr && ::IsWindow(owner) != FALSE) GetWindowRect(owner, &game);
    wchar_t line[640] {};
    const int length = wsprintfW(line,
        L"[%02u:%02u:%02u.%03u] %s panel=%p win=(%ld,%ld)-(%ld,%ld) vis=%d shown=%d "
        L"layout=%d restore=%d game=%p gam=(%ld,%ld)-(%ld,%ld) a=%ld b=%ld\r\n",
        now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, tag,
        static_cast<void*>(gPanel), window.left, window.top, window.right, window.bottom,
        (gPanel != nullptr && ::IsWindowVisible(gPanel) != FALSE) ? 1 : 0,
        gPanelShown ? 1 : 0, static_cast<int>(gLayout), gRestoreRequested ? 1 : 0,
        static_cast<void*>(owner), game.left, game.top, game.right, game.bottom, a, b);
    DWORD written = 0;
    static_cast<void>(WriteFile(file, line, static_cast<DWORD>(length * sizeof(wchar_t)), &written, nullptr));
    CloseHandle(file);
}

// 自绘标题条要跟游戏窗的标题栏一样高，面板内容区上下边才能和游戏画面严格对齐；
// 直接写死 24 会比游戏标题栏（约 31）矮一截，视觉上就多出一段。
int StripHeight() noexcept
{
    return gStripHeight > 0 ? gStripHeight : Scale(kTitleStrip);
}

// 量游戏窗标题栏高度：拿它自己的样式和 DPI 算非客户区上边距。
int MeasureGameTitleBar(const HWND owner) noexcept
{
    if (owner == nullptr) return Scale(kTitleStrip);
    RECT frame {0, 0, 500, 500};
    const auto style = static_cast<DWORD>(GetWindowLongPtrW(owner, GWL_STYLE));
    const auto exStyle = static_cast<DWORD>(GetWindowLongPtrW(owner, GWL_EXSTYLE));
    if (AdjustWindowRectExForDpi(&frame, style, FALSE, exStyle, gDpi) == FALSE) {
        return Scale(kTitleStrip);
    }
    const int inset = -frame.top;
    return inset > 0 ? inset : Scale(kTitleStrip);
}

std::wstring PanelTitle()
{
    return kPanelTitle;
}

int ChatAreaHeight(const int totalHeight) noexcept
{
    const int minChat = Scale(kChatMin);
    // 功能框最小高度之外还要给顶部自绘标题条留位置，否则 640x480 档会把功能框压残。
    const int minAssistant = Scale(kAssistantMin) + StripHeight();
    // 没拖过就按窗口高度的 40% 给聊天区，功能框默认占大头。
    const int preferred = gChatHeight > 0 ? gChatHeight
                                          : std::max<int>(Scale(kChatMin), totalHeight * 2 / 5);
    return std::clamp(preferred, minChat, std::max(minChat, totalHeight - minAssistant - kSplitter));
}

int SplitterTop(const int totalHeight) noexcept
{
    return totalHeight - ChatAreaHeight(totalHeight) - kSplitter;
}

// 摆放一个子窗，并确保它内部控件排布真的跑过一遍。
// MoveWindow 在尺寸不变时不会发 WM_SIZE，而子窗的 WM_CREATE 阶段 gWindow/gChatWindow
// 还没赋值、排布函数直接返回，结果控件会永远停在创建时的 10x10。
void PlaceChild(void* const raw, const int x, const int y, const int width, const int height)
{
    auto* const child = static_cast<HWND>(raw);
    if (child == nullptr) return;
    MoveWindow(child, x, y, width, height, TRUE);
    SendMessageW(child, WM_SIZE, SIZE_RESTORED, MAKELPARAM(width, height));
}

// 上：功能框（多标签），下：聊天区；中间 kSplitter 像素留给拖动条。
// 单块模式（只开内挂或只开聊天）时，唯一那块占满标题条以下的整个区域。
void LayoutChildren()
{
    if (gPanel == nullptr) return;
    RECT client {};
    GetClientRect(gPanel, &client);
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    if (width <= 0 || height <= 0) return;

    // 顶部自绘标题条占掉一条，其下才是功能框/聊天区。
    const int bodyTop = StripHeight();
    if (gLayout != Layout::Both) {
        const int bodyHeight = std::max(0, height - bodyTop);
        if (gLayout == Layout::AssistantOnly) {
            PlaceChild(AssistantWindowNativeHandle(), 0, bodyTop, width, bodyHeight);
        } else {
            PlaceChild(ExternalChatWindowNativeHandle(), 0, bodyTop, width, bodyHeight);
        }
        return;
    }
    const int topHeight = std::max(bodyTop, SplitterTop(height));
    const int chatHeight = std::max(0, height - topHeight - kSplitter);

    PlaceChild(AssistantWindowNativeHandle(), 0, bodyTop, width,
        std::max(0, topHeight - bodyTop));
    PlaceChild(ExternalChatWindowNativeHandle(), 0, topHeight + kSplitter, width, chatHeight);
}

// 子窗整块强制重画：分层父窗显示后，子窗只有创建时那一小块被标脏过，
// 剩下的客户区永远不画，看起来就是"只画出标签条、下面透出桌面"。
void ForceRepaintChild(void* const raw)
{
    auto* const child = static_cast<HWND>(raw);
    if (child == nullptr || IsWindowVisible(child) == FALSE) return;
    InvalidateRect(child, nullptr, TRUE);
    RedrawWindow(child, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
    UpdateWindow(child);
}

// 切换排布：控制两个子窗的显隐，再重排 + 整窗重画（分层窗改布局常留白）。
// 隐藏用「ShowWindow(SW_HIDE) + SetWindowPos(SWP_HIDEWINDOW) + 收到 1x1 角落」三重保险：
// 分层父窗下单独一次 ShowWindow(SW_HIDE) 实测会被系统忽略，块会继续盖在上面。
void ApplyLayout(const Layout layout)
{
    gLayout = layout;
    if (gPanel == nullptr) return;
    const auto place = [](void* const raw, const bool visible) {
        auto* const child = static_cast<HWND>(raw);
        if (child == nullptr) return;
        if (!visible) {
            ShowWindow(child, SW_HIDE);
            SetWindowPos(child, nullptr, 0, 0, 0, 0,
                SWP_HIDEWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            MoveWindow(child, -32000, -32000, 1, 1, FALSE);
            return;
        }
        ShowWindow(child, SW_SHOW);
        SetWindowPos(child, nullptr, 0, 0, 0, 0,
            SWP_SHOWWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    };
    place(AssistantWindowNativeHandle(), layout != Layout::ChatOnly);
    place(ExternalChatWindowNativeHandle(), layout != Layout::AssistantOnly);
    LayoutChildren();
    ForceRepaintChild(AssistantWindowNativeHandle());
    ForceRepaintChild(ExternalChatWindowNativeHandle());
    InvalidateRect(gPanel, nullptr, TRUE);
    RedrawWindow(gPanel, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

// 拖动分隔条：改聊天区高度，功能框（含瞬移记录列表）随之伸缩。
void DragSplitter(const int clientY)
{
    if (gPanel == nullptr) return;
    RECT client {};
    GetClientRect(gPanel, &client);
    const int height = client.bottom - client.top;
    const int minChat = Scale(kChatMin);
    const int minAssistant = Scale(kAssistantMin) + StripHeight();
    const int wanted = height - clientY - kSplitter;
    gChatHeight = std::clamp(wanted, minChat,
        std::max(minChat, height - minAssistant - kSplitter));
    LayoutChildren();
    InvalidateRect(gPanel, nullptr, TRUE);
}

LRESULT CALLBACK PanelProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_CREATE: {
        gDpi = GetDpiForWindow(window);
        if (gDpi == 0) gDpi = USER_DEFAULT_SCREEN_DPI;
        // 只建子窗，不做显隐/排布：此时窗口还没显示、还是分层窗，任何 ShowWindow
        // 都可能被忽略，导致该收起的块一直盖在上面（曾把标题条整个压掉）。
        CreateAssistantWindowChild(window);
        CreateExternalChatWindowChild(window);
        PanelLife(L"wm_create");
        return 0;
    }
    case WM_SHOWWINDOW: {
        gPanelShown = wParam != FALSE;
        PanelLife(wParam != FALSE ? L"wm_show" : L"wm_hide", static_cast<long>(lParam));
        return 0;
    }
    case WM_SIZE:
        LayoutChildren();
        ForceRepaintChild(AssistantWindowNativeHandle());
        ForceRepaintChild(ExternalChatWindowNativeHandle());
        InvalidateRect(window, nullptr, TRUE);
        return 0;
    case WM_PAINT: {
        ++gPaintCount;
        PAINTSTRUCT paint {};
        const HDC device = BeginPaint(window, &paint);
        RECT client {};
        GetClientRect(window, &client);
        FillRect(device, &client, GetSysColorBrush(COLOR_BTNFACE));
        // 自绘标题条（无边框窗）：只放标题文字，整条当拖动条。
        // 不再画关闭钮：隐藏游戏内聊天后再点 × 会把两个聊天入口一起关掉，留热键/指令开关即可。
        const int strip = StripHeight();
        RECT titleBar {client.left, client.top, client.right, client.top + strip};
        HBRUSH barBrush = CreateSolidBrush(RGB(58, 84, 126));
        FillRect(device, &titleBar, barBrush);
        DeleteObject(barBrush);
        HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        HFONT previous = static_cast<HFONT>(SelectObject(device, font));
        SetBkMode(device, TRANSPARENT);
        SetTextColor(device, RGB(238, 242, 250));
        RECT textRect = titleBar;
        textRect.left += Scale(8);
        textRect.right -= Scale(8);
        DrawTextW(device, kPanelTitle, -1, &textRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(device, previous);
        // 上下两块之间的分隔线，画在拖动条中间（单块模式没有分隔条）。
        if (gLayout == Layout::Both) {
            const int dividerY = SplitterTop(client.bottom - client.top) + kSplitter / 2;
            if (dividerY > 0 && dividerY < client.bottom) {
                RECT divider {client.left, dividerY, client.right, dividerY + 1};
                FillRect(device, &divider, GetSysColorBrush(COLOR_3DSHADOW));
            }
        }
        EndPaint(window, &paint);
        return 0;
    }
    case WM_NCHITTEST: {
        // 标题条整条当标题栏用，只负责拖动；关闭入口只留热键/指令。
        POINT cursor {static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
        ScreenToClient(window, &cursor);
        if (cursor.y >= 0 && cursor.y < StripHeight()) {
            return HTCAPTION;
        }
        return HTCLIENT;
    }
    case WM_ERASEBKGND: {
        ++gEraseCount;
        RECT client {};
        GetClientRect(window, &client);
        FillRect(reinterpret_cast<HDC>(wParam), &client, GetSysColorBrush(COLOR_BTNFACE));
        return 1;
    }
    case WM_GETMINMAXINFO: {
        auto& limits = *reinterpret_cast<MINMAXINFO*>(lParam);
        limits.ptMinTrackSize.x = Scale(340);
        limits.ptMinTrackSize.y = Scale(480);
        return 0;
    }
    case WM_SETCURSOR: {
        if (LOWORD(lParam) != HTCLIENT || gLayout != Layout::Both) break;
        POINT cursor {};
        GetCursorPos(&cursor);
        ScreenToClient(window, &cursor);
        RECT client {};
        GetClientRect(window, &client);
        const int splitter = SplitterTop(client.bottom - client.top);
        if (cursor.y >= splitter - Scale(2) && cursor.y <= splitter + kSplitter + Scale(2)) {
            SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32645))); // IDC_SIZENS
            return TRUE;
        }
        break;
    }
    case WM_LBUTTONDOWN: {
        if (gLayout != Layout::Both) break;
        const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
        RECT client {};
        GetClientRect(window, &client);
        const int splitter = SplitterTop(client.bottom - client.top);
        if (y >= splitter - Scale(2) && y <= splitter + kSplitter + Scale(2)) {
            gDragging = true;
            SetCapture(window);
            return 0;
        }
        break;
    }
    case WM_MOUSEMOVE:
        if (gDragging) {
            DragSplitter(static_cast<int>(static_cast<short>(HIWORD(lParam))));
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (gDragging) {
            gDragging = false;
            ReleaseCapture();
            DragSplitter(static_cast<int>(static_cast<short>(HIWORD(lParam))));
            return 0;
        }
        break;
    case WM_CLOSE:
        gPanelShown = false;
        PanelLife(L"wm_close");
        ShowWindow(window, SW_HIDE);
        return 0;
    case WM_DESTROY: {
        // 面板可能不是走 DestroyPanelWindow()，而是被窗口链连带销毁；
        // 这时也要按「销毁前开着的排布」登记恢复请求，否则重登后面板不再自动出现。
        const bool wasShown = gPanelShown;
        PanelLife(L"wm_destroy", wasShown ? 1 : 0, static_cast<long>(gLayout));
        if (wasShown) {
            gRestoreRequested = true;
            gRestoreLayout = gLayout;
        }
        gPanelShown = false;
        gPanel = nullptr;
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void EnsureClass()
{
    if (gClassRegistered) return;
    WNDCLASSW type {};
    type.style = CS_DBLCLKS;
    type.lpfnWndProc = PanelProcedure;
    type.hInstance = reinterpret_cast<HINSTANCE>(gInstance);
    type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    // 面板带 WS_EX_APPWINDOW 会出现在任务栏，图标与主窗统一用内嵌资源 ID 1。
    type.hIcon = static_cast<HICON>(LoadImageW(type.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON,
        0, 0, LR_DEFAULTCOLOR | LR_SHARED));
    type.hbrBackground = nullptr;
    type.lpszClassName = kPanelClass;
    WNDCLASSW existing {};
    if (GetClassInfoW(type.hInstance, kPanelClass, &existing) == 0 && RegisterClassW(&type) == 0) {
        return;
    }
    gClassRegistered = true;
}

} // namespace

void CreatePanelWindow()
{
    PanelLife(L"create_enter", gLegacyWindow != 0 ? 1 : 0, static_cast<long>(gLayout));
    // 句柄可能在上一次会话里随游戏窗一起被销毁（WM_NCDESTROY → ShutdownSessionWindow），
    // 这里先验活，避免拿着失效句柄去 ShowWindow 变成「面板明明打开了却不显示」。
    if (gPanel != nullptr && ::IsWindow(gPanel) == FALSE) gPanel = nullptr;
    if (gPanel != nullptr) {
        PanelLife(L"create_already");
        ShowWindow(gPanel, SW_SHOW);
        SetForegroundWindow(gPanel);
        return;
    }
    EnsureClass();
    const HWND owner = reinterpret_cast<HWND>(gLegacyWindow);
    const UINT dpi = owner != nullptr ? GetDpiForWindow(owner) : GetDpiForSystem();
    const UINT useDpi = dpi != 0 ? dpi : USER_DEFAULT_SCREEN_DPI;
    gDpi = useDpi;
    gStripHeight = MeasureGameTitleBar(owner); // 标题条高度随游戏标题栏走

    // 高度 = 标题栏 + 游戏客户区，即从游戏窗外框顶一直到游戏画面底边，
    // 这样标题条与游戏标题栏等高、面板内容区与游戏画面上下严格对齐。
    RECT clientRect {0, 0, MulDiv(kBaseWidth, useDpi, USER_DEFAULT_SCREEN_DPI),
        MulDiv(kBaseHeight, useDpi, USER_DEFAULT_SCREEN_DPI)};
    if (owner != nullptr) {
        RECT game {};
        RECT gameClient {};
        if (GetWindowRect(owner, &game) != FALSE && game.bottom > game.top
            && GetClientRect(owner, &gameClient) != FALSE) {
            clientRect.bottom = static_cast<LONG>(gStripHeight) + (gameClient.bottom - gameClient.top);
        }
        const LONG minHeight = static_cast<LONG>(gStripHeight)
            + MulDiv(kAssistantMin + kChatMin + kSplitter, useDpi, USER_DEFAULT_SCREEN_DPI);
        if (clientRect.bottom < minHeight) clientRect.bottom = minHeight;
    }
    RECT frame = clientRect;
    AdjustWindowRectExForDpi(&frame, WS_POPUP, FALSE, 0, useDpi);
    int width = frame.right - frame.left;
    int height = frame.bottom - frame.top;

    int x = 0;
    int y = 0;
    if (owner != nullptr) {
        RECT game {};
        GetWindowRect(owner, &game);
        MONITORINFO monitor {};
        monitor.cbSize = sizeof(monitor);
        const bool haveMonitor = GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE;
        if (haveMonitor) {
            const int workHeight = monitor.rcWork.bottom - monitor.rcWork.top;
            if (height > workHeight) height = workHeight;
        }
        // 无边框窗的客户区就是窗口本身，横向贴住游戏窗客户区右缘（正好盖住游戏窗那条 8px 边框），纵向对齐游戏窗顶部。
        POINT topLeft {0, 0};
        POINT bottomRight {static_cast<LONG>(game.right), 0};
        RECT gameClient {};
        if (GetClientRect(owner, &gameClient) != FALSE) {
            bottomRight.x = gameClient.right;
            bottomRight.y = gameClient.bottom;
        }
        ClientToScreen(owner, &topLeft);
        ClientToScreen(owner, &bottomRight);
        x = bottomRight.x;
        y = game.top;
        if (haveMonitor) {
            if (x + width > monitor.rcWork.right) {
                x = std::max<int>(monitor.rcWork.left, topLeft.x - width);
            }
            y = std::clamp<int>(y, monitor.rcWork.top,
                std::max<int>(monitor.rcWork.top, monitor.rcWork.bottom - height));
        }
    }

    gPanel = CreateWindowExW(WS_EX_APPWINDOW, kPanelClass, PanelTitle().c_str(),
        WS_POPUP, x, y, width, height, nullptr, nullptr,
        reinterpret_cast<HINSTANCE>(gInstance), nullptr);
    if (gPanel == nullptr) return;
    // 任务栏/Alt+Tab 图标和主窗统一（内嵌资源 ID 1）。
    {
        const auto instance = reinterpret_cast<HINSTANCE>(gInstance);
        if (const HICON icon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR | LR_SHARED))) {
            SendMessageW(gPanel, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
        }
        if (const HICON icon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR | LR_SHARED))) {
            SendMessageW(gPanel, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
        }
    }
    // 不再用 WS_EX_LAYERED：实测分层父窗会丢掉子窗画好的内容（只剩标题条/标签条，
    // 其余整块透出桌面）。改成普通窗口，子窗内容才真正合成上去。
    PanelDiag(L"create-before-show");
    ShowWindow(gPanel, SW_SHOWNOACTIVATE);
    UpdateWindow(gPanel);
    // 窗口真正显示之后再排布/显隐子窗：创建期对分层窗的子窗做 ShowWindow 会被系统吞掉。
    ApplyLayout(gLayout);
    UpdateWindow(gPanel);
    PanelDiag(L"create-after-show");
}

void TogglePanelWindow()
{
    PanelLife(L"toggle_panel");
    if (gPanel == nullptr) {
        CreatePanelWindow();
        return;
    }
    if (IsWindowVisible(gPanel) != FALSE) {
        ShowWindow(gPanel, SW_HIDE);
    } else {
        ShowWindow(gPanel, SW_SHOW);
        SetForegroundWindow(gPanel);
    }
}

// 分辨率切换后重新吸附：面板贴回游戏窗右侧、高度跟随新的客户区，
// 否则会停在旧分辨率算出的位置上（游戏窗变大就被盖住，或干脆落到屏幕外）。
void RelayoutPanelWindow()
{
    if (gPanel == nullptr) return;
    const HWND owner = reinterpret_cast<HWND>(gLegacyWindow);
    if (owner == nullptr) return;
    const UINT dpi = GetDpiForWindow(owner);
    gDpi = dpi != 0 ? dpi : USER_DEFAULT_SCREEN_DPI;
    gStripHeight = MeasureGameTitleBar(owner);

    RECT game {};
    RECT gameClient {};
    if (GetWindowRect(owner, &game) == FALSE) return;
    if (GetClientRect(owner, &gameClient) == FALSE) return;

    RECT current {};
    if (GetWindowRect(gPanel, &current) == FALSE) return;
    int width = static_cast<int>(current.right - current.left);
    if (width <= 0) width = Scale(kBaseWidth);

    // 高度 = 标题栏 + 客户区：底边落在游戏画面底边，标题条与游戏标题栏等高。
    const int minPanelHeight = gStripHeight + Scale(kAssistantMin + kChatMin + kSplitter);
    const LONG wantedHeight = static_cast<LONG>(gStripHeight) + (gameClient.bottom - gameClient.top);
    RECT frame {0, 0, 100,
        std::max<LONG>(wantedHeight, static_cast<LONG>(minPanelHeight))};
    AdjustWindowRectExForDpi(&frame, WS_POPUP, FALSE, 0, gDpi);
    int height = static_cast<int>(frame.bottom - frame.top);

    const bool wasVisible = IsWindowVisible(gPanel) != FALSE;
    // 面板无边框，横向贴住游戏窗客户区右缘，正好压住游戏窗那条 8px 边框，视觉上零缝。
    POINT clientTopLeft {0, 0};
    POINT clientBottomRight {static_cast<LONG>(game.right), 0};
    ClientToScreen(owner, &clientTopLeft);
    clientBottomRight.x = gameClient.right;
    clientBottomRight.y = gameClient.bottom;
    ClientToScreen(owner, &clientBottomRight);
    int x = static_cast<int>(clientBottomRight.x);
    int y = static_cast<int>(game.top);
    MONITORINFO monitor {};
    monitor.cbSize = sizeof(monitor);
    if (GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE) {
        const int workWidth = static_cast<int>(monitor.rcWork.right - monitor.rcWork.left);
        const int workHeight = static_cast<int>(monitor.rcWork.bottom - monitor.rcWork.top);
        if (height > workHeight) height = workHeight;
        if (width > workWidth) width = workWidth;
        if (x + width > monitor.rcWork.right) {
            x = static_cast<int>(clientTopLeft.x) - width;
        }
        // 两侧都放不下时也不许出屏，宁可压住游戏窗一角。
        x = std::clamp<int>(x, monitor.rcWork.left,
            std::max<int>(monitor.rcWork.left, monitor.rcWork.right - width));
        y = std::clamp<int>(y, monitor.rcWork.top,
            std::max<int>(monitor.rcWork.top, monitor.rcWork.bottom - height));
    }
    // 原来可见就保持可见并抬到普通窗口最上层，避免被放大后的游戏窗盖住。
    SetWindowPos(gPanel, nullptr, x, y, width, height,
                 SWP_NOACTIVATE | SWP_FRAMECHANGED | (wasVisible ? SWP_SHOWWINDOW : 0));
    LayoutChildren();
    if (wasVisible) {
        // 改完尺寸后子控件常留白（白屏），隐藏再显示可强制整块重绘。
        ShowWindow(gPanel, SW_HIDE);
        ShowWindow(gPanel, SW_SHOWNOACTIVATE);
    }
    // 分层窗在改尺寸后常常只重画自己、子控件留白，这里强制连子窗一起重画。
    RedrawWindow(gPanel, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
    UpdateWindow(gPanel);
}

void ShowPanelSingle(const bool wantAssistant)
{
    PanelLife(L"show_single", wantAssistant ? 1 : 0, gPanel != nullptr ? 1 : 0);
    const Layout wanted = wantAssistant ? Layout::AssistantOnly : Layout::ChatOnly;
    if (gPanel == nullptr) {
        gLayout = wanted;   // WM_CREATE 按这个排布
        CreatePanelWindow();
        return;
    }
    ApplyLayout(wanted);
    ShowWindow(gPanel, SW_SHOW);
    SetForegroundWindow(gPanel);
}

void ShowPanelBoth()
{
    PanelLife(L"show_both", gPanel != nullptr ? 1 : 0);
    if (gPanel == nullptr) {
        gLayout = Layout::Both;
        CreatePanelWindow();
        return;
    }
    ApplyLayout(Layout::Both);
    ShowWindow(gPanel, SW_SHOW);
    SetForegroundWindow(gPanel);
}

PanelLayout PanelLayoutMode() noexcept
{
    switch (gLayout) {
    case Layout::AssistantOnly:
        return PanelLayout::AssistantOnly;
    case Layout::ChatOnly:
        return PanelLayout::ChatOnly;
    default:
        return PanelLayout::Both;
    }
}

void DestroyPanelWindow() noexcept
{
    // 先记下「关之前面板是开着还是关着」，重登后按原样恢复。
    const bool wasVisible = PanelWindowVisible();
    const Layout previousLayout = gLayout;
    PanelLife(L"destroy_panel", wasVisible ? 1 : 0, static_cast<long>(previousLayout));
    // 先拆子窗再销毁面板，避免子窗随父窗销毁时还持有面板句柄。
    gLayout = Layout::Both;   // 下次重建默认回到合并态
    gPanelShown = false;
    DestroyExternalChatWindow();
    DestroyAssistantWindow();
    if (gPanel != nullptr) {
        DestroyWindow(gPanel);
        gPanel = nullptr;
    }
    if (wasVisible) {
        gRestoreRequested = true;
        gRestoreLayout = previousLayout;
    }
    PanelLife(L"destroy_panel_done", gRestoreRequested ? 1 : 0, static_cast<long>(gRestoreLayout));
}

// 会话重建后把面板恢复成关之前的样子（原来关着就什么都不做）。
void RestorePanelWindowIfRequested()
{
    PanelLife(L"restore_enter", gRestoreRequested ? 1 : 0, static_cast<long>(gRestoreLayout));
    if (!gRestoreRequested) return;
    gRestoreRequested = false;
    const Layout wanted = gRestoreLayout;
    gRestoreLayout = Layout::Both;
    if (gPanel != nullptr && ::IsWindow(gPanel) != FALSE) {
        gLayout = wanted;
        ApplyLayout(wanted);
        ShowWindow(gPanel, SW_SHOW);
        PanelLife(L"restore_existing", static_cast<long>(wanted));
        return;
    }
    gLayout = wanted;   // WM_CREATE 按这个排布
    CreatePanelWindow();
    PanelLife(L"restore_created", static_cast<long>(wanted));
}

// 拆开合并面板：先把两个子窗摘回独立窗（样式/位置都还原），再销毁面板容器。
// 子窗是 SetParent 挂在面板上的，直接 DestroyWindow(面板) 会把它们一起收掉，
// 所以必须先解父。
void DetachPanelWindow() noexcept
{
    DetachExternalChatWindowFromPanel();
    DetachAssistantWindowFromPanel();
    if (gPanel != nullptr) {
        DestroyWindow(gPanel);
        gPanel = nullptr;
    }
}

bool PanelWindowVisible() noexcept
{
    return gPanel != nullptr && IsWindowVisible(gPanel) != FALSE;
}

void* PanelWindowNativeHandle() noexcept
{
    return gPanel != nullptr ? static_cast<void*>(gPanel) : nullptr;
}

void PanelTrace(const wchar_t* const tag, const long a, const long b) noexcept
{
    PanelLife(tag, a, b);
}

} // namespace cg::platform