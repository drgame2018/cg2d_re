#include "cg/render/SdlPresenter.hpp"
#include "cg/session/ClientSession.hpp"
#include "cg/text/Encoding.hpp"
#include "cg/text/Encoding.hpp"
#include "cg/core/m_log.hpp"
#include <ctime>
#include <string>
#include "cg/platform/LegacyWindow.hpp"
#include "cg/platform/MainLoop.hpp"
#include "cg/platform/Startup.hpp"
#include "cg/render/RendererResources.hpp"
#include "cg/render/SurfaceState.hpp"

#include "Anime4K.hpp"
#include "GraphicDxCacheState.hpp"
#include "LegacyTextureDrawing.hpp"
#include "PngImageInternal.hpp"
#include "../world/ChatHistory.hpp"
#include "../platform/SessionWindow.hpp"

#include <SDL3/SDL.h>

#include <Windows.h>

#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <exception> // 原0x00540A5C：MSVC std::terminate；原数组包装已无消费者。
#include <format>
#include <limits>
#include <new>
#include <utility>
#include <algorithm>
#include <cmath>
#include <vector>
#include <cstdio> // 原CRT：0x0053B1D0、0x0053B2F1；直接沿MSVC文件流。 // 原格式化／扫描接口：0x0053B304；直接沿MSVC CRT。
#include <cerrno> // 原CRT接口：0x01085FE0、0x0053C654；原参数／返回合同由直接调用承接。
#include <direct.h>

#if !defined(SDL_PLATFORM_WIN32)
#error "SdlPresenter 仅支持 Win32 窗口。"
#endif

namespace cg::render {

static_assert(sizeof(std::uintptr_t) == 8, "SdlPresenter 要求 64 位原生窗口引用。");
static_assert(sizeof(std::uint32_t) == 4, "SdlPresenter 要求每像素 4 字节。");

static SdlPresenter gRendererPresenter;

// 原截图专用槽，仅在 453760/503C80 发布，不复用渲染源掩码或其他计时器。
static std::uint32_t gScreenshotRedMask62A64C = 0; // 原全局：0x0062A64C。
static std::uint32_t gScreenshotGreenMask62A650 = 0; // 原全局：0x0062A650。
static std::uint32_t gScreenshotBlueMask62A654 = 0; // 原全局：0x0062A654。

// 初始化资源前先提交不透明黑底，不等待loading循环的首帧。
static bool PresentInitialBlackFrame(SDL_Renderer* const renderer) noexcept
{
    return SDL_SetRenderTarget(renderer, nullptr)
        && SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255)
        && SDL_RenderClear(renderer)
        && SDL_RenderPresent(renderer);
}

std::uint32_t gFrameParity628FC8 = 0; // 原全局：0x00628FC8。

struct SdlPresenter::Impl {
    // 只记录本次 SDL_InitSubSystem 成功获得的 VIDEO 引用。
    bool videoInitialized {false};
    // 创建窗口期间的临时属性组；成功包装后立即释放。
    SDL_PropertiesID windowProperties = 0;
    // 外部窗口的 SDL wrapper，本类不拥有对应的原生窗口。
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* texture = nullptr;
    SDL_Texture* backTarget = nullptr; // GRT01：整帧合成的持久 GPU Back。
    SDL_Texture* displayBack = nullptr; // 按需展开，不参与 CPU 回读。
    SDL_Texture* displayTemp = nullptr; // 与最近一次成功的逻辑 Back -> Temp 同步。
    UINT tempDpi = 0;
    bool tempHasText = false;
    struct TempCopy { SDL_FRect source, destination; };
    std::array<TempCopy, 128> tempCopies;
    std::size_t tempCopyCount = 0;
    std::unique_ptr<Anime4K> anime4K;
    bool anime4KUnavailable = false;
    SDL_Texture* uiLayer = nullptr; // 高清文字之后的连续贴图，按逻辑尺寸合成。
    bool uiLayerUnavailable = false;
    bool uiPending = false;
    bool backHasText = false;
    UINT displayDpi = 0; // 0 表示当前只有逻辑 Back 有效。
    HWND nativeWindow = nullptr; // 借用外部窗口，不参与销毁。
    SDL_Texture* completedGame = nullptr; // 窗口重绘只读取已完成帧，不能提前展示正在绘制的 Back。
    SDL_Texture* previousCompleted = nullptr;
    SDL_Texture* previousBack = nullptr;
    SDL_Texture* previousUpload = nullptr;

    void DropDisplayLayers() noexcept
    {
        InvalidateDisplay();
        tempDpi = 0;
        tempHasText = false;
        backHasText = false;
        anime4K.reset();
        anime4KUnavailable = uiLayerUnavailable = false;
        if (uiLayer) SDL_DestroyTexture(std::exchange(uiLayer, nullptr));
        if (displayTemp) SDL_DestroyTexture(std::exchange(displayTemp, nullptr));
        if (displayBack) SDL_DestroyTexture(std::exchange(displayBack, nullptr));
    }
    bool cpuModified = true;
    bool gpuModified = false;
    bool gpuDrawing = false;
    // 最终帧的固定尺寸，与外部窗口实际输出尺寸相互独立。
    int width = 0;
    int height = 0;
    SDL_WindowID windowId = 0;
    bool watchingEvents {false};
    // 观察器可能在其他线程执行；只发布失效，不接触资源或上层状态。
    std::atomic<bool> resourcesLost {false};

    bool EnsureFrame(SDL_Texture*& frame, const int w, const int h) noexcept
    {
        if (frame && frame->w == w && frame->h == h) return true;
        SDL_Texture* next = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888,
            SDL_TEXTUREACCESS_TARGET, w, h);
        if (!next) return false;
        if (!SDL_SetTextureBlendMode(next, SDL_BLENDMODE_NONE)
            || !SDL_SetTextureScaleMode(next, SDL_SCALEMODE_NEAREST)) {
            SDL_DestroyTexture(next);
            return false;
        }
        if (frame) SDL_DestroyTexture(frame);
        frame = next;
        return true;
    }

    SDL_FRect DisplayRect(const SDL_FRect& rect) const noexcept
    {
        // 取整两端边界而非原点和宽度，保证相邻转场条带共用同一条边。
        const auto pixel = [this](float edge) {
            return static_cast<float>(MulDiv(static_cast<int>(edge), static_cast<int>(displayDpi), USER_DEFAULT_SCREEN_DPI));
        };
        const float left = pixel(rect.x);
        const float top = pixel(rect.y);
        return {left, top, pixel(rect.x + rect.w) - left, pixel(rect.y + rect.h) - top};
    }

    void InvalidateDisplay() noexcept
    {
        uiPending = false;
        tempCopyCount = 0;
        displayDpi = 0;
    }

    bool EnsureUiLayer() noexcept
    {
        if (uiLayer) return true;
        if (uiLayerUnavailable) return false;
        if (EnsureFrame(uiLayer, width, height)) return true;
        SDL_LogWarn(SDL_LOG_CATEGORY_RENDER, "DPI UI layer -> individual textures: %s", SDL_GetError());
        uiLayerUnavailable = true;
        return false;
    }

    bool EnsureAnime4K() noexcept
    {
        if (!platform::gAnime4K || anime4KUnavailable) return false;
        if (anime4K) return true;
        anime4K.reset(new (std::nothrow) Anime4K);
        if (anime4K && EnsureUiLayer()
            && anime4K->Initialize(renderer, backTarget, uiLayer)) return true;
        SDL_LogWarn(SDL_LOG_CATEGORY_RENDER, "Anime4K -> PixelArt: %s",
            anime4K ? SDL_GetError() : "out of memory");
        anime4K.reset();
        anime4KUnavailable = true;
        return false;
    }

    bool DrawAnime4K(const bool ui) noexcept
    {
        // 两种输入共用一张 2x 结果，先让 SDL 消费上一轮输出。
        if (!SDL_FlushRenderer(renderer) || resourcesLost.load(std::memory_order_relaxed)) return false;
        SDL_Texture* const image = anime4K->Dispatch(ui);
        return SDL_SetTextureBlendMode(image, ui ? SDL_BLENDMODE_BLEND_PREMULTIPLIED : SDL_BLENDMODE_NONE)
            && SDL_RenderTexture(renderer, image, nullptr, nullptr);
    }

    bool FlushUi() noexcept
    {
        if (!std::exchange(uiPending, false)) return true;
        if (!SDL_SetRenderTarget(renderer, displayBack) || !SDL_SetRenderScale(renderer, 1.0f, 1.0f)) return false;
        if (anime4K) return DrawAnime4K(true);
        // PixelArt 在边界仍会插值。整层只采样一次，避免分别过滤相邻贴图的透明边。
        return SDL_SetTextureScaleMode(uiLayer, SDL_SCALEMODE_PIXELART)
            && SDL_SetTextureBlendMode(uiLayer, SDL_BLENDMODE_BLEND_PREMULTIPLIED)
            && SDL_RenderTexture(renderer, uiLayer, nullptr, nullptr);
    }

    bool FlushTempCopies() noexcept
    {
        // 逐行转场可能连续提交数百次，分批切换目标，避免逐行刷新 SDL 或临时分配。
        const auto count = std::exchange(tempCopyCount, 0);
        if (!count) return true;
        if (!SDL_SetRenderTarget(renderer, displayBack) || !SDL_SetRenderScale(renderer, 1.0f, 1.0f)) return false;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& copy = tempCopies[i];
            if (!SDL_RenderTexture(renderer, displayTemp, &copy.source, &copy.destination)) return false;
        }
        return true;
    }

    bool SelectUiLayer() noexcept
    {
        // 条带与贴图不可跨批重排。普通混合写入透明底后，结果已经是预乘颜色。
        if (!FlushTempCopies() || !SDL_SetRenderTarget(renderer, uiLayer)) return false;
        if (uiPending) return true;
        uiPending = SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0) && SDL_RenderClear(renderer);
        return uiPending;
    }

    bool FlushDisplayLayers() noexcept
    {
        return FlushUi() && FlushTempCopies();
    }

    bool SelectDisplay(const bool logicalCoordinates) noexcept
    {
        // SDL 的 scale 和 clip 属于各自渲染目标。高清字形已换算过像素，不能再次缩放。
        return FlushDisplayLayers() && SDL_SetRenderTarget(renderer, displayBack)
            && SDL_SetRenderScale(renderer,
                logicalCoordinates ? static_cast<float>(displayBack->w) / width : 1.0f,
                logicalCoordinates ? static_cast<float>(displayBack->h) / height : 1.0f);
    }

    bool CopyFrame(SDL_Texture* source, SDL_Texture* target, const bool reconstruct = true) noexcept
    {
        if (source == displayBack && !FlushDisplayLayers()) return false;
        const bool enlarge = source->w < target->w || source->h < target->h;
        if (!SDL_SetRenderTarget(renderer, target) || !SDL_SetRenderScale(renderer, 1.0f, 1.0f)) return false;
        // 只重建未叠字的逻辑画面。高清帧复制、带字回退及窗口重绘不重复处理。
        if (reconstruct && enlarge && source == backTarget && !backHasText && EnsureAnime4K()) {
            return DrawAnime4K(false);
        }
        return SDL_SetTextureScaleMode(source, enlarge ? SDL_SCALEMODE_PIXELART : SDL_SCALEMODE_NEAREST)
            && SDL_RenderTexture(renderer, source, nullptr, nullptr);
    }

    static bool SDLCALL ObserveRenderEvent(void* userdata, SDL_Event* event) noexcept
    {
        auto* const state = static_cast<Impl*>(userdata);
        if ((event->type == SDL_EVENT_RENDER_DEVICE_RESET
                || event->type == SDL_EVENT_RENDER_DEVICE_LOST)
            && event->render.windowID == state->windowId) {
            state->resourcesLost.store(true, std::memory_order_relaxed);
        }
        return true;
    }

    ~Impl()
    {
        if (watchingEvents) {
            SDL_RemoveEventWatch(ObserveRenderEvent, this);
        }
        if (previousCompleted) SDL_DestroyTexture(previousCompleted);
        if (previousBack) SDL_DestroyTexture(previousBack);
        if (previousUpload) SDL_DestroyTexture(previousUpload);
        anime4K.reset();
        if (uiLayer) SDL_DestroyTexture(uiLayer);
        if (completedGame) SDL_DestroyTexture(completedGame);
        if (displayTemp) SDL_DestroyTexture(displayTemp);
        if (displayBack) SDL_DestroyTexture(displayBack);
        if (texture != nullptr) {
            SDL_DestroyTexture(texture);
        }
        if (backTarget != nullptr) {
            SDL_DestroyTexture(backTarget);
        }
        if (renderer != nullptr) {
            ReleaseRendererGpuTextures(renderer);
            SDL_DestroyRenderer(renderer);
        }
        if (window != nullptr) {
            SDL_DestroyWindow(window);
        }
        if (windowProperties != 0) {
            SDL_DestroyProperties(windowProperties);
        }
        if (videoInitialized) {
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
        }
    }
};

SdlPresenter::SdlPresenter() noexcept = default;

SdlPresenter::~SdlPresenter()
{
    // 活跃资源不能在错误线程释放，也不能通过析构静默泄漏或调度窗口事件。
    if (!Destroy()) {
        std::terminate();
    }
}

bool SdlPresenter::Create(
    std::uintptr_t nativeWindow, int width, int height, const char* driver) noexcept
{
    if (impl_ != nullptr) {
        return Fail(L"Create", L"实例已创建，须先调用 Destroy。");
    }
    if (nativeWindow == 0) {
        return Fail(L"Create", L"外部原生窗口引用不能为零。");
    }
    if (GetWindowThreadProcessId(
            reinterpret_cast<HWND>(nativeWindow), nullptr)
        != GetCurrentThreadId()) {
        return Fail(L"Create", L"外部窗口无效或不属于当前线程。");
    }
    if (!SDL_IsMainThread()) {
        return Fail(L"Create", L"必须在 SDL 主线程调用。");
    }
    if (width <= 0 || height <= 0) {
        return Fail(L"Create", L"帧宽度和高度必须为正。");
    }
    constexpr int bytesPerPixel = sizeof(std::uint32_t);
    if (width > (std::numeric_limits<int>::max)() / bytesPerPixel) {
        return Fail(L"Create", L"帧行字节数超出 SDL 的 int pitch 范围。");
    }
    if (driver != nullptr && driver[0] == '\0') {
        return Fail(L"Create", L"driver 不能为空字符串；自动选择须显式传 nullptr。");
    }

    // 完整创建后才发布 impl_；任一返回路径均由临时实例按逆序清理。
    std::unique_ptr<Impl> pending(new (std::nothrow) Impl);
    if (pending == nullptr) {
        return Fail(L"Create", L"分配呈现器状态失败。");
    }
    pending->width = width;
    pending->height = height;
    pending->nativeWindow = reinterpret_cast<HWND>(nativeWindow);
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        return FailSdl(L"SDL_InitSubSystem(VIDEO)");
    }
    pending->videoInitialized = true;

    // 拒绝 dummy/offscreen 等后端，避免其忽略原生窗口属性而新建窗口。
    const char* videoDriver = SDL_GetCurrentVideoDriver();
    if (videoDriver == nullptr) {
        return Fail(L"SDL_GetCurrentVideoDriver", L"VIDEO 初始化成功后仍没有活动的视频后端。");
    }
    if (std::strcmp(videoDriver, "windows") != 0) {
        return Fail(L"Create", L"当前 SDL VIDEO 后端不支持此 Win32 外部窗口包装。");
    }

    pending->windowProperties = SDL_CreateProperties();
    if (pending->windowProperties == 0) {
        return FailSdl(L"SDL_CreateProperties");
    }
    if (!SDL_SetPointerProperty(
            pending->windowProperties,
            SDL_PROP_WINDOW_CREATE_WIN32_HWND_POINTER,
            reinterpret_cast<void*>(nativeWindow))) {
        return FailSdl(L"SDL_SetPointerProperty(WIN32_HWND)");
    }
    // SDL 3.4.8 的 DX11 透明缓冲使用 DISCARD，避开本机 flip 前台约 30 FPS。
    // XRGB8888、NONE 混合及 Alpha=255 清屏仍保证最终画面不透明，见呈现 SPEC。
    if (driver != nullptr && std::strcmp(driver, "direct3d11") == 0
        && !SDL_SetBooleanProperty(pending->windowProperties,
            SDL_PROP_WINDOW_CREATE_TRANSPARENT_BOOLEAN, true)) {
        return FailSdl(L"SDL_SetBooleanProperty(TRANSPARENT)");
    }
    pending->window = SDL_CreateWindowWithProperties(pending->windowProperties);
    if (pending->window == nullptr) {
        return FailSdl(L"SDL_CreateWindowWithProperties");
    }
    SDL_DestroyProperties(std::exchange(pending->windowProperties, 0));
    if ((SDL_GetWindowFlags(pending->window) & SDL_WINDOW_EXTERNAL) == 0) {
        return Fail(L"Create", L"SDL 未将窗口标记为外部窗口。");
    }
    pending->windowId = SDL_GetWindowID(pending->window);
    if (pending->windowId == 0) {
        return FailSdl(L"SDL_GetWindowID");
    }

    pending->renderer = SDL_CreateRenderer(pending->window, driver);
    if (pending->renderer == nullptr) {
        return FailSdl(L"SDL_CreateRenderer");
    }
    if (!PresentInitialBlackFrame(pending->renderer)) {
        return FailSdl(L"Present initial black frame");
    }
    pending->texture = SDL_CreateTexture(
        pending->renderer,
        SDL_PIXELFORMAT_XRGB8888,
        SDL_TEXTUREACCESS_STREAMING,
        width,
        height);
    if (pending->texture == nullptr) {
        return FailSdl(L"SDL_CreateTexture(XRGB8888, STREAMING)");
    }
    if (!SDL_SetTextureBlendMode(pending->texture, SDL_BLENDMODE_NONE)) {
        return FailSdl(L"SDL_SetTextureBlendMode(NONE)");
    }
    if (!SDL_SetTextureScaleMode(pending->texture, SDL_SCALEMODE_NEAREST)) {
        return FailSdl(L"SDL_SetTextureScaleMode(NEAREST)");
    }
    pending->backTarget = SDL_CreateTexture(
        pending->renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, width, height);
    if (pending->backTarget == nullptr
        || !SDL_SetTextureBlendMode(pending->backTarget, SDL_BLENDMODE_NONE)
        || !SDL_SetTextureScaleMode(pending->backTarget, SDL_SCALEMODE_NEAREST)) {
        return FailSdl(L"Create GPU Back");
    }
    if (!SDL_SetRenderTarget(pending->renderer, pending->backTarget)
        || !SDL_SetRenderDrawColor(pending->renderer, 0, 0, 0, 255)
        || !SDL_RenderClear(pending->renderer)
        || !SDL_SetRenderTarget(pending->renderer, nullptr)) {
        return FailSdl(L"Initialize opaque GPU Back");
    }
    if (nativeWindow == platform::gLegacyWindow) {
        if (!pending->EnsureFrame(pending->completedGame, width, height)
            || !SDL_SetRenderTarget(pending->renderer, pending->completedGame)
            || !SDL_SetRenderDrawColor(pending->renderer, 0, 0, 0, 255)
            || !SDL_RenderClear(pending->renderer)
            || !SDL_SetRenderTarget(pending->renderer, nullptr)) return FailSdl(L"Initialize completed game frame");
    }
    if (!SDL_AddEventWatch(Impl::ObserveRenderEvent, pending.get())) {
        return FailSdl(L"SDL_AddEventWatch");
    }
    pending->watchingEvents = true;

    impl_ = std::move(pending);
    if (impl_->completedGame && !RepaintWindow()) {
        impl_.reset();
        return false;
    }
    lastError_.clear();
    return true;
}

bool SdlPresenter::ResizeFrame(const int width, const int height) noexcept
{
    if (!SDL_IsMainThread() || !impl_ || width <= 0 || height <= 0
        || width > (std::numeric_limits<int>::max)() / 4
        || impl_->resourcesLost.load(std::memory_order_relaxed)) {
        return Fail(L"ResizeFrame", L"呈现器或帧尺寸无效。");
    }
    if (!impl_->completedGame || impl_->previousCompleted) return false;
    const SIZE physical = platform::SessionGameSize(platform::SessionGameDpi(impl_->nativeWindow));
    SDL_Texture* output = nullptr;
    if (!impl_->EnsureFrame(output, physical.cx, physical.cy)) return FailSdl(L"Resize display");
    using TextureOwner = std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)>;
    TextureOwner completed(output, SDL_DestroyTexture);
    if (width == impl_->width && height == impl_->height) {
        if (!SDL_SetRenderTarget(impl_->renderer, nullptr)) return FailSdl(L"Unbind display");
        impl_->previousCompleted = std::exchange(impl_->completedGame, completed.release());
        impl_->InvalidateDisplay();
        impl_->tempDpi = 0;
        return true;
    }
    const auto makeTexture = [&](const SDL_PixelFormat format, const SDL_TextureAccess access) {
        TextureOwner texture(SDL_CreateTexture(impl_->renderer, format, access, width, height), SDL_DestroyTexture);
        if (texture && (!SDL_SetTextureBlendMode(texture.get(), SDL_BLENDMODE_NONE)
            || !SDL_SetTextureScaleMode(texture.get(), SDL_SCALEMODE_NEAREST))) texture.reset();
        return texture;
    };
    auto streaming = makeTexture(SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING);
    auto back = makeTexture(SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET);
    if (!streaming || !back) {
        return FailSdl(L"Allocate resized frame");
    }
    SDL_Texture* const previousTarget = SDL_GetRenderTarget(impl_->renderer);
    const auto clearTarget = [&](SDL_Texture* const target) {
        return SDL_SetRenderTarget(impl_->renderer, target)
            && SDL_SetRenderDrawColor(impl_->renderer, 0, 0, 0, 255)
            && SDL_RenderClear(impl_->renderer);
    };
    const bool initialized = clearTarget(back.get()) && (!completed || clearTarget(completed.get()));
    const bool restored = SDL_SetRenderTarget(impl_->renderer, previousTarget);
    if (!initialized || !restored) {
        if (!restored) impl_->resourcesLost.store(true, std::memory_order_relaxed);
        return FailSdl(L"Initialize resized frame");
    }
    // Anime4K 借用逻辑 Back 和 UI 层，先撤销借用，再交换目标。
    if (!SDL_SetRenderTarget(impl_->renderer, nullptr)) return FailSdl(L"Unbind old frame");
    impl_->DropDisplayLayers();
    impl_->previousUpload = std::exchange(impl_->texture, streaming.release());
    impl_->previousBack = std::exchange(impl_->backTarget, back.release());
    impl_->previousCompleted = std::exchange(impl_->completedGame, completed.release());
    impl_->width = width;
    impl_->height = height;
    impl_->cpuModified = true;
    impl_->gpuModified = false;
    impl_->gpuDrawing = false;
    lastError_.clear();
    return true;
}

void SdlPresenter::FinishResize(const bool commit) noexcept
{
    if (!impl_ || !impl_->previousCompleted) return;
    auto& state = *impl_;
    if (!commit) {
        if (!SDL_SetRenderTarget(state.renderer, nullptr)) state.resourcesLost.store(true);
        std::swap(state.completedGame, state.previousCompleted);
        state.InvalidateDisplay();
        state.tempDpi = 0;
        if (state.previousBack) {
            state.DropDisplayLayers();
            std::swap(state.texture, state.previousUpload);
            std::swap(state.backTarget, state.previousBack);
            state.width = state.backTarget->w;
            state.height = state.backTarget->h;
            state.gpuDrawing = state.gpuModified = false;
            state.cpuModified = true;
        }
    }
    SDL_DestroyTexture(std::exchange(state.previousCompleted, nullptr));
    if (state.previousBack) SDL_DestroyTexture(std::exchange(state.previousBack, nullptr));
    if (state.previousUpload) SDL_DestroyTexture(std::exchange(state.previousUpload, nullptr));
}

bool SdlPresenter::Present(std::span<const std::uint32_t> pixels, int pitchBytes) noexcept
{
    if (!SDL_IsMainThread()) {
        return Fail(L"Present", L"必须在 SDL 主线程调用。");
    }
    if (impl_ == nullptr) {
        return Fail(L"Present", L"实例尚未创建或已销毁。");
    }
    if (impl_->resourcesLost.load(std::memory_order_relaxed)) {
        return Fail(L"Present", L"呈现资源已失效，须销毁后重新创建。");
    }
    constexpr int bytesPerPixel = sizeof(std::uint32_t);
    if (pitchBytes <= 0 || pitchBytes % bytesPerPixel != 0) {
        return Fail(L"Present", L"pitchBytes 必须为正且为 4 的倍数。");
    }
    const auto pitchPixels = static_cast<std::size_t>(pitchBytes / bytesPerPixel);
    const auto rowPixels = static_cast<std::size_t>(impl_->width);
    if (pitchPixels < rowPixels) {
        return Fail(L"Present", L"pitchBytes 小于一行有效像素的字节数。");
    }
    if (pixels.data() == nullptr || pixels.size() < rowPixels) {
        return Fail(L"Present", L"pixels 不足以覆盖第一行有效像素。");
    }
    // 等价于 (height - 1) * pitchPixels + rowPixels <= pixels.size()，
    // 先减后除以避免乘加溢出，并允许省略最后一行的尾部 padding。
    const auto precedingRows = static_cast<std::size_t>(impl_->height - 1);
    if (precedingRows > (pixels.size() - rowPixels) / pitchPixels) {
        return Fail(L"Present", L"pixels 未覆盖到最后一行的最后一个有效像素。");
    }

    if (impl_->cpuModified || !impl_->gpuDrawing) {
        if (!SDL_SetRenderTarget(impl_->renderer, impl_->backTarget)
            || !SDL_UpdateTexture(impl_->texture, nullptr, pixels.data(), pitchBytes)
            || !SDL_RenderTexture(impl_->renderer, impl_->texture, nullptr, nullptr)) {
            impl_->resourcesLost.store(true, std::memory_order_relaxed);
            return FailSdl(L"Upload CPU Back");
        }
        impl_->cpuModified = false;
        impl_->gpuModified = false;
        impl_->InvalidateDisplay();
    }
    if (impl_->completedGame) {
        // 完成帧只随 DPI 换尺寸，不随本帧有无文字反复分配。
        const UINT dpi = platform::SessionGameDpi(impl_->nativeWindow);
        const SIZE size = platform::SessionGameSize(dpi);
        if (impl_->displayDpi != dpi) impl_->InvalidateDisplay();
        SDL_Texture* const frame = impl_->displayDpi ? impl_->displayBack : impl_->backTarget;
        if (!impl_->EnsureFrame(impl_->completedGame, size.cx, size.cy)
            || !impl_->CopyFrame(frame, impl_->completedGame)) {
            impl_->resourcesLost.store(true, std::memory_order_relaxed);
            return FailSdl(L"Retain completed game frame");
        }
        if (dpi == USER_DEFAULT_SCREEN_DPI) {
            if (impl_->displayBack) SDL_DestroyTexture(std::exchange(impl_->displayBack, nullptr));
            if (impl_->displayTemp) SDL_DestroyTexture(std::exchange(impl_->displayTemp, nullptr));
            impl_->tempDpi = 0;
        }
    }
    return RepaintWindow();
}

bool SdlPresenter::RepaintWindow() noexcept
{
    if (!impl_) return true; // 启动/重建期间尚无可呈现帧。
    if (!SDL_IsMainThread()) return Fail(L"RepaintWindow", L"必须在 SDL 主线程调用。");
    auto& state = *impl_;
    if (state.resourcesLost.load(std::memory_order_relaxed)) return false;
    if (IsIconic(state.nativeWindow)) return true;
    auto* const renderer = state.renderer;
    const auto fail = [&](const wchar_t* operation) {
        state.resourcesLost.store(true, std::memory_order_relaxed);
        return FailSdl(operation);
    };
    SDL_Texture* gameTexture = state.backTarget;
    SDL_FRect destination {};
    if (state.completedGame) {
        const RECT game = platform::SessionGameRect(state.nativeWindow);
        if (IsRectEmpty(&game)) return Fail(L"RepaintWindow", L"无法取得有效的游戏区域。");
        gameTexture = state.completedGame;
        destination = {float(game.left), float(game.top), float(game.right - game.left), float(game.bottom - game.top)};
        const bool enlarge = gameTexture->w < game.right - game.left || gameTexture->h < game.bottom - game.top;
        if (!SDL_SetTextureScaleMode(gameTexture, enlarge ? SDL_SCALEMODE_PIXELART : SDL_SCALEMODE_NEAREST)) {
            return fail(L"Set completed frame sampling");
        }
    }
    // 客户区即游戏画面；系统标题栏与边框由 Windows 绘制，不参与合成。
    if (!SDL_SetRenderTarget(renderer, nullptr)
        || !SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255)
        || !SDL_RenderClear(renderer)
        || !SDL_RenderTexture(renderer, gameTexture, nullptr, state.completedGame ? &destination : nullptr)
        || !SDL_RenderPresent(renderer)) {
        return fail(L"Present window composition");
    }
    if (impl_->resourcesLost.load(std::memory_order_relaxed)) {
        return Fail(L"Present", L"提交期间呈现设备已重置或丢失，须重新创建。");
    }
    lastError_.clear();
    return true;
}

bool SdlPresenter::PrepareGpuFrame() noexcept
{
    if (impl_ == nullptr || impl_->resourcesLost.load(std::memory_order_relaxed)) {
        return Fail(L"GPU Back", L"呈现资源尚未创建或已经失效。");
    }
    if (!SDL_SetRenderTarget(impl_->renderer, impl_->backTarget)) {
        return FailSdl(L"SDL_SetRenderTarget(Back)");
    }
    if (impl_->cpuModified) {
        if (!SDL_UpdateTexture(impl_->texture, nullptr, ReadCpuBackPixels().data(),
                static_cast<int>(GetCpuSurfacePitchBytes()))
            || !SDL_RenderTexture(impl_->renderer, impl_->texture, nullptr, nullptr)) {
            return FailSdl(L"Upload modified CPU Back");
        }
        impl_->cpuModified = false;
        impl_->gpuModified = false;
    }
    impl_->gpuDrawing = true;
    return true;
}

std::uint32_t SdlPresenter::BeginText() noexcept
{
    if (!impl_ || !impl_->completedGame) return USER_DEFAULT_SCREEN_DPI;
    return PrepareDisplay(platform::SessionGameDpi(impl_->nativeWindow), true);
}

std::uint32_t SdlPresenter::PrepareDisplay(const std::uint32_t dpi, const bool reconstruct) noexcept
{
    auto& state = *impl_;
    if (state.displayDpi == dpi) return dpi;
    state.InvalidateDisplay();
    if (dpi == USER_DEFAULT_SCREEN_DPI) return dpi;
    const SIZE size = platform::SessionGameSize(dpi);
    if (!PrepareGpuFrame()
        || !state.EnsureFrame(state.displayBack, size.cx, size.cy)
        || !state.CopyFrame(state.backTarget, state.displayBack, reconstruct)) {
        state.resourcesLost.store(true, std::memory_order_relaxed);
        static_cast<void>(FailSdl(L"Prepare DPI display frame"));
        return USER_DEFAULT_SCREEN_DPI;
    }
    state.displayDpi = dpi;
    return dpi;
}

void SdlPresenter::DiscardDisplayBack() noexcept
{
    if (impl_) impl_->InvalidateDisplay();
}

void SdlPresenter::CaptureDisplayTemp() noexcept
{
    if (!impl_) return;
    auto& state = *impl_;
    state.tempDpi = 0;
    state.tempHasText = state.backHasText;
    if (!state.displayDpi) return;
    if (!state.EnsureFrame(state.displayTemp, state.displayBack->w, state.displayBack->h)
        || !state.CopyFrame(state.displayBack, state.displayTemp)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_RENDER, "DPI Temp: %s", SDL_GetError());
        state.InvalidateDisplay();
        return;
    }
    state.tempDpi = state.displayDpi;
}

bool SdlPresenter::DrawTexture(
    TextureSurface* const surface, const std::array<float, 4>& source,
    const std::array<float, 4>& destination, const std::uint32_t color,
    const LegacyTextureBlend sourceBlend, const LegacyTextureBlend destinationBlend,
    const bool linearSampling, const TexturePass pass) noexcept
{
    const bool fromTemp = pass == TexturePass::Scene && surface && surface == gCpuTempSurface
        && sourceBlend == LegacyTextureBlend::One && destinationBlend == LegacyTextureBlend::Zero;
    // 转场可能整帧没有新文字，首条回贴时直接展开底色，不再运行 DoG。
    if (fromTemp && impl_ && impl_->completedGame && !impl_->displayDpi && impl_->tempDpi) {
        const UINT dpi = platform::SessionGameDpi(impl_->nativeWindow);
        if (dpi == impl_->tempDpi) static_cast<void>(PrepareDisplay(dpi, false));
    }
    if (pass == TexturePass::DisplayGlyph) {
        if (!impl_ || !impl_->displayDpi || !impl_->SelectDisplay(false)) {
            return FailSdl(L"Select DPI glyph target");
        }
    } else if (!PrepareGpuFrame()) { return false; }
    SDL_BlendMode blend;
    if (sourceBlend == LegacyTextureBlend::One && destinationBlend == LegacyTextureBlend::Zero) {
        blend = SDL_BLENDMODE_NONE;
    } else if (sourceBlend == LegacyTextureBlend::One && destinationBlend == LegacyTextureBlend::One) {
        blend = SDL_BLENDMODE_ADD_PREMULTIPLIED;
    } else {
        blend = SDL_BLENDMODE_BLEND;
    }
    const bool mirror = pass == TexturePass::Scene && impl_->displayDpi != 0;
    const bool restoreTemp = fromTemp && mirror && impl_->tempDpi == impl_->displayDpi;
    const bool alphaTexture = surface != nullptr && blend == SDL_BLENDMODE_BLEND;
    const bool scaledOverlay = mirror && alphaTexture && impl_->displayDpi > USER_DEFAULT_SCREEN_DPI;
    const bool compositeUi = scaledOverlay
        && (impl_->EnsureAnime4K() || (!linearSampling && impl_->EnsureUiLayer()));
    // 无透明合成面时，逐张 PixelArt 也必须在插值前预乘，不能再用普通混合乘一次 Alpha。
    const bool premultiplyAlpha = alphaTexture && (linearSampling || (scaledOverlay && !compositeUi));
    if (premultiplyAlpha) {
        blend = SDL_BLENDMODE_BLEND_PREMULTIPLIED;
    }
    const SDL_FRect output {std::min(destination[0], destination[2]),
        std::min(destination[1], destination[3]), std::abs(destination[2] - destination[0]),
        std::abs(destination[3] - destination[1])};
    const auto red = static_cast<std::uint8_t>(color >> 16);
    const auto green = static_cast<std::uint8_t>(color >> 8);
    const auto blue = static_cast<std::uint8_t>(color);
    const auto alpha = static_cast<std::uint8_t>(color >> 24);
    // 地图缓存回贴可不经清屏直接替换整面。局部回贴仍需保留原有高清字形。
    bool replacesBack = pass == TexturePass::Scene && blend == SDL_BLENDMODE_NONE
        && output.x == 0 && output.y == 0
        && output.w == static_cast<float>(impl_->width) && output.h == static_cast<float>(impl_->height)
        && !SDL_RenderClipEnabled(impl_->renderer);
    bool drawn;
    if (surface == nullptr) {
        const auto fill = [&] {
            return SDL_SetRenderDrawBlendMode(impl_->renderer, blend)
                && SDL_SetRenderDrawColor(impl_->renderer, red, green, blue, alpha)
                && SDL_RenderFillRect(impl_->renderer, &output);
        };
        drawn = fill() && (!mirror || replacesBack || (impl_->SelectDisplay(true) && fill()));
    } else {
        SDL_Texture* const texture = GetTextureGpuTexture(surface, impl_->renderer, premultiplyAlpha);
        if (texture == nullptr) { return FailSdl(L"Upload image texture"); }
        const SDL_FRect input {std::min(source[0], source[2]), std::min(source[1], source[3]),
            std::abs(source[2] - source[0]), std::abs(source[3] - source[1])};
        // SDL 对无交集的源矩形也可返回成功，只有完整有效的输入才丢弃旧显示面。
        replacesBack = replacesBack && input.x >= 0 && input.y >= 0 && input.w > 0 && input.h > 0
            && input.x + input.w <= static_cast<float>(texture->w)
            && input.y + input.h <= static_cast<float>(texture->h);
        const bool flipX = (source[2] < source[0]) != (destination[2] < destination[0]);
        const bool flipY = (source[3] < source[1]) != (destination[3] < destination[1]);
        const auto flip = static_cast<SDL_FlipMode>(
            (flipX ? SDL_FLIP_HORIZONTAL : 0) | (flipY ? SDL_FLIP_VERTICAL : 0));
        // 预乘混合不再由硬件将RGB乘Alpha，全局透明度也须同步调制RGB。
        const auto colorAlpha = premultiplyAlpha ? static_cast<unsigned int>(alpha) : 255u;
        const auto modRed = static_cast<std::uint8_t>((red * colorAlpha + 127u) / 255u);
        const auto modGreen = static_cast<std::uint8_t>((green * colorAlpha + 127u) / 255u);
        const auto modBlue = static_cast<std::uint8_t>((blue * colorAlpha + 127u) / 255u);
        // 共享纹理可能随后用于普通绘制，每次提交均明确采样模式。
        const auto draw = [&](const SDL_ScaleMode sampling) {
            return SDL_SetTextureScaleMode(texture, sampling)
                && SDL_RenderTextureRotated(impl_->renderer, texture, &input, &output, 0.0, nullptr, flip);
        };
        const auto logicalSampling = linearSampling ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST;
        drawn = SDL_SetTextureColorMod(texture, modRed, modGreen, modBlue)
            && SDL_SetTextureAlphaMod(texture, alpha)
            && SDL_SetTextureBlendMode(texture, blend)
            && draw(logicalSampling);
        if (drawn && restoreTemp) {
            drawn = impl_->FlushUi();
            if (drawn) {
                impl_->tempCopies[impl_->tempCopyCount++] = {impl_->DisplayRect(input), impl_->DisplayRect(output)};
                if (impl_->tempCopyCount == impl_->tempCopies.size()) drawn = impl_->FlushTempCopies();
            }
        } else if (drawn && mirror && !replacesBack) {
            if (compositeUi) {
                drawn = impl_->SelectUiLayer() && draw(logicalSampling);
            } else {
                drawn = impl_->SelectDisplay(true)
                    && draw(linearSampling ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_PIXELART);
            }
        }
    }
    if (!drawn) {
        if (impl_->displayDpi) impl_->resourcesLost.store(true, std::memory_order_relaxed);
        return FailSdl(L"Draw GPU rectangle");
    }
    if (pass != TexturePass::DisplayGlyph) impl_->gpuModified = true;
    if (replacesBack) {
        if (!restoreTemp) impl_->InvalidateDisplay();
        impl_->backHasText = false;
    }
    if (pass == TexturePass::LogicalGlyph || (fromTemp && impl_->tempHasText)) impl_->backHasText = true;
    return true;
}

bool SdlPresenter::DrawTriangles(
    const std::span<const ColorVertex> vertices, const std::array<std::int32_t, 4>& clip) noexcept
{
    if (!PrepareGpuFrame()) { return false; }
    std::vector<SDL_Vertex> native;
    const std::size_t count = vertices.size() / 3 * 3;
    native.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        const auto& vertex = vertices[index];
        const auto color = vertices[index / 3 * 3].color;
        native.push_back({{vertex.x + 0.5f, vertex.y + 0.5f},
            {static_cast<std::uint8_t>(color >> 16) / 255.0f,
             static_cast<std::uint8_t>(color >> 8) / 255.0f,
             static_cast<std::uint8_t>(color) / 255.0f,
             static_cast<std::uint8_t>(color >> 24) / 255.0f}, {0, 0}});
    }
    const SDL_Rect rectangle {clip[0], clip[1], clip[2] - clip[0], clip[3] - clip[1]};
    const auto draw = [&] {
        SDL_Rect previous;
        const bool hadClip = SDL_RenderClipEnabled(impl_->renderer);
        if (!SDL_GetRenderClipRect(impl_->renderer, &previous)) return false;
        const bool drawn = SDL_SetRenderClipRect(impl_->renderer, &rectangle)
            && SDL_SetRenderDrawBlendMode(impl_->renderer, SDL_BLENDMODE_BLEND)
            && SDL_RenderGeometry(impl_->renderer, nullptr, native.data(), static_cast<int>(native.size()), nullptr, 0);
        return SDL_SetRenderClipRect(impl_->renderer, hadClip ? &previous : nullptr) && drawn;
    };
    if (!draw() || (impl_->displayDpi && (!impl_->SelectDisplay(true) || !draw()))) {
        if (impl_->displayDpi) impl_->resourcesLost.store(true, std::memory_order_relaxed);
        return FailSdl(L"Draw GPU triangles");
    }
    impl_->gpuModified = true;
    return true;
}

bool SdlPresenter::ClearFrame(const std::uint32_t color) noexcept
{
    if (impl_ == nullptr) { return Fail(L"Clear GPU Back", L"呈现器尚未创建。"); }
    if (!SDL_SetRenderTarget(impl_->renderer, impl_->backTarget)
        || !SDL_SetRenderDrawColor(impl_->renderer, static_cast<std::uint8_t>(color >> 16),
            static_cast<std::uint8_t>(color >> 8), static_cast<std::uint8_t>(color), 255)
        || !SDL_RenderClear(impl_->renderer)) {
        return FailSdl(L"Clear GPU Back");
    }
    impl_->gpuDrawing = true;
    impl_->cpuModified = false;
    impl_->gpuModified = true;
    impl_->backHasText = false;
    impl_->InvalidateDisplay();
    return true;
}

bool SdlPresenter::ReadFrame(std::span<std::uint32_t> pixels, const int pitchBytes) noexcept
{
    if (impl_ == nullptr) { return Fail(L"Read GPU Back", L"呈现器尚未创建。"); }
    if (!impl_->gpuModified) { return true; }
    if (!SDL_SetRenderTarget(impl_->renderer, impl_->backTarget)) { return FailSdl(L"Read GPU target"); }
    std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> captured {
        SDL_RenderReadPixels(impl_->renderer, nullptr), SDL_DestroySurface
    };
    if (captured == nullptr || !SDL_ConvertPixels(impl_->width, impl_->height,
            captured->format, captured->pixels, captured->pitch,
            SDL_PIXELFORMAT_XRGB8888, pixels.data(), pitchBytes)) {
        return FailSdl(L"Read GPU Back pixels");
    }
    impl_->gpuModified = false;
    return true;
}

void SdlPresenter::MarkCpuFrameModified() noexcept
{
    if (impl_ != nullptr) {
        impl_->cpuModified = true;
        impl_->gpuModified = false;
        impl_->InvalidateDisplay();
    }
}

std::uint32_t BeginGpuText() noexcept { return gRendererPresenter.BeginText(); }
void DiscardGpuDisplayBack() noexcept { gRendererPresenter.DiscardDisplayBack(); }
void CaptureGpuDisplayTemp() noexcept { gRendererPresenter.CaptureDisplayTemp(); }

bool DrawGpuTexture(TextureSurface* const surface, const std::array<float, 4>& source,
    const std::array<float, 4>& destination, const std::uint32_t color,
    const LegacyTextureBlend sourceBlend, const LegacyTextureBlend destinationBlend,
    const bool linearSampling, const TexturePass pass) noexcept
{
    const bool drawn = gRendererPresenter.DrawTexture(
        surface, source, destination, color, sourceBlend, destinationBlend, linearSampling, pass);
    if (!drawn) { m_log_iw(L"[render] %ls\n", gRendererPresenter.LastError()); }
    return drawn;
}

bool DrawGpuTriangles(const std::span<const ColorVertex> vertices, const TextureRectangle& clip) noexcept
{
    const bool drawn = gRendererPresenter.DrawTriangles(vertices, clip);
    if (!drawn) { m_log_iw(L"[render] %ls\n", gRendererPresenter.LastError()); }
    return drawn;
}

bool ClearGpuBack(const std::uint32_t color) noexcept { return gRendererPresenter.ClearFrame(color); }

bool SynchronizeBackToCpu() noexcept
{
    SDL_Surface* const back = GetCpuBackSdlSurface();
    return back != nullptr && gRendererPresenter.ReadFrame(
        {static_cast<std::uint32_t*>(back->pixels), GetCpuSurfacePixelCount()}, back->pitch);
}

void MarkCpuBackModified() noexcept { gRendererPresenter.MarkCpuFrameModified(); }

bool SdlPresenter::IsLost() noexcept
{
    if (impl_ == nullptr) {
        return false;
    }
    if (impl_->resourcesLost.load(std::memory_order_relaxed)) {
        return true;
    }
    int width;
    int height;
    if (!SDL_GetRenderOutputSize(impl_->renderer, &width, &height)) {
        impl_->resourcesLost.store(true, std::memory_order_relaxed);
        static_cast<void>(FailSdl(L"SDL_GetRenderOutputSize"));
    }
    return impl_->resourcesLost.load(std::memory_order_relaxed);
}

bool SdlPresenter::Destroy() noexcept
{
    if (impl_ == nullptr) {
        return true;
    }
    if (!SDL_IsMainThread()) {
        return Fail(L"Destroy", L"必须在 SDL 主线程释放活跃资源。");
    }
    impl_.reset();
    return true;
}

const wchar_t* SdlPresenter::LastError() const noexcept
{
    return lastError_.c_str();
}

bool SdlPresenter::Fail(const wchar_t* operation, std::wstring_view detail) noexcept
{
    lastError_ = operation;
    lastError_ += L": ";
    lastError_ += detail;
    return false;
}

bool SdlPresenter::FailSdl(const wchar_t* operation) noexcept
{
    const char* detail = SDL_GetError();
    return Fail(operation, detail[0] != '\0' ? cg::text::FromUtf8Wide(detail) : L"SDL 未提供详细错误。");
}

bool CreateRendererPresenter() noexcept
{
    return gRendererPresenter.Create(
        platform::gLegacyWindow, GetCpuSurfaceWidth(), GetCpuSurfaceHeight(), "direct3d11");
}

bool DestroyRendererPresenter() noexcept
{
    return gRendererPresenter.Destroy();
}

bool ResizeRendererPresenter(const int width, const int height) noexcept
{
    return gRendererPresenter.ResizeFrame(width, height);
}

void FinishPresenterResize(const bool commit) noexcept
{
    gRendererPresenter.FinishResize(commit);
}

const wchar_t* RendererPresenterLastError() noexcept
{
    return gRendererPresenter.LastError();
}

void RepaintSessionWindow() noexcept
{
    if (!gRendererPresenter.RepaintWindow()) platform::gRendererLost = 1;
}

// 原函数：0x0044C560。
bool Flip_44C560()
{
    const bool presented = gRendererPresenter.Present(
        ReadCpuBackPixels(), static_cast<int>(GetCpuSurfacePitchBytes()));
    if (!presented) {
        platform::gRendererLost = 1;
    }
    gFrameParity628FC8 = gFrameParity628FC8 == 0 ? 1u : 0u;
    CleanupPngImageCache();
    return presented;
}

// 原函数：0x00453E80。
std::int32_t SaveScreenshotBitmap_453E80(
    const std::uint8_t* pixels, std::int32_t width, std::int32_t height, const wchar_t* path)
{
    static_assert(sizeof(BITMAPFILEHEADER) == 14);
    static_assert(offsetof(BITMAPFILEHEADER, bfSize) == 2);
    static_assert(offsetof(BITMAPFILEHEADER, bfOffBits) == 10);
    static_assert(sizeof(BITMAPINFOHEADER) == 40);
    static_assert(offsetof(BITMAPINFOHEADER, biHeight) == 8);
    static_assert(offsetof(BITMAPINFOHEADER, biBitCount) == 14);
    static_assert(offsetof(BITMAPINFOHEADER, biSizeImage) == 20);
    const std::int32_t pitch = (width * 3 + 3) & ~3;
    const std::int32_t absoluteHeight = height < 0 ? -height : height;
    BITMAPFILEHEADER fileHeader {};
    fileHeader.bfType = 0x4D42;
    fileHeader.bfSize = static_cast<DWORD>(pitch * absoluteHeight + 54);
    fileHeader.bfOffBits = 54;
    BITMAPINFOHEADER infoHeader {};
    infoHeader.biSize = 40;
    infoHeader.biWidth = width;
    infoHeader.biHeight = height;
    infoHeader.biPlanes = 1;
    infoHeader.biBitCount = 24;
    infoHeader.biCompression = BI_RGB;

    const HANDLE file = CreateFileW(
        path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return 0;
    }
    DWORD written;
    if (!WriteFile(file, &fileHeader, 14, &written, nullptr) || written != 14) {
        static_cast<void>(CloseHandle(file));
        return 0;
    }
    if (!WriteFile(file, &infoHeader, 40, &written, nullptr) || written != 40) {
        static_cast<void>(CloseHandle(file));
        return 0;
    }
    const DWORD pixelBytes = fileHeader.bfSize - fileHeader.bfOffBits;
    if (!WriteFile(file, pixels, pixelBytes, &written, nullptr) || written != pixelBytes) {
        static_cast<void>(CloseHandle(file));
        return 0;
    }
    static_cast<void>(CloseHandle(file));
    return 1;
}

// 原函数：0x00453760。
void TakeScreenshot_453760(session::ClientSession& session)
{
    const HWND window = reinterpret_cast<HWND>(platform::gLegacyWindow);
    const RECT game = platform::SessionGameRect(window);
    POINT origin {game.left, game.top};
    static_cast<void>(ClientToScreen(window, &origin));
    if (::_wmkdir(L"screenshot" /* 原常量参考：0x00556738。 */) != 0
        && errno != 17) {
        return;
    }
    __time64_t time;
    time = ::_time64(nullptr);
    const std::tm* const calendar = session.LocalTime(&time);
    std::wstring path;
    std::int32_t sequence = 0;
    for (; sequence < 1000; ++sequence) {
        const std::int32_t month = calendar->tm_mon;
        const std::int32_t day = calendar->tm_mday;
        const std::int32_t year = calendar->tm_year;
        path = std::format(L"screenshot\\CG{:02}{:02}{:02}_{:03}.bmp", year % 100, month + 1, day, sequence);
        std::FILE* const probe = _wfopen(path.c_str(), L"r" /* 原常量参考：0x00554908。 */);
        if (probe == nullptr) {
            break;
        }
        static_cast<void>(std::fclose(probe));
    }
    if (sequence >= 1000) {
        world::AppendChatMessage_44B050(session, L"今天已经不能存取更多的画面了。" /* 原常量参考：0x005566F4。 */, 4, 3);
        return;
    }
    if (GetLegacyTextureState().pixelBitCount == 32) {
        const std::uint32_t red = gRendererRedMask;
        const std::uint32_t green = gRendererGreenMask;
        const std::uint32_t blue = gRendererBlueMask;
        gScreenshotRedMask62A64C = red;
        gScreenshotGreenMask62A650 = green;
        gScreenshotBlueMask62A654 = blue;
    }

    // SDL 无桌面 Primary 锁；沿原 4539BC GDI 路径，不读取正在构帧的 CPU Back。
    const HDC desktop = GetDC(nullptr);
    BITMAPINFO bitmapInfo;
    bitmapInfo.bmiHeader = {};
    bitmapInfo.bmiHeader.biSize = 40;
    bitmapInfo.bmiHeader.biWidth = 640;
    bitmapInfo.bmiHeader.biHeight = 480;
    bitmapInfo.bmiHeader.biPlanes = 1;
    bitmapInfo.bmiHeader.biBitCount = 24;
    auto* const pixels = static_cast<std::uint8_t*>(std::malloc(0x12C000));
    const HDC compatible = CreateCompatibleDC(desktop);
    std::wstring message;
    if (compatible == nullptr) {
        message = std::format(L"画面储存失败(G1)。({})" /* 原常量参考：0x00556640。 */, path);
    } else {
        const HBITMAP bitmap = CreateCompatibleBitmap(desktop, 640, 480);
        if (bitmap == nullptr) {
            message = std::format(L"画面储存失败(G2)。({})" /* 原常量参考：0x0055661C。 */, path);
        } else {
            const HGDIOBJ previous = SelectObject(compatible, bitmap);
            // BVT01 仍截取左上角逻辑 640×480，不能只截放大后的左上部分。
            const UINT dpi = platform::SessionGameDpi(window);
            const bool captured = dpi == USER_DEFAULT_SCREEN_DPI
                ? BitBlt(compatible, 0, 0, 640, 480, desktop, origin.x, origin.y, SRCCOPY) != FALSE
                : SetStretchBltMode(compatible, HALFTONE) != 0
                    && SetBrushOrgEx(compatible, 0, 0, nullptr)
                    && StretchBlt(compatible, 0, 0, 640, 480, desktop, origin.x, origin.y,
                        MulDiv(640, dpi, USER_DEFAULT_SCREEN_DPI),
                        MulDiv(480, dpi, USER_DEFAULT_SCREEN_DPI), SRCCOPY);
            if (!captured) {
                message = std::format(L"画面储存失败(G3)。({})" /* 原常量参考：0x005565F8。 */, path);
            } else {
                static_cast<void>(SelectObject(compatible, previous));
                if (GetDIBits(compatible, bitmap, 0, 480, pixels, &bitmapInfo, DIB_RGB_COLORS) == 0) {
                    message = std::format(L"画面储存失败(G4)。({})" /* 原常量参考：0x005565D4。 */, path);
                } else {
                    static_cast<void>(DeleteObject(bitmap));
                    // 保留原成功支路的释放参数及失败残留，详见截图局部适配裁决。
                    static_cast<void>(ReleaseDC(
                        reinterpret_cast<HWND>(platform::gLegacyWindow), compatible));
                    static_cast<void>(ReleaseDC(
                        reinterpret_cast<HWND>(platform::gLegacyWindow), desktop));
                    if (SaveScreenshotBitmap_453E80(pixels, 640, 480, path.c_str()) != 0) {
                        message = std::format(L"画面已储存。({})" /* 原常量参考：0x005565BC。 */, path);
                    } else {
                        message = std::format(L"画面储存失败(7)。({})" /* 原常量参考：0x00556598。 */, path);
                    }
                }
            }
        }
    }
    world::AppendChatMessage_44B050(session, message, 4, 3);
    std::free(pixels);
}

// 原函数：0x00503C80。
std::uint32_t TakeScreenshotThrottled_503C80(session::ClientSession& session)
{
    static std::uint64_t lastScreenshotTick = 0; // 原全局：0x00D68A78。
    const std::uint64_t now = platform::ReadTickCount64();
    if (lastScreenshotTick + 500u > now) {
        return static_cast<std::uint32_t>(now);
    }
    TakeScreenshot_453760(session);
    const std::uint64_t completed = platform::ReadTickCount64();
    lastScreenshotTick = completed;
    return static_cast<std::uint32_t>(completed);
}

// 原函数：0x0044C3C0。
void RendererDestroy_44C3C0() noexcept
{
    if (!SDL_IsMainThread()) {
        return;
    }
    // 16 位专用 PALDATA 不属于当前 32 位 CPU 后端。
    ReleaseTextureNodeSurfaces_44C408();
    DestroyCpuCacheSurfaces();
    ReleaseRendererTextureDevice();
    ReleaseRendererTextureInterface();
    ReleaseRendererPaletteBinding();
    DestroyCpuBackSurface();
    if (!DestroyRendererPresenter()) {
        return; // 后端销毁失败时保留 owner，供主线程重试销毁。
    }
    ReleaseRendererResources();
}

// 原4536D0：每项检查后继续，节点数量动态重读；CPU锁定不等于lost。
int IsLost_4536D0()
{
    const std::int32_t initialCount = gTextureNodeCount;
    int lost = 0;
    if (initialCount > 0) {
        std::int32_t index = 0;
        TextureNode* node = gTextureNodes.data();
        for (;;) {
            TextureSurface* const surface = node->surface;
            if (surface != nullptr) {
                SDL_Surface* const native = GetTextureSdlSurface(surface);
                if (native == nullptr || native->pixels == nullptr) {
                    lost = 1;
                }
            }
            const std::int32_t currentCount = gTextureNodeCount;
            ++index;
            ++node;
            if (index >= currentCount) {
                break;
            }
        }
    }
    TextureSurface* const temp = cg::render::gCpuTempSurface;
    if (temp != nullptr) {
        SDL_Surface* const native = GetTextureSdlSurface(temp);
        if (native == nullptr || native->pixels == nullptr) {
            lost = 1;
        }
    }
    SDL_Surface* const back = GetCpuBackSdlSurface();
    if (back != nullptr && back->pixels == nullptr) {
        lost = 1;
    }
    if (gRendererPresenter.IsLost()) {
        return 1;
    }
    return lost;
}

// 原 44C6B0：DX 合作级别探测在 SDL 后端映射为可尝试重建的门禁。
int TestCooperativeLevel_44C6B0()
{
    return SDL_IsMainThread()
        && GetWindowThreadProcessId(
               reinterpret_cast<HWND>(platform::gLegacyWindow), nullptr)
            == GetCurrentThreadId();
}

} // namespace cg::render
