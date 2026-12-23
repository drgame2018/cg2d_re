// 外置聊天窗口实现：可嵌入「工具面板」的聊天区（富文本日志 + 单行输入 + 发送 + 颜色 + 隐藏游戏内聊天）。
// 与原客户端的关系：
//  - 记录读取 WorldScene().chatDisplay 环形表（512 项，写指针 writeIndex）；
//  - 发送前把文本写入 inputs.chat，再走原 SendPlayerChatInput_50C940 的完整门禁；
//  - 勾选“隐藏游戏内聊天”直接改游戏自身的 chatPanelVisible，
//    取消勾选把该标志还原成 1，内嵌聊天框才会重新出现；
//  - 发送后清空输入上下文，避免游戏内在说线位置残留一个闪烁光标。

#include "ExternalChatWindow.hpp"

#include "AssistantWindow.hpp"
#include "PanelWindow.hpp"
#include "cg/input/Input.hpp"
#include "cg/platform/LegacyWindow.hpp"
#include "cg/platform/Startup.hpp"
#include "cg/render/Font.hpp"
#include "cg/session/ClientHost.hpp"
#include "cg/session/ClientSession.hpp"
#include "cg/ui/WindowRuntime.hpp"
#include "../world/PlayerState.hpp"
#include "../world/ChatHistory.hpp"

#include <Windows.h>

#include <algorithm>
#include <cstdlib>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace cg::platform {
namespace {

constexpr wchar_t kChatWindowClass[] = L"CG2D_RE_ExternalChat";
constexpr int kBaseWidth = 440;  // 96 DPI 下的初始客户区宽度。
constexpr int kBaseHeight = 320; // 96 DPI 下的初始客户区高度。

// 窗口自带刷新节拍：替代旧版“主循环每帧调用”。
constexpr UINT_PTR kUpdateTimerId = 1;
constexpr UINT kUpdateIntervalMs = 50;
constexpr std::size_t kMaxLines = 512;
constexpr int kBottomBar = 76; // 输入行 + 勾选/颜色行的固定高度（96 DPI）。

constexpr int kIdInput = 1001;
constexpr int kIdSend = 1002;
constexpr int kIdHide = 1003;
constexpr int kIdColor = 1004;
constexpr UINT kSendRequest = WM_APP + 0x5C;

// 原客户端聊天可用颜色索引：0..9，其中 4 被跳过（原逻辑 3 直接到 5）。
constexpr std::int32_t kColorIndices[] = {0, 1, 2, 3, 5, 6, 7, 8, 9};
constexpr int kColorCount = static_cast<int>(sizeof(kColorIndices) / sizeof(kColorIndices[0]));

// 富文本日志控件用到的消息号（与 richedit.h 定义一致）。
constexpr UINT kEmSetBkColor = 0x0443;    // EM_SETBKGNDCOLOR。
constexpr UINT kEmSetCharFormat = 0x0444; // EM_SETCHARFORMAT。
constexpr UINT kEmExSetSel = 0x0437;      // EM_EXSETSEL。
constexpr UINT kEmReplaceSel = 0x00C2;    // EM_REPLACESEL。
constexpr UINT kEmScrollCaret = 0x00B7;   // EM_SCROLLCARET。
constexpr UINT kEmSetReadOnly = 0x00CF;   // EM_SETREADONLY。
constexpr WPARAM kScfSelection = 0x0001;
constexpr WPARAM kScfAll = 0x0004;

struct ChatLine {
    std::wstring text;
    COLORREF color = RGB(230, 230, 230);
};

struct CharRange {
    LONG cpMin;
    LONG cpMax;
};

struct CharFormat {
    UINT cbSize;
    DWORD dwMask;
    DWORD dwEffects;
    LONG yHeight;
    LONG yOffset;
    COLORREF crTextColor;
    BYTE bCharSet;
    BYTE bPitchAndFamily;
    wchar_t szFaceName[32];
};

constexpr DWORD kCfmBold = 0x00000001;
constexpr DWORD kCfmColor = 0x40000000;
constexpr DWORD kCfmFace = 0x20000000;
constexpr DWORD kCfmSize = 0x80000000;

HWND gChatWindow = nullptr;
HWND gLog = nullptr;
HWND gInput = nullptr;
HWND gSend = nullptr;
HWND gHide = nullptr;
HWND gColor = nullptr;
WNDPROC gInputProcedure = nullptr;
HFONT gSmallFont = nullptr;
HBRUSH gBackBrush = nullptr;
UINT gDpi = USER_DEFAULT_SCREEN_DPI;
bool gHideGameChat = false; // 默认不隐藏：游戏内聊天框启动即显示，需要时可在外置聊天窗勾选隐藏。
std::wstring gPendingSend;
std::wstring gTitle;
std::deque<ChatLine> gLines;
std::uint64_t gSeenSession = 0;
std::int32_t gSeenCount = 0;
std::int32_t gSeenWrite = 0;
bool gClassRegistered = false;
bool gLogAvailable = false;

int Scale(const int value) noexcept
{
    return MulDiv(value, static_cast<int>(gDpi), USER_DEFAULT_SCREEN_DPI);
}

// 临时诊断：定位“设置颜色后发出去仍是白色”。定位完连同 SceneState 里那处调用一起删。
constexpr bool kChatColorDiag = true;

std::wstring DiagPath()
{
    std::wstring path(MAX_PATH, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return L"chat_color_diag.log";
    path.resize(length);
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return L"chat_color_diag.log";
    path.resize(slash + 1);
    path += L"chat_color_diag.log";
    return path;
}

HFONT MakeFont(const UINT dpi, const int points, const int weight)
{
    LOGFONTW type {};
    type.lfHeight = -MulDiv(points, static_cast<int>(dpi), 72);
    type.lfWeight = weight;
    type.lfCharSet = DEFAULT_CHARSET;
    type.lfQuality = CLEARTYPE_QUALITY;
    lstrcpynW(type.lfFaceName, L"Microsoft YaHei UI", LF_FACESIZE);
    return CreateFontIndirectW(&type);
}

// 聊天区底色：跟游戏内聊天框一致的深色底。
// 必须深底：游戏九种聊天色里 0 号就是纯白，浅底上白字直接看不见（此前外置把 0 号
// 压成黑的根因）。
COLORREF ChatBackColor() noexcept
{
    return RGB(24, 24, 26);
}

HBRUSH BackBrush()
{
    if (gBackBrush == nullptr) {
        gBackBrush = CreateSolidBrush(ChatBackColor());
    }
    return gBackBrush != nullptr ? gBackBrush : GetSysColorBrush(COLOR_WINDOW);
}

// 颜色直接用游戏自己的文字颜色表（Font.cpp 的 kTextColors），不做任何明度/饱和度
// 重映射：外置日志里看到的颜色就是游戏内聊天框里看到的颜色。
COLORREF ChatColor(const std::int32_t index) noexcept
{
    const std::uint8_t value = index < 0 ? 0 : static_cast<std::uint8_t>(index & 0x7F);
    const std::uint32_t color = render::GetTextColor(value);
    return RGB(static_cast<BYTE>((color >> 16) & 0xFF),
        static_cast<BYTE>((color >> 8) & 0xFF), static_cast<BYTE>(color & 0xFF));
}

std::int32_t ColorOfItem(const int item) noexcept
{
    if (item < 0 || item >= kColorCount) return kColorIndices[0];
    return kColorIndices[item];
}

RECT LogRect()
{
    RECT client {};
    GetClientRect(gChatWindow, &client);
    client.bottom = std::max<LONG>(client.top, client.bottom - Scale(kBottomBar));
    return client;
}

void SetLogInset()
{
    if (gLog == nullptr) return;
    RECT inset {};
    GetClientRect(gLog, &inset);
    InflateRect(&inset, -Scale(4), -Scale(2));
    SendMessageW(gLog, 0x00B3 /* EM_SETRECT */, 0, reinterpret_cast<LPARAM>(&inset));
}

void LayoutChildren()
{
    if (gChatWindow == nullptr) return;
    RECT client {};
    GetClientRect(gChatWindow, &client);
    const int margin = Scale(8);
    const int gap = Scale(6);
    const int rowHeight = Scale(28);
    const int barTop = client.bottom - Scale(kBottomBar) + Scale(6);
    const int sendWidth = Scale(64);
    const int colorWidth = Scale(96);
    if (gLog != nullptr) {
        RECT log = LogRect();
        MoveWindow(gLog, log.left, log.top, log.right - log.left, log.bottom - log.top, TRUE);
        SetLogInset();
    }
    if (gInput != nullptr) {
        MoveWindow(gInput, margin, barTop,
            std::max<int>(Scale(60), client.right - margin * 2 - sendWidth - gap),
            rowHeight, TRUE);
    }
    if (gSend != nullptr) {
        MoveWindow(gSend, client.right - margin - sendWidth, barTop, sendWidth, rowHeight, TRUE);
    }
    const int secondTop = barTop + rowHeight + Scale(6);
    if (gHide != nullptr) {
        MoveWindow(gHide, margin, secondTop,
            std::max<int>(Scale(120), client.right - margin * 2 - colorWidth - gap),
            Scale(24), TRUE);
    }
    if (gColor != nullptr) {
        // 颜色选择固定贴右下角。
        MoveWindow(gColor, client.right - margin - colorWidth, secondTop, colorWidth,
            Scale(240), TRUE);
    }
}

void ScrollLogToEnd()
{
    if (gLog == nullptr) return;
    CharRange range {-1, -1};
    SendMessageW(gLog, kEmExSetSel, 0, reinterpret_cast<LPARAM>(&range));
    SendMessageW(gLog, 0x0434 /* EM_SCROLLCARET */, 0, 0);
}

void FillDefaultFormat()
{
    if (gLog == nullptr) return;
    CharFormat format {};
    format.cbSize = sizeof(format);
    format.dwMask = kCfmColor | kCfmFace | kCfmSize;
    format.crTextColor = ChatColor(0);
    format.yHeight = 220; // 11pt，单位为 1/20 磅。
    format.bCharSet = DEFAULT_CHARSET;
    lstrcpynW(format.szFaceName, L"Microsoft YaHei UI", 32);
    SendMessageW(gLog, kEmSetCharFormat, kScfAll, reinterpret_cast<LPARAM>(&format));
}

void AppendLineToControl(const ChatLine& line)
{
    if (gLog == nullptr) return;
    // 富文本控件在 ES_READONLY 下会忽略 EM_REPLACESEL，追加前后临时切换。
    SendMessageW(gLog, kEmSetReadOnly, FALSE, 0);
    CharRange end {-1, -1};
    SendMessageW(gLog, kEmExSetSel, 0, reinterpret_cast<LPARAM>(&end));
    CharFormat format {};
    format.cbSize = sizeof(format);
    format.dwMask = kCfmColor;
    format.crTextColor = line.color;
    SendMessageW(gLog, kEmSetCharFormat, kScfSelection, reinterpret_cast<LPARAM>(&format));
    std::wstring text = line.text;
    text += L"\r\n";
    SendMessageW(gLog, kEmReplaceSel, FALSE, reinterpret_cast<LPARAM>(text.c_str()));
    SendMessageW(gLog, kEmSetReadOnly, TRUE, 0);
}

void ResetLogControl()
{
    if (gLog == nullptr) return;
    SetWindowTextW(gLog, L"");
    FillDefaultFormat();
}

void QueueSend()
{
    const int length = GetWindowTextLengthW(gInput);
    if (length <= 0) return;
    std::vector<wchar_t> buffer(static_cast<std::size_t>(length) + 1, L'\0');
    const int copied = GetWindowTextW(gInput, buffer.data(), length + 1);
    if (copied <= 0) return;
    std::wstring text(buffer.data(), static_cast<std::size_t>(copied));
    while (!text.empty() && (text.back() == L' ' || text.back() == L'\t')) text.pop_back();
    if (text.empty()) return;
    SetWindowTextW(gInput, L"");
    // 本地开关：在聊天输入框里发「.内挂」或「/内挂」直接收起/展开内挂窗，不发到服务端。
    if (text == L".内挂" || text == L"/内挂") {
        ToggleAssistantWindow();
        return;
    }
    gPendingSend = text;
    PostMessageW(gChatWindow, kSendRequest, 0, 0);
}

LRESULT CALLBACK InputProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_KEYDOWN) {
        if (wParam == VK_RETURN) {
            QueueSend();
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            SetWindowTextW(window, L"");
            return 0;
        }
    }
    if (message == WM_CHAR && (wParam == L'\r' || wParam == L'\n')) return 0;
    return CallWindowProcW(gInputProcedure, window, message, wParam, lParam);
}

void SyncTitle()
{
    auto* const session = session::GetClientHost().CurrentSession();
    std::wstring title = L"游戏聊天";
    if (session != nullptr) {
        const wchar_t* const name = world::GetPlayerDisplayText(*session, 1);
        if (name != nullptr && name[0] != L'\0') {
            title += L" - ";
            title += name;
        }
    }
    if (title != gTitle) {
        gTitle = title;
        if (gChatWindow != nullptr) SetWindowTextW(gChatWindow, gTitle.c_str());
    }
}

// 每帧从环形表取增量；count 饱和（512）时用写指针差值判断新消息。
void SyncMessages()
{
    auto& host = session::GetClientHost();
    auto* const session = host.CurrentSession();
    if (session == nullptr) return;
    const std::uint64_t id = host.CurrentId();
    if (id != gSeenSession) {
        gSeenSession = id;
        gLines.clear();
        gSeenCount = 0;
        gSeenWrite = 0;
        ResetLogControl();
    }
    auto& display = session->WorldScene().chatDisplay;
    const std::int32_t count = display.count;
    const std::int32_t write = display.writeIndex;
    if (count == 0) {
        if (!gLines.empty()) {
            gLines.clear();
            ResetLogControl();
        }
        gSeenCount = 0;
        gSeenWrite = write;
        return;
    }

    std::int32_t produced = 0;
    if (count != gSeenCount) {
        produced = count - gSeenCount;
    } else if (write != gSeenWrite) {
        produced = (write - gSeenWrite + 512) % 512;
    }
    if (produced <= 0) {
        gSeenCount = count;
        gSeenWrite = write;
        return;
    }
    produced = std::min<std::int32_t>(produced, 512);
    // 首次同步只回放最近 80 条，避免启动即铺满整屏历史。
    if (gLines.empty()) produced = std::min<std::int32_t>(produced, 80);

    const std::int32_t start = (write - produced + 1024) % 512;
    for (std::int32_t index = 0; index < produced; ++index) {
        const auto& record = display.records[(start + index) % 512];
        if (record.text.empty()) continue;
        ChatLine line {record.text, ChatColor(record.color)};
        gLines.push_back(line);
        AppendLineToControl(line);
    }
    while (gLines.size() > kMaxLines) {
        gLines.pop_front();
        ResetLogControl();
        for (const auto& line : gLines) AppendLineToControl(line);
    }
    gSeenCount = count;
    gSeenWrite = write;
    ScrollLogToEnd();
}

// 复用原聊天门禁；非世界场景（地图未就绪）直接忽略，避免空指针。
void SendPending()
{
    if (gPendingSend.empty()) return;
    std::wstring text = std::move(gPendingSend);
    gPendingSend.clear();
    auto* const session = session::GetClientHost().CurrentSession();
    if (session == nullptr || session->WorldScene().map.crypt == nullptr) return;
    auto& inputs = session->UiFrame().native.inputs;
    // 颜色只认游戏自己的 inputs.chat.color：游戏内点「变更文字的颜色」与外置下拉
    // 改的是同一个值，两边始终同步。
    const std::int32_t color = inputs.chat.color == 4 ? 5 : inputs.chat.color;
    ChatColorDiagLog(L"SEND", color, session->WorldScene().chatDisplay.range,
        gChatTextSizeMode_73ECBC, text.c_str());
    // 用输入上下文的副本发送：不改 currentContext，游戏内就不会残留闪烁光标。
    input::InputContext temporary = inputs.chat;
    temporary.setText(text);
    temporary.color = color;
    static_cast<void>(world::SendPlayerChatInput_50C940(*session, &temporary, color));
}

// 当前生效的聊天文字颜色（取游戏输入上下文）。
std::int32_t CurrentChatColor()
{
    auto* const session = session::GetClientHost().CurrentSession();
    if (session == nullptr) return 0;
    const std::int32_t color = session->UiFrame().native.inputs.chat.color;
    return color < 0 || color > 9 ? 0 : color;
}

// 颜色值 → 下拉项序号；颜色 4 在原逻辑里被跳过，落到 5 的位置。
int ComboIndexForColor(const std::int32_t color) noexcept
{
    for (int index = 0; index < kColorCount; ++index) {
        if (kColorIndices[index] == color) return index;
    }
    if (color <= kColorIndices[0]) return 0;
    int nearest = 0;
    int best = 99;
    for (int index = 0; index < kColorCount; ++index) {
        const int distance = std::abs(kColorIndices[index] - color);
        if (distance < best) {
            best = distance;
            nearest = index;
        }
    }
    return nearest;
}

// 把游戏侧的颜色变更同步到下拉框（游戏内改了颜色，这里跟着变）。
// 玩家正在操作这个下拉（有焦点或列表展开）时不要改写，否则会把刚点下的选择顶回去。
void SyncColorSelection()
{
    if (gColor == nullptr) return;
    if (GetFocus() == gColor) return;
    if (SendMessageW(gColor, CB_GETDROPPEDSTATE, 0, 0) != 0) return;
    const int want = ComboIndexForColor(CurrentChatColor());
    if (static_cast<int>(SendMessageW(gColor, CB_GETCURSEL, 0, 0)) != want) {
        SendMessageW(gColor, CB_SETCURSEL, static_cast<WPARAM>(want), 0);
        InvalidateRect(gColor, nullptr, TRUE);
        // 游戏内换了颜色，输入框着色同步跟上。
        if (gInput != nullptr) InvalidateRect(gInput, nullptr, TRUE);
    }
}

void SyncHideState()
{
    if (gHide != nullptr) {
        SendMessageW(gHide, BM_SETCHECK, gHideGameChat ? BST_CHECKED : BST_UNCHECKED, 0);
    }
}

// 取消勾选必须把 chatPanelVisible 还原成 1，否则内嵌聊天框不会复活。
// 注意不要动 chatLogSuppressed：它是玩家聊天入日志的总闸，置 1 会把外置日志一起掐掉。
void ApplyGameChatHidden(const bool hidden)
{
    gHideGameChat = hidden;
    SyncHideState();
    auto* const session = session::GetClientHost().CurrentSession();
    if (session == nullptr) return;
    session->UiFrame().inputState.chatPanelVisible = hidden ? 0 : 1;
}

void DrawColorItem(const DRAWITEMSTRUCT& item)
{
    const int itemId = item.itemID == static_cast<UINT>(-1)
        ? static_cast<int>(SendMessageW(gColor, CB_GETCURSEL, 0, 0))
        : static_cast<int>(item.itemID);
    // 下拉在浅色底条上，按系统窗口底色画，白/近白色块才看得见。
    FillRect(item.hDC, &item.rcItem, GetSysColorBrush(COLOR_WINDOW));
    if (itemId < 0 || itemId >= kColorCount) return;
    const std::int32_t index = ColorOfItem(itemId);
    RECT swatch = item.rcItem;
    swatch.left += Scale(3);
    swatch.right = swatch.left + Scale(18);
    InflateRect(&swatch, 0, -Scale(4));
    const HBRUSH brush = CreateSolidBrush(ChatColor(index));
    if (brush != nullptr) {
        FillRect(item.hDC, &swatch, brush);
        DeleteObject(brush);
    }
    FrameRect(item.hDC, &swatch, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    wchar_t text[32] {};
    wsprintfW(text, L"颜色 %d", static_cast<int>(index));
    RECT label = item.rcItem;
    label.left = swatch.right + Scale(5);
    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, RGB(20, 20, 20));
    HFONT previous = nullptr;
    if (gSmallFont != nullptr) previous = static_cast<HFONT>(SelectObject(item.hDC, gSmallFont));
    DrawTextW(item.hDC, text, -1, &label, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (previous != nullptr) SelectObject(item.hDC, previous);
}

// 富文本控件需在首次创建窗口前加载；失败时整窗退化为只有输入与勾选。
bool EnsureRichEdit()
{
    if (gLogAvailable) return true;
    static const wchar_t* className = nullptr;
    if (className == nullptr) {
        if (LoadLibraryW(L"Msftedit.dll") != nullptr) className = L"RICHEDIT50W";
        else if (LoadLibraryW(L"Riched20.dll") != nullptr) className = L"RichEdit20W";
        else return false;
    }
    gLogAvailable = true;
    return true;
}

LRESULT CALLBACK ChatWindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_CREATE: {
        gDpi = GetDpiForWindow(window);
        if (gDpi == 0) gDpi = USER_DEFAULT_SCREEN_DPI;
        gSmallFont = MakeFont(gDpi, 10, FW_NORMAL);
        if (EnsureRichEdit()) {
            gLog = CreateWindowExW(WS_EX_CLIENTEDGE, L"RICHEDIT50W", L"",
                WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_NOHIDESEL,
                0, 0, 10, 10, window, nullptr, reinterpret_cast<HINSTANCE>(gInstance), nullptr);
            if (gLog == nullptr) {
                gLog = CreateWindowExW(WS_EX_CLIENTEDGE, L"RichEdit20W", L"",
                    WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_NOHIDESEL,
                    0, 0, 10, 10, window, nullptr, reinterpret_cast<HINSTANCE>(gInstance), nullptr);
            }
            if (gLog != nullptr) {
                SendMessageW(gLog, kEmSetBkColor, 0, ChatBackColor());
                SendMessageW(gLog, EM_SETLIMITTEXT, 0x7FFFFFFE, 0);
                FillDefaultFormat();
                // 日志区留 4px 内边距，避免首字贴边。
                RECT inset {};
                GetClientRect(gLog, &inset);
                InflateRect(&inset, -Scale(4), -Scale(4));
                SendMessageW(gLog, 0x00B3 /* EM_SETRECT */, 0, reinterpret_cast<LPARAM>(&inset));
            }
        }
        gInput = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_LEFT,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdInput)),
            reinterpret_cast<HINSTANCE>(gInstance), nullptr);
        gSend = CreateWindowExW(0, L"BUTTON", L"发送",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSend)),
            reinterpret_cast<HINSTANCE>(gInstance), nullptr);
        gHide = CreateWindowExW(0, L"BUTTON", L"隐藏游戏内聊天",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdHide)),
            reinterpret_cast<HINSTANCE>(gInstance), nullptr);
        gColor = CreateWindowExW(0, L"COMBOBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED
                | CBS_HASSTRINGS,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdColor)),
            reinterpret_cast<HINSTANCE>(gInstance), nullptr);
        if (gColor != nullptr) {
            for (int index = 0; index < kColorCount; ++index) {
                wchar_t text[32] {};
                wsprintfW(text, L"颜色 %d", static_cast<int>(kColorIndices[index]));
                SendMessageW(gColor, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
            }
            SendMessageW(gColor, CB_SETCURSEL,
                static_cast<WPARAM>(ComboIndexForColor(CurrentChatColor())), 0);
        }
        for (const HWND control : {gInput, gSend, gHide, gColor}) {
            if (control != nullptr) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(gSmallFont), TRUE);
        }
        if (gInput != nullptr) {
            gInputProcedure = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(gInput, GWLP_WNDPROC,
                reinterpret_cast<LONG_PTR>(InputProcedure)));
        }
        // 面板首次建出来时把勾选状态真正落到游戏开关上（默认隐藏游戏内聊天）。
        ApplyGameChatHidden(gHideGameChat);
        LayoutChildren();
        // 本分支不挂主循环：窗口自带节拍驱动消息同步与待发送。
        SetTimer(window, kUpdateTimerId, kUpdateIntervalMs, nullptr);
        return 0;
    }
    case WM_SIZE:
        LayoutChildren();
        return 0;
    case WM_TIMER:
        if (wParam == kUpdateTimerId) {
            UpdateExternalChatWindow();
            return 0;
        }
        break;
    case WM_GETMINMAXINFO: {
        auto& limits = *reinterpret_cast<MINMAXINFO*>(lParam);
        limits.ptMinTrackSize.x = Scale(320);
        limits.ptMinTrackSize.y = Scale(220);
        return 0;
    }
    case WM_MEASUREITEM: {
        auto* const measure = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
        if (measure != nullptr && measure->CtlID == kIdColor) {
            measure->itemHeight = static_cast<UINT>(Scale(22));
            return TRUE;
        }
        break;
    }
    case WM_DRAWITEM: {
        const auto* const item = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
        if (item != nullptr && item->CtlID == kIdColor) {
            DrawColorItem(*item);
            return TRUE;
        }
        break;
    }
    case WM_ERASEBKGND: {
        RECT client {};
        GetClientRect(window, &client);
        HDC device = reinterpret_cast<HDC>(wParam);
        // 底条跟面板同色（浅），只有日志区铺深底。
        FillRect(device, &client, GetSysColorBrush(COLOR_BTNFACE));
        const RECT log = LogRect();
        FillRect(device, &log, BackBrush());
        return 1;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        // 底条仍是面板浅底（勾选框文字才看得清），只有日志区是深底。
        const HDC device = reinterpret_cast<HDC>(wParam);
        SetBkColor(device, GetSysColor(COLOR_BTNFACE));
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
    }
    // 输入框按当前聊天文字颜色着色：底色与聊天记录一致（深色），
    // 这样色表里的白/青/黄等浅色都能看清，换色后立刻重画。
    case WM_CTLCOLOREDIT: {
        if (reinterpret_cast<HWND>(lParam) == gInput) {
            auto* const dc = reinterpret_cast<HDC>(wParam);
            SetTextColor(dc, ChatColor(CurrentChatColor()));
            SetBkColor(dc, ChatBackColor());
            return reinterpret_cast<LRESULT>(BackBrush());
        }
        break;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wParam);
        if (id == kIdSend && HIWORD(wParam) == BN_CLICKED) {
            QueueSend();
            return 0;
        }
        if (id == kIdHide && HIWORD(wParam) == BN_CLICKED) {
            ApplyGameChatHidden(SendMessageW(gHide, BM_GETCHECK, 0, 0) == BST_CHECKED);
            return 0;
        }
        if (id == kIdColor && HIWORD(wParam) == CBN_SELCHANGE) {
            const int selection = static_cast<int>(SendMessageW(gColor, CB_GETCURSEL, 0, 0));
            const std::int32_t color = ColorOfItem(selection);
            // 写回游戏输入上下文与恢复源，游戏内聊天框的颜色按钮会显示同一个值。
            auto* const session = session::GetClientHost().CurrentSession();
            if (session != nullptr) {
                session->UiFrame().native.inputs.chat.color = color;
                session->UiFrame().native.inputs.chatDefaults.color = color;
            }
            InvalidateRect(gColor, nullptr, TRUE);
            // 输入框文字颜色跟着换（WM_CTLCOLOREDIT 每次重画都取当前色）。
            if (gInput != nullptr) InvalidateRect(gInput, nullptr, TRUE);
            return 0;
        }
        return 0;
    }
    case kSendRequest:
        // 只投递到下一帧统一发送，避免在窗口消息内重入会话业务。
        return 0;
    case WM_CLOSE:
        ShowWindow(window, SW_HIDE);
        return 0;
    case WM_DESTROY:
        KillTimer(window, kUpdateTimerId);
        if (gInput != nullptr && gInputProcedure != nullptr) {
            SetWindowLongPtrW(gInput, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(gInputProcedure));
            gInputProcedure = nullptr;
        }
        gLog = nullptr;
        gInput = nullptr;
        gSend = nullptr;
        gHide = nullptr;
        gColor = nullptr;
        if (gSmallFont != nullptr) {
            DeleteObject(gSmallFont);
            gSmallFont = nullptr;
        }
        if (gBackBrush != nullptr) {
            DeleteObject(gBackBrush);
            gBackBrush = nullptr;
        }
        gChatWindow = nullptr;
        return 0;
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
    type.lpfnWndProc = ChatWindowProcedure;
    type.hInstance = reinterpret_cast<HINSTANCE>(gInstance);
    type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
    type.hbrBackground = nullptr;
    type.lpszClassName = kChatWindowClass;
    WNDCLASSW existing {};
    if (GetClassInfoW(type.hInstance, kChatWindowClass, &existing) == 0 && RegisterClassW(&type) == 0) {
        return;
    }
    gClassRegistered = true;
}

} // namespace

// 临时诊断输出：UTF-8 追加，一次一行，定位完就删。
void ChatColorDiagLog(const wchar_t* tag, int first, int second, int third, const wchar_t* text)
{
    if (!kChatColorDiag) return;
    const HANDLE file = CreateFileW(DiagPath().c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    wchar_t line[768] {};
    wsprintfW(line, L"%s %d %d %d %s\r\n", tag != nullptr ? tag : L"-", first, second, third,
        text != nullptr ? text : L"");
    const int needed = WideCharToMultiByte(CP_UTF8, 0, line, -1, nullptr, 0, nullptr, nullptr);
    if (needed > 1) {
        std::string narrow(static_cast<std::size_t>(needed - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, line, -1, narrow.data(), needed, nullptr, nullptr);
        DWORD written = 0;
        WriteFile(file, narrow.data(), static_cast<DWORD>(narrow.size()), &written, nullptr);
    }
    CloseHandle(file);
}

// 原始协议行：可打印视图 + 十六进制，一次看清分隔符与字段。
void ChatColorDiagRaw(const char* raw, int length)
{
    if (!kChatColorDiag || raw == nullptr || length <= 0) return;
    const int capped = length > 160 ? 160 : length;
    std::wstring line = L"RAW ";
    wchar_t buffer[8] {};
    for (int index = 0; index < capped; ++index) {
        const unsigned char byte = static_cast<unsigned char>(raw[index]);
        line += (byte >= 0x20 && byte < 0x7F) ? static_cast<wchar_t>(byte) : L'.';
    }
    line += L" | ";
    for (int index = 0; index < capped; ++index) {
        wsprintfW(buffer, L"%02X ", static_cast<unsigned>(static_cast<unsigned char>(raw[index])));
        line += buffer;
    }
    line += L"\r\n";
    const HANDLE file = CreateFileW(DiagPath().c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    const int needed = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (needed > 1) {
        std::string narrow(static_cast<std::size_t>(needed - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, narrow.data(), needed, nullptr, nullptr);
        DWORD written = 0;
        WriteFile(file, narrow.data(), static_cast<DWORD>(narrow.size()), &written, nullptr);
    }
    CloseHandle(file);
}

void CreateExternalChatWindow()
{
    if (gChatWindow != nullptr) {
        ShowWindow(gChatWindow, SW_SHOW);
        SetForegroundWindow(gChatWindow);
        return;
    }
    EnsureClass();
    const HWND owner = reinterpret_cast<HWND>(gLegacyWindow);
    const UINT dpi = owner != nullptr ? GetDpiForWindow(owner) : GetDpiForSystem();
    const UINT useDpi = dpi != 0 ? dpi : USER_DEFAULT_SCREEN_DPI;
    gDpi = useDpi;
    RECT frame {0, 0, MulDiv(kBaseWidth, useDpi, USER_DEFAULT_SCREEN_DPI),
        MulDiv(kBaseHeight, useDpi, USER_DEFAULT_SCREEN_DPI)};
    // 独立呼出时与游戏主窗体同高：客户区高度直接取游戏客户区高度。
    if (owner != nullptr) {
        RECT gameClient {};
        if (GetClientRect(owner, &gameClient) != FALSE && gameClient.bottom > gameClient.top) {
            frame.bottom = frame.top + (gameClient.bottom - gameClient.top);
        }
    }
    AdjustWindowRectExForDpi(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0, useDpi);
    const int width = frame.right - frame.left;
    const int height = frame.bottom - frame.top;

    int x = 0;
    int y = 0;
    if (owner != nullptr) {
        RECT game {};
        GetWindowRect(owner, &game);
        x = game.right; // 退路：贴游戏窗右外框。
        RECT gameClient {};
        POINT clientOrigin {0, 0};
        if (GetClientRect(owner, &gameClient) != FALSE && ClientToScreen(owner, &clientOrigin) != FALSE
            && gameClient.right > gameClient.left) {
            x = clientOrigin.x + gameClient.right + frame.left; // 画面右缘对齐。
        }
        // 内挂窗已单独开着时，聊天窗顺延到它右侧，避免两窗叠在一起。
        if (void* const assistantHandle = AssistantWindowNativeHandle()) {
            auto* const assistant = static_cast<HWND>(assistantHandle);
            RECT assistantRect {};
            if (IsWindowVisible(assistant) != FALSE && GetWindowRect(assistant, &assistantRect) != FALSE
                && assistantRect.right > x) {
                x = assistantRect.right;
            }
        }
        y = game.top;
        MONITORINFO monitor {};
        monitor.cbSize = sizeof(monitor);
        if (GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) {
            if (x + width > monitor.rcWork.right) {
                x = std::max<int>(monitor.rcWork.left,
                    game.left - width);
            }
            y = std::clamp<int>(y, monitor.rcWork.top,
                std::max<int>(monitor.rcWork.top, monitor.rcWork.bottom - height));
        }
    }
    gTitle.clear();
    gChatWindow = CreateWindowExW(WS_EX_APPWINDOW, kChatWindowClass, L"游戏聊天",
        WS_OVERLAPPEDWINDOW, x, y, width, height, nullptr, nullptr,
        reinterpret_cast<HINSTANCE>(gInstance), nullptr);
    if (gChatWindow == nullptr) return;
    SyncTitle();
    SyncHideState();
    ShowWindow(gChatWindow, SW_SHOWNOACTIVATE);
    UpdateWindow(gChatWindow);
}

// 作为工具面板的子窗创建：不自绘标题栏、不自己定位，尺寸由面板排布决定。
// 已经以独立窗存在时改父窗并入面板，保留聊天记录与输入状态。
void CreateExternalChatWindowChild(void* const parentHandle)
{
    const HWND parent = static_cast<HWND>(parentHandle);
    if (parent == nullptr) return;
    EnsureClass();
    if (gChatWindow != nullptr) {
        if (GetParent(gChatWindow) == parent) return;
        SetParent(gChatWindow, parent);
        LONG style = GetWindowLongW(gChatWindow, GWL_STYLE);
        style &= ~(WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
        style |= WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN;
        SetWindowLongW(gChatWindow, GWL_STYLE, style);
        SetWindowPos(gChatWindow, nullptr, 0, 0, 0, 0,
            SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
        ShowWindow(gChatWindow, SW_SHOW);
        return;
    }
    const UINT dpi = GetDpiForWindow(parent);
    gDpi = dpi != 0 ? dpi : USER_DEFAULT_SCREEN_DPI;
    gChatWindow = CreateWindowExW(0, kChatWindowClass, L"游戏聊天",
        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0,
        MulDiv(kBaseWidth, gDpi, USER_DEFAULT_SCREEN_DPI),
        MulDiv(kBaseHeight, gDpi, USER_DEFAULT_SCREEN_DPI),
        parent, nullptr, reinterpret_cast<HINSTANCE>(gInstance), nullptr);
    if (gChatWindow == nullptr) return;
    ShowWindow(gChatWindow, SW_SHOW);
}

void UpdateExternalChatWindow()
{
    SyncMessages();
    SyncTitle();
    SyncColorSelection();
    if (!gPendingSend.empty()) SendPending();
}

void RelayoutExternalChatWindow();

// 从合并面板里摘出来：拿掉 WS_CHILD、恢复独立窗边框，再贴回游戏画面右缘。
void DetachExternalChatWindowFromPanel() noexcept
{
    if (gChatWindow == nullptr) return;
    const HWND parent = GetParent(gChatWindow);
    if (parent == nullptr) return;
    SetParent(gChatWindow, nullptr);
    LONG style = GetWindowLongW(gChatWindow, GWL_STYLE);
    style &= ~static_cast<LONG>(WS_CHILD | WS_CLIPCHILDREN);
    style |= WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
    SetWindowLongW(gChatWindow, GWL_STYLE, style);
    SetWindowTextW(gChatWindow, L"游戏聊天");
    SetWindowPos(gChatWindow, nullptr, 0, 0, 0, 0,
        SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
    RelayoutExternalChatWindow();
}

// 三态切换：面板没开就「只聊天」开出来；只有聊天则收起；只有内挂则合并；合并中则只留内挂。
void ToggleExternalChatWindow()
{
    PanelTrace(L"toggle_chat");
    if (PanelWindowNativeHandle() == nullptr || !PanelWindowVisible()) {
        ShowPanelSingle(false);
        return;
    }
    switch (PanelLayoutMode()) {
    case PanelLayout::ChatOnly:        // 只有聊天且正显示 → 收起整个窗口
        TogglePanelWindow();
        return;
    case PanelLayout::AssistantOnly:   // 只有内挂 → 加上聊天（合并）
        ShowPanelBoth();
        return;
    default:                           // 合并中 → 收起聊天这一块，只留内挂
        ShowPanelSingle(true);
        return;
    }
}

// 独立外置聊天窗（不是面板子窗时）在分辨率切换后重新贴回游戏窗右侧。
void RelayoutExternalChatWindow()
{
    if (gChatWindow == nullptr) return;
    if (GetParent(gChatWindow) != nullptr) return; // 面板子窗由面板重新排布
    const HWND owner = reinterpret_cast<HWND>(gLegacyWindow);
    if (owner == nullptr) return;
    const UINT dpi = GetDpiForWindow(owner);
    const UINT useDpi = dpi != 0 ? dpi : USER_DEFAULT_SCREEN_DPI;
    gDpi = useDpi;

    RECT game {};
    RECT current {};
    if (GetWindowRect(owner, &game) == FALSE) return;
    if (GetWindowRect(gChatWindow, &current) == FALSE) return;
    const int width = static_cast<int>(current.right - current.left);
    const int height = static_cast<int>(current.bottom - current.top);
    RECT frameMetrics {};
    AdjustWindowRectExForDpi(&frameMetrics, WS_OVERLAPPEDWINDOW, FALSE, 0, useDpi);
    int x = static_cast<int>(game.right); // 退路：贴游戏窗右外框。
    RECT gameClient {};
    POINT clientOrigin {0, 0};
    if (GetClientRect(owner, &gameClient) != FALSE && ClientToScreen(owner, &clientOrigin) != FALSE
        && gameClient.right > gameClient.left) {
        x = clientOrigin.x + gameClient.right + frameMetrics.left; // 画面右缘对齐。
    }
    if (void* const assistantHandle = AssistantWindowNativeHandle()) {
        auto* const assistant = static_cast<HWND>(assistantHandle);
        RECT assistantRect {};
        if (IsWindowVisible(assistant) != FALSE && GetWindowRect(assistant, &assistantRect) != FALSE
            && assistantRect.right > x) {
            x = assistantRect.right;
        }
    }
    int y = static_cast<int>(game.top);
    MONITORINFO monitor {};
    monitor.cbSize = sizeof(monitor);
    if (GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE) {
        if (x + width > monitor.rcWork.right) {
            x = std::max<int>(monitor.rcWork.left,
                static_cast<int>(game.left) - width);
        }
        y = std::clamp<int>(y, monitor.rcWork.top,
            std::max<int>(monitor.rcWork.top, monitor.rcWork.bottom - height));
    }
    SetWindowPos(gChatWindow, nullptr, x, y, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void DestroyExternalChatWindow() noexcept
{
    if (gChatWindow != nullptr) {
        DestroyWindow(gChatWindow);
        gChatWindow = nullptr;
    }
    gLines.clear();
    gPendingSend.clear();
    gTitle.clear();
    gSeenSession = 0;
    gSeenCount = 0;
    gSeenWrite = 0;
}

bool ExternalChatWindowVisible() noexcept
{
    return gChatWindow != nullptr && IsWindowVisible(gChatWindow) != 0;
}

void* ExternalChatWindowNativeHandle() noexcept
{
    return gChatWindow != nullptr ? static_cast<void*>(gChatWindow) : nullptr;
}

bool ExternalChatSuppressesGameChat() noexcept
{
    return gHideGameChat;
}

void ToggleExternalGameChatHidden()
{
    ApplyGameChatHidden(!gHideGameChat);
}

} // namespace cg::platform