#include "AssistantWindow.hpp"

#include "cg/network/CgConnection.hpp"
#include "PanelWindow.hpp"
#include "cg/platform/LegacyWindow.hpp"
#include "cg/platform/Startup.hpp"
#include "cg/session/ClientHost.hpp"
#include "cg/session/ClientSession.hpp"

#include "../world/PlayerState.hpp"
#include "../world/WorldMapState.hpp"

#include <Windows.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace cg::platform {
namespace {

constexpr wchar_t kAssistantClass[] = L"CG2D_RE_Assistant";
constexpr wchar_t kWindowTitleText[] = L"魔力宝贝祝您游戏愉快！";

constexpr int kBaseWidth = 440;
constexpr int kBaseHeight = 600;
constexpr int kTabHeight = 36;

constexpr int kIdPosition = 2010;
constexpr int kIdEditX = 2011;
constexpr int kIdEditY = 2012;
constexpr int kIdTeleport = 2013;
constexpr int kIdRecord = 2014;
constexpr int kIdDelete = 2015;
constexpr int kIdList = 2017;
constexpr int kIdStatus = 2018;
constexpr int kIdPlaceholder = 2019;
constexpr int kIdLabelX = 2020;
constexpr int kIdLabelY = 2021;
constexpr int kIdModeBuiltin = 2022;
constexpr int kIdModeCustom = 2023;
constexpr int kIdCategory = 2024;
constexpr int kIdSwitchFirst = 2030; // 设置页 14 个功能开关，连续 ID。
constexpr int kIdSwitchHint = 2029;
constexpr int kSwitchCount = 14;

// 窗口自带刷新节拍：替代旧版“主循环每帧调用”。
constexpr UINT_PTR kUpdateTimerId = 1;
constexpr UINT kUpdateIntervalMs = 50;

// 「职业」「任务」标签先撤掉，位置让给「设置」。
constexpr wchar_t kTabNames[5][8] = {
    L"瞬移", L"攻略", L"生产", L"技能", L"设置"
};

// 设置页开关：功能待 VIP 系统敲定后再接，本批只做界面与状态。
constexpr wchar_t kSwitchNames[kSwitchCount][12] = {
    L"高速采集", L"高速制造", L"高速鉴定", L"治疗招魂", L"完美修理",
    L"不遇敌", L"步步遇敌", L"自动贩卖", L"自动整理",
    L"全服经验", L"全服技能经验", L"全服伤害", L"全服减伤", L"100%逃跑"
};

struct Target {
    std::wstring name;
    int x = 0;
    int y = 0;
};

// point.txt 的一段（[新人脚本] 这类分节）及其坐标点。
struct ScriptSection {
    std::wstring name;
    std::vector<Target> points;
};

HWND gWindow = nullptr;
HWND gPosition = nullptr;
HWND gEditX = nullptr;
HWND gEditY = nullptr;
HWND gTeleport = nullptr;
HWND gRecord = nullptr;
HWND gDelete = nullptr;
HWND gModeBuiltin = nullptr;
HWND gModeCustom = nullptr;
HWND gCategory = nullptr;
HWND gList = nullptr;
HWND gStatus = nullptr;
HWND gPlaceholder = nullptr;
HWND gSwitch[kSwitchCount] {};
HWND gSwitchHint = nullptr;
HWND gLabelX = nullptr;
HWND gLabelY = nullptr;
HFONT gFont = nullptr;
HFONT gTabFont = nullptr;
HBRUSH gAccentBrush = nullptr;
UINT gDpi = USER_DEFAULT_SCREEN_DPI;
bool gClassRegistered = false;

int gActiveTab = 0;
// false = 自带脚本（point.txt），true = 自定义（assistant_targets.txt）。
bool gCustomMode = false;
bool gTeleportPending = false;
int gPendingX = 0;
int gPendingY = 0;
bool gAwaitActive = false;
int gAwaitX = 0;
int gAwaitY = 0;
std::uint64_t gAwaitStartTick = 0;
std::wstring gStatusText = L"输入目标坐标后点“瞬移”。";
std::wstring gPositionText;
std::vector<Target> gTargets;
std::vector<ScriptSection> gSections;
int gSectionIndex = 0;

int Scale(const int value) noexcept
{
    return MulDiv(value, static_cast<int>(gDpi), USER_DEFAULT_SCREEN_DPI);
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

// 常用点文件放在 exe 同目录，避免依赖工作目录。
std::wstring TargetsPath()
{
    std::wstring path(MAX_PATH, L'\0');
    DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return L"assistant_targets.txt";
    path.resize(length);
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return L"assistant_targets.txt";
    path.resize(slash + 1);
    path += L"assistant_targets.txt";
    return path;
}

std::wstring SiblingPath(const wchar_t* const fileName)
{
    std::wstring path(MAX_PATH, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return fileName;
    path.resize(length);
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return fileName;
    path.resize(slash + 1);
    path += fileName;
    return path;
}

std::wstring Utf8ToWide(const std::string& text)
{
    if (text.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, text.data(),
        static_cast<int>(text.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
        wide.data(), needed);
    return wide;
}

std::string WideToUtf8(const std::wstring& text)
{
    if (text.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, text.data(),
        static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string narrow(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
        narrow.data(), needed, nullptr, nullptr);
    return narrow;
}

void LoadTargets()
{
    gTargets.clear();
    HANDLE file = CreateFileW(TargetsPath().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    std::string bytes;
    char buffer[4096];
    DWORD read = 0;
    while (ReadFile(file, buffer, sizeof(buffer), &read, nullptr) != 0 && read > 0) {
        bytes.append(buffer, read);
    }
    CloseHandle(file);
    const std::wstring text = Utf8ToWide(bytes);
    std::size_t cursor = 0;
    while (cursor < text.size()) {
        std::size_t end = text.find_first_of(L"\r\n", cursor);
        if (end == std::wstring::npos) end = text.size();
        const std::wstring line = text.substr(cursor, end - cursor);
        cursor = end + 1;
        if (line.empty() || line[0] == L'#') continue;
        const std::size_t first = line.find(L'|');
        if (first == std::wstring::npos) continue;
        const std::size_t second = line.find(L'|', first + 1);
        if (second == std::wstring::npos) continue;
        Target item;
        item.name = line.substr(0, first);
        if (item.name.empty()) continue;
        const std::wstring xs = line.substr(first + 1, second - first - 1);
        const std::wstring ys = line.substr(second + 1);
        item.x = static_cast<int>(wcstol(xs.c_str(), nullptr, 10));
        item.y = static_cast<int>(wcstol(ys.c_str(), nullptr, 10));
        gTargets.push_back(item);
    }
}

std::wstring GbkToWide(const std::string& text)
{
    if (text.empty()) return {};
    const int needed = MultiByteToWideChar(936, 0, text.data(),
        static_cast<int>(text.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(936, 0, text.data(), static_cast<int>(text.size()),
        wide.data(), needed);
    return wide;
}

// point.txt 为 GBK：`[分节]` 之后是 `PointN=名称:X:Y[:附加]`，
// [选项] 段是分节索引（MapN=名称），直接跳过。
void LoadScriptPoints()
{
    gSections.clear();
    HANDLE file = CreateFileW(SiblingPath(L"point.txt").c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    std::string bytes;
    char buffer[8192];
    DWORD read = 0;
    while (ReadFile(file, buffer, sizeof(buffer), &read, nullptr) != 0 && read > 0) {
        bytes.append(buffer, read);
    }
    CloseHandle(file);
    const std::wstring text = GbkToWide(bytes);
    std::size_t cursor = 0;
    ScriptSection* current = nullptr;
    while (cursor < text.size()) {
        std::size_t end = text.find_first_of(L"\r\n", cursor);
        if (end == std::wstring::npos) end = text.size();
        const std::wstring line = text.substr(cursor, end - cursor);
        cursor = end + 1;
        if (line.empty() || line[0] == L';') continue;
        if (line[0] == L'[') {
            const std::size_t close = line.find(L']');
            if (close == std::wstring::npos) {
                current = nullptr;
                continue;
            }
            const std::wstring name = line.substr(1, close - 1);
            if (name == L"选项") {
                current = nullptr; // 分节索引，不是坐标段。
                continue;
            }
            gSections.push_back(ScriptSection {name, {}});
            current = &gSections.back();
            continue;
        }
        if (current == nullptr) continue;
        const std::size_t equals = line.find(L'=');
        if (equals == std::wstring::npos) continue;
        const std::wstring body = line.substr(equals + 1);
        // 名称里可能带冒号，坐标固定取最后两段数字。
        std::vector<std::wstring> parts;
        std::size_t start = 0;
        while (start <= body.size()) {
            const std::size_t next = body.find(L':', start);
            if (next == std::wstring::npos) {
                parts.push_back(body.substr(start));
                break;
            }
            parts.push_back(body.substr(start, next - start));
            start = next + 1;
        }
        if (parts.size() < 3) continue;
        Target item;
        item.name = parts[0];
        const std::wstring xs = parts[1];
        const std::wstring ys = parts[2];
        if (item.name.empty() || xs.empty() || ys.empty()) continue;
        wchar_t* endX = nullptr;
        wchar_t* endY = nullptr;
        const long px = wcstol(xs.c_str(), &endX, 10);
        const long py = wcstol(ys.c_str(), &endY, 10);
        if (endX == xs.c_str() || endY == ys.c_str()) continue;
        item.x = static_cast<int>(px);
        item.y = static_cast<int>(py);
        current->points.push_back(item);
    }
    // 丢掉没有任何坐标点的空段，避免下拉里出现空页。
    std::erase_if(gSections, [](const ScriptSection& section) { return section.points.empty(); });
}

void SaveTargets()
{
    std::string bytes;
    for (const auto& item : gTargets) {
        std::wstring line = item.name + L"|" + std::to_wstring(item.x) + L"|"
            + std::to_wstring(item.y) + L"\r\n";
        bytes += WideToUtf8(line);
    }
    HANDLE file = CreateFileW(TargetsPath().c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    if (!bytes.empty()) {
        WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    }
    CloseHandle(file);
}

std::wstring TargetText(const Target& item)
{
    return item.name + L"　东:" + std::to_wstring(item.x) + L" 南:" + std::to_wstring(item.y);
}

// 当前模式下列表展示的坐标点：自带脚本取 point.txt 的选中分节，自定义取本机记录。
const std::vector<Target>& ActivePoints()
{
    static const std::vector<Target> kEmpty;
    if (gCustomMode) return gTargets;
    if (gSectionIndex < 0 || gSectionIndex >= static_cast<int>(gSections.size())) return kEmpty;
    return gSections[static_cast<std::size_t>(gSectionIndex)].points;
}

void RefreshCategories()
{
    if (gCategory == nullptr) return;
    SendMessageW(gCategory, CB_RESETCONTENT, 0, 0);
    for (const auto& section : gSections) {
        SendMessageW(gCategory, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(section.name.c_str()));
    }
    if (gSections.empty()) {
        gSectionIndex = -1;
        return;
    }
    gSectionIndex = std::clamp(gSectionIndex, 0, static_cast<int>(gSections.size()) - 1);
    SendMessageW(gCategory, CB_SETCURSEL, static_cast<WPARAM>(gSectionIndex), 0);
}

void RefreshList()
{
    if (gList == nullptr) return;
    const int keep = static_cast<int>(SendMessageW(gList, LB_GETCURSEL, 0, 0));
    const auto& points = ActivePoints();
    SendMessageW(gList, LB_RESETCONTENT, 0, 0);
    for (const auto& item : points) {
        const std::wstring text = TargetText(item);
        SendMessageW(gList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
    }
    if (!points.empty()) {
        const int index = std::clamp(keep, 0, static_cast<int>(points.size()) - 1);
        SendMessageW(gList, LB_SETCURSEL, static_cast<WPARAM>(index), 0);
    }
}

// 两个模式按钮互斥；分类下拉与记录/删除按钮按模式显隐。
void ApplyMode()
{
    if (gModeBuiltin != nullptr) {
        SendMessageW(gModeBuiltin, BM_SETCHECK, gCustomMode ? BST_UNCHECKED : BST_CHECKED, 0);
    }
    if (gModeCustom != nullptr) {
        SendMessageW(gModeCustom, BM_SETCHECK, gCustomMode ? BST_CHECKED : BST_UNCHECKED, 0);
    }
    const bool teleportPage = gActiveTab == 0;
    if (gCategory != nullptr) {
        ShowWindow(gCategory, teleportPage && !gCustomMode ? SW_SHOW : SW_HIDE);
    }
    for (const HWND control : {gRecord, gDelete}) {
        if (control != nullptr) ShowWindow(control, teleportPage && gCustomMode ? SW_SHOW : SW_HIDE);
    }
}

void SetStatus(const std::wstring& text)
{
    gStatusText = text;
    if (gStatus != nullptr) SetWindowTextW(gStatus, gStatusText.c_str());
}

bool ReadCoordinate(const HWND edit, int& value)
{
    wchar_t buffer[16] {};
    GetWindowTextW(edit, buffer, 16);
    if (buffer[0] == L'\0') return false;
    wchar_t* end = nullptr;
    const long parsed = wcstol(buffer, &end, 10);
    if (end == buffer || (end != nullptr && *end != L'\0')) return false;
    value = static_cast<int>(parsed);
    return true;
}

// 队列一次位移请求；真正执行放到下一帧的 UpdateAssistantWindow。
void QueueTeleport(const int x, const int y)
{
    gPendingX = x;
    gPendingY = y;
    gTeleportPending = true;
}

void SyncPositionText()
{
    std::wstring text = L"当前位置：未进入地图";
    auto* const session = session::GetClientHost().CurrentSession();
    if (session != nullptr && session->WorldScene().map.crypt != nullptr
        && (session->WorldScene().map.mapId != 0 || session->WorldScene().map.width != 0)) {
        const auto& scene = session->WorldScene();
        const int x = static_cast<int>(scene.map.crypt->playerX);
        const int y = static_cast<int>(scene.map.crypt->playerY);
        text = L"当前位置：东:" + std::to_wstring(x) + L" 南:" + std::to_wstring(y);
        if (!scene.map.name.empty()) {
            text += L"　地图：" + scene.map.name;
        }
        text += L"（地图类型 " + std::to_wstring(scene.map.mapId) + L" · 地图编号 "
            + std::to_wstring(static_cast<int>(scene.map.floor)) + L"）";
    }
    if (text != gPositionText) {
        gPositionText = text;
        if (gPosition != nullptr) SetWindowTextW(gPosition, gPositionText.c_str());
    }
}

// 位移执行：服务端权威瞬移优先（自定义封包 tpxy），本地写坐标仅作调试用的对照模式。
void ApplyPendingTeleport()
{
    if (!gTeleportPending) return;
    gTeleportPending = false;
    const int x = gPendingX;
    const int y = gPendingY;

    auto* const session = session::GetClientHost().CurrentSession();
    if (session == nullptr) {
        SetStatus(L"瞬移失败：当前没有活动会话。");
        return;
    }
    auto& scene = session->WorldScene();
    if (scene.map.crypt == nullptr) {
        SetStatus(L"瞬移失败：角色尚未进入地图。");
        return;
    }
    const int width = static_cast<int>(scene.map.width);
    const int height = static_cast<int>(scene.map.height);
    if (width <= 0 || height <= 0) {
        SetStatus(L"瞬移失败：地图尺寸尚未就绪。");
        return;
    }
    if (x < 0 || y < 0 || x >= width || y >= height) {
        SetStatus(L"瞬移失败：目标超出本地图范围（东 0-" + std::to_wstring(width - 1)
            + L"，南 0-" + std::to_wstring(height - 1) + L"）。");
        return;
    }

    // 服务端权威瞬移（已固定为唯一方式）：客户端只发坐标请求，位移由服务端 Char.Warp 执行后回推。
    const std::string packet = "tpxy " + std::to_string(x) + " " + std::to_string(y) + "\n";
    const auto result = session->Connection().SendPacket(
        packet.data(), static_cast<std::uint32_t>(packet.size()));
    if (result != network::SendResult::Queued) {
        SetStatus(L"瞬移失败：连接不可用，请求未发出。");
        return;
    }
    gAwaitActive = true;
    gAwaitX = x;
    gAwaitY = y;
    gAwaitStartTick = GetTickCount64();
    SetStatus(L"已请求服务端瞬移到 东:" + std::to_wstring(x) + L" 南:" + std::to_wstring(y) + L"…");
}

// 等服务端回执：坐标落到目标即成功；超时仍未变化就明确报告服务端没有处理。
void CheckTeleportResult()
{
    if (!gAwaitActive) return;
    auto* const session = session::GetClientHost().CurrentSession();
    if (session == nullptr || session->WorldScene().map.crypt == nullptr) return;
    const int px = static_cast<int>(session->WorldScene().map.crypt->playerX);
    const int py = static_cast<int>(session->WorldScene().map.crypt->playerY);
    if (px == gAwaitX && py == gAwaitY) {
        gAwaitActive = false;
        SetStatus(L"瞬移成功：东:" + std::to_wstring(px) + L" 南:" + std::to_wstring(py));
        return;
    }
    if (GetTickCount64() - gAwaitStartTick > 1500) {
        gAwaitActive = false;
        SetStatus(L"服务端未执行瞬移（1.5 秒无变化）：确认服务端 lua/Modules/tp.lua 已加载并在 ModuleConfig.lua 里注册。");
    }
}

void AddCurrentTarget()
{
    auto* const session = session::GetClientHost().CurrentSession();
    if (session == nullptr || session->WorldScene().map.crypt == nullptr) {
        SetStatus(L"记录失败：角色尚未进入地图。");
        return;
    }
    const auto& scene = session->WorldScene();
    Target item;
    item.x = static_cast<int>(scene.map.crypt->playerX);
    item.y = static_cast<int>(scene.map.crypt->playerY);
    std::wstring name = scene.map.name.empty() ? L"未命名" : scene.map.name;
    name += L" " + std::to_wstring(gTargets.size() + 1);
    item.name = name;
    gTargets.push_back(item);
    SaveTargets();
    RefreshList();
    SetStatus(L"已记录 " + TargetText(item));
}

void DeleteSelectedTarget()
{
    if (gList == nullptr) return;
    const int index = static_cast<int>(SendMessageW(gList, LB_GETCURSEL, 0, 0));
    if (index < 0 || index >= static_cast<int>(gTargets.size())) {
        SetStatus(L"删除失败：请先在列表里选中一项。");
        return;
    }
    const std::wstring removed = gTargets[static_cast<std::size_t>(index)].name;
    gTargets.erase(gTargets.begin() + index);
    SaveTargets();
    RefreshList();
    SetStatus(L"已删除 " + removed);
}

void ApplyTabVisibility()
{
    const bool teleportPage = gActiveTab == 0;
    const bool settingsPage = gActiveTab == 4;
    for (const HWND control : {gPosition, gLabelX, gEditX, gLabelY, gEditY, gTeleport,
             gModeBuiltin, gModeCustom, gList, gStatus}) {
        if (control != nullptr) ShowWindow(control, teleportPage ? SW_SHOW : SW_HIDE);
    }
    ApplyMode();
    for (const HWND control : gSwitch) {
        if (control != nullptr) ShowWindow(control, settingsPage ? SW_SHOW : SW_HIDE);
    }
    if (gSwitchHint != nullptr) {
        ShowWindow(gSwitchHint, settingsPage ? SW_SHOW : SW_HIDE);
    }
    if (gPlaceholder != nullptr) {
        // 攻略/生产/技能还是占位页；设置页有自己的控件。
        const bool placeholderPage = gActiveTab >= 1 && gActiveTab <= 3;
        ShowWindow(gPlaceholder, placeholderPage ? SW_SHOW : SW_HIDE);
        if (placeholderPage) {
            std::wstring text = std::wstring(kTabNames[gActiveTab])
                + L" 页：按参考图排期，本批次只交付“瞬移”。";
            SetWindowTextW(gPlaceholder, text.c_str());
        }
    }
}

RECT PageRect()
{
    RECT client {};
    if (gWindow != nullptr) GetClientRect(gWindow, &client);
    client.top += Scale(kTabHeight);
    return client;
}

void LayoutChildren()
{
    if (gWindow == nullptr) return;
    const RECT page = PageRect();
    const int margin = Scale(12);
    const int width = page.right - page.left;
    const int left = page.left + margin;
    const int usable = std::max<int>(Scale(120), width - margin * 2);
    int y = page.top + Scale(12);

    const int rowHeight = Scale(28);
    if (gPosition != nullptr) {
        MoveWindow(gPosition, left, y, usable, Scale(22), TRUE);
    }
    y += Scale(30);
    const int labelWidth = Scale(28);
    const int gap = Scale(8);
    // 东/南各只装 4 位数字，避免把一行撑得过宽。
    const int fieldWidth = Scale(58);
    if (gLabelX != nullptr) {
        MoveWindow(gLabelX, left, y, labelWidth, rowHeight, TRUE);
    }
    if (gEditX != nullptr) {
        MoveWindow(gEditX, left + labelWidth, y, fieldWidth, rowHeight, TRUE);
    }
    const int secondLeft = left + labelWidth + fieldWidth + gap * 2;
    if (gLabelY != nullptr) {
        MoveWindow(gLabelY, secondLeft, y, labelWidth, rowHeight, TRUE);
    }
    if (gEditY != nullptr) {
        MoveWindow(gEditY, secondLeft + labelWidth, y, fieldWidth, rowHeight, TRUE);
    }
    if (gTeleport != nullptr) {
        MoveWindow(gTeleport, left + usable - Scale(96), y, Scale(96), rowHeight, TRUE);
    }
    y += rowHeight + Scale(10);

    // 模式行：自带脚本 / 自定义 / 分类下拉。
    const int modeWidth = Scale(88);
    if (gModeBuiltin != nullptr) {
        MoveWindow(gModeBuiltin, left, y, modeWidth, rowHeight, TRUE);
    }
    if (gModeCustom != nullptr) {
        MoveWindow(gModeCustom, left + modeWidth + gap, y, modeWidth, rowHeight, TRUE);
    }
    if (gCategory != nullptr) {
        const int categoryLeft = left + (modeWidth + gap) * 2;
        const int categoryWidth = std::max<int>(Scale(80), left + usable - categoryLeft);
        MoveWindow(gCategory, categoryLeft, y, categoryWidth, Scale(240), TRUE);
    }
    y += rowHeight + Scale(8);

    if (gCustomMode) {
        const int half = (usable - gap) / 2;
        if (gRecord != nullptr) {
            MoveWindow(gRecord, left, y, half, rowHeight, TRUE);
        }
        if (gDelete != nullptr) {
            MoveWindow(gDelete, left + half + gap, y, usable - half - gap, rowHeight, TRUE);
        }
        y += rowHeight + Scale(10);
    }

    const int statusHeight = Scale(40);
    const int listHeight = std::max<int>(Scale(80), page.bottom - Scale(12) - statusHeight
        - Scale(8) - y);
    if (gList != nullptr) {
        MoveWindow(gList, left, y, usable, listHeight, TRUE);
    }
    if (gStatus != nullptr) {
        MoveWindow(gStatus, left, y + listHeight + Scale(8), usable, statusHeight, TRUE);
    }
    if (gPlaceholder != nullptr) {
        MoveWindow(gPlaceholder, left, page.top + Scale(16), usable,
            std::max<int>(Scale(40), page.bottom - page.top - Scale(32)), TRUE);
    }
    if (gActiveTab == 4) {
        // 设置页：14 个开关两列排（左右各 7）。
        const int columnGap = Scale(10);
        const int columnWidth = (usable - columnGap) / 2;
        const int rowGap = Scale(30);
        const int firstTop = page.top + Scale(48);
        if (gSwitchHint != nullptr) {
            MoveWindow(gSwitchHint, left, page.top + Scale(14), usable, Scale(22), TRUE);
        }
        for (int index = 0; index < kSwitchCount; ++index) {
            if (gSwitch[index] == nullptr) continue;
            const int column = index / 7;
            const int row = index % 7;
            MoveWindow(gSwitch[index], left + column * (columnWidth + columnGap),
                firstTop + row * rowGap, columnWidth, Scale(24), TRUE);
        }
    }
}

void DrawTabStrip(HWND window, HDC device)
{
    RECT client {};
    GetClientRect(window, &client);
    const int tabHeight = Scale(kTabHeight);
    RECT strip {client.left, client.top, client.right, client.top + tabHeight};
    FillRect(device, &strip, GetSysColorBrush(COLOR_BTNFACE));

    const int tabWidth = (client.right - client.left) / 5;
    HFONT previous = static_cast<HFONT>(SelectObject(device, gTabFont));
    SetBkMode(device, TRANSPARENT);
    for (int index = 0; index < 5; ++index) {
        RECT tab {client.left + tabWidth * index, client.top,
            client.left + tabWidth * (index + 1), client.top + tabHeight};
        const bool active = index == gActiveTab;
        if (active) {
            RECT body = tab;
            InflateRect(&body, -Scale(2), -Scale(4));
            FillRect(device, &body, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        }
        SetTextColor(device, active ? RGB(20, 60, 140) : RGB(70, 70, 70));
        RECT text = tab;
        DrawTextW(device, kTabNames[index], -1, &text,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (active) {
            RECT underline {tab.left + Scale(6), tab.bottom - Scale(4),
                tab.right - Scale(6), tab.bottom - Scale(1)};
            FillRect(device, &underline, gAccentBrush != nullptr
                ? gAccentBrush : GetSysColorBrush(COLOR_HIGHLIGHT));
        }
    }
    SelectObject(device, previous);
    RECT divider {client.left, client.top + tabHeight - Scale(1), client.right,
        client.top + tabHeight};
    FillRect(device, &divider, GetSysColorBrush(COLOR_3DSHADOW));
}

void HandleTabClick(HWND window, const int clickX, const int y)
{
    if (y >= Scale(kTabHeight)) return;
    RECT client {};
    GetClientRect(window, &client);
    const int tabWidth = std::max<int>(1, (client.right - client.left) / 5);
    const int index = std::clamp(clickX / tabWidth, 0, 4);
    if (index == gActiveTab) return;
    gActiveTab = index;
    ApplyTabVisibility();
    LayoutChildren();
    InvalidateRect(window, nullptr, TRUE);
}

LRESULT CALLBACK AssistantWindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_CREATE: {
        gDpi = GetDpiForWindow(window);
        if (gDpi == 0) gDpi = USER_DEFAULT_SCREEN_DPI;
        gFont = MakeFont(gDpi, 10, FW_NORMAL);
        gTabFont = MakeFont(gDpi, 11, FW_SEMIBOLD);
        gAccentBrush = CreateSolidBrush(RGB(40, 110, 200));
        const auto instance = reinterpret_cast<HINSTANCE>(gInstance);
        gPosition = CreateWindowExW(0, L"STATIC", L"当前位置：未进入地图",
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdPosition)),
            instance, nullptr);
        gLabelX = CreateWindowExW(0, L"STATIC", L"东",
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdLabelX)),
            instance, nullptr);
        gEditX = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER | ES_AUTOHSCROLL | ES_LEFT,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdEditX)),
            instance, nullptr);
        gLabelY = CreateWindowExW(0, L"STATIC", L"南",
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdLabelY)),
            instance, nullptr);
        gEditY = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER | ES_AUTOHSCROLL | ES_LEFT,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdEditY)),
            instance, nullptr);
        gTeleport = CreateWindowExW(0, L"BUTTON", L"瞬移",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdTeleport)),
            instance, nullptr);
        // 两种坐标来源互斥，用 pushlike 单选框当按钮：同一组里只有一个能按下。
        gModeBuiltin = CreateWindowExW(0, L"BUTTON", L"自带脚本",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_GROUP | BS_AUTORADIOBUTTON | BS_PUSHLIKE,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdModeBuiltin)),
            instance, nullptr);
        gModeCustom = CreateWindowExW(0, L"BUTTON", L"自定义",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTORADIOBUTTON | BS_PUSHLIKE,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdModeCustom)),
            instance, nullptr);
        gCategory = CreateWindowExW(0, L"COMBOBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_HASSTRINGS,
            0, 0, 10, 240, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdCategory)),
            instance, nullptr);
        gRecord = CreateWindowExW(0, L"BUTTON", L"记录当前坐标",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdRecord)),
            instance, nullptr);
        gDelete = CreateWindowExW(0, L"BUTTON", L"删除选中",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdDelete)),
            instance, nullptr);
        gList = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdList)),
            instance, nullptr);
        gStatus = CreateWindowExW(0, L"STATIC", L"",
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdStatus)),
            instance, nullptr);
        gPlaceholder = CreateWindowExW(0, L"STATIC", L"",
            WS_CHILD | SS_LEFT | SS_NOPREFIX,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdPlaceholder)),
            instance, nullptr);
        // 设置页：功能开关清单（本批只落状态，功能等 VIP 系统）。
        gSwitchHint = CreateWindowExW(0, L"STATIC",
            L"功能开关（暂只保存状态，功能待 VIP 系统接入后生效）",
            WS_CHILD | SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE,
            0, 0, 10, 10, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSwitchHint)),
            instance, nullptr);
        for (int index = 0; index < kSwitchCount; ++index) {
            gSwitch[index] = CreateWindowExW(0, L"BUTTON", kSwitchNames[index],
                WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX,
                0, 0, 10, 10, window,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSwitchFirst + index)),
                instance, nullptr);
        }

        for (const HWND control : {gPosition, gLabelX, gEditX, gLabelY, gEditY, gTeleport,
                 gModeBuiltin, gModeCustom, gCategory, gRecord, gDelete, gList, gStatus,
                 gPlaceholder, gSwitchHint}) {
            if (control != nullptr) {
                SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(gFont), TRUE);
            }
        }
        for (const HWND control : gSwitch) {
            if (control != nullptr) {
                SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(gFont), TRUE);
            }
        }
        LoadTargets();
        LoadScriptPoints();
        RefreshCategories();
        RefreshList();
        SetWindowTextW(gStatus, gStatusText.c_str());
        ApplyTabVisibility();
        LayoutChildren();
        SyncPositionText();
        // 本分支不挂主循环：窗口自带节拍驱动瞬移执行与坐标刷新。
        SetTimer(window, kUpdateTimerId, kUpdateIntervalMs, nullptr);
        return 0;
    }
    case WM_TIMER:
        if (wParam == kUpdateTimerId) {
            UpdateAssistantWindow();
            return 0;
        }
        break;
    case WM_SIZE:
        LayoutChildren();
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT paint {};
        HDC device = BeginPaint(window, &paint);
        DrawTabStrip(window, device);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_ERASEBKGND: {
        RECT client {};
        GetClientRect(window, &client);
        HDC device = reinterpret_cast<HDC>(wParam);
        FillRect(device, &client, GetSysColorBrush(COLOR_BTNFACE));
        RECT page = PageRect();
        FillRect(device, &page, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        return 1;
    }
    case WM_CTLCOLORSTATIC: {
        HDC device = reinterpret_cast<HDC>(wParam);
        SetBkMode(device, TRANSPARENT);
        return reinterpret_cast<LRESULT>(static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    }
    case WM_LBUTTONDOWN:
        HandleTabClick(window,
            static_cast<int>(static_cast<short>(LOWORD(lParam))),
            static_cast<int>(static_cast<short>(HIWORD(lParam))));
        return 0;
    case WM_GETMINMAXINFO: {
        auto& limits = *reinterpret_cast<MINMAXINFO*>(lParam);
        limits.ptMinTrackSize.x = Scale(380);
        limits.ptMinTrackSize.y = Scale(360);
        return 0;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wParam);
        const int notification = HIWORD(wParam);
        if (id == kIdTeleport && notification == BN_CLICKED) {
            int x = 0;
            int y = 0;
            if (!ReadCoordinate(gEditX, x) || !ReadCoordinate(gEditY, y)) {
                SetStatus(L"请输入整数坐标：东 0 起，南 0 起。");
                return 0;
            }
            QueueTeleport(x, y);
            return 0;
        }
        if (id == kIdRecord && notification == BN_CLICKED) {
            AddCurrentTarget();
            return 0;
        }
        if (id == kIdDelete && notification == BN_CLICKED) {
            DeleteSelectedTarget();
            return 0;
        }
        if (id == kIdModeBuiltin && notification == BN_CLICKED) {
            gCustomMode = false;
            ApplyMode();
            LayoutChildren();
            RefreshList();
            SetStatus(gSections.empty()
                ? L"没读到 point.txt：把它放在 exe 同目录后重开面板。"
                : L"自带脚本：选分类，双击坐标点传送。");
            return 0;
        }
        if (id == kIdModeCustom && notification == BN_CLICKED) {
            gCustomMode = true;
            ApplyMode();
            LayoutChildren();
            RefreshList();
            SetStatus(L"自定义：记录当前坐标后可双击传送。");
            return 0;
        }
        if (id == kIdCategory && notification == CBN_SELCHANGE) {
            gSectionIndex = static_cast<int>(SendMessageW(gCategory, CB_GETCURSEL, 0, 0));
            RefreshList();
            return 0;
        }
        if (id == kIdList && notification == LBN_DBLCLK) {
            const int index = static_cast<int>(SendMessageW(gList, LB_GETCURSEL, 0, 0));
            const auto& points = ActivePoints();
            if (index >= 0 && index < static_cast<int>(points.size())) {
                const auto& item = points[static_cast<std::size_t>(index)];
                QueueTeleport(item.x, item.y);
            }
            return 0;
        }
        return 0;
    }
    case WM_CLOSE:
        ShowWindow(window, SW_HIDE);
        return 0;
    case WM_DESTROY:
        KillTimer(window, kUpdateTimerId);
        gPosition = nullptr;
        gEditX = nullptr;
        gEditY = nullptr;
        gTeleport = nullptr;
        gModeBuiltin = nullptr;
        gModeCustom = nullptr;
        gCategory = nullptr;
        gRecord = nullptr;
        gDelete = nullptr;
        gList = nullptr;
        gStatus = nullptr;
        gPlaceholder = nullptr;
        gLabelX = nullptr;
        gLabelY = nullptr;
        gSwitchHint = nullptr;
        for (HWND& control : gSwitch) { control = nullptr; }
        if (gFont != nullptr) {
            DeleteObject(gFont);
            gFont = nullptr;
        }
        if (gTabFont != nullptr) {
            DeleteObject(gTabFont);
            gTabFont = nullptr;
        }
        if (gAccentBrush != nullptr) {
            DeleteObject(gAccentBrush);
            gAccentBrush = nullptr;
        }
        gWindow = nullptr;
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
    type.lpfnWndProc = AssistantWindowProcedure;
    type.hInstance = reinterpret_cast<HINSTANCE>(gInstance);
    type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    type.hbrBackground = nullptr;
    type.lpszClassName = kAssistantClass;
    WNDCLASSW existing {};
    if (GetClassInfoW(type.hInstance, kAssistantClass, &existing) == 0
        && RegisterClassW(&type) == 0) {
        return;
    }
    gClassRegistered = true;
}

} // namespace

void CreateAssistantWindow()
{
    if (gWindow != nullptr) {
        ShowWindow(gWindow, SW_SHOW);
        SetForegroundWindow(gWindow);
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
        // 贴紧游戏“画面”右缘：以客户区右边界为基准，再让窗口自身的左边框压到游戏边框上，
        // 避免两层边框叠出十几像素的缝（旧版直接贴窗口外框，看上去是浮着的）。
        RECT gameClient {};
        POINT clientOrigin {0, 0};
        if (GetClientRect(owner, &gameClient) != FALSE && ClientToScreen(owner, &clientOrigin) != FALSE
            && gameClient.right > gameClient.left) {
            x = clientOrigin.x + gameClient.right + frame.left;
        } else {
            x = game.right;
        }
        y = game.top;
        MONITORINFO monitor {};
        monitor.cbSize = sizeof(monitor);
        if (GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) {
            // 屏幕宽度不够时优先贴到游戏窗左侧，避免整窗落到屏幕外。
            if (x + width > monitor.rcWork.right) {
                x = std::max<int>(monitor.rcWork.left,
                    game.left - width);
            }
            const int workTop = static_cast<int>(monitor.rcWork.top);
            const int workBottom = static_cast<int>(monitor.rcWork.bottom);
            y = std::clamp(y, workTop, std::max(workTop, workBottom - height));
        }
    }

    gWindow = CreateWindowExW(WS_EX_APPWINDOW, kAssistantClass, kWindowTitleText,
        WS_OVERLAPPEDWINDOW, x, y, width, height, nullptr, nullptr,
        reinterpret_cast<HINSTANCE>(gInstance), nullptr);
    if (gWindow == nullptr) return;
    ShowWindow(gWindow, SW_SHOWNOACTIVATE);
    UpdateWindow(gWindow);
}

// 作为工具面板的子窗创建：无标题栏，尺寸由面板排布决定。
// 已经以独立窗存在时（用户先单独呼出了内挂窗）不销毁，直接改父窗并入面板，
// 这样「单独呼出 → 再呼出外置聊天」会合并成一个面板，且窗口内容与状态不丢。
void CreateAssistantWindowChild(void* const parentHandle)
{
    const HWND parent = static_cast<HWND>(parentHandle);
    if (parent == nullptr) return;
    EnsureClass();
    if (gWindow != nullptr) {
        if (GetParent(gWindow) == parent) return;
        SetParent(gWindow, parent);
        LONG style = GetWindowLongW(gWindow, GWL_STYLE);
        style &= ~(WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
        style |= WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN;
        SetWindowLongW(gWindow, GWL_STYLE, style);
        SetWindowPos(gWindow, nullptr, 0, 0, 0, 0,
            SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
        ShowWindow(gWindow, SW_SHOW);
        return;
    }
    const UINT dpi = GetDpiForWindow(parent);
    gDpi = dpi != 0 ? dpi : USER_DEFAULT_SCREEN_DPI;
    gWindow = CreateWindowExW(0, kAssistantClass, kWindowTitleText,
        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0,
        MulDiv(kBaseWidth, gDpi, USER_DEFAULT_SCREEN_DPI),
        MulDiv(kBaseHeight, gDpi, USER_DEFAULT_SCREEN_DPI),
        parent, nullptr, reinterpret_cast<HINSTANCE>(gInstance), nullptr);
    if (gWindow == nullptr) return;
    ShowWindow(gWindow, SW_SHOW);
}

// 窗口节拍（WM_TIMER 50ms）：执行待处理瞬移、判回执、刷新当前位置。
void UpdateAssistantWindow()
{
    if (gWindow == nullptr) return;
    ApplyPendingTeleport();
    CheckTeleportResult();
    if (IsWindowVisible(gWindow) == FALSE) return;
    SyncPositionText();
}

void RelayoutAssistantWindow();

// 从合并面板里摘出来：拿掉 WS_CHILD、恢复独立窗边框，再贴回游戏画面右缘。
void DetachAssistantWindowFromPanel() noexcept
{
    if (gWindow == nullptr) return;
    const HWND parent = GetParent(gWindow);
    if (parent == nullptr) return;
    SetParent(gWindow, nullptr);
    LONG style = GetWindowLongW(gWindow, GWL_STYLE);
    style &= ~static_cast<LONG>(WS_CHILD | WS_CLIPCHILDREN);
    style |= WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
    SetWindowLongW(gWindow, GWL_STYLE, style);
    SetWindowTextW(gWindow, kWindowTitleText);
    SetWindowPos(gWindow, nullptr, 0, 0, 0, 0,
        SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
    RelayoutAssistantWindow();
}

// 三态切换：面板没开就「只内挂」开出来；只有内挂则收起；只有聊天则合并；合并中则只留聊天。
void ToggleAssistantWindow()
{
    PanelTrace(L"toggle_assistant");
    if (PanelWindowNativeHandle() == nullptr || !PanelWindowVisible()) {
        ShowPanelSingle(true);
        return;
    }
    switch (PanelLayoutMode()) {
    case PanelLayout::AssistantOnly:   // 只有内挂且正显示 → 收起整个窗口
        TogglePanelWindow();
        return;
    case PanelLayout::ChatOnly:        // 只有聊天 → 加上内挂（合并）
        ShowPanelBoth();
        return;
    default:                           // 合并中 → 收起内挂这一块，只留聊天
        ShowPanelSingle(false);
        return;
    }
}

// 独立助手窗在分辨率切换后重新贴回游戏窗右侧。
void RelayoutAssistantWindow()
{
    if (gWindow == nullptr) return;
    if (GetParent(gWindow) != nullptr) return; // 面板子窗由面板重新排布
    const HWND owner = reinterpret_cast<HWND>(gLegacyWindow);
    if (owner == nullptr) return;
    const UINT dpi = GetDpiForWindow(owner);
    const UINT useDpi = dpi != 0 ? dpi : USER_DEFAULT_SCREEN_DPI;
    gDpi = useDpi;

    RECT game {};
    RECT current {};
    if (GetWindowRect(owner, &game) == FALSE) return;
    if (GetWindowRect(gWindow, &current) == FALSE) return;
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
    SetWindowPos(gWindow, nullptr, x, y, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void DestroyAssistantWindow() noexcept
{
    if (gWindow != nullptr) {
        DestroyWindow(gWindow);
        gWindow = nullptr;
    }
    gTeleportPending = false;
}

bool AssistantWindowVisible() noexcept
{
    return gWindow != nullptr && IsWindowVisible(gWindow) != FALSE;
}

void* AssistantWindowNativeHandle() noexcept
{
    return gWindow != nullptr ? static_cast<void*>(gWindow) : nullptr;
}

} // namespace cg::platform