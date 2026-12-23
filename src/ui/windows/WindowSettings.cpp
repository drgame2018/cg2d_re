#include "cg/session/ClientSession.hpp"
#include "cg/network/CgConnection.hpp"
#include "cg/scene/login/LoginRequest.hpp"
#include "../../scene/login/LoginSavedState.hpp"
#include "cg/render/GraphicPendingQueue.hpp"
#include "cg/render/PngImage.hpp"
#include "cg/render/TextPendingQueue.hpp"
#include "../WindowRuntimeInternal.hpp"
#include "../../world/WorldUpdateDependencies.hpp"
#include <algorithm>
#include <cstdio>

// 分辨率三档与切换请求由 platform 侧实现（WindowLifecycle.cpp）。
namespace cg::platform {
int CurrentGameResolutionIndex();
void RequestGameResolution(int width, int height);
}

// 系统设定侧栏底图（音乐/绘图）已编译进 exe，见 PanelArtData.inc。
#include "PanelArtData.inc"

namespace cg::ui {

namespace {

// 内嵌底图首次绘制时释放到 images\，由既有 PNG 覆盖管线读取；
// 已存在同名文件则不覆盖，方便仍然手工换图。
void EnsureEmbeddedPanelArt()
{
    static bool done = false;
    if (done) return;
    done = true;
    struct Entry {
        const wchar_t* path;
        const unsigned char* data;
        unsigned int size;
    };
    const Entry entries[] = {
        {L"images\\panel_music.png", kPanelArtMusicPng, kPanelArtMusicPngSize},
        {L"images\\panel_drawing.png", kPanelArtDrawingPng, kPanelArtDrawingPngSize},
    };
    for (const Entry& entry : entries) {
        if (::GetFileAttributesW(entry.path) != INVALID_FILE_ATTRIBUTES) continue;
        ::CreateDirectoryW(L"images", nullptr);
        std::FILE* stream = nullptr;
        if (::_wfopen_s(&stream, entry.path, L"wb") != 0 || stream == nullptr) continue;
        std::fwrite(entry.data, 1, entry.size, stream);
        std::fclose(stream);
    }
}

} // namespace

// 固定元素ID；创建与业务查找使用同一枚举，0保留给自动分配。
enum class WindowSettingsElementId : ElementId {
    ButtonClose = 1,
    ButtonLogoutPanel = 2,
    ButtonInputPanel = 3,
    ButtonAudioPanel = 4,
    ButtonDisplayPanel = 5,
    ButtonHotkeys = 6,
    Element7 = 7,
    Element8 = 8,
    ButtonLogout = 9,
    ButtonServerSelect = 10,
    ToggleItemStacking = 11,
    ToggleCursor = 12,
    CycleHotkeyMode = 13,
    Element14 = 14,
    ButtonMusicDecrease = 15,
    ButtonMusicIncrease = 16,
    Element17 = 17,
    ButtonSoundDecrease = 18,
    ButtonSoundIncrease = 19,
    ToggleChannels = 20,
    ToggleAudioFlag = 21,
    ToggleScanlines = 22,
    DrawRenderModeButton = 23,
    DrawRenderModeButton_24 = 24,
    DrawRenderModeButton_25 = 25,
    DrawRenderModeButton_26 = 26,
    DrawRenderModeButton_27 = 27,
    HandleSideArea = 28,
    HandleSideArea_29 = 29,
    HandleSideArea_30 = 30,
    HandleSideArea_31 = 31,
    HandleSideArea_32 = 32,
    TogglePlayerNames,
    ToggleNpcNames,
    LabelPlayerNames,
    LabelNpcNames,
    ToggleOtherNames,
    LabelOtherNames,
    LabelResolution,
    LabelResolutionValue,
    ResolutionPrev,
    ResolutionNext,
};

namespace detail {

// 音乐和绘图侧栏共用展开尺寸与左上角。
static constexpr int kTallPanelWidth = 150;
static constexpr int kTallPanelHeight = 203;
static std::int32_t WindowSettings_ToggleMapNames(WindowInstance&, ElementId, std::int32_t);

// 按钮绘制和点击读取同一份名称设置。
static constexpr struct {
    WindowSettingsElementId id;
    bool* enabled;
} kMapNameButtons[] {
    {WindowSettingsElementId::TogglePlayerNames, &platform::gShowMapPlayerNames},
    {WindowSettingsElementId::ToggleNpcNames, &platform::gShowMapNpcNames},
    {WindowSettingsElementId::ToggleOtherNames, &platform::gShowMapOtherNames},
};

// 回调与内部函数前置声明。

// 原函数：0x00493A70。
static void WindowSettings_RefreshLogoutPanel(WindowInstance& callbackWindow, std::int32_t offset); // 设置窗口登出侧栏裁剪与两按钮显隐。

// 原函数：0x00493AF0。
static void WindowSettings_RefreshInputPanel(WindowInstance& callbackWindow, std::int32_t offset); // 设置窗口输入侧栏裁剪与三按钮显隐。

// 原函数：0x00493B70。
static void WindowSettings_RefreshAudioPanel(WindowInstance& callbackWindow, std::int32_t offset); // 设置窗口音量侧栏，两同源数字分别测宽。

// 原函数：0x00493CB0。
static void WindowSettings_RefreshDisplayPanel(WindowInstance& callbackWindow, std::int32_t offset); // 设置窗口显示侧栏，读取当前模式S8。

// 原函数：0x00493D60。
static std::int32_t WindowSettings_Update(WindowInstance& callbackWindow, std::int32_t value); // -1仅隐藏侧栏、清活动索引和位移。

// 原函数：0x00493DB0。
// 关联原入口：0x00493DF9（共享尾已并入本函数正文）。
static std::int32_t WindowSettings_Draw(WindowInstance& callbackWindow, std::int32_t unusedValue); // 四侧栏减速展开与公共绘制尾。

// 原函数：0x00493E10。
static void WindowSettings_Release(WindowInstance&); // 设置写回/持久化后播放关闭音效。

// 原函数：0x00493EE0。
static std::int32_t WindowSettings_ButtonLogoutPanel(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 登出侧栏开关。

// 原函数：0x00494000。
static std::int32_t WindowSettings_ButtonInputPanel(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 输入侧栏，展开后保留元素11载荷别名。

// 原函数：0x00494180。
static std::int32_t WindowSettings_ButtonAudioPanel(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 音量侧栏，生成两个type7同源文本。

// 原函数：0x00494370。
static std::int32_t WindowSettings_ButtonDisplayPanel(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 显示侧栏，展开后保留元素21载荷别名。

// 分辨率左右箭头：三档 640x480 / 800x600 / 960x720 实时切换。
static std::int32_t WindowSettings_StepResolution(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state);

// 原函数：0x00493E50。
static std::int32_t WindowSettings_ButtonClose(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 设置窗关闭标记，无直接音效。

// 原函数：0x004944A0。
static std::int32_t WindowSettings_ButtonHotkeys(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 快捷键窗口25开关。

// 原函数：0x00494550。
static std::int32_t WindowSettings_ButtonLogout(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // lO请求与场景10状态7。

// 原函数：0x00494620。
static std::int32_t WindowSettings_ButtonServerSelect(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 返回服务器选择，非场景10构造CryptInt零值。

// 原函数：0x00494720。
static std::int32_t WindowSettings_ToggleItemStacking(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 物品堆叠输入设置。

// 原函数：0x004947F0。
static std::int32_t WindowSettings_ToggleCursor(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 光标切换，非零模式逐帧预览。

// 原函数：0x004948F0。
static std::int32_t WindowSettings_CycleHotkeyMode(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 快捷键模式，同源六项图号表。

// 原函数：0x004949C0。
static std::int32_t WindowSettings_ButtonMusicDecrease(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 音乐减量，bit400触发。

// 原函数：0x00494AE0。
static std::int32_t WindowSettings_ButtonMusicIncrease(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 音乐增量。

// 原函数：0x00494C10。
static std::int32_t WindowSettings_ButtonSoundDecrease(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 音效减量，仍调用BGM音量入口。

// 原函数：0x00494D30。
static std::int32_t WindowSettings_ButtonSoundIncrease(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 音效增量。

// 原函数：0x00494E60。
static std::int32_t WindowSettings_ToggleChannels(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 声道设置，保留W32奇偶切换。

// 原函数：0x00494F30。
static std::int32_t WindowSettings_ToggleAudioFlag(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 554644切换，提示仍复用声道文案。

// 原函数：0x00495000。
static std::int32_t WindowSettings_ToggleScanlines(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 低U8切换后写W16扫描线设置。

// 原函数：0x004950D0。
static std::int32_t WindowSettings_DrawRenderModeButton(WindowInstance& callbackWindow, ElementId elementId, std::int32_t state); // 当前渲染模式提示/图号，恒返0。

// 原函数：0x00493D60。
static std::int32_t WindowSettings_Update(WindowInstance& callbackWindow, std::int32_t value);

// 原函数：0x00493DB0。
// 关联原入口：0x00493DF9（共享尾已并入本函数正文）。
static std::int32_t WindowSettings_Draw(WindowInstance& callbackWindow, std::int32_t value);

// 原函数：0x00493E10。
static void WindowSettings_Release(WindowInstance&);

// 控件载荷、窗口状态、组件表与原型。

// 数字载荷只借用进程共用的音量显示，不携带角色或侧栏现场。
// 原全局：0x00D3041C。 5689C0借用，音乐音量S32的%d文本。
static std::wstring gSettingsMusicTextD3041C {}; // 原全局：0x00D3041C。

// 原全局：0x00D2EA64。 5689B8借用，音效音量S32的%d文本。
static std::wstring gSettingsEffectTextD2EA64 {}; // 原全局：0x00D2EA64。

static constexpr std::array<WindowValueCallback, 4> kSettingsPanelCallbacks57DF38 { // 原常量参考：0x0057DF38。
    &WindowSettings_RefreshLogoutPanel, &WindowSettings_RefreshInputPanel, &WindowSettings_RefreshAudioPanel, &WindowSettings_RefreshDisplayPanel,
};

static constexpr std::array<std::int32_t, 6> kSettingsKeyImages54F460 { // 原常量参考：0x0054F460。
    0x3BE63, 0x3BE64, 0x3BE65, 0x3BE66, 0x3BE67, 0x3BE68,
};

static WindowGraphicData gWindowGraphic568720 {0x3B538, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568720。

static WindowGraphicData gWindowGraphic568738 {0x3B8BE, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568738。

static WindowGraphicData gWindowGraphic568750 {0x3B8C1, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568750。

static WindowGraphicData gWindowGraphic568768 {0x3B8C4, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568768。

static WindowGraphicData gWindowGraphic568780 {0x3B8C7, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568780。

static WindowGraphicData gWindowGraphic568798 {0x3B8CA, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568798。

static WindowGraphicData gWindowGraphic5687B0 {0x3B8D0, 0, 0, 0, 79, 0xFFFFFFFFu}; // 原全局：0x005687B0。

static WindowGraphicData gWindowGraphic5687C8 {0x3B8DA, 0, 0, 0, 128, 0xFFFFFFFFu}; // 原全局：0x005687C8。

static WindowGraphicData gWindowGraphic5687E0 {0x3B8EE, 0, 0, 0, kTallPanelHeight, 0xFFFFFFFFu}; // 原全局：0x005687E0。
static WindowGraphicData gWindowGraphic5687F8 {0x3B8F8, 0, 0, 0, kTallPanelHeight, 0xFFFFFFFFu}; // 绘图设定底图 243960。曾试 0x3B8EE（音乐设定），因其自带「背景音量设定」等文字而回退。

static WindowTextPrototype gLabelPlayerNames{{12|0x80, 12}, L"玩家名称"};
static WindowTextPrototype gLabelNpcNames{{12|0x80, 12}, L"NPC名称"};
static WindowTextPrototype gLabelOtherNames{{12|0x80, 12}, L"其他名称"};
// 参考图绘图设定栏最后一行：分辨率标题 + 数值，左右各一个箭头按钮。
static WindowTextPrototype gLabelResolution{{12|0x80, 12}, L"分辨率"};
static WindowTextPrototype gLabelResolutionValue{{12|0x80, 12}, L"800x600"};
static WindowGraphicData gWindowGraphicResolutionPrev {0x3B556, 0, 0, 0, 0, 0xFFFFFFFFu};
static WindowGraphicData gWindowGraphicResolutionNext {0x3B559, 0, 0, 0, 0, 0xFFFFFFFFu};

static WindowGraphicData gWindowGraphic568810 {0x3B8D1, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568810。

static WindowGraphicData gWindowGraphic568828 {0x3B8D4, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568828。

static WindowGraphicData gWindowGraphic568840 {0x3B8DB, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568840。

static WindowGraphicData gWindowGraphic568858 {0x3B8E1, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568858。

static WindowGraphicData gWindowGraphic568870 {0x3B556, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568870。

static WindowGraphicData gWindowGraphic568888 {0x3B559, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568888。

static WindowGraphicData gWindowGraphic5688A0 {0x3B8EF, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x005688A0。

static WindowGraphicData gWindowGraphic5688B8 {0x3B8F9, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x005688B8。

static WindowGraphicData gWindowGraphic5688D0 {0x3B8BC, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x005688D0。

static WindowGraphicData gWindowGraphic5688E8 {0x3B8BD, 0, 0, 0, 0, 0x99FFFFFFu}; // 原全局：0x005688E8。

static WindowGraphicData gWindowGraphic568900 {0x3BE63, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568900。

// 音效和地图名称开关共用的普通、悬停图。
enum SettingsSwitchImage : std::int32_t {
    SwitchOff = 0x3BE78, SwitchOffHover = 0x3BE7A,
    SwitchOn = 0x3BE7B, SwitchOnHover = 0x3BE7D,
};
static WindowGraphicData gWindowGraphic568918 {SwitchOff, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568918。

static WindowGraphicData gWindowGraphic568930 {0x3B5E2, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568930。

static WindowGraphicData gWindowGraphic568948 {0x3B5E5, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568948。

static WindowGraphicData gWindowGraphic568960 {0x3B5E8, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568960。

static WindowGraphicData gWindowGraphic568978 {0x3B5EB, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568978。

static WindowGraphicData gWindowGraphic568990 {0x3B5EE, 0, 0, 0, 0, 0xFFFFFFFFu}; // 原全局：0x00568990。

static WindowNumberData gWindowNumber5689B8 {&gSettingsEffectTextD2EA64, 0, 3, 0, 0}; // 原全局：0x005689B8。

static WindowNumberData gWindowNumber5689C0 {&gSettingsMusicTextD3041C, 0, 3, 0, 0}; // 原全局：0x005689C0。

static WindowElementPrototype gWindowElements5689C8[] { // 原全局：0x005689C8。
    {WindowElementType_Graphic, 186, 9, 11, 11, 1, {.graphic = &gWindowGraphic568720}, &WindowSettings_ButtonClose, -1, static_cast<ElementId>(WindowSettingsElementId::ButtonClose)},
    {WindowElementType_Graphic, 69, 51, 70, 17, 1, {.graphic = &gWindowGraphic568738}, &WindowSettings_ButtonLogoutPanel, -1, static_cast<ElementId>(WindowSettingsElementId::ButtonLogoutPanel)},
    {WindowElementType_Graphic, 69, 79, 70, 17, 1, {.graphic = &gWindowGraphic568750}, &WindowSettings_ButtonInputPanel, -1, static_cast<ElementId>(WindowSettingsElementId::ButtonInputPanel)},
    {WindowElementType_Graphic, 69, 109, 70, 17, 1, {.graphic = &gWindowGraphic568768}, &WindowSettings_ButtonAudioPanel, -1, static_cast<ElementId>(WindowSettingsElementId::ButtonAudioPanel)},
    {WindowElementType_Graphic, 69, 142, 70, 17, 1, {.graphic = &gWindowGraphic568780}, &WindowSettings_ButtonDisplayPanel, -1, static_cast<ElementId>(WindowSettingsElementId::ButtonDisplayPanel)},
    {WindowElementType_Graphic, 69, 174, 70, 17, 1, {.graphic = &gWindowGraphic568798}, &WindowSettings_ButtonHotkeys, -1, static_cast<ElementId>(WindowSettingsElementId::ButtonHotkeys)},
    {WindowElementType_Graphic, 0, 0, 40, 11, 1, {.graphic = &gWindowGraphic5688D0}, &WindowElement_NoOp, -1, static_cast<ElementId>(WindowSettingsElementId::Element7)},
    {WindowElementType_Graphic, 13, 26, 40, 11, 1, {.graphic = &gWindowGraphic5688E8}, &WindowElement_NoOp, -1, static_cast<ElementId>(WindowSettingsElementId::Element8)},
    {WindowElementType_Graphic, -111, 30, 102, 18, 1, {.graphic = &gWindowGraphic568810}, &WindowSettings_ButtonLogout, -1, static_cast<ElementId>(WindowSettingsElementId::ButtonLogout)},
    {WindowElementType_Graphic, -111, 58, 102, 18, 1, {.graphic = &gWindowGraphic568828}, &WindowSettings_ButtonServerSelect, -1, static_cast<ElementId>(WindowSettingsElementId::ButtonServerSelect)},
    {WindowElementType_Graphic, -117, 40, 88, 18, 1, {.graphic = &gWindowGraphic568840}, &WindowSettings_ToggleItemStacking, -1, static_cast<ElementId>(WindowSettingsElementId::ToggleItemStacking)},
    {WindowElementType_Graphic, -117, 75, 88, 18, 1, {.graphic = &gWindowGraphic568858}, &WindowSettings_ToggleCursor, -1, static_cast<ElementId>(WindowSettingsElementId::ToggleCursor)},
    {WindowElementType_Graphic, -117, 110, 88, 18, 1, {.graphic = &gWindowGraphic568900}, &WindowSettings_CycleHotkeyMode, -1, static_cast<ElementId>(WindowSettingsElementId::CycleHotkeyMode)},
    {WindowElementType_Number, -72, 51, 0, 0, 1, {.number = &gWindowNumber5689C0}, &WindowElement_NoOp, -1, static_cast<ElementId>(WindowSettingsElementId::Element14)},
    {WindowElementType_Graphic, -98, 47, 18, 18, 1, {.graphic = &gWindowGraphic568870}, &WindowSettings_ButtonMusicDecrease, -1, static_cast<ElementId>(WindowSettingsElementId::ButtonMusicDecrease)},
    {WindowElementType_Graphic, -35, 47, 18, 18, 1, {.graphic = &gWindowGraphic568888}, &WindowSettings_ButtonMusicIncrease, -1, static_cast<ElementId>(WindowSettingsElementId::ButtonMusicIncrease)},
    {WindowElementType_Number, -72, 95, 0, 0, 1, {.number = &gWindowNumber5689B8}, &WindowElement_NoOp, -1, static_cast<ElementId>(WindowSettingsElementId::Element17)},
    {WindowElementType_Graphic, -98, 91, 18, 18, 1, {.graphic = &gWindowGraphic568870}, &WindowSettings_ButtonSoundDecrease, -1, static_cast<ElementId>(WindowSettingsElementId::ButtonSoundDecrease)},
    {WindowElementType_Graphic, -35, 91, 18, 18, 1, {.graphic = &gWindowGraphic568888}, &WindowSettings_ButtonSoundIncrease, -1, static_cast<ElementId>(WindowSettingsElementId::ButtonSoundIncrease)},
    {WindowElementType_Graphic, -88, 141, 63, 18, 1, {.graphic = &gWindowGraphic5688A0}, &WindowSettings_ToggleChannels, -1, static_cast<ElementId>(WindowSettingsElementId::ToggleChannels)},
    {WindowElementType_Graphic, -88, 185, 63, 18, 1, {.graphic = &gWindowGraphic568918}, &WindowSettings_ToggleAudioFlag, -1, static_cast<ElementId>(WindowSettingsElementId::ToggleAudioFlag)},
    {WindowElementType_Graphic, -45, 25, 44, 18, 1, {.graphic = &gWindowGraphic5688B8}, &WindowSettings_ToggleScanlines, -1, static_cast<ElementId>(WindowSettingsElementId::ToggleScanlines)},
    // 五张渲染模式图共用同一槽位，逐帧只显示当前模式那张；槽位居中于「非同步」按钮列并上移到「扫瞄模式」同行。
    {WindowElementType_Graphic, -34, 49, 22, 19, 0, {.graphic = &gWindowGraphic568930}, &WindowSettings_DrawRenderModeButton, -1, static_cast<ElementId>(WindowSettingsElementId::DrawRenderModeButton)},
    {WindowElementType_Graphic, -34, 49, 22, 19, 1, {.graphic = &gWindowGraphic568948}, &WindowSettings_DrawRenderModeButton, -1, static_cast<ElementId>(WindowSettingsElementId::DrawRenderModeButton_24)},
    {WindowElementType_Graphic, -34, 49, 22, 19, 1, {.graphic = &gWindowGraphic568960}, &WindowSettings_DrawRenderModeButton, -1, static_cast<ElementId>(WindowSettingsElementId::DrawRenderModeButton_25)},
    {WindowElementType_Graphic, -34, 49, 22, 19, 1, {.graphic = &gWindowGraphic568978}, &WindowSettings_DrawRenderModeButton, -1, static_cast<ElementId>(WindowSettingsElementId::DrawRenderModeButton_26)},
    {WindowElementType_Graphic, -34, 49, 22, 19, 1, {.graphic = &gWindowGraphic568990}, &WindowSettings_DrawRenderModeButton, -1, static_cast<ElementId>(WindowSettingsElementId::DrawRenderModeButton_27)},
    {WindowElementType_Graphic, -130, 10, 150, 79, 1, {.graphic = &gWindowGraphic5687B0}, &WindowElement_HandleSideArea, -1, static_cast<ElementId>(WindowSettingsElementId::HandleSideArea)},
    {WindowElementType_Graphic, -130, 10, 150, 128, 1, {.graphic = &gWindowGraphic5687C8}, &WindowElement_HandleSideArea, -1, static_cast<ElementId>(WindowSettingsElementId::HandleSideArea_29)},
    {WindowElementType_Graphic, -130, 10, kTallPanelWidth, kTallPanelHeight, 1, {.graphic = &gWindowGraphic5687E0}, &WindowElement_HandleSideArea, -1, static_cast<ElementId>(WindowSettingsElementId::HandleSideArea_30)},
    {WindowElementType_Graphic, -130, 10, kTallPanelWidth, kTallPanelHeight, 1, {.graphic = &gWindowGraphic5687F8}, &WindowElement_HandleSideArea, -1, static_cast<ElementId>(WindowSettingsElementId::HandleSideArea_31)},
    {WindowElementType_EventArea, 209, 7, 18, 78, 1, {.unusedValue = 0}, &WindowElement_HandleSideArea, -1, static_cast<ElementId>(WindowSettingsElementId::HandleSideArea_32)},
    {WindowElementType_Graphic, -66, 76, 63, 18, 0, {.graphic = &gWindowGraphic568918}, &WindowSettings_ToggleMapNames, 21, static_cast<ElementId>(WindowSettingsElementId::TogglePlayerNames)},
    {WindowElementType_Graphic, -66, 102, 63, 18, 0, {.graphic = &gWindowGraphic568918}, &WindowSettings_ToggleMapNames, 21, static_cast<ElementId>(WindowSettingsElementId::ToggleNpcNames)},
    {WindowElementType_Text, -116, 79, 0, 0, 0, {.text = &gLabelPlayerNames}, &WindowElement_NoOp, 21, static_cast<ElementId>(WindowSettingsElementId::LabelPlayerNames)},
    {WindowElementType_Text, -116, 105, 0, 0, 0, {.text = &gLabelNpcNames}, &WindowElement_NoOp, 21, static_cast<ElementId>(WindowSettingsElementId::LabelNpcNames)},
    {WindowElementType_Graphic, -66, 128, 63, 18, 0, {.graphic = &gWindowGraphic568918}, &WindowSettings_ToggleMapNames, 21, static_cast<ElementId>(WindowSettingsElementId::ToggleOtherNames)},
    {WindowElementType_Text, -116, 131, 0, 0, 0, {.text = &gLabelOtherNames}, &WindowElement_NoOp, 21, static_cast<ElementId>(WindowSettingsElementId::LabelOtherNames)},
    {WindowElementType_Text, -116, 157, 0, 0, 0, {.text = &gLabelResolution}, &WindowElement_NoOp, 21, static_cast<ElementId>(WindowSettingsElementId::LabelResolution)},
    {WindowElementType_Graphic, -116, 176, 18, 18, 0, {.graphic = &gWindowGraphicResolutionPrev}, &WindowSettings_StepResolution, 21, static_cast<ElementId>(WindowSettingsElementId::ResolutionPrev)},
    {WindowElementType_Text, -94, 179, 0, 0, 0, {.text = &gLabelResolutionValue}, &WindowElement_NoOp, 21, static_cast<ElementId>(WindowSettingsElementId::LabelResolutionValue)},
    {WindowElementType_Graphic, -12, 176, 18, 18, 0, {.graphic = &gWindowGraphicResolutionNext}, &WindowSettings_StepResolution, 21, static_cast<ElementId>(WindowSettingsElementId::ResolutionNext)},
};

// 原型：窗口24；原全局：0x0054E660。
WindowPrototype gWindowPrototypeSettings {0, 4, 409, 100, 207, 222, 0x80010101u, static_cast<int>(std::size(gWindowElements5689C8)), gWindowElements5689C8, &WindowSettings_Update, &WindowSettings_Draw, &WindowSettings_Release}; // 24: 54E660

// 窗口函数实现。

// 原函数：0x00493A70。
static void WindowSettings_RefreshLogoutPanel(WindowInstance& callbackWindow, const std::int32_t offset)
{
    WindowInstance* const window = WindowRuntime_States(*callbackWindow.ownerSession)[WindowId_Settings].window;
    if (auto* const handleSideAreaElement = window ? window->FindElementById(WindowSettingsElementId::HandleSideArea) : nullptr; handleSideAreaElement) handleSideAreaElement->x = offset + 16;
    auto* elementsWindow = window;
    auto* const handleSideAreaElement2 = elementsWindow ? elementsWindow->FindElementById(WindowSettingsElementId::HandleSideArea) : nullptr;
    if (handleSideAreaElement2) {
        const std::int32_t x = handleSideAreaElement2->x;
        auto* const handleSideAreaElement3 = elementsWindow ? elementsWindow->FindElementById(WindowSettingsElementId::HandleSideArea) : nullptr;
        if (handleSideAreaElement3) {
            auto* const graphic = handleSideAreaElement3->data.graphic;
            const std::int32_t width = 16 - x;
            graphic->width = width;
            auto* const handleSideAreaElement4 = window ? window->FindElementById(WindowSettingsElementId::HandleSideArea) : nullptr;
            if (handleSideAreaElement4) {
                const std::int32_t limit = handleSideAreaElement4->width;
                if (width > limit) {
                    graphic->width = limit;
                }
            }
        }
    }
    const std::int32_t visible = offset <= -146 ? 1 : 0;
    if (auto* const buttonLogoutElement = window ? window->FindElementById(WindowSettingsElementId::ButtonLogout) : nullptr; buttonLogoutElement) buttonLogoutElement->visible = visible;
    if (auto* const buttonServerSelectElement = window ? window->FindElementById(WindowSettingsElementId::ButtonServerSelect) : nullptr; buttonServerSelectElement) buttonServerSelectElement->visible = visible;
}

// 原函数：0x00493AF0。
static void WindowSettings_RefreshInputPanel(WindowInstance& callbackWindow, const std::int32_t offset)
{
    WindowInstance* const window = WindowRuntime_States(*callbackWindow.ownerSession)[WindowId_Settings].window;
    if (auto* const handleSideArea_29Element = window ? window->FindElementById(WindowSettingsElementId::HandleSideArea_29) : nullptr; handleSideArea_29Element) handleSideArea_29Element->x = offset + 16;
    auto* elementsWindow = window;
    auto* const handleSideArea_29Element2 = elementsWindow ? elementsWindow->FindElementById(WindowSettingsElementId::HandleSideArea_29) : nullptr;
    if (handleSideArea_29Element2) {
        const std::int32_t x = handleSideArea_29Element2->x;
        auto* const handleSideArea_29Element3 = elementsWindow ? elementsWindow->FindElementById(WindowSettingsElementId::HandleSideArea_29) : nullptr;
        if (handleSideArea_29Element3) {
            auto* const graphic = handleSideArea_29Element3->data.graphic;
            const std::int32_t width = 16 - x;
            graphic->width = width;
            auto* const handleSideArea_29Element4 = window ? window->FindElementById(WindowSettingsElementId::HandleSideArea_29) : nullptr;
            if (handleSideArea_29Element4) {
                const std::int32_t limit = handleSideArea_29Element4->width;
                if (width > limit) {
                    graphic->width = limit;
                }
            }
        }
    }
    const std::int32_t visible = offset <= -146 ? 1 : 0;
    if (auto* const toggleItemStackingElement = window ? window->FindElementById(WindowSettingsElementId::ToggleItemStacking) : nullptr; toggleItemStackingElement) toggleItemStackingElement->visible = visible;
    if (auto* const toggleCursorElement = window ? window->FindElementById(WindowSettingsElementId::ToggleCursor) : nullptr; toggleCursorElement) toggleCursorElement->visible = visible;
    if (auto* const cycleHotkeyModeElement = window ? window->FindElementById(WindowSettingsElementId::CycleHotkeyMode) : nullptr; cycleHotkeyModeElement) cycleHotkeyModeElement->visible = visible;
}

// 原函数：0x00493B70。
static void WindowSettings_RefreshAudioPanel(WindowInstance& callbackWindow, const std::int32_t offset)
{
    WindowInstance* const window = WindowRuntime_States(*callbackWindow.ownerSession)[WindowId_Settings].window;
    if (auto* const handleSideArea_30Element = window ? window->FindElementById(WindowSettingsElementId::HandleSideArea_30) : nullptr; handleSideArea_30Element) handleSideArea_30Element->x = offset + 16;
    auto* elementsWindow = window;
    auto* const handleSideArea_30Element2 = elementsWindow ? elementsWindow->FindElementById(WindowSettingsElementId::HandleSideArea_30) : nullptr;
    if (handleSideArea_30Element2) {
        const std::int32_t x = handleSideArea_30Element2->x;
        auto* const handleSideArea_30Element3 = elementsWindow ? elementsWindow->FindElementById(WindowSettingsElementId::HandleSideArea_30) : nullptr;
        if (handleSideArea_30Element3) {
            auto* const graphic = handleSideArea_30Element3->data.graphic;
            const std::int32_t width = 16 - x;
            graphic->width = width;
            auto* const handleSideArea_30Element4 = window ? window->FindElementById(WindowSettingsElementId::HandleSideArea_30) : nullptr;
            if (handleSideArea_30Element4) {
                const std::int32_t limit = handleSideArea_30Element4->width;
                if (width > limit) {
                    graphic->width = limit;
                }
            }
        }
    }
    if (offset > -146) {
        for (std::int32_t index = 13; index <= 20; ++index) {
            if (auto* const indexedElement = window ? window->FindElementById(NativeElementKey(index)) : nullptr; indexedElement) indexedElement->visible = 0;
        }
        return;
    }
    if (auto* const element14 = window ? window->FindElementById(WindowSettingsElementId::Element14) : nullptr; element14) element14->visible = 1;
    const std::int32_t musicWidth = WindowNumber_MeasureWidth(gSettingsMusicTextD3041C, 3);
    if (auto* const element142 = window ? window->FindElementById(WindowSettingsElementId::Element14) : nullptr; element142) element142->x = ((37 - musicWidth) >> 1) + offset + 69;
    if (auto* const buttonMusicDecreaseElement = window ? window->FindElementById(WindowSettingsElementId::ButtonMusicDecrease) : nullptr; buttonMusicDecreaseElement) buttonMusicDecreaseElement->visible = 1;
    if (auto* const buttonMusicIncreaseElement = window ? window->FindElementById(WindowSettingsElementId::ButtonMusicIncrease) : nullptr; buttonMusicIncreaseElement) buttonMusicIncreaseElement->visible = 1;
    if (auto* const element17 = window ? window->FindElementById(WindowSettingsElementId::Element17) : nullptr; element17) element17->visible = 1;
    const std::int32_t effectWidth = WindowNumber_MeasureWidth(gSettingsEffectTextD2EA64, 3);
    if (auto* const element172 = window ? window->FindElementById(WindowSettingsElementId::Element17) : nullptr; element172) element172->x = ((37 - effectWidth) >> 1) + offset + 69;
    if (auto* const buttonSoundDecreaseElement = window ? window->FindElementById(WindowSettingsElementId::ButtonSoundDecrease) : nullptr; buttonSoundDecreaseElement) buttonSoundDecreaseElement->visible = 1;
    if (auto* const buttonSoundIncreaseElement = window ? window->FindElementById(WindowSettingsElementId::ButtonSoundIncrease) : nullptr; buttonSoundIncreaseElement) buttonSoundIncreaseElement->visible = 1;
    if (auto* const toggleChannelsElement = window ? window->FindElementById(WindowSettingsElementId::ToggleChannels) : nullptr; toggleChannelsElement) toggleChannelsElement->visible = 1;
    if (auto* const toggleAudioFlagElement = window ? window->FindElementById(WindowSettingsElementId::ToggleAudioFlag) : nullptr; toggleAudioFlagElement) toggleAudioFlagElement->visible = 1;
}

// 原函数：0x00493CB0。
static void WindowSettings_RefreshDisplayPanel(WindowInstance& callbackWindow, const std::int32_t offset)
{
    const bool expanded = offset <= -146;
    if (auto* area = callbackWindow.FindElementById(WindowSettingsElementId::HandleSideArea_31)) {
        area->x = offset + 16;
        if (auto* graphic = area->data.graphic) {
            graphic->width = (std::min)(-offset, area->width);
        }
    }
    for (auto id : {WindowSettingsElementId::ToggleScanlines, WindowSettingsElementId::TogglePlayerNames,
                    WindowSettingsElementId::ToggleNpcNames, WindowSettingsElementId::LabelPlayerNames,
                    WindowSettingsElementId::LabelNpcNames, WindowSettingsElementId::ToggleOtherNames,
                    WindowSettingsElementId::LabelOtherNames, WindowSettingsElementId::LabelResolution,
                    WindowSettingsElementId::LabelResolutionValue, WindowSettingsElementId::ResolutionPrev,
                    WindowSettingsElementId::ResolutionNext}) {
        if (auto* element = callbackWindow.FindElementById(id)) element->visible = expanded;
    }
    const auto mode = std::bit_cast<std::int8_t>(platform::gSupportedRenderMode);
    for (int i = 0; i < 5; ++i) {
        if (auto* element = callbackWindow.FindElementById(NativeElementKey(22 + i))) {
            element->visible = expanded && i == mode;
        }
    }
}

// 切换页签和初始化共用；右侧固定事件区始终保留。
static void WindowSettings_HideSidePanels(WindowInstance& window)
{
    for (const auto& prototype : gWindowElements5689C8) {
        const auto id = static_cast<WindowSettingsElementId>(prototype.elementId);
        if (id >= WindowSettingsElementId::ButtonLogout && id != WindowSettingsElementId::HandleSideArea_32) {
            if (auto* element = window.FindElementById(id)) element->visible = 0;
        }
    }
}

// 原函数：0x00493D60。
static std::int32_t WindowSettings_Update(WindowInstance& callbackWindow, const std::int32_t value)
{
    auto& settingsPanel = callbackWindow.ownerSession->UiFrame().native.settingsPanel;
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    if (value == -1) {
        WindowSettings_HideSidePanels(*currentWindow);
        settingsPanel.panel = -1;
        settingsPanel.offset = 0;
    }
    return 1;
}

// 原函数：0x00493DB0。
// 关联原入口：0x00493DF9（共享尾已并入本函数正文）。
static std::int32_t WindowSettings_Draw(WindowInstance& callbackWindow, const std::int32_t)
{
    auto& settingsPanel = callbackWindow.ownerSession->UiFrame().native.settingsPanel;
    const std::int8_t panel = settingsPanel.panel;
    if (panel >= 0) {
        std::int32_t offset = settingsPanel.offset;
        if (offset > -146) {
            const std::int32_t step = settingsPanel.step;
            offset -= step;
            settingsPanel.offset = offset;
            settingsPanel.step = step - 1;
            if (offset < -146) {
                offset = -146;
                settingsPanel.offset = offset;
            }
            kSettingsPanelCallbacks57DF38[panel](callbackWindow, offset);
        }
    }
    if (panel == 3) {
        for (const auto& [id, setting] : kMapNameButtons) {
            auto* button = callbackWindow.FindElementById(id);
            if (!button || !button->visible || !button->data.graphic) continue;
            const bool enabled = *setting;
            const bool hovered = button->mouseState == WindowMouseState_Hover;
            button->data.graphic->imageNo = enabled ? (hovered ? SwitchOnHover : SwitchOn)
                                                    : (hovered ? SwitchOffHover : SwitchOff);
        }
    }
    WindowRuntime_DrawCurrent(callbackWindow);
    // 外部 PNG 覆盖侧栏底图：exe 内置一份（首次运行自动释放到 images\），
    // 手工替换同路径文件即可覆盖，不必再改 2GB 的 Graphic_66.bin。
    EnsureEmbeddedPanelArt();
    const wchar_t* const panelOverlay = panel == 2 ? L"images\\panel_music.png"
        : panel == 3 ? L"images\\panel_drawing.png" : nullptr;
    bool overlayActive = false;
    if (panelOverlay != nullptr && GetFileAttributesW(panelOverlay) != INVALID_FILE_ATTRIBUTES) {
        auto* const artElement = callbackWindow.FindElementById(panel == 2
            ? WindowSettingsElementId::HandleSideArea_30
            : WindowSettingsElementId::HandleSideArea_31);
        if (artElement != nullptr && artElement->visible == 1 && artElement->data.graphic != nullptr) {
            const std::int32_t panelX = callbackWindow.x + artElement->x;
            const std::int32_t panelY = callbackWindow.y + artElement->y;
            if (render::DrawPngImage(panelOverlay, nullptr, panelX, panelY,
                    kTallPanelWidth, kTallPanelHeight, 0xFFFFFFFFu, 0xDE) >= 0) {
                // 原生底图让位，否则会盖住外部 PNG。
                artElement->data.graphic->imageNo = 0;
                overlayActive = true;
            }
        }
    }
    // 绘图设定侧栏：H 盘这套画集的 243960 只画到「扫瞄模式」下面一点，
    // 下面三行名称与分辨率直接压在游戏画面上。参考图整块是米色底板，
    // 故先按底图同色 (#D9CFAD) 补一块内衬，让整栏 150x203 连成一体。
    if (panel == 3) {
        static constexpr wchar_t kResolutionTexts[3][9] {L"640x480", L"800x600", L"960x720"};
        const std::int32_t resolutionIndex = cg::platform::CurrentGameResolutionIndex();
        const wchar_t* const resolutionText = kResolutionTexts[resolutionIndex < 0 ? 1 : resolutionIndex];
        gLabelResolutionValue.text = resolutionText;
        // 箭头跨度：左箭头贴名称列左边缘，右箭头右边缘与「其他名称」那行的开关右边缘对齐；
        // 分辨率标题与数值都按这两个箭头的中线居中，所以换行距也不用改这里。
        const std::int32_t panelLeft = settingsPanel.offset + 16;
        const std::int32_t prevX = panelLeft + 14;
        std::int32_t nextX = panelLeft + kTallPanelWidth - 14 - 18;
        if (const auto* const otherToggle = callbackWindow.FindElementById(WindowSettingsElementId::ToggleOtherNames)) {
            nextX = otherToggle->x + otherToggle->width - 18;
        }
        const std::int32_t arrowsCenter = (prevX + nextX + 18) / 2;
        if (auto* const titleElement = callbackWindow.FindElementById(WindowSettingsElementId::LabelResolution)) {
            const std::int32_t titleWidth = render::MeasureColoredText(L"分辨率",
                std::bit_cast<std::int8_t>(gLabelResolution.style.font));
            titleElement->x = static_cast<std::int32_t>(arrowsCenter - titleWidth / 2);
        }
        if (auto* const prevElement = callbackWindow.FindElementById(WindowSettingsElementId::ResolutionPrev)) {
            prevElement->x = prevX;
        }
        if (auto* const nextElement = callbackWindow.FindElementById(WindowSettingsElementId::ResolutionNext)) {
            nextElement->x = nextX;
        }
        // 实例元素是创建时从原型拷下来的，改原型对已打开的窗口无效，必须改实例自己那份。
        if (auto* const valueElement = callbackWindow.FindElementById(WindowSettingsElementId::LabelResolutionValue)) {
            if (valueElement->data.text != nullptr) {
                valueElement->data.text->text = resolutionText;
            }
            const std::int32_t valueWidth = render::MeasureColoredText(resolutionText,
                std::bit_cast<std::int8_t>(gLabelResolutionValue.style.font));
            valueElement->x = static_cast<std::int32_t>(arrowsCenter - valueWidth / 2);
        }
        // 243960 只画到「扫瞄模式」下面一点，下面三行名称与分辨率会压在游戏画面上，
        // 所以按底图同色 (#D9CFAD) 补一块 138x191 的内衬把整栏连成一体。
        const std::int32_t left = settingsPanel.offset + 16;
        if (!overlayActive && left < -8) {
            render::DrawRectangle(static_cast<std::int16_t>(callbackWindow.x + left + 6),
                                  static_cast<std::int16_t>(callbackWindow.y + 10 + 6),
                                  static_cast<std::int16_t>(kTallPanelWidth - 12),
                                  static_cast<std::int16_t>(kTallPanelHeight - 12),
                                  0xDF, 0xFFD9CFADu);
        }
        // 「其他名称」行下面补一条点线，样式照抄底图里「扫瞄模式」下方那条：1px 点、间隔 2px。
        for (std::int32_t dotX = settingsPanel.offset + 27; dotX <= settingsPanel.offset + 137; dotX += 2) {
            render::DrawRectangle(static_cast<std::int16_t>(callbackWindow.x + dotX),
                                  static_cast<std::int16_t>(callbackWindow.y + 148),
                                  1, 1, 0xE0, 0xFFFFFFFFu);
        }
    }
    return 1;
}

// 原函数：0x00493E10。
static void WindowSettings_Release(WindowInstance& releasedWindow)
{
    login::detail::CaptureAudioPreferences_520470(*releasedWindow.ownerSession);
    static_cast<void>(login::detail::CaptureClientPreferenceBytes_520590(*releasedWindow.ownerSession));
    const std::int32_t selected = releasedWindow.ownerSession->Connection().LoginRequests().selectedCharacterIndex;
    static_cast<void>(login::detail::CaptureCharacterDisplaySettings_520510(*releasedWindow.ownerSession, selected));
    static_cast<void>(login::detail::CapturePresetChatTexts_520640(*releasedWindow.ownerSession));
    static_cast<void>(login::detail::CaptureContactSortMode_5206F0(*releasedWindow.ownerSession));
    static_cast<void>(login::detail::SaveCurrentLoginRecord_520200(*releasedWindow.ownerSession));
    static_cast<void>(audio::PlaySe_52C450(*releasedWindow.ownerSession, 57, 320));
}

// 原函数：0x00493EE0。
static std::int32_t WindowSettings_ButtonLogoutPanel(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    auto& settingsPanel = callbackWindow.ownerSession->UiFrame().native.settingsPanel;
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    auto* const graphicElement = currentWindow->FindElementById(elementId);
    auto* const graphic = graphicElement ? graphicElement->data.graphic : nullptr;
    std::int32_t consumed = 0;
    if (graphic) graphic->imageNo = 0x3B8BE;
    if ((state & MouseFlag_Hover) != 0) {
        if (graphic) graphic->imageNo = 0x3B8C0;
        uiFrame.hoverText = L"登出伺服器。" /* 原常量参考：0x00586DE8。 */;
    }
    if ((state & MouseFlag_LDownEvent) != 0) {
        auto* const handleSideAreaElement = currentWindow->FindElementById(WindowSettingsElementId::HandleSideArea);
        if (handleSideAreaElement) {
            const std::int32_t visible = handleSideAreaElement->visible;
            WindowSettings_HideSidePanels(*currentWindow);
            settingsPanel.panel = -1;
            settingsPanel.offset = 0;
            if (visible == 0) {
                settingsPanel.panel = 0;
                settingsPanel.step = 17;
                if (auto* const buttonLogoutElement = currentWindow->FindElementById(WindowSettingsElementId::ButtonLogout); buttonLogoutElement) buttonLogoutElement->visible = 1;
                if (auto* const buttonServerSelectElement = currentWindow->FindElementById(WindowSettingsElementId::ButtonServerSelect); buttonServerSelectElement) buttonServerSelectElement->visible = 1;
                if (auto* const handleSideAreaElement2 = currentWindow->FindElementById(WindowSettingsElementId::HandleSideArea); handleSideAreaElement2) handleSideAreaElement2->visible = 1;
            }
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 51, 320));
            consumed = 1;
        }
    }
    auto* const handleSideAreaElement = currentWindow->FindElementById(WindowSettingsElementId::HandleSideArea);
    if (handleSideAreaElement) {
        if (handleSideAreaElement->visible != 0) {
            if (graphic) graphic->imageNo = 0x3B8BF;
        }
    }
    return consumed;
}

// 原函数：0x00494000。
static std::int32_t WindowSettings_ButtonInputPanel(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    auto& settingsPanel = callbackWindow.ownerSession->UiFrame().native.settingsPanel;
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    auto* const graphicElement = currentWindow->FindElementById(elementId);
    auto* graphic = graphicElement ? graphicElement->data.graphic : nullptr;
    std::int32_t consumed = 0;
    if (graphic) graphic->imageNo = 0x3B8C1;
    if ((state & MouseFlag_Hover) != 0) {
        if (graphic) graphic->imageNo = 0x3B8C3;
        uiFrame.hoverText = L"设定滑鼠与键盘的操作方式。" /* 原常量参考：0x00586DF8。 */;
    }
    if ((state & MouseFlag_LDownEvent) != 0) {
        auto* const handleSideArea_29Element = currentWindow->FindElementById(WindowSettingsElementId::HandleSideArea_29);
        if (handleSideArea_29Element) {
            const std::int32_t visible = handleSideArea_29Element->visible;
            WindowSettings_HideSidePanels(*currentWindow);
            settingsPanel.panel = -1;
            settingsPanel.offset = 0;
            if (visible == 0) {
                settingsPanel.panel = 1;
                settingsPanel.step = 17;
                if (auto* const toggleItemStackingElement = currentWindow->FindElementById(WindowSettingsElementId::ToggleItemStacking); toggleItemStackingElement) toggleItemStackingElement->visible = 1;
                if (auto* const toggleCursorElement = currentWindow->FindElementById(WindowSettingsElementId::ToggleCursor); toggleCursorElement) toggleCursorElement->visible = 1;
                if (auto* const cycleHotkeyModeElement = currentWindow->FindElementById(WindowSettingsElementId::CycleHotkeyMode); cycleHotkeyModeElement) cycleHotkeyModeElement->visible = 1;
                if (auto* const handleSideArea_29Element2 = currentWindow->FindElementById(WindowSettingsElementId::HandleSideArea_29); handleSideArea_29Element2) handleSideArea_29Element2->visible = 1;
                auto* const toggleItemStackingElement2 = currentWindow->FindElementById(WindowSettingsElementId::ToggleItemStacking);
                if (toggleItemStackingElement2) {
                    auto* const inputGraphic = toggleItemStackingElement2->data.graphic;
                    inputGraphic->imageNo = 0x3B8DE;
                    if (platform::gInvertItemSplitModifier_D67AE8 != 0) {
                        inputGraphic->imageNo = 0x3B8DB;
                    }
                }
                // 原494121改写EBP；末尾选中图也写这个借用载荷。
                auto* const toggleCursorElement2 = currentWindow->FindElementById(WindowSettingsElementId::ToggleCursor);
                graphic = toggleCursorElement2 ? toggleCursorElement2->data.graphic : nullptr;
                if (graphic) graphic->imageNo = 0x3B8E4;
                if (platform::gNativeCursorEnabled_D67AE4 != 0) {
                    if (graphic) graphic->imageNo = 0x3B8E1;
                }
            }
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 51, 320));
            consumed = 1;
        }
    }
    auto* const handleSideArea_29Element = currentWindow->FindElementById(WindowSettingsElementId::HandleSideArea_29);
    if (handleSideArea_29Element) {
        if (handleSideArea_29Element->visible != 0) {
            if (graphic) graphic->imageNo = 0x3B8C2;
        }
    }
    return consumed;
}

// 原函数：0x00494180。
static std::int32_t WindowSettings_ButtonAudioPanel(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    auto& settingsPanel = callbackWindow.ownerSession->UiFrame().native.settingsPanel;
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    auto* const graphicElement = currentWindow->FindElementById(elementId);
    auto* const graphic = graphicElement ? graphicElement->data.graphic : nullptr;
    std::int32_t consumed = 0;
    if (graphic) graphic->imageNo = 0x3B8C4;
    if ((state & MouseFlag_Hover) != 0) {
        if (graphic) graphic->imageNo = 0x3B8C6;
        uiFrame.hoverText = L"设定音乐音效。" /* 原常量参考：0x00586E14。 */;
    }
    if ((state & MouseFlag_LDownEvent) != 0) {
        auto* const handleSideArea_30Element = currentWindow->FindElementById(WindowSettingsElementId::HandleSideArea_30);
        if (handleSideArea_30Element) {
            const std::int32_t visible = handleSideArea_30Element->visible;
            WindowSettings_HideSidePanels(*currentWindow);
            settingsPanel.panel = -1;
            settingsPanel.offset = 0;
            if (visible == 0) {
                settingsPanel.panel = 2;
                settingsPanel.step = 17;
                if (auto* const toggleChannelsElement = currentWindow->FindElementById(WindowSettingsElementId::ToggleChannels); toggleChannelsElement) toggleChannelsElement->visible = 1;
                if (auto* const element14 = currentWindow->FindElementById(WindowSettingsElementId::Element14); element14) element14->visible = 1;
                if (auto* const buttonMusicDecreaseElement = currentWindow->FindElementById(WindowSettingsElementId::ButtonMusicDecrease); buttonMusicDecreaseElement) buttonMusicDecreaseElement->visible = 1;
                if (auto* const buttonMusicIncreaseElement = currentWindow->FindElementById(WindowSettingsElementId::ButtonMusicIncrease); buttonMusicIncreaseElement) buttonMusicIncreaseElement->visible = 1;
                if (auto* const element17 = currentWindow->FindElementById(WindowSettingsElementId::Element17); element17) element17->visible = 1;
                if (auto* const buttonSoundDecreaseElement = currentWindow->FindElementById(WindowSettingsElementId::ButtonSoundDecrease); buttonSoundDecreaseElement) buttonSoundDecreaseElement->visible = 1;
                if (auto* const buttonSoundIncreaseElement = currentWindow->FindElementById(WindowSettingsElementId::ButtonSoundIncrease); buttonSoundIncreaseElement) buttonSoundIncreaseElement->visible = 1;
                if (auto* const handleSideArea_30Element2 = currentWindow->FindElementById(WindowSettingsElementId::HandleSideArea_30); handleSideArea_30Element2) handleSideArea_30Element2->visible = 1;
                cg::text::FormatTo(gSettingsMusicTextD3041C, L"{}", platform::gMusicVolume);
                const std::int32_t musicWidth = WindowNumber_MeasureWidth(gSettingsMusicTextD3041C, 3);
                auto* const element142 = currentWindow->FindElementById(WindowSettingsElementId::Element14);
                if (element142) {
                    element142->x =
                        ((37 - musicWidth) >> 1) + settingsPanel.offset + 69;
                }
                cg::text::FormatTo(gSettingsEffectTextD2EA64, L"{}", platform::gEffectVolume);
                const std::int32_t effectWidth = WindowNumber_MeasureWidth(gSettingsEffectTextD2EA64, 3);
                auto* const element172 = currentWindow->FindElementById(WindowSettingsElementId::Element17);
                if (element172) {
                    element172->x =
                        ((37 - effectWidth) >> 1) + settingsPanel.offset + 69;
                }
            }
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 51, 320));
            consumed = 1;
        }
    }
    auto* const handleSideArea_30Element = currentWindow->FindElementById(WindowSettingsElementId::HandleSideArea_30);
    if (handleSideArea_30Element) {
        if (handleSideArea_30Element->visible != 0) {
            if (graphic) graphic->imageNo = 0x3B8C5;
        }
    }
    return consumed;
}

// 原函数：0x00494370。
static std::int32_t WindowSettings_ButtonDisplayPanel(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    auto& settingsPanel = callbackWindow.ownerSession->UiFrame().native.settingsPanel;
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    auto* const graphicElement = currentWindow->FindElementById(elementId);
    auto* graphic = graphicElement ? graphicElement->data.graphic : nullptr;
    std::int32_t consumed = 0;
    if (graphic) graphic->imageNo = 0x3B8C7;
    if ((state & MouseFlag_Hover) != 0) {
        if (graphic) graphic->imageNo = 0x3B8C9;
        uiFrame.hoverText = L"扫描线同期设定" /* 原常量参考：0x00586E24。 */;
    }
    if ((state & MouseFlag_LDownEvent) != 0) {
        auto* const handleSideArea_31Element = currentWindow->FindElementById(WindowSettingsElementId::HandleSideArea_31);
        if (handleSideArea_31Element) {
            const std::int32_t visible = handleSideArea_31Element->visible;
            WindowSettings_HideSidePanels(*currentWindow);
            settingsPanel.panel = -1;
            settingsPanel.offset = 0;
            if (visible == 0) {
                settingsPanel.panel = 3;
                settingsPanel.step = 17;
                auto* const scanlines = currentWindow->FindElementById(WindowSettingsElementId::ToggleScanlines);
                if (scanlines) scanlines->visible = 1;
                handleSideArea_31Element->visible = 1;
                // 原49444C改写EBP，后续选中图仍写元素21。
                graphic = scanlines ? scanlines->data.graphic : nullptr;
                if (graphic) graphic->imageNo = platform::gScanlineSyncMode ? 0x3B8FC : 0x3B8F9;
            }
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 51, 320));
            consumed = 1;
        }
    }
    auto* const handleSideArea_31Element = currentWindow->FindElementById(WindowSettingsElementId::HandleSideArea_31);
    if (handleSideArea_31Element) {
        if (handleSideArea_31Element->visible != 0) {
            if (graphic) graphic->imageNo = 0x3B8C8;
        }
    }
    return consumed;
}

// 分辨率左右箭头：按 640x480 → 800x600 → 960x720 循环，实际切换在 platform 主循环执行。
static std::int32_t WindowSettings_StepResolution(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    if ((state & MouseFlag_Hover) != 0) {
        callbackWindow.ownerSession->UiFrame().hoverText = L"切换游戏分辨率。";
    }
    if ((state & MouseFlag_LDownEvent) != 0) {
        static constexpr std::int32_t kResolutions[3][2] {{640, 480}, {800, 600}, {960, 720}};
        const std::int32_t current = cg::platform::CurrentGameResolutionIndex();
        const std::int32_t base = current < 0 ? 0 : current;
        const std::int32_t forward = elementId == static_cast<ElementId>(WindowSettingsElementId::ResolutionNext) ? 1 : 0;
        const std::int32_t next = forward != 0 ? (base + 1) % 3 : (base + 2) % 3;
        cg::platform::RequestGameResolution(kResolutions[next][0], kResolutions[next][1]);
        static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 51, 320));
        return 1;
    }
    return 0;
}

// 原函数：0x00493E50。
static std::int32_t WindowSettings_ButtonClose(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    WindowInstance* const window = currentWindow;
    auto* const graphicElement = window->FindElementById(elementId);
    if (graphicElement) {
        auto* const graphic = graphicElement->data.graphic;
        std::int32_t consumed = 0;
        if ((state & MouseFlag_Hover) != 0) {
            uiFrame.hoverText = kSettingsClose55331C;
        }
        if ((state & MouseFlag_LDownEvent) != 0) {
            window->state |= 0x8000u;
            consumed = 1;
        }
        graphic->imageNo = 0x3B538;
        if ((state & MouseFlag_Hover) != 0) {
            graphic->imageNo = 0x3B53A;
        }
        if ((state & MouseFlag_LHoldPhysical) != 0) {
            graphic->imageNo = 0x3B539;
        }
        return consumed;
    }
    return 0;
}

// 原函数：0x004944A0。
static std::int32_t WindowSettings_ButtonHotkeys(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    auto* const graphicElement = currentWindow->FindElementById(elementId);
    if (graphicElement) {
        auto* const graphic = graphicElement->data.graphic;
        std::int32_t consumed = 0;
        graphic->imageNo = 0x3B8CA;
        if ((state & MouseFlag_Hover) != 0) {
            graphic->imageNo = 0x3B8CC;
            uiFrame.hoverText = L"开启热键一览表。" /* 原常量参考：0x00586E34。 */;
        }
        if ((state & MouseFlag_LDownEvent) != 0) {
            WindowInstance* const hotkeys = WindowRuntime_States(*callbackWindow.ownerSession)[WindowId_Hotkeys].window;
            if (hotkeys != nullptr) {
                hotkeys->state |= 0x8000u;
                static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 57, 320));
            } else {
                static_cast<void>(WindowRuntime_CreateAnimation(*callbackWindow.ownerSession, WindowId_Hotkeys, 1, 0, nullptr));
            }
            consumed = 1;
        }
        if (WindowRuntime_States(*callbackWindow.ownerSession)[WindowId_Hotkeys].window != nullptr) {
            graphic->imageNo = 0x3B8CB;
        }
        return consumed;
    }
    return 0;
}

// 原函数：0x00494550。
static std::int32_t WindowSettings_ButtonLogout(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    WindowInstance* window = currentWindow;
    auto* const graphicElement = window->FindElementById(elementId);
    if (graphicElement) {
        auto* const graphic = graphicElement->data.graphic;
        std::int32_t consumed = 0;
        if ((state & MouseFlag_Hover) != 0) {
            uiFrame.hoverText = L"登出并回到城内登入点。" /* 原常量参考：0x00586E48。 */;
            window = currentWindow;
        }
        if ((state & MouseFlag_LDownEvent) != 0) {
            window->state |= 0x2000u;
            static_cast<void>(callbackWindow.ownerSession->Connection().RequestLogoutToTown());
            if (callbackWindow.ownerSession->WorldScene().sceneType == 10) {
                callbackWindow.ownerSession->WorldScene().sceneState = 7;
            }
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 60, 320));
            consumed = 1;
            callbackWindow.ownerSession->WorldScene().logoutToTownPending = 1;
        }
        graphic->imageNo = 0x3B8D1;
        if ((state & MouseFlag_Hover) != 0) {
            graphic->imageNo = 0x3B8D3;
        }
        if ((state & MouseFlag_LHoldPhysical) != 0) {
            graphic->imageNo = 0x3B8D2;
        }
        return consumed;
    }
    return 0;
}

// 原函数：0x00494620。
static std::int32_t WindowSettings_ButtonServerSelect(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    WindowInstance* window = currentWindow;
    auto* const graphicElement = window->FindElementById(elementId);
    if (graphicElement) {
        auto* const graphic = graphicElement->data.graphic;
        std::int32_t consumed = 0;
        if ((state & MouseFlag_Hover) != 0) {
            graphic->imageNo = 0x3B8D6;
            uiFrame.hoverText = L"登出后回到伺服器选择画面。" /* 原常量参考：0x00586E60。 */;
            window = currentWindow;
        }
        if ((state & MouseFlag_LDownEvent) != 0) {
            window->state |= 0x2000u;
            if (callbackWindow.ownerSession->WorldScene().sceneType == 10) {
                callbackWindow.ownerSession->WorldScene().sceneState = 9;
            } else {
                callbackWindow.ownerSession->WorldScene().map.crypt->sceneTransitionValue = std::int32_t{0};
                static_cast<void>(world::SetPendingSceneType(*callbackWindow.ownerSession, 7));
            }
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 60, 320));
            consumed = 1;
        }
        graphic->imageNo = 0x3B8D4;
        if ((state & MouseFlag_Hover) != 0) {
            graphic->imageNo = 0x3B8D6;
        }
        if ((state & MouseFlag_LHoldPhysical) != 0) {
            graphic->imageNo = 0x3B8D5;
        }
        return consumed;
    }
    return 0;
}

// 原函数：0x00494720。
static std::int32_t WindowSettings_ToggleItemStacking(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    WindowInstance* const window = currentWindow;
    auto* const graphicElement = window->FindElementById(elementId);
    if (graphicElement) {
        auto* const graphic = graphicElement->data.graphic;
        std::int32_t consumed = 0;
        if ((state & MouseFlag_Hover) != 0) {
            uiFrame.hoverText = L"变更物品堆叠视窗的开启方式。" /* 原常量参考：0x00586E7C。 */;
        }
        if ((state & MouseFlag_LDownEvent) != 0) {
            window->state |= 0x2000u;
            platform::gInvertItemSplitModifier_D67AE8 = (platform::gInvertItemSplitModifier_D67AE8 - 1u) & 1u;
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 51, 320));
            consumed = 1;
        }
        if (platform::gInvertItemSplitModifier_D67AE8 != 0) {
            graphic->imageNo = 0x3B8DB;
            if ((state & MouseFlag_Hover) != 0) {
                graphic->imageNo = 0x3B8DD;
            }
        } else {
            graphic->imageNo = 0x3B8DE;
            if ((state & MouseFlag_Hover) != 0) {
                graphic->imageNo = 0x3B8E0;
            }
        }
        return consumed;
    }
    return 0;
}

// 原函数：0x004947F0。
static std::int32_t WindowSettings_ToggleCursor(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    WindowInstance* const window = currentWindow;
    auto* const graphicElement = window->FindElementById(elementId);
    if (graphicElement) {
        auto* const graphic = graphicElement->data.graphic;
        std::int32_t consumed = 0;
        if ((state & MouseFlag_Hover) != 0) {
            uiFrame.hoverText = L"变更滑鼠游标种类。" /* 原常量参考：0x00586E9C。 */;
        }
        if ((state & MouseFlag_LDownEvent) != 0) {
            window->state |= 0x2000u;
            platform::gNativeCursorEnabled_D67AE4 = platform::gNativeCursorEnabled_D67AE4 == 0 ? 1u : 0u;
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 51, 320));
            consumed = 1;
        }
        if (platform::gNativeCursorEnabled_D67AE4 != 0) {
            graphic->imageNo = 0x3B8E1;
            if ((state & MouseFlag_Hover) != 0) {
                graphic->imageNo = 0x3B8E3;
            }
            const std::int32_t y = (callbackWindow.ownerSession->UiFrame().mouse.state->mouseY + 16);
            const std::int32_t x = (callbackWindow.ownerSession->UiFrame().mouse.state->mouseX + 16);
            static_cast<void>(cg::render::DrawGraphic(x, y, 231, 22000, 0, nullptr));
        } else {
            graphic->imageNo = 0x3B8E4;
            if ((state & MouseFlag_Hover) != 0) {
                graphic->imageNo = 0x3B8E6;
            }
        }
        return consumed;
    }
    return 0;
}

// 原函数：0x004948F0。
static std::int32_t WindowSettings_CycleHotkeyMode(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    WindowInstance* const window = currentWindow;
    auto* const graphicElement = window->FindElementById(elementId);
    if (graphicElement) {
        auto* const graphic = graphicElement->data.graphic;
        std::int32_t consumed = 0;
        if ((state & MouseFlag_Hover) != 0) {
            uiFrame.hoverText = L"变更快速键的型态。" /* 原常量参考：0x00586EB0。 */;
        }
        if ((state & MouseFlag_LDownEvent) != 0) {
            window->state |= 0x2000u;
            const std::int32_t mode = WindowRuntime_Settings(*callbackWindow.ownerSession).hotkeyLayoutMode + 1;
            WindowRuntime_Settings(*callbackWindow.ownerSession).hotkeyLayoutMode = mode;
            if (mode == 2) {
                WindowRuntime_Settings(*callbackWindow.ownerSession).hotkeyLayoutMode = 0;
            }
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 51, 320));
            consumed = 1;
        }
        graphic->imageNo = kSettingsKeyImages54F460[3 * WindowRuntime_Settings(*callbackWindow.ownerSession).hotkeyLayoutMode];
        if ((state & MouseFlag_Hover) != 0) {
            graphic->imageNo = kSettingsKeyImages54F460[3 * WindowRuntime_Settings(*callbackWindow.ownerSession).hotkeyLayoutMode + 2];
        }
        return consumed;
    }
    return 0;
}

// 原函数：0x004949C0。
static std::int32_t WindowSettings_ButtonMusicDecrease(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    auto& settingsPanel = callbackWindow.ownerSession->UiFrame().native.settingsPanel;
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    WindowInstance* const window = currentWindow;
    auto* const graphicElement = window->FindElementById(elementId);
    auto* const graphic = graphicElement ? graphicElement->data.graphic : nullptr;
    std::int32_t consumed = 0;
    if ((state & MouseFlag_Hover) != 0) {
        const wchar_t* const hint = platform::gMusicVolume <= 0
            ? L"无法再降低背景音乐的音量。" /* 原常量参考：0x00586EC4。 */ : L"降低背景音乐的音量。" /* 原常量参考：0x00586EE0。 */;
        uiFrame.hoverText = hint;
    }
    if ((state & MouseFlag_LRepeatDown) != 0) {
        window->state |= 0x2000u;
        const std::int32_t volume = platform::gMusicVolume;
        if (volume <= 0) {
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 55, 320));
        } else {
            platform::gMusicVolume = volume - 1;
            static_cast<void>(audio::ApplyBgmVolume_52C3D0(*callbackWindow.ownerSession));
            cg::text::FormatTo(gSettingsMusicTextD3041C, L"{}", platform::gMusicVolume);
            const std::int32_t width = WindowNumber_MeasureWidth(gSettingsMusicTextD3041C, 3);
            const std::int32_t x = ((37 - width) >> 1) + settingsPanel.offset + 69;
            if (auto* const element14 = currentWindow->FindElementById(WindowSettingsElementId::Element14); element14) element14->x = x;
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 51, 320));
        }
        consumed = 1;
    }
    if (graphic) graphic->imageNo = 0x3B556;
    if ((state & MouseFlag_Hover) != 0) {
        if (graphic) graphic->imageNo = 0x3B558;
    }
    if ((state & MouseFlag_LHoldPhysical) != 0) {
        if (graphic) graphic->imageNo = 0x3B557;
    }
    return consumed;
}

// 原函数：0x00494AE0。
static std::int32_t WindowSettings_ButtonMusicIncrease(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    auto& settingsPanel = callbackWindow.ownerSession->UiFrame().native.settingsPanel;
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    WindowInstance* const window = currentWindow;
    auto* const graphicElement = window->FindElementById(elementId);
    auto* const graphic = graphicElement ? graphicElement->data.graphic : nullptr;
    std::int32_t consumed = 0;
    if ((state & MouseFlag_Hover) != 0) {
        const wchar_t* const hint = platform::gMusicVolume >= 15
            ? L"无法再提高背景音乐的音量。" /* 原常量参考：0x00586EF8。 */ : L"提高背景音乐的音量。" /* 原常量参考：0x00586F14。 */;
        uiFrame.hoverText = hint;
    }
    if ((state & MouseFlag_LRepeatDown) != 0) {
        window->state |= 0x2000u;
        const std::int32_t volume = platform::gMusicVolume;
        if (volume >= 15) {
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 55, 320));
        } else {
            platform::gMusicVolume = volume + 1;
            static_cast<void>(audio::ApplyBgmVolume_52C3D0(*callbackWindow.ownerSession));
            cg::text::FormatTo(gSettingsMusicTextD3041C, L"{}", platform::gMusicVolume);
            const std::int32_t width = WindowNumber_MeasureWidth(gSettingsMusicTextD3041C, 3);
            const std::int32_t x = ((37 - width) >> 1) + settingsPanel.offset + 69;
            if (auto* const element14 = currentWindow->FindElementById(WindowSettingsElementId::Element14); element14) element14->x = x;
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 51, 320));
        }
        consumed = 1;
    }
    if (graphic) graphic->imageNo = 0x3B559;
    if ((state & MouseFlag_Hover) != 0) {
        if (graphic) graphic->imageNo = 0x3B55B;
    }
    if ((state & MouseFlag_LHoldPhysical) != 0) {
        if (graphic) graphic->imageNo = 0x3B55A;
    }
    return consumed;
}

// 原函数：0x00494C10。
static std::int32_t WindowSettings_ButtonSoundDecrease(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    auto& settingsPanel = callbackWindow.ownerSession->UiFrame().native.settingsPanel;
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    WindowInstance* const window = currentWindow;
    auto* const graphicElement = window->FindElementById(elementId);
    auto* const graphic = graphicElement ? graphicElement->data.graphic : nullptr;
    std::int32_t consumed = 0;
    if ((state & MouseFlag_Hover) != 0) {
        const wchar_t* const hint = platform::gEffectVolume <= 0
            ? L"无法再降低效果音量。" /* 原常量参考：0x00586F2C。 */ : L"降低效果音量。" /* 原常量参考：0x00586F44。 */;
        uiFrame.hoverText = hint;
    }
    if ((state & MouseFlag_LRepeatDown) != 0) {
        window->state |= 0x2000u;
        const std::int32_t volume = platform::gEffectVolume;
        if (volume <= 0) {
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 55, 320));
        } else {
            platform::gEffectVolume = volume - 1;
            static_cast<void>(audio::ApplyBgmVolume_52C3D0(*callbackWindow.ownerSession));
            cg::text::FormatTo(gSettingsEffectTextD2EA64, L"{}", platform::gEffectVolume);
            const std::int32_t width = WindowNumber_MeasureWidth(gSettingsEffectTextD2EA64, 3);
            const std::int32_t x = ((37 - width) >> 1) + settingsPanel.offset + 69;
            if (auto* const element17 = currentWindow->FindElementById(WindowSettingsElementId::Element17); element17) element17->x = x;
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 51, 320));
        }
        consumed = 1;
    }
    if (graphic) graphic->imageNo = 0x3B556;
    if ((state & MouseFlag_Hover) != 0) {
        if (graphic) graphic->imageNo = 0x3B558;
    }
    if ((state & MouseFlag_LHoldPhysical) != 0) {
        if (graphic) graphic->imageNo = 0x3B557;
    }
    return consumed;
}

// 原函数：0x00494D30。
static std::int32_t WindowSettings_ButtonSoundIncrease(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    auto& settingsPanel = callbackWindow.ownerSession->UiFrame().native.settingsPanel;
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    WindowInstance* const window = currentWindow;
    auto* const graphicElement = window->FindElementById(elementId);
    auto* const graphic = graphicElement ? graphicElement->data.graphic : nullptr;
    std::int32_t consumed = 0;
    if ((state & MouseFlag_Hover) != 0) {
        const wchar_t* const hint = platform::gEffectVolume >= 15
            ? L"无法再提高效果音量。" /* 原常量参考：0x00586F54。 */ : L"提高效果音量。" /* 原常量参考：0x00586F6C。 */;
        uiFrame.hoverText = hint;
    }
    if ((state & MouseFlag_LRepeatDown) != 0) {
        window->state |= 0x2000u;
        const std::int32_t volume = platform::gEffectVolume;
        if (volume >= 15) {
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 55, 320));
        } else {
            platform::gEffectVolume = volume + 1;
            static_cast<void>(audio::ApplyBgmVolume_52C3D0(*callbackWindow.ownerSession));
            cg::text::FormatTo(gSettingsEffectTextD2EA64, L"{}", platform::gEffectVolume);
            const std::int32_t width = WindowNumber_MeasureWidth(gSettingsEffectTextD2EA64, 3);
            const std::int32_t x = ((37 - width) >> 1) + settingsPanel.offset + 69;
            if (auto* const element17 = currentWindow->FindElementById(WindowSettingsElementId::Element17); element17) element17->x = x;
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 51, 320));
        }
        consumed = 1;
    }
    if (graphic) graphic->imageNo = 0x3B559;
    if ((state & MouseFlag_Hover) != 0) {
        if (graphic) graphic->imageNo = 0x3B55B;
    }
    if ((state & MouseFlag_LHoldPhysical) != 0) {
        if (graphic) graphic->imageNo = 0x3B55A;
    }
    return consumed;
}

// 原函数：0x00494E60。
static std::int32_t WindowSettings_ToggleChannels(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    WindowInstance* const window = currentWindow;
    auto* const graphicElement = window->FindElementById(elementId);
    if (graphicElement) {
        auto* const graphic = graphicElement->data.graphic;
        std::int32_t consumed = 0;
        if ((state & MouseFlag_Hover) != 0) {
            uiFrame.hoverText = L"变更音响输出类型。" /* 原常量参考：0x00586F7C。 */;
        }
        if ((state & MouseFlag_LDownEvent) != 0) {
            window->state |= 0x2000u;
            platform::gUseStereo = static_cast<std::int32_t>(
                (static_cast<std::uint32_t>(platform::gUseStereo) - 1u) & 1u);
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 51, 320));
            consumed = 1;
        }
        if (platform::gUseStereo != 0) {
            graphic->imageNo = 0x3B8EF;
            if ((state & MouseFlag_Hover) != 0) {
                graphic->imageNo = 0x3B8F1;
            }
        } else {
            graphic->imageNo = 0x3B8F2;
            if ((state & MouseFlag_Hover) != 0) {
                graphic->imageNo = 0x3B8F4;
            }
        }
        return consumed;
    }
    return 0;
}

// 原函数：0x00494F30。
static std::int32_t WindowSettings_ToggleAudioFlag(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    WindowInstance* const window = currentWindow;
    auto* const graphicElement = window->FindElementById(elementId);
    if (graphicElement) {
        auto* const graphic = graphicElement->data.graphic;
        std::int32_t consumed = 0;
        if ((state & MouseFlag_Hover) != 0) {
            uiFrame.hoverText = L"变更音响输出类型。" /* 原常量参考：0x00586F7C。 */;
        }
        if ((state & MouseFlag_LDownEvent) != 0) {
            window->state |= 0x2000u;
            platform::gChatNotificationSoundEnabled_554644 = static_cast<std::int32_t>(
                (static_cast<std::uint32_t>(platform::gChatNotificationSoundEnabled_554644) - 1u) & 1u);
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 51, 320));
            consumed = 1;
        }
        if (platform::gChatNotificationSoundEnabled_554644 != 0) {
            graphic->imageNo = SwitchOn;
            if ((state & MouseFlag_Hover) != 0) {
                graphic->imageNo = SwitchOnHover;
            }
        } else {
            graphic->imageNo = SwitchOff;
            if ((state & MouseFlag_Hover) != 0) {
                graphic->imageNo = SwitchOffHover;
            }
        }
        return consumed;
    }
    return 0;
}

// 原函数：0x00495000。
static std::int32_t WindowSettings_ToggleScanlines(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    WindowInstance* const window = currentWindow;
    auto* const graphicElement = window->FindElementById(elementId);
    if (graphicElement) {
        auto* const graphic = graphicElement->data.graphic;
        std::int32_t consumed = 0;
        if ((state & MouseFlag_Hover) != 0) {
            uiFrame.hoverText = L"扫描线同期设定" /* 原常量参考：0x00586E24。 */;
        }
        if ((state & MouseFlag_LDownEvent) != 0) {
            window->state |= 0x2000u;
            platform::gScanlineSyncMode = static_cast<std::uint16_t>(
                (static_cast<std::uint8_t>(platform::gScanlineSyncMode) - 1) & 1);
            static_cast<void>(audio::PlaySe_52C450(*callbackWindow.ownerSession, 51, 320));
            consumed = 1;
        }
        if (platform::gScanlineSyncMode != 0) {
            graphic->imageNo = 0x3B8FC;
            if ((state & MouseFlag_Hover) != 0) {
                graphic->imageNo = 0x3B8FE;
            }
        } else {
            graphic->imageNo = 0x3B8F9;
            if ((state & MouseFlag_Hover) != 0) {
                graphic->imageNo = 0x3B8FB;
            }
        }
        return consumed;
    }
    return 0;
}

// 地图名称即时切换，随系统设定窗口的关闭流程写回。
static std::int32_t WindowSettings_ToggleMapNames(WindowInstance& window, const ElementId id, const std::int32_t state)
{
    if (!(state & MouseFlag_LDownEvent)) return 0;
    for (const auto& [buttonId, setting] : kMapNameButtons) {
        if (id == static_cast<ElementId>(buttonId)) {
            *setting = !*setting;
            window.state |= 0x2000u;
            static_cast<void>(audio::PlaySe_52C450(*window.ownerSession, 51, 320));
            return 1;
        }
    }
    return 0;
}

// 原函数：0x004950D0。
static std::int32_t WindowSettings_DrawRenderModeButton(WindowInstance& callbackWindow, const ElementId elementId, const std::int32_t state)
{
    auto& uiFrame = callbackWindow.ownerSession->UiFrame();
    const std::int32_t index = static_cast<std::int32_t>(elementId) - 1; // 原生业务索引，独立于元素排序。
    WindowInstance* const currentWindow = &callbackWindow;
    if (!currentWindow) return 0;
    auto* const graphicElement = currentWindow->FindElementById(elementId);
    if (graphicElement) {
        auto* const graphic = graphicElement->data.graphic;
        if ((state & MouseFlag_Hover) != 0) {
            uiFrame.hoverText = L"目前的描绘功能。" /* 原常量参考：0x00586F90。 */;
        }
        graphic->imageNo = 0x3B5A0 + 3 * index;
    }
    return 0;
}

} // namespace detail

} // namespace cg::ui
