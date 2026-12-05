#include "MyCraft/imgui.hpp"

#include <imgui.h>
#include <imgui_impl_sdl3.h>

#include "MyCraft/window.hpp"
#include "SDL3/SDL_video.h"

namespace mc::imgui {
namespace {

Window* g_window = nullptr;
Config g_config{};
float g_pixel_density = 1.0F;
bool g_initialized = false;

// 按像素密度重建字体图集。ImGui 的默认字体是 13px 位图，放大后必然糊，
// 所以这里直接以 font_size * density 重新生成。
void buildFonts(ImGuiIO& io) {
    io.Fonts->Clear();

    ImFontConfig font_config;
    font_config.SizePixels = g_config.font_size * g_pixel_density;
    font_config.OversampleH = 1;
    font_config.OversampleV = 1;
    font_config.PixelSnapH = true;
    io.Fonts->AddFontDefault(&font_config);
    io.Fonts->Build();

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
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    } else {
        io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
    }

    if (g_config.save_layout) {
        io.IniFilename = g_config.layout_path.c_str();
    } else {
        io.IniFilename = nullptr;
    }

    g_pixel_density = SDL_GetWindowPixelDensity(window.nativeHandle());
    if (g_pixel_density <= 0.0F) {
        g_pixel_density = 1.0F;
    }
    buildFonts(io);

    if (!ImGui_ImplSDL3_InitForOther(window.nativeHandle())) {
        ImGui::DestroyContext(context);
        g_window = nullptr;
        return false;
    }

    // ImGui 必须比业务代码先看到事件，否则拖窗口/输入法会抢焦点。
    window.setRawEventHandler([](const SDL_Event& event) {
        return ImGui_ImplSDL3_ProcessEvent(&event);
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

}  // namespace mc::imgui
