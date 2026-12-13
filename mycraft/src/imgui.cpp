#include "MyCraft/imgui.hpp"
#include "MyCraft/imgui_util.hpp"

#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_internal.h>

#include "MyCraft/window.hpp"
#include "SDL3/SDL_events.h"
#include "SDL3/SDL_video.h"

#include "MyCraft/core.hpp"

namespace mc::imgui {
namespace {

const Logger log{"imgui"};

Window* g_window = nullptr;
Config g_config{};
float g_pixel_density = 1.0F;
bool g_initialized = false;

// 按像素密度重建字体图集。ImGui 的默认字体是 13px 点阵，放大后必然糊，
// 所以优先加载调用方给的轮廓字体；没给才退回默认字体。
void buildFonts(ImGuiIO& io) {
    // 缩放必须在烘焙图集之前设定：图集是按"当前生效的字号"光栅化的，
    // 先 Build 再把 FontScaleMain 调大，得到的是 16px 位图被拉成 24px——糊。
    ImGui::GetStyle() = ImGuiStyle{};
    ImGui::GetStyle().FontScaleMain = g_pixel_density;
    ImGui::GetStyle().FontScaleDpi = 1.0F;
    ImGui::GetStyle().ScaleAllSizes(g_pixel_density);

    io.Fonts->Clear();

    ImFontConfig font_config;
    font_config.OversampleH = 2;
    font_config.OversampleV = 1;
    font_config.PixelSnapH = true;
    font_config.RasterizerDensity = g_pixel_density;

    ImFont* loaded = nullptr;
    if (!g_config.font_path.empty()) {
        // 用 ImGui 自己的文件读取：字体数据必须活到图集销毁，交给它管最省心。
        const ImWchar* ranges =
            g_config.font_cjk_ranges ? io.Fonts->GetGlyphRangesChineseSimplifiedCommon() : nullptr;
        loaded = io.Fonts->AddFontFromFileTTF(g_config.font_path.c_str(), g_config.font_size,
                                              &font_config, ranges);
        if (loaded == nullptr) {
            log.warn("font load failed, falling back to the built-in font: {}", g_config.font_path);
        }
    }
    if (loaded == nullptr) {
        font_config.SizePixels = g_config.font_size;
        io.Fonts->AddFontDefault(&font_config);
    }

    // 事件坐标已经是物理像素，因此 framebuffer scale 保持 1:1。
    io.DisplayFramebufferScale = ImVec2(1.0F, 1.0F);
}

}  // namespace

bool init(Window& window, const Config& config) {
    if (g_initialized) {
        return true;
    }
    if (!window.valid()) {
        return false;
    }

    g_window = &window;
    g_config = config;

    IMGUI_CHECKVERSION();
    ImGuiContext* context = ImGui::CreateContext();
    if (context == nullptr) {
        g_window = nullptr;
        return false;
    }
    ImGui::SetCurrentContext(context);

    ImGuiIO& io = ImGui::GetIO();
    if (g_config.enable_keyboard_nav) {
        io.ConfigFlags = mcOrFlags(io.ConfigFlags, ImGuiConfigFlags_NavEnableKeyboard);
    } else {
        // 清位：|= 的 mcOrFlags 不覆盖这种用法，这里逐个转 unsigned 再做取反与与。
        io.ConfigFlags = static_cast<ImGuiConfigFlags>(static_cast<unsigned>(io.ConfigFlags) &
                                                      ~static_cast<unsigned>(ImGuiConfigFlags_NavEnableKeyboard));
    }

    if (g_config.save_layout) {
        io.IniFilename = g_config.layout_path.c_str();
    } else {
        io.IniFilename = nullptr;
    }

    // UI 缩放取"系统显示比例"而不是 framebuffer 的像素密度：Windows 上
    // SDL_GetWindowSizeInPixels 与 SDL_GetWindowSize 相等，像素密度恒为 1，
    // 但用户把系统缩放设成 150% 时界面就该大 1.5 倍。
    g_pixel_density = SDL_GetWindowDisplayScale(window.nativeHandle());
    if (g_pixel_density <= 0.0F) {
        g_pixel_density = SDL_GetWindowPixelDensity(window.nativeHandle());
    }
    if (g_pixel_density <= 0.0F) {
        g_pixel_density = 1.0F;
    }
    buildFonts(io);
    log.info("style: FontScaleMain={:.2f} FontScaleDpi={:.2f} FontSizeBase={:.2f} ItemSpacing={:.2f}",
             ImGui::GetStyle().FontScaleMain, ImGui::GetStyle().FontScaleDpi,
             ImGui::GetStyle().FontSizeBase, ImGui::GetStyle().ItemSpacing.y);
    int logical_w = 0;
    int logical_h = 0;
    int pixel_w = 0;
    int pixel_h = 0;
    SDL_GetWindowSize(window.nativeHandle(), &logical_w, &logical_h);
    SDL_GetWindowSizeInPixels(window.nativeHandle(), &pixel_w, &pixel_h);
    log.info("font {}px, pixel density {:.2f}, display scale {:.2f}, logical {}x{}, pixels {}x{}",
             g_config.font_size, g_pixel_density, SDL_GetWindowDisplayScale(window.nativeHandle()),
             logical_w, logical_h, pixel_w, pixel_h);

    if (!ImGui_ImplSDL3_InitForOther(window.nativeHandle())) {
        ImGui::DestroyContext(context);
        g_window = nullptr;
        return false;
    }

    // ImGui 必须比业务代码先看到事件，否则拖窗口/输入法会抢焦点。
    //
    // 但"后端处理了"不等于"业务不该看到"：ImGui_ImplSDL3_ProcessEvent 对几乎所有
    // 鼠标键盘事件都返回 true，照它的返回值拦下来，游戏就永远收不到走路和视角输入
    // （症状是 UI 一切正常、画面纹丝不动）。真正该拦的判断依据是 WantCapture*，
    // 而且相对鼠标模式（游戏内）下视角优先，UI 不抢鼠标。
    window.setRawEventHandler([&window](const SDL_Event& event) {
        ImGui_ImplSDL3_ProcessEvent(&event);
        const ImGuiIO& io = ImGui::GetIO();
        const bool locked = window.relativeMouse();
        switch (event.type) {
            case SDL_EVENT_MOUSE_MOTION:
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
            case SDL_EVENT_MOUSE_WHEEL:
                return !locked && io.WantCaptureMouse;
            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP:
                return !locked && io.WantCaptureKeyboard;
            case SDL_EVENT_TEXT_INPUT:
                return true;  // 文本输入只归 ImGui，业务不需要
            default:
                // 窗口事件（关闭、改变尺寸、焦点）必须继续往下传，
                // 否则点关闭按钮没反应。
                return false;
        }
    });

    g_initialized = true;
    return true;
}

void shutdown() {
    if (!g_initialized) {
        return;
    }

    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();

    g_initialized = false;
    g_window = nullptr;
    g_config = Config{};
    g_pixel_density = 1.0F;
}

void newFrame() {
    if (!g_initialized) {
        return;
    }

    ImGui_ImplSDL3_NewFrame();

    // ImGui_ImplSDL3_NewFrame 用窗口逻辑尺寸填 DisplaySize，这里改回物理像素，
    // 保持与输入事件、渲染目标同一坐标系。
    if (g_window != nullptr && g_window->valid()) {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(static_cast<float>(g_window->width()),
                                static_cast<float>(g_window->height()));
    }

    ImGui::NewFrame();
}

void setPixelDensity(float density) {
    if (!g_initialized || density <= 0.0F) {
        return;
    }
    if (density == g_pixel_density) {
        return;
    }

    g_pixel_density = density;
    buildFonts(ImGui::GetIO());
}

bool initialized() noexcept { return g_initialized; }

void registerUserTexture(ImTextureData* texture) {
    if (!g_initialized || texture == nullptr) {
        return;
    }
    ImGui::RegisterUserTexture(texture);
}

void unregisterUserTexture(ImTextureData* texture) {
    if (texture == nullptr) {
        return;
    }
    ImGui::UnregisterUserTexture(texture);
}

}  // namespace mc::imgui
