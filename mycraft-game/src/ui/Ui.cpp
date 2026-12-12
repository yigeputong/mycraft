// Mycraft 客户端（新引擎）—— UI 绘制
//
// 从 src/client/ClientUI.cpp 逐行移植：只把数据来源换成 State / Actions / Frame，
// 不改界面结构与文案。旧文件仍由旧客户端使用，两边暂时并存。
//
// 为什么是一组匿名 namespace 函数：UI 没有需要跨调用保留的私有状态，
// 所有跨帧状态都在 State 里，函数之间只传引用，比一个只有静态成员的类更直白。

#include "game/ui/Ui.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>
#include <string>
#include <unordered_set>
#include <utility>

// 旧目标用 MYCRAFT_VERSION，新目标用 MYCRAFT_ENGINE_VERSION。
// 两个宏谁在就用谁，都没有时给个占位，保证单独编译 Ui.cpp 不会断。
#ifndef MYCRAFT_VERSION
#ifdef MYCRAFT_ENGINE_VERSION
#define MYCRAFT_VERSION MYCRAFT_ENGINE_VERSION
#else
#define MYCRAFT_VERSION "0.0.0"
#endif
#endif

namespace game::ui {

namespace {

// 物品图标：按方块 id 从 app 预先注册的图标图集里取格子。
// 图集缺失或物品不是方块时退回旧版纯灰块，避免出现空白槽。
void DrawItemIcon(ImDrawList* dl, const Frame& frame, const mc::GameData& data,
                  const mc::ItemStack& stack, const ImVec2& min, const ImVec2& size) {
    const ImVec2 max(min.x + size.x, min.y + size.y);
    if (frame.icon_sheet == nullptr || frame.icon_columns <= 0 || frame.icon_rows <= 0) {
        dl->AddRectFilled(min, max, IM_COL32(150, 150, 150, 255));
        return;
    }

    const mc::BlockId block = data.GetItem(stack.type).placeBlock;
    if (block == mc::AIR_ID || block == mc::UNKNOWN_ID) {
        dl->AddRectFilled(min, max, IM_COL32(150, 150, 150, 255));
        return;
    }

    const int columns = frame.icon_columns;
    const int rows = frame.icon_rows;
    const int column = static_cast<int>(block) % columns;
    const int row = static_cast<int>(block) / columns;
    if (row >= rows) {
        dl->AddRectFilled(min, max, IM_COL32(150, 150, 150, 255));
        return;
    }

    const ImVec2 uv0(static_cast<float>(column) / static_cast<float>(columns),
                     static_cast<float>(row) / static_cast<float>(rows));
    const ImVec2 uv1(static_cast<float>(column + 1) / static_cast<float>(columns),
                     static_cast<float>(row + 1) / static_cast<float>(rows));
    dl->AddImage(frame.icon_sheet->GetTexRef(), min, max, uv0, uv1);
}

// ==========================================
// UI 尺寸与颜色常量（基于 FontSize 动态缩放）
// ==========================================
constexpr float PADDING_RATIO = 1.0f;
constexpr float LEFT_PANEL_WIDTH_RATIO = 12.0f;
constexpr float ITEM_WIDTH_RATIO = 10.0f;
constexpr float BUTTON_HEIGHT_RATIO = 1.75f;
constexpr float MIN_BTN_WIDTH_RATIO = 6.0f;

// 移动端安全区比例
constexpr float SAFE_TOP_RATIO = 1.5f;
constexpr float SAFE_BOTTOM_RATIO = 2.5f;
constexpr float SAFE_SIDE_RATIO = 1.0f;

// 主题颜色
constexpr ImVec4 COLOR_ACCENT = ImVec4(0.20f, 0.80f, 0.80f, 1.00f);
constexpr ImVec4 COLOR_TEXT_ACTIVE = ImVec4(0.20f, 0.80f, 0.80f, 1.00f);
constexpr ImVec4 COLOR_TEXT_MUTED = ImVec4(0.60f, 0.60f, 0.60f, 1.00f);
constexpr ImVec4 COLOR_WARNING = ImVec4(1.00f, 0.80f, 0.20f, 1.00f);
constexpr ImVec4 COLOR_ERROR = ImVec4(1.00f, 0.30f, 0.30f, 1.00f);

// 翻译入口，key 缺失时原样显示 key，方便一眼看出漏翻。
const char* tr(const mc::GameData& data, std::string_view key) {
    return data.LangCStr(key);
}

// 格式化时间戳为可读字符串
std::string formatTimeAgo(std::int64_t timestamp, const mc::GameData& data) {
    if (timestamp <= 0)
        return std::string(data.Lang("time.never"));

    // 统一使用毫秒来计算，彻底规避不同平台 count() 精度不一致的问题
    auto now_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();

    std::int64_t diff_ms = static_cast<std::int64_t>(now_ms) - timestamp;
    if (diff_ms < 0)
        diff_ms = 0;  // 防止系统时间往回改导致负数

    std::int64_t diff_sec = diff_ms / 1000LL;

    if (diff_sec < 60)
        return data.LangF("time.just_now");
    if (diff_sec < 3600)
        return data.LangF("time.minutes_ago", diff_sec / 60);
    if (diff_sec < 86400)
        return data.LangF("time.hours_ago", diff_sec / 3600);
    return data.LangF("time.days_ago", diff_sec / 86400);
}

// 按像素宽度把文本截成一行，尾部补 "..."。
// 左面板只有 250px 左右，完整的启动失败原因常常是 2~7 行，
// 铺开会把按钮挤下去；这里只留一行，全文交给 tooltip。
std::string ellipsizeToWidth(const std::string& text, float maxWidth) {
    if (ImGui::CalcTextSize(text.c_str()).x <= maxWidth)
        return text;

    constexpr const char* kEllipsis = "...";
    const float ellipsisWidth = ImGui::CalcTextSize(kEllipsis).x;

    std::string out = text;
    while (!out.empty() && ImGui::CalcTextSize(out.c_str()).x + ellipsisWidth > maxWidth) {
        // 按 UTF-8 码点回退，避免把中文切成半个字符
        std::size_t cut = out.size() - 1;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) {
            --cut;
        }
        out.erase(cut);
    }
    return out + kEllipsis;
}

// ==========================================
// UI 辅助工具实现
// ==========================================
void drawTextWithShadow(ImDrawList* dl, ImVec2 pos, ImU32 color, const char* text) {
    // 获取当前的全局 Alpha（BeginDisabled 会把它调低）
    float alpha = ImGui::GetStyle().Alpha;

    // 处理阴影（应用 Alpha）
    ImVec4 shadowV = ImVec4(30.0f / 255.0f, 30.0f / 255.0f, 30.0f / 255.0f, alpha);
    ImU32 shadowColor = ImGui::ColorConvertFloat4ToU32(shadowV);

    // 处理文字（应用 Alpha）
    ImVec4 textV = ImGui::ColorConvertU32ToFloat4(color);
    textV.w *= alpha;
    ImU32 textColor = ImGui::ColorConvertFloat4ToU32(textV);

    // 字形是点阵位图，落在半像素上就会糊：位置取整、阴影偏移也取整（至少 1 像素）。
    const ImVec2 snapped(std::floor(pos.x), std::floor(pos.y));
    const float offset = std::max(1.0f, std::floor(ImGui::GetFontSize() * 0.1f));
    dl->AddText(ImVec2(snapped.x + offset, snapped.y + offset), shadowColor, text);
    dl->AddText(snapped, textColor, text);
}

bool drawButton(const char* label, ImVec2 size) {
    ImVec2 pos = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    bool clicked = ImGui::InvisibleButton(label, size);
    bool hovered = ImGui::IsItemHovered();
    bool active = ImGui::IsItemActive();

    // 获取当前的全局 Alpha
    float alpha = ImGui::GetStyle().Alpha;

    // 背景颜色计算（根据状态）
    ImVec4 bgV = ImVec4(0.39f, 0.39f, 0.39f, 1.0f);  // 100/255
    if (active)
        bgV = ImVec4(0.55f, 0.55f, 0.55f, 1.0f);  // 140/255
    else if (hovered)
        bgV = ImVec4(0.47f, 0.47f, 0.47f, 1.0f);  // 120/255

    // 应用 Alpha
    bgV.w *= alpha;
    ImU32 bgColor = ImGui::ColorConvertFloat4ToU32(bgV);

    dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), bgColor);

    float borderThickness = std::max(1.0f, ImGui::GetFontSize() * 0.1f);

    // 外边框（纯黑，应用 Alpha）
    ImVec4 outerV = ImVec4(0, 0, 0, alpha);
    dl->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), ImGui::ColorConvertFloat4ToU32(outerV), 0.0f, 0,
                borderThickness * 2.0f);

    // 内边框（应用 Alpha）
    ImVec4 innerV = (hovered || active) ? ImVec4(1.0f, 1.0f, 1.0f, alpha) : ImVec4(0.31f, 0.31f, 0.31f, alpha);
    ImU32 innerColor = ImGui::ColorConvertFloat4ToU32(innerV);

    dl->AddRect(ImVec2(pos.x + borderThickness, pos.y + borderThickness),
                ImVec2(pos.x + size.x - borderThickness, pos.y + size.y - borderThickness), innerColor, 0.0f, 0,
                borderThickness);

    ImVec2 textSize = ImGui::CalcTextSize(label);
    ImVec2 textPos = ImVec2(pos.x + (size.x - textSize.x) * 0.5f, pos.y + (size.y - textSize.y) * 0.5f);

    // 内部调用 drawTextWithShadow 已经自动处理了 Alpha
    drawTextWithShadow(dl, textPos, IM_COL32(255, 255, 255, 255), label);

    return clicked;
}

void drawRotatedText(ImDrawList* dl, ImVec2 center, const char* text, float angleRad, ImU32 color) {
    ImVec2 textSize = ImGui::CalcTextSize(text);
    ImVec2 pos = ImVec2(center.x - textSize.x * 0.5f, center.y - textSize.y * 0.5f);

    int vtxStart = dl->VtxBuffer.Size;
    float offset = ImGui::GetFontSize() * 0.1f;
    dl->AddText(ImVec2(pos.x + offset, pos.y + offset), IM_COL32(30, 30, 30, 255), text);
    dl->AddText(pos, color, text);
    int vtxEnd = dl->VtxBuffer.Size;

    float cosA = std::cos(angleRad);
    float sinA = std::sin(angleRad);

    for (int i = vtxStart; i < vtxEnd; ++i) {
        ImDrawVert& v = dl->VtxBuffer[i];
        float dx = v.pos.x - center.x;
        float dy = v.pos.y - center.y;
        v.pos.x = center.x + (dx * cosA - dy * sinA);
        v.pos.y = center.y + (dx * sinA + dy * cosA);
    }
}

[[maybe_unused]] void drawIsometricBlock(ImDrawList* dl, ImVec2 center, float size, mc::BlockId id,
                                         ImTextureID /*texId*/, const mc::GameData& reg) {
    if (id == mc::AIR_ID || id == mc::UNKNOWN_ID)
        return;

    const auto& def = reg.Get(id);
    std::string name = def.displayName;

    // 兼容处理：由于 ImGui 不支持直接采样 Texture Array，暂时用大色块代替
    ImU32 topColor = IM_COL32(150, 150, 150, 255);
    ImU32 sideColor = IM_COL32(100, 100, 100, 255);

    if (name.find("grass") != std::string::npos) {
        topColor = IM_COL32(88, 160, 70, 255);   // 草绿
        sideColor = IM_COL32(110, 75, 50, 255);  // 泥土棕
    } else if (name.find("dirt") != std::string::npos) {
        topColor = IM_COL32(110, 75, 50, 255);
        sideColor = IM_COL32(90, 60, 40, 255);
    } else if (name.find("sand") != std::string::npos) {
        topColor = IM_COL32(220, 210, 160, 255);
        sideColor = IM_COL32(190, 180, 130, 255);
    } else if (name.find("stone") != std::string::npos) {
        topColor = IM_COL32(128, 128, 128, 255);
        sideColor = IM_COL32(100, 100, 100, 255);
    } else if (name.find("torch") != std::string::npos) {
        topColor = IM_COL32(255, 200, 50, 255);
        sideColor = IM_COL32(150, 100, 50, 255);
    } else if (name.find("water") != std::string::npos) {
        topColor = IM_COL32(63, 118, 228, 255);
        sideColor = IM_COL32(40, 90, 180, 255);
    }

    float w = size * 0.5f;
    float h = size * 0.25f;
    float d = size * 0.5f;

    float cx = center.x;
    float cy = center.y;
    float totalHeight = h * 2 + d;
    float topY = cy - (totalHeight * 0.5f);
    float midY = topY + h;
    float botY = midY + h;

    // 左侧面
    dl->AddQuadFilled(ImVec2(cx - w, midY), ImVec2(cx, midY - h), ImVec2(cx, midY - h + d), ImVec2(cx - w, midY + d),
                      sideColor);
    // 右侧面
    dl->AddQuadFilled(ImVec2(cx, midY - h), ImVec2(cx + w, midY), ImVec2(cx + w, midY + d), ImVec2(cx, midY - h + d),
                      IM_COL32(80, 80, 80, 255));
    // 顶面
    dl->AddQuadFilled(ImVec2(cx, topY), ImVec2(cx + w, midY), ImVec2(cx, botY), ImVec2(cx - w, midY), topColor);
}

void drawMainMenu(State& state, Actions& actions, const Frame& frame, const mc::GameData& data) {
    ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    dl->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 160));

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##MainMenuRoot", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);

    float fontSize = ImGui::GetFontSize();
    float safeTop = 0.0f, safeBottom = 0.0f;
    if (frame.mobile) {
        safeTop = fontSize * SAFE_TOP_RATIO;
        safeBottom = fontSize * SAFE_BOTTOM_RATIO;
    }

    float menuWidth = fontSize * 15.0f;
    float buttonHeight = fontSize * 1.8f;
    float buttonGap = fontSize * 0.6f;

    float titleTextBaseWidth = ImGui::CalcTextSize("MYCRAFT").x;
    float desiredScale = 2.0f;
    if (titleTextBaseWidth * desiredScale > io.DisplaySize.x * 0.8f) {
        desiredScale = (io.DisplaySize.x * 0.8f) / titleTextBaseWidth;
    }

    // 字号取整：1.93 的动态字形按整数字号烘焙，2.0 倍缩放给出 32.0 才清晰，
    // 给 32.37 这种值会落到相邻档位再被拉伸，字就糊了。
    // 注意 PushFont 收的是"缩放前的基准字号"，全局 FontScaleMain 会再乘一次，
    // 所以这里必须用 FontSizeBase 而不是 GetFontSize()，否则标题会被放大两次。
    // 基准字号取 ImFont::LegacySize（AddFont 时传的 16），它不受全局缩放影响，
    // 正是 PushFont 想要的"缩放前字号"。style.FontSizeBase 可能是 0（表示跟随默认），
    // GetFontSize() 则已经乘过 FontScaleMain，两者都不能直接用。
    const float fontSizeBase = ImGui::GetFont()->LegacySize;
    const float titleFontSize =
        std::max(fontSizeBase, std::floor(fontSizeBase * desiredScale));

    ImGui::PushFont(ImGui::GetFont(), titleFontSize);
    ImVec2 titleSize = ImGui::CalcTextSize("MYCRAFT");
    ImGui::PopFont();

    float titleToButtonsSpace = fontSize * 2.0f;
    float totalButtonsHeight = buttonHeight * 3 + buttonGap * 2;
    float versionSpace = fontSize * 3.0f;
    float totalContentHeight = titleSize.y + titleToButtonsSpace + totalButtonsHeight + versionSpace;

    float usableHeight = io.DisplaySize.y - safeTop - safeBottom;
    float blockStartY = safeTop + (usableHeight - totalContentHeight) * 0.5f;
    if (blockStartY < safeTop + fontSize * 2.0f)
        blockStartY = safeTop + fontSize * 2.0f;

    float startX = (io.DisplaySize.x - menuWidth) * 0.5f;
    ImVec2 titlePos = ImVec2(std::floor((io.DisplaySize.x - titleSize.x) * 0.5f), std::floor(blockStartY));

    ImGui::PushFont(ImGui::GetFont(), titleFontSize);
    drawTextWithShadow(ImGui::GetWindowDrawList(), titlePos, IM_COL32(200, 200, 200, 255), "MYCRAFT");
    ImGui::PopFont();

    const char* splash = tr(data, "menu.splash");
    float splashAngle = -0.3f;
    ImVec2 splashCenter(titlePos.x + titleSize.x - fontSize * 2.0f,
                        titlePos.y + titleSize.y - fontSize * 0.15f);
    drawRotatedText(ImGui::GetWindowDrawList(), splashCenter, splash, splashAngle, IM_COL32(255, 255, 0, 255));

    float buttonsStartY = blockStartY + titleSize.y + titleToButtonsSpace;

    ImGui::SetCursorScreenPos(ImVec2(startX, buttonsStartY));
    if (drawButton(tr(data, "menu.single_player"), ImVec2(menuWidth, buttonHeight))) {
        if (actions.refresh_worlds) {
            actions.refresh_worlds();
        }
        state.state = GameState::WorldSelect;
    }

    ImGui::SetCursorScreenPos(ImVec2(startX, buttonsStartY + buttonHeight + buttonGap));
    if (drawButton(tr(data, "menu.multiplayer"), ImVec2(menuWidth, buttonHeight))) {
        state.show_multiplayer_dialog = true;
    }

    ImGui::SetCursorScreenPos(ImVec2(startX, buttonsStartY + (buttonHeight + buttonGap) * 2));
    if (drawButton(tr(data, "menu.options"), ImVec2(menuWidth * 0.48f, buttonHeight))) {
        state.menu_open = true;
    }
    ImGui::SetCursorScreenPos(ImVec2(startX + menuWidth * 0.52f, buttonsStartY + (buttonHeight + buttonGap) * 2));
    if (drawButton(tr(data, "menu.quit"), ImVec2(menuWidth * 0.48f, buttonHeight))) {
        state.should_quit = true;
    }

    // 启动失败原因：单行显示，鼠标悬停看完整内容。
    // 完整原因（例如缺少哪几个方块该怎么修）放在 tooltip 里，面板高度不随文案变化。
    if (!state.status_text.empty()) {
        ImGui::Spacing();
        const float availableWidth = ImGui::GetContentRegionAvail().x;
        const std::string oneLine = ellipsizeToWidth(state.status_text, availableWidth);
        ImGui::TextColored(COLOR_ERROR, "%s", oneLine.c_str());

        if (oneLine != state.status_text && ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
            ImGui::TextUnformatted(state.status_text.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }

    float bottomTextY = io.DisplaySize.y - safeBottom - fontSize * 1.5f;
    const char* versionStr = "Mycraft v" MYCRAFT_VERSION;
    ImVec2 versionSize = ImGui::CalcTextSize(versionStr);
    ImGui::GetWindowDrawList()->AddText(ImVec2((io.DisplaySize.x - versionSize.x) * 0.5f, bottomTextY),
                                        IM_COL32(150, 150, 150, 255), versionStr);

    ImGui::End();

    // 多人弹窗
    if (state.show_multiplayer_dialog)
        ImGui::OpenPopup(tr(data, "connect.title"));
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(fontSize * 25.0f, 0), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal(tr(data, "connect.title"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        // 0.5.0 还没有联机实现：输入框和连接按钮全部禁用，并说清楚原因。
        // 让玩家点下去只得到一句"连接失败"比直接标灰更糟。
        ImGui::TextWrapped(tr(data, "connect.unavailable"));
        ImGui::Spacing();
        ImGui::BeginDisabled(true);
        ImGui::InputText(tr(data, "connect.address"), &state.ip_buffer);
        ImGui::InputInt(tr(data, "connect.port"), &state.port_input);
        ImGui::Spacing();
        ImGui::Button(tr(data, "connect.connect"), ImVec2(fontSize * 6.0f, buttonHeight));
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(tr(data, "connect.cancel"), ImVec2(fontSize * 6.0f, buttonHeight))) {
            state.show_multiplayer_dialog = false;
            state.status_text.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void drawWorldSelectMenu(State& state, Actions& actions, const Frame& frame, const mc::GameData& data) {
    ImGuiIO& io = ImGui::GetIO();
    ImDrawList* bg_dl = ImGui::GetBackgroundDrawList();
    bg_dl->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 180));

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##WorldSelectRoot", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);

    const float fontSize = ImGui::GetFontSize();
    ImGuiStyle& style = ImGui::GetStyle();
    float spacing = style.ItemSpacing.x;  // 统一使用全局的 ItemSpacing 作为间隙

    float safeTop = 0.0f, safeBottom = 0.0f, safeSide = 0.0f;
    if (frame.mobile) {
        safeTop = fontSize * SAFE_TOP_RATIO;
        safeBottom = fontSize * SAFE_BOTTOM_RATIO;
        safeSide = fontSize * SAFE_SIDE_RATIO;
    }

    ImVec2 rootPos(safeSide + fontSize, safeTop + fontSize);
    ImVec2 rootSize(io.DisplaySize.x - (safeSide + fontSize) * 2.0f,
                    io.DisplaySize.y - safeTop - safeBottom - fontSize * 2.0f);

    float leftPanelWidth = fontSize * LEFT_PANEL_WIDTH_RATIO;
    float rightPanelWidth = rootSize.x - leftPanelWidth - spacing;

    // =========================================================
    // 左侧控制面板
    // =========================================================
    ImGui::SetCursorScreenPos(rootPos);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(spacing, spacing));
    ImGui::BeginChild("##LeftPanel", ImVec2(leftPanelWidth, rootSize.y), true, ImGuiWindowFlags_NoScrollbar);
    {
        // 1. 顶部信息区
        if (!state.selected_world_id.empty()) {
            auto it = std::find_if(state.saved_worlds.begin(), state.saved_worlds.end(),
                                   [&](const auto& w) { return w.id == state.selected_world_id; });

            if (it != state.saved_worlds.end()) {
                ImGui::PushTextWrapPos(leftPanelWidth - spacing * 2.0f);
                ImGui::TextColored(COLOR_ACCENT, "%s", it->name.c_str());
                ImGui::Spacing();
                ImGui::TextColored(ImVec4(0.8f, 0.8f, 0.8f, 1.0f), "%s", data.LangF("world.seed", it->seed).c_str());
                ImGui::TextColored(ImVec4(0.8f, 0.8f, 0.8f, 1.0f), "%s",
                                   data.LangF("world.last_played", formatTimeAgo(it->last_played, data)).c_str());
                ImGui::PopTextWrapPos();
            }
        } else {
            ImGui::TextDisabled("%s", tr(data, "world.no_selection"));
        }

        // 启动失败原因：必须画在面板内部。
        // 旧代码用 rootPos.y - fontSize * 2 定位，那是内容区上方，早被窗口裁掉了。
        if (!state.status_text.empty()) {
            ImGui::Spacing();
            ImGui::PushTextWrapPos(leftPanelWidth - spacing * 4.0f);
            ImGui::TextColored(COLOR_ERROR, "%s", state.status_text.c_str());
            ImGui::PopTextWrapPos();
        }

        // 2. 底部按钮区
        float btnHeight = fontSize * 2.5f;
        float btnGap = fontSize * 0.5f;  // ★ 把间隙调小
        float totalBtnHeight = (btnHeight * 4.0f) + (btnGap * 3.0f);

        float contentBottomY = ImGui::GetWindowContentRegionMax().y;
        float startY = contentBottomY - totalBtnHeight;

        if (ImGui::GetCursorPosY() > startY) {
            startY = ImGui::GetCursorPosY();
        }

        ImGui::SetCursorPosY(startY);
        float btnWidth = ImGui::GetContentRegionAvail().x;
        bool hasSelection = !state.selected_world_id.empty();

        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(spacing, btnGap));

        // 按钮 1: Play
        ImGui::BeginDisabled(!hasSelection);
        if (drawButton(tr(data, "world.play"), ImVec2(btnWidth, btnHeight))) {
            if (actions.play_world && actions.play_world(state.selected_world_id)) {
                if (actions.enter_game) {
                    actions.enter_game();
                }
            }
        }
        ImGui::EndDisabled();

        // 按钮 2: Create a New World
        if (drawButton(tr(data, "world.create"), ImVec2(btnWidth, btnHeight))) {
            state.show_new_world_dialog = true;
            state.new_world_name.clear();
            state.new_world_seed.clear();
        }

        // 按钮 3: Delete World
        ImGui::BeginDisabled(!hasSelection);
        if (drawButton(tr(data, "world.delete"), ImVec2(btnWidth, btnHeight))) {
            state.world_to_delete = state.selected_world_id;
            state.show_delete_confirm_dialog = true;
        }
        ImGui::EndDisabled();

        // 按钮 4: Back to Menu
        if (drawButton(tr(data, "world.back"), ImVec2(btnWidth, btnHeight))) {
            if (actions.back_to_menu) {
                actions.back_to_menu();
            }
            state.state = GameState::MainMenu;
            state.selected_world_id.clear();
            state.status_text.clear();
        }

        ImGui::PopStyleVar();  // 恢复 ItemSpacing
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();  // 恢复 WindowPadding

    // =========================================================
    // 右侧世界列表区
    // =========================================================
    ImGui::SetCursorScreenPos(ImVec2(rootPos.x + leftPanelWidth + spacing, rootPos.y));
    ImGui::BeginChild("##RightPanel", ImVec2(rightPanelWidth, rootSize.y), true);
    {
        ImGui::SetCursorPos(ImVec2(spacing, spacing));
        ImGui::SetNextItemWidth(rightPanelWidth - spacing * 2.0f);
        ImGui::InputTextWithHint("##Search", tr(data, "world.search"), &state.search_buffer);

        ImGui::Separator();
        ImGui::Spacing();

        ImGui::BeginChild("##ListScroll", ImVec2(0, 0), false);
        {
            ImDrawList* dl = ImGui::GetWindowDrawList();

            std::string searchStr = state.search_buffer;
            std::transform(searchStr.begin(), searchStr.end(), searchStr.begin(), ::tolower);

            for (std::size_t i = 0; i < state.saved_worlds.size(); ++i) {
                const auto& meta = state.saved_worlds[i];

                std::string worldNameStr = meta.name;
                std::transform(worldNameStr.begin(), worldNameStr.end(), worldNameStr.begin(), ::tolower);
                if (!searchStr.empty() && worldNameStr.find(searchStr) == std::string::npos) {
                    continue;
                }

                float itemHeight = fontSize * 4.5f;
                float itemWidth = ImGui::GetContentRegionAvail().x;
                ImGui::PushID(static_cast<int>(i));

                ImVec2 cardPos = ImGui::GetCursorScreenPos();
                if (ImGui::InvisibleButton("##card", ImVec2(itemWidth, itemHeight))) {
                    state.selected_world_id = meta.id;
                    state.status_text.clear();
                }

                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {
                    state.selected_world_id = meta.id;
                    if (actions.play_world && actions.play_world(state.selected_world_id)) {
                        if (actions.enter_game) {
                            actions.enter_game();
                        }
                    }
                }

                bool hovered = ImGui::IsItemHovered();
                bool selected = (state.selected_world_id == meta.id);

                ImU32 cardBg = selected ? IM_COL32(80, 80, 80, 255)
                                        : (hovered ? IM_COL32(60, 60, 60, 255) : IM_COL32(30, 30, 30, 255));
                dl->AddRectFilled(cardPos, ImVec2(cardPos.x + itemWidth, cardPos.y + itemHeight), cardBg);

                if (selected) {
                    dl->AddRect(cardPos, ImVec2(cardPos.x + itemWidth, cardPos.y + itemHeight),
                                IM_COL32(255, 255, 255, 255), 0.0f, 0, 3.0f);
                }

                float textX = cardPos.x + spacing;
                dl->AddText(ImVec2(textX, cardPos.y + fontSize * 0.8f), IM_COL32(255, 255, 255, 255),
                            meta.name.c_str());

                std::string details = data.LangF("world.summary", meta.seed, formatTimeAgo(meta.last_played, data));
                dl->AddText(ImVec2(textX, cardPos.y + fontSize * 2.5f), IM_COL32(200, 200, 200, 255), details.c_str());

                ImGui::Dummy(ImVec2(0, fontSize * 0.5f));
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
    }
    ImGui::EndChild();

    ImGui::End();

    // =========================================================
    // 弹窗管理
    // =========================================================
    if (state.show_new_world_dialog)
        ImGui::OpenPopup(tr(data, "world.create"));
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(tr(data, "world.create"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        // 加一点内边距，让界面不那么挤
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8, 8));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 12));

        ImGui::TextUnformatted(tr(data, "world.name_label"));
        ImGui::SetNextItemWidth(fontSize * 20.0f);
        ImGui::InputText("##WorldName", &state.new_world_name);

        ImGui::Spacing();

        ImGui::TextUnformatted(tr(data, "world.seed_label"));
        ImGui::SetNextItemWidth(fontSize * 20.0f);
        ImGui::InputText("##WorldSeed", &state.new_world_seed);

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (ImGui::Button(tr(data, "world.create_btn"), ImVec2(fontSize * 8.0f, fontSize * 2.5f))) {
            if (actions.create_world) {
                std::string newId = actions.create_world(state.new_world_name, state.new_world_seed);
                if (!newId.empty()) {
                    if (actions.refresh_worlds) {
                        actions.refresh_worlds();
                    }
                    state.selected_world_id = newId;
                    state.status_text.clear();
                    state.show_new_world_dialog = false;
                    ImGui::CloseCurrentPopup();
                } else {
                    state.status_text = tr(data, "world.failed_create");
                }
            }
        }
        ImGui::SameLine();
        if (ImGui::Button(tr(data, "world.cancel"), ImVec2(fontSize * 8.0f, fontSize * 2.5f))) {
            state.show_new_world_dialog = false;
            state.status_text.clear();
            ImGui::CloseCurrentPopup();
        }

        ImGui::PopStyleVar(2);
        ImGui::EndPopup();
    }

    if (state.show_delete_confirm_dialog) {
        ImGui::OpenPopup(tr(data, "world.delete"));
    }
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(tr(data, "world.delete"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(COLOR_ERROR, "%s", tr(data, "world.delete_confirm"));
        ImGui::TextUnformatted(tr(data, "world.delete_warning"));
        ImGui::Spacing();

        if (ImGui::Button(tr(data, "world.delete_btn"), ImVec2(fontSize * 8.0f, fontSize * 2.5f))) {
            const bool deleted = actions.delete_world && actions.delete_world(state.world_to_delete);
            if (deleted) {
                if (actions.refresh_worlds) {
                    actions.refresh_worlds();
                }
                if (state.selected_world_id == state.world_to_delete) {
                    state.selected_world_id.clear();
                }
                state.status_text.clear();
            } else {
                state.status_text = tr(data, "world.failed_delete");
            }
            state.show_delete_confirm_dialog = false;
            state.world_to_delete.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr(data, "world.cancel"), ImVec2(fontSize * 8.0f, fontSize * 2.5f))) {
            state.show_delete_confirm_dialog = false;
            state.world_to_delete.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void drawSettingsMenu(State& state, Actions& actions, const Frame& frame, const mc::GameData& data) {
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.08f, 0.08f, 0.09f, 0.98f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.12f, 0.12f, 0.14f, 0.85f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.90f, 0.90f, 0.90f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.20f, 0.22f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.25f, 0.25f, 0.28f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.15f, 0.15f, 0.17f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_CheckMark, COLOR_ACCENT);
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, COLOR_ACCENT);
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(0.30f, 0.90f, 0.90f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.20f, 0.80f, 0.80f, 0.20f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.20f, 0.80f, 0.80f, 0.30f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);

    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##SettingsRoot", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);

    const float fontSize = ImGui::GetFontSize();
    const float padding = fontSize * PADDING_RATIO;
    const float buttonHeight = fontSize * BUTTON_HEIGHT_RATIO;
    const float leftWidth = fontSize * LEFT_PANEL_WIDTH_RATIO;

    float safeTop = 0.0f, safeBottom = 0.0f, safeSide = 0.0f;
    if (frame.mobile) {
        safeTop = fontSize * SAFE_TOP_RATIO;
        safeBottom = fontSize * SAFE_BOTTOM_RATIO;
        safeSide = fontSize * SAFE_SIDE_RATIO;
    }

    // 统一四周边距
    const float marginX = padding + safeSide;
    const float marginY = padding + safeTop;

    // ==========================================
    // 1. 顶部工具栏 (占满整行，两端严格对齐 marginX)
    // ==========================================
    ImGui::SetCursorPos(ImVec2(marginX, marginY));

    const char* leftBtnText =
        (state.state == GameState::Playing) ? tr(data, "options.save_quit") : tr(data, "options.back_to_menu");
    float leftBtnWidth = ImGui::CalcTextSize(leftBtnText).x + padding * 2.0f;
    if (leftBtnWidth < fontSize * ITEM_WIDTH_RATIO)
        leftBtnWidth = fontSize * ITEM_WIDTH_RATIO;
    if (ImGui::Button(leftBtnText, ImVec2(leftBtnWidth, buttonHeight))) {
        if (state.state == GameState::Playing)
            state.return_to_menu_pending = true;
        else
            state.menu_open = false;
    }

    ImGui::SameLine();
    float applyWidth = ImGui::CalcTextSize(tr(data, "options.apply")).x + padding * 2.0f;
    if (applyWidth < fontSize * MIN_BTN_WIDTH_RATIO)
        applyWidth = fontSize * MIN_BTN_WIDTH_RATIO;
    if (ImGui::Button(tr(data, "options.apply"), ImVec2(applyWidth, buttonHeight))) {
        state.apply_pending = true;
        if (actions.save_settings) {
            actions.save_settings();
        }
    }

    ImGui::SameLine();
    float doneWidth = ImGui::CalcTextSize(tr(data, "options.done")).x + padding * 2.0f;
    if (doneWidth < fontSize * MIN_BTN_WIDTH_RATIO)
        doneWidth = fontSize * MIN_BTN_WIDTH_RATIO;
    if (ImGui::Button(tr(data, "options.done"), ImVec2(doneWidth, buttonHeight))) {
        state.apply_pending = true;
        state.menu_open = false;
        if (actions.save_settings) {
            actions.save_settings();
        }
    }

    // 搜索框和 X 按钮
    ImGui::SameLine();
    float currentX = ImGui::GetCursorPosX();
    float xBtnWidth = buttonHeight;
    float rightEdgeX = io.DisplaySize.x - marginX - xBtnWidth;  // X按钮左边界
    float searchWidth = rightEdgeX - ImGui::GetStyle().ItemSpacing.x - currentX;

    if (searchWidth > fontSize * 5.0f) {
        float calculatedFramePaddingY = (buttonHeight - fontSize) * 0.5f;
        if (calculatedFramePaddingY < 0.0f)
            calculatedFramePaddingY = 0.0f;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            ImVec2(ImGui::GetStyle().FramePadding.x, calculatedFramePaddingY));
        ImGui::SetNextItemWidth(searchWidth);
        static std::string searchBuf;
        ImGui::InputTextWithHint("##Search", tr(data, "options.search"), &searchBuf);
        ImGui::PopStyleVar();
        ImGui::SameLine();
    } else {
        ImGui::SetCursorPosX(rightEdgeX);
    }

    if (ImGui::Button("X", ImVec2(xBtnWidth, buttonHeight)))
        state.menu_open = false;

    ImGui::Separator();
    ImGui::Spacing();

    // ==========================================
    // 2. 主体内容区 (搬用 WorldSelectMenu 的等宽绝对定位方案)
    // ==========================================
    const float contentStartY = ImGui::GetCursorPosY();
    // 留出底部安全区及边距 (使用 marginY 或 marginX 保持一致)
    float contentHeight = io.DisplaySize.y - contentStartY - (padding + safeBottom);
    if (contentHeight < fontSize * LEFT_PANEL_WIDTH_RATIO)
        contentHeight = fontSize * LEFT_PANEL_WIDTH_RATIO;

    float spacing = ImGui::GetStyle().ItemSpacing.x;
    // 右侧面板严格等宽计算：屏幕宽度 - (左边距 * 2) - 左侧面板宽度 - 中间间距
    float rightPanelWidth = io.DisplaySize.x - (marginX * 2.0f) - leftWidth - spacing;
    if (rightPanelWidth < 0.0f)
        rightPanelWidth = 0.0f;

    // 给子窗口加上统一的内边距，避免内部文字/滚动条贴边框
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding, padding));

    // 左侧面板
    ImGui::SetCursorPos(ImVec2(marginX, contentStartY));
    ImGui::BeginChild("##LeftPanel", ImVec2(leftWidth, contentHeight), true, ImGuiWindowFlags_NoScrollbar);
    {
        ImGui::Spacing();
        auto DrawTab = [&](const char* label, int tabId) {
            if (state.settings_tab == tabId)
                ImGui::PushStyleColor(ImGuiCol_Text, COLOR_TEXT_ACTIVE);
            else
                ImGui::PushStyleColor(ImGuiCol_Text, COLOR_TEXT_MUTED);
            if (ImGui::Selectable(label, state.settings_tab == tabId))
                state.settings_tab = tabId;
            ImGui::PopStyleColor();
        };
        DrawTab(tr(data, "options.video"), 0);
        DrawTab(tr(data, "options.audio"), 1);
        DrawTab(tr(data, "options.controls"), 2);
        DrawTab(tr(data, "options.language"), 3);
        DrawTab(tr(data, "options.about"), 4);
    }
    ImGui::EndChild();

    // 右侧面板
    ImGui::SetCursorPos(ImVec2(marginX + leftWidth + spacing, contentStartY));
    ImGui::BeginChild("##RightPanel", ImVec2(rightPanelWidth, contentHeight), true);
    {
        // 新引擎把"窗口配置"与"引擎窗口配置"并成同一份，wcfg 和 ecfg 指向同一个结构；
        // 旧代码里再写一次 engine.GetConfig().window.apitype 的冗余行因此删掉。
        auto& wcfg = frame.window;
        auto& rcfg = frame.render;
        auto& ecfg = frame.window;

        // 获取内部可用宽度（剔除滚动条和 Padding）
        float innerAvailWidth = ImGui::GetContentRegionAvail().x;

        // 比例分配：标签占 40%，控件占剩余空间（扣除间距），实现右侧严格对齐
        const float textOffset = innerAvailWidth * 0.40f;
        const float controlWidth = innerAvailWidth - textOffset - ImGui::GetStyle().ItemSpacing.x;
        const float textWrapWidth = innerAvailWidth;

        if (state.settings_tab == 0) {
            ImGui::Spacing();
            ImGui::TextUnformatted(tr(data, "options.video.render_distance"));
            ImGui::SameLine(textOffset);
            ImGui::SetNextItemWidth(controlWidth);
            // 单位进标签，格式串只留 %d —— 翻译文本永远不当格式串。
            // 上限跟 app 里的 kMaxViewDistance 一致：没有 LOD，再大只是几十万区块的全精度网格。
            ImGui::SliderInt("##rd", &state.render_distance, 2, 8, "%d");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr(data, "options.video.render_distance_tooltip"));
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // LOD 已实现：勾选后远景用低模环带，距离上限仍是原生视距的 16 倍。
            ImGui::Checkbox(tr(data, "options.video.enable_lod"), &state.enable_lod);
            ImGui::BeginDisabled(!state.enable_lod);
            ImGui::TextUnformatted(tr(data, "options.video.lod_distance"));
            ImGui::SameLine(textOffset);
            ImGui::SetNextItemWidth(controlWidth);
            ImGui::InputInt("##lrd", &state.lod_render_distance, 1, 10);
            int minLodDist = state.render_distance;
            int maxLodDist = state.render_distance * 16;
            if (state.lod_render_distance < minLodDist)
                state.lod_render_distance = minLodDist;
            if (state.lod_render_distance > maxLodDist)
                state.lod_render_distance = maxLodDist;
            ImGui::EndDisabled();
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::TextUnformatted(tr(data, "options.video.fullscreen"));
            ImGui::SameLine(textOffset);
            bool fs = wcfg.fullscreen;
            if (ImGui::Checkbox("##fs", &fs)) {
                wcfg.fullscreen = fs;
                // 窗口切换是即时的；把值写回设置页，跟着一起落盘。
                if (actions.set_fullscreen) {
                    actions.set_fullscreen(fs);
                }
                state.apply_pending = true;
            }
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::TextUnformatted(tr(data, "options.video.vsync"));
            ImGui::SameLine(textOffset);
            if (ImGui::Checkbox("##vsync", &wcfg.vsync))
                state.apply_pending = true;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr(data, "options.video.vsync_tooltip"));
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // AO 强度：改的是地形片元的 push constant，不用重建网格。
            ImGui::TextUnformatted(tr(data, "options.video.ambient_occlusion"));
            ImGui::SameLine(textOffset);
            {
                bool ao = rcfg.m_aoStrength > 0.5f;
                if (ImGui::Checkbox("##ao", &ao)) {
                    rcfg.m_aoStrength = ao ? 1.0f : 0.0f;
                    state.apply_pending = true;
                }
            }
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // mipmap：0 = 不生成，1..4 = 逐级降采样；改完重建图集纹理
            // （图集保持 16px，最多 5 级）。
            ImGui::TextUnformatted(tr(data, "options.video.mipmap_levels"));
            ImGui::SameLine(textOffset);
            ImGui::SetNextItemWidth(controlWidth);
            if (ImGui::SliderInt("##mipmap", &rcfg.mipmapLevels, 0, 4, "%d")) {
                state.apply_pending = true;
            }
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // 各向异性：与 mipmap 一样只重建图集；1x 等价于关闭。
            ImGui::TextUnformatted(tr(data, "options.video.anisotropic"));
            ImGui::SameLine(textOffset);
            if (ImGui::Checkbox("##aniso", &rcfg.enableAnisotropic)) {
                state.apply_pending = true;
            }
            if (rcfg.enableAnisotropic) {
                ImGui::TextUnformatted(tr(data, "options.video.aniso_level"));
                ImGui::SameLine(textOffset);
                ImGui::SetNextItemWidth(controlWidth);
                const char* anisoItems[] = {"2x", "4x", "8x", "16x"};
                int anisoIndex = 3;
                if (rcfg.maxAnisotropy <= 2.0f)
                    anisoIndex = 0;
                else if (rcfg.maxAnisotropy <= 4.0f)
                    anisoIndex = 1;
                else if (rcfg.maxAnisotropy <= 8.0f)
                    anisoIndex = 2;
                if (ImGui::Combo("##anisolevel", &anisoIndex, anisoItems, IM_ARRAYSIZE(anisoItems))) {
                    static constexpr float anisoValues[] = {2.0f, 4.0f, 8.0f, 16.0f};
                    rcfg.maxAnisotropy = anisoValues[anisoIndex];
                    state.apply_pending = true;
                }
            }

            ImGui::Spacing();
            ImGui::PushTextWrapPos(textWrapWidth);
            ImGui::TextColored(COLOR_WARNING, "%s", tr(data, "options.video.texture_restart_note"));
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::TextUnformatted(tr(data, "options.video.fov"));
            ImGui::SameLine(textOffset);
            ImGui::SetNextItemWidth(controlWidth);
            ImGui::SliderFloat("##fov", &rcfg.fov, 30.0f, 120.0f, "%.0f");
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            const char* apiDesc = tr(data, "options.video.api_desc_default");
            ImVec4 descColor = ImVec4(0.8f, 0.8f, 0.8f, 1.0f);
            if (ecfg.apitype == RenderApi::Vulkan) {
                apiDesc = tr(data, "options.video.api_desc_vulkan");
                descColor = COLOR_WARNING;
            }
            ImGui::PushTextWrapPos(textWrapWidth);
            ImGui::TextColored(descColor, "%s", apiDesc);
            ImGui::PopTextWrapPos();
            ImGui::Spacing();

            ImGui::TextUnformatted(tr(data, "options.video.api"));
            ImGui::SameLine(textOffset);
            ImGui::SetNextItemWidth(controlWidth);
            int currentApi = static_cast<int>(ecfg.apitype);
            const char* apiItems[] = {
                tr(data, "options.video.api_default"),
                tr(data, "options.video.api_opengl"),
                tr(data, "options.video.api_vulkan"),
            };
            if (ImGui::Combo("##api", &currentApi, apiItems, IM_ARRAYSIZE(apiItems))) {
                wcfg.apitype = static_cast<RenderApi>(currentApi);
                state.api_changed = true;
            }
            if (state.api_changed)
                ImGui::TextColored(COLOR_ERROR, "%s", tr(data, "options.video.api_restart"));
            ImGui::Dummy(ImVec2(0, fontSize * 2.0f));
        } else if (state.settings_tab == 1) {
            ImGui::Spacing();
            ImGui::TextDisabled("%s", tr(data, "options.audio.coming_soon"));
        } else if (state.settings_tab == 2) {
            ImGui::Spacing();

            // "自动" 后面挂当前生效的模式：括号里的词也来自语言表
            std::string autoLabel(tr(data, "options.controls.auto"));
            autoLabel += " (";
            autoLabel += (state.active_input_mode == InputMode::Touch) ? tr(data, "options.controls.touch")
                                                                       : tr(data, "options.controls.keyboard");
            autoLabel += ')';

            const char* modes[] = {autoLabel.c_str(), tr(data, "options.controls.keyboard"),
                                   tr(data, "options.controls.touch")};
            int currentMode = static_cast<int>(state.input_mode);
            ImGui::TextUnformatted(tr(data, "options.controls.input_pref"));
            ImGui::SameLine(textOffset);
            ImGui::SetNextItemWidth(controlWidth);
            if (ImGui::Combo("##inputmode", &currentMode, modes, IM_ARRAYSIZE(modes))) {
                state.input_mode = static_cast<InputMode>(currentMode);
                if (state.input_mode != InputMode::Auto) {
                    state.active_input_mode = state.input_mode;
                }
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            bool showTouchSettings =
                (state.input_mode == InputMode::Touch) ||
                (state.input_mode == InputMode::Auto && state.active_input_mode == InputMode::Touch);
            if (showTouchSettings) {
                ImGui::TextUnformatted(tr(data, "options.controls.touch_sensitivity"));
                ImGui::SameLine(textOffset);
                ImGui::SetNextItemWidth(controlWidth);
                ImGui::SliderFloat("##touchsens", &state.touch_sensitivity, 0.05f, 0.50f, "%.2f");

                ImGui::Spacing();
                ImGui::TextUnformatted(tr(data, "options.controls.touch_deadzone"));
                ImGui::SameLine(textOffset);
                ImGui::SetNextItemWidth(controlWidth);
                ImGui::SliderFloat("##touchdeadzone", &state.touch_deadzone, 0.0f, 20.0f, "%.0f px");

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                if (ImGui::Button(tr(data, "options.controls.edit_layout"), ImVec2(controlWidth, buttonHeight))) {
                    state.is_editing_layout = true;
                    state.menu_open = false;
                }
            } else {
                ImGui::TextDisabled("%s", tr(data, "options.controls.touch_hidden"));
            }

            // 键位绑定：点一下动作右侧的按钮，再按新键（由调用方在事件里接住）。
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            ImGui::TextUnformatted("Keyboard");
            ImGui::Spacing();
            for (auto& [action, key] : state.key_bindings) {
                ImGui::PushID(action.c_str());
                ImGui::TextUnformatted(action.c_str());
                ImGui::SameLine(textOffset);
                const bool rebinding = state.rebinding_action == action;
                const std::string label = rebinding ? "Press a key..." : key;
                if (ImGui::Button(label.c_str(), ImVec2(controlWidth * 0.5f, buttonHeight))) {
                    state.rebinding_action = rebinding ? std::string{} : action;
                }
                ImGui::PopID();
            }
            ImGui::Dummy(ImVec2(0, fontSize * 2.0f));
        } else if (state.settings_tab == 3) {
            ImGui::Spacing();
            ImGui::TextColored(COLOR_ACCENT, "%s", tr(data, "options.language_title"));
            ImGui::Separator();
            ImGui::Spacing();
            ImGui::TextWrapped("%s", tr(data, "options.language_note"));
            ImGui::Spacing();

            // 语言表全部在启动时已载入内存，切换只是换查表目标，不需要重启。
            for (const std::string& code : state.languages) {
                const std::string labelKey = "language." + code;
                const char* label = tr(data, labelKey);
                const bool active = state.language == code;
                if (active)
                    ImGui::PushStyleColor(ImGuiCol_Text, COLOR_TEXT_ACTIVE);
                if (ImGui::Selectable(label, active)) {
                    if (actions.set_language)
                        actions.set_language(code);
                }
                if (active)
                    ImGui::PopStyleColor();
            }
            if (state.languages.empty())
                ImGui::TextDisabled("%s", tr(data, "options.language_none"));

            ImGui::Dummy(ImVec2(0, fontSize * 2.0f));
        } else if (state.settings_tab == 4) {
            ImGui::Spacing();
            ImGui::TextColored(COLOR_ACCENT, "Mycraft Engine v" MYCRAFT_VERSION);
            ImGui::Separator();
            ImGui::Spacing();
            ImGui::Text("%s", tr(data, "options.about.repository"));
            ImGui::SameLine();
            ImGui::TextLinkOpenURL("yigeputong/mycraft", "https://github.com/yigeputong/mycraft");
            ImGui::Spacing();
            ImGui::Text("%s", tr(data, "options.about.credits"));
            ImGui::Spacing();

            auto LinkItem = [](const char* name, const char* repo, const char* url) {
                ImGui::BulletText("%s", name);
                ImGui::SameLine();
                ImGui::TextLinkOpenURL(repo, url);
            };
            LinkItem("SDL3", "libsdl-org/SDL", "https://github.com/libsdl-org/SDL");
            LinkItem("Dear ImGui", "ocornut/imgui", "https://github.com/ocornut/imgui");
            LinkItem("glad (GL/GLES Loader)", "Dav1dde/glad", "https://github.com/Dav1dde/glad");
            LinkItem("glm (OpenGL Mathematics)", "g-truc/glm", "https://github.com/g-truc/glm");
            LinkItem("Vulkan SDK", "KhronosGroup/Vulkan-SDK", "https://github.com/KhronosGroup/Vulkan-SDK");
            LinkItem("Volk (Vulkan Meta-loader)", "zeux/volk", "https://github.com/zeux/volk");
            LinkItem("VulkanMemoryAllocator", "GPUOpen/VulkanMemoryAllocator",
                     "https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator");
            LinkItem("Assimp (3D Model Loader)", "assimp/assimp", "https://github.com/assimp/assimp");
            LinkItem("nlohmann/json", "nlohmann/json", "https://github.com/nlohmann/json");
            LinkItem("SDL_image", "libsdl-org/SDL_image", "https://github.com/libsdl-org/SDL_image");
            LinkItem("SDL_net", "libsdl-org/SDL_net", "https://github.com/libsdl-org/SDL_net");
            LinkItem("libiconv", "GNU libiconv", "https://savannah.gnu.org/projects/libiconv/");
            LinkItem("vcpkg (C++ Package Manager)", "microsoft/vcpkg", "https://github.com/microsoft/vcpkg");
            ImGui::Spacing();
            ImGui::TextColored(COLOR_TEXT_MUTED, "%s", tr(data, "options.about.footer"));
            ImGui::Dummy(ImVec2(0, fontSize * 2.0f));
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();  // 恢复 WindowPadding

    ImGui::End();
    ImGui::PopStyleVar(5);
    ImGui::PopStyleColor(11);
}

void drawHud(State& state, const Frame& frame, const mc::GameData& data) {
    ImGuiIO& io = ImGui::GetIO();
    float fontSize = ImGui::GetFontSize();
    float safeTop = 0.0f, safeBottom = 0.0f, safeSide = 0.0f;
    if (frame.mobile) {
        safeTop = fontSize * SAFE_TOP_RATIO;
        safeBottom = fontSize * SAFE_BOTTOM_RATIO;
        safeSide = fontSize * SAFE_SIDE_RATIO;
    }
    ImDrawList* dl = ImGui::GetForegroundDrawList();

    // 统一从 State 取本地玩家状态，避免 Debug 段多处判空
    const glm::vec3 playerPos = state.has_local_player ? state.player_position : glm::vec3(0.0f);
    const float playerYaw = state.has_local_player ? state.player_yaw : 0.0f;
    const float playerPitch = state.has_local_player ? state.player_pitch : 0.0f;

    if (!state.inventory_open) {
        ImVec2 center(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);
        float LEN = fontSize * 0.6f, THICK = fontSize * 0.15f, GAP = fontSize * 0.15f;
        ImU32 color = IM_COL32(255, 255, 255, 200);
        dl->AddLine(ImVec2(center.x - GAP - LEN, center.y), ImVec2(center.x - GAP, center.y), color, THICK);
        dl->AddLine(ImVec2(center.x + GAP, center.y), ImVec2(center.x + GAP + LEN, center.y), color, THICK);
        dl->AddLine(ImVec2(center.x, center.y - GAP - LEN), ImVec2(center.x, center.y - GAP), color, THICK);
        dl->AddLine(ImVec2(center.x, center.y + GAP), ImVec2(center.x, center.y + GAP + LEN), color, THICK);

        if (state.ray_hit.hit) {
            // 旧代码在这里调 GetBlockAt；现在由调用方按 ray_hit 查好放进 ray_target_block。
            mc::BlockId targetId = state.ray_target_block;
            if (targetId != mc::AIR_ID && targetId != mc::UNKNOWN_ID) {
                const std::string& name = data.Get(targetId).displayName;
                ImVec2 textSize = ImGui::CalcTextSize(name.c_str());
                ImVec2 textPos = ImVec2(center.x - textSize.x * 0.5f, center.y + GAP + LEN + fontSize * 0.5f);
                dl->AddRectFilled(ImVec2(textPos.x - 4, textPos.y - 2),
                                  ImVec2(textPos.x + textSize.x + 4, textPos.y + textSize.y + 2),
                                  IM_COL32(0, 0, 0, 150));
                dl->AddText(textPos, IM_COL32(255, 255, 255, 255), name.c_str());
            }
        }
    }

    float SLOT = fontSize * 3.5f;
    float GAP_ITEM = fontSize * 0.3f;
    float totalW = kHotbarSize * SLOT + (kHotbarSize - 1) * GAP_ITEM;
    float startX = (io.DisplaySize.x - totalW) * 0.5f;
    float y = io.DisplaySize.y - SLOT - safeBottom - fontSize * 1.5f;

    const mc::ItemId dirtItem = data.GetItemForBlock(data.Get("mycraft:dirt").id);
    const mc::ItemId grassItem = data.GetItemForBlock(data.Get("mycraft:grass_block").id);
    const mc::ItemId sandItem = data.GetItemForBlock(data.Get("mycraft:sand").id);
    const mc::ItemId stoneItem = data.GetItemForBlock(data.Get("mycraft:stone").id);

    // drawHud 没有 ImGui::Begin 包裹，
    // 不能调用 InvisibleButton 等需要窗口上下文的 API。
    // 这里改为直接通过鼠标坐标和触摸点手动判定点击，彻底消除 FallbackWindow。
    ImVec2 mousePos = ImGui::GetIO().MousePos;
    bool isMouseClicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::GetIO().WantCaptureMouse;

    // 查找是否有新的触摸点落在了物品栏区域（针对移动端）
    ImVec2 touchClickPos(-1.0f, -1.0f);
    if (state.active_input_mode == InputMode::Touch) {
        for (const auto& t : state.touches) {
            if (t.active && !t.prev_active) {
                touchClickPos = ImVec2(t.pos.x * io.DisplaySize.x, t.pos.y * io.DisplaySize.y);
                break;
            }
        }
    }

    for (int i = 0; i < kHotbarSize; ++i) {
        float x = startX + static_cast<float>(i) * (SLOT + GAP_ITEM);
        ImVec2 p0(x, y), p1(x + SLOT, y + SLOT);

        // 手动点击命中判定
        bool clicked = false;
        if (isMouseClicked) {
            if (mousePos.x >= p0.x && mousePos.x <= p1.x && mousePos.y >= p0.y && mousePos.y <= p1.y) {
                clicked = true;
            }
        }
        if (touchClickPos.x >= 0.0f) {
            if (touchClickPos.x >= p0.x && touchClickPos.x <= p1.x && touchClickPos.y >= p0.y &&
                touchClickPos.y <= p1.y) {
                clicked = true;
            }
        }

        if (clicked) {
            state.hotbar_index = static_cast<std::uint8_t>(i);
        }

        ImU32 bg = (i == state.hotbar_index) ? IM_COL32(255, 255, 255, 200) : IM_COL32(0, 0, 0, 120);
        dl->AddRectFilled(p0, p1, bg);
        dl->AddRect(p0, p1, IM_COL32(255, 255, 255, 255), 0, 0, 2.0f);

        // 从合并后的 inventory 读取前 9 格
        const auto& slot = state.inventory[i];
        if (slot.isEmpty())
            continue;

        const float inset = SLOT * 0.15f;
        DrawItemIcon(dl, frame, data, slot, ImVec2(p0.x + inset, p0.y + inset),
                     ImVec2(SLOT - inset * 2.0f, SLOT - inset * 2.0f));

        // 数量仍然用右上角小字；图标本身已经能看出是什么方块。
        if (slot.count > 1) {
            char cnt[8];
            std::snprintf(cnt, sizeof(cnt), "%d", slot.count);
            const ImVec2 cntSize = ImGui::CalcTextSize(cnt);
            dl->AddText(ImVec2(x + SLOT - cntSize.x - 2.0f, y + fontSize * 0.15f),
                        IM_COL32(255, 255, 255, 255), cnt);
        }
    }

    if (state.show_debug) {
        auto DrawLineBgLeft = [&](float x, float y, ImU32 color, const char* fmt, ...) {
            char buf[512];
            va_list args;
            va_start(args, fmt);
            vsnprintf(buf, sizeof(buf), fmt, args);
            va_end(args);
            ImVec2 textSize = ImGui::CalcTextSize(buf);
            dl->AddRectFilled(ImVec2(x - 4, y - 1), ImVec2(x + textSize.x + 4, y + textSize.y + 1),
                              IM_COL32(0, 0, 0, 130));
            dl->AddText(ImVec2(x, y), color, buf);
        };
        auto DrawLineBgRight = [&](float rightX, float y, ImU32 color, const char* fmt, ...) {
            char buf[512];
            va_list args;
            va_start(args, fmt);
            vsnprintf(buf, sizeof(buf), fmt, args);
            va_end(args);
            ImVec2 textSize = ImGui::CalcTextSize(buf);
            float x = rightX - textSize.x;
            dl->AddRectFilled(ImVec2(x - 4, y - 1), ImVec2(rightX + 4, y + textSize.y + 1), IM_COL32(0, 0, 0, 130));
            dl->AddText(ImVec2(x, y), color, buf);
        };

        float dbgY = safeTop + fontSize * 0.5f;
        float lineHeight = ImGui::GetTextLineHeight() + 4.0f;
        ImU32 white = IM_COL32(255, 255, 255, 255), green = IM_COL32(85, 255, 85, 255),
              yellow = IM_COL32(255, 255, 85, 255);

        float leftX = safeSide + fontSize * 0.8f;
        DrawLineBgLeft(leftX, dbgY, green, "Mycraft v" MYCRAFT_VERSION);
        dbgY += lineHeight;
        DrawLineBgLeft(leftX, dbgY, white, "%.0f fps | Frame: %.2f ms", state.fps, state.frame_ms);
        dbgY += lineHeight;
        DrawLineBgLeft(leftX, dbgY, white, "Server tick: %.2f ms", state.server_tick_ms);
        dbgY += lineHeight;
        dbgY += lineHeight * 0.5f;

        // ★ 玩家位置
        int bx = (int)std::floor(playerPos.x);
        int by = (int)std::floor(playerPos.y);
        int bz = (int)std::floor(playerPos.z);
        DrawLineBgLeft(leftX, dbgY, white, "XYZ: %.2f / %.2f / %.2f", playerPos.x, playerPos.y, playerPos.z);
        dbgY += lineHeight;
        DrawLineBgLeft(leftX, dbgY, white, "Block: %d, %d, %d", bx, by, bz);
        dbgY += lineHeight;
        DrawLineBgLeft(leftX, dbgY, white, "Chunk: %d, %d", bx >> 4, bz >> 4);
        dbgY += lineHeight;
        // ★ 玩家朝向
        DrawLineBgLeft(leftX, dbgY, white, "Yaw / Pitch: %.1f / %.1f", playerYaw, playerPitch);
        dbgY += lineHeight;
        dbgY += lineHeight * 0.5f;

        DrawLineBgLeft(leftX, dbgY, white, "Data Chunks: %zu", state.world_chunk_count);
        dbgY += lineHeight;
        DrawLineBgLeft(leftX, dbgY, white, "Requests In Flight: %zu", state.world_requests_in_flight);
        dbgY += lineHeight;
        if (state.server_running)
            DrawLineBgLeft(leftX, dbgY, white, "Server Chunks: %zu", state.server_chunk_count);
        dbgY += lineHeight;
        dbgY += lineHeight * 0.5f;

        DrawLineBgLeft(leftX, dbgY, white, "Native Distance: %d chunks", state.render_distance);
        dbgY += lineHeight;
        if (state.enable_lod) {
            DrawLineBgLeft(leftX, dbgY, yellow, "LOD Distance: %d chunks", state.lod_render_distance);
            dbgY += lineHeight;
            DrawLineBgLeft(leftX, dbgY, yellow, "LOD Units: %zu", state.lod_unit_count);
            dbgY += lineHeight;
        } else {
            DrawLineBgLeft(leftX, dbgY, yellow, "LOD: Disabled");
            dbgY += lineHeight;
        }
        dbgY += lineHeight * 0.5f;

        DrawLineBgLeft(leftX, dbgY, white, "Player ID: %u", state.client_id);
        dbgY += lineHeight;

        int hh = static_cast<int>(state.time_of_day);
        int mm = static_cast<int>((state.time_of_day - static_cast<float>(hh)) * 60.0f);
        DrawLineBgLeft(leftX, dbgY, white, "Time: %02d:%02d", hh, mm);
        dbgY += lineHeight;

        DrawLineBgLeft(leftX, dbgY, green, "Seed: %u", state.world_seed);
        dbgY += lineHeight;

        float rightX = io.DisplaySize.x - safeSide - fontSize * 0.8f;
        dbgY = safeTop + fontSize * 0.5f;
        DrawLineBgRight(rightX, dbgY, white, "Backend: %s", state.device_info.backend.c_str());
        dbgY += lineHeight;
        DrawLineBgRight(rightX, dbgY, white, "GPU: %s", state.device_info.device_name.c_str());
        dbgY += lineHeight;
        DrawLineBgRight(rightX, dbgY, white, "Vendor: %s", state.device_info.vendor.c_str());
        dbgY += lineHeight;
        DrawLineBgRight(rightX, dbgY, white, "API: %s", state.device_info.api_version.c_str());
        dbgY += lineHeight;
        DrawLineBgRight(rightX, dbgY, white, "Driver: %s", state.device_info.driver_version.c_str());
        dbgY += lineHeight;
        DrawLineBgRight(rightX, dbgY, white, "Shader: %s", state.device_info.shading_language.c_str());
    }

    // 在线玩家列表（Tab 切换）：居中面板，列出自己与服务器上的其他人。
    if (state.show_player_list && !state.online_players.empty()) {
        const int count = static_cast<int>(state.online_players.size());
        const float lineHeight = fontSize * 1.35f;
        const float panelWidth = 220.0f;
        const float panelHeight = static_cast<float>(count + 1) * lineHeight + lineHeight;
        const ImVec2 panelMin(io.DisplaySize.x * 0.5f - panelWidth * 0.5f, safeTop + fontSize * 1.5f);
        const ImVec2 panelMax(panelMin.x + panelWidth, panelMin.y + panelHeight);
        dl->AddRectFilled(panelMin, panelMax, IM_COL32(0, 0, 0, 140));
        dl->AddRect(panelMin, panelMax, IM_COL32(255, 255, 255, 110));
        float nameY = panelMin.y + lineHeight * 0.5f;
        char header[64];
        std::snprintf(header, sizeof(header), "Players: %d", count);
        dl->AddText(ImVec2(panelMin.x + fontSize * 0.6f, nameY), IM_COL32(255, 255, 80, 255), header);
        nameY += lineHeight;
        for (const std::string& name : state.online_players) {
            dl->AddText(ImVec2(panelMin.x + fontSize * 0.6f, nameY), IM_COL32(255, 255, 255, 255),
                        name.c_str());
            nameY += lineHeight;
        }
    }
}

void drawInventory(State& state, Actions& actions, const Frame& frame, const mc::GameData& data) {
    if (!state.inventory_open)
        return;

    ImGuiIO& io = ImGui::GetIO();
    io.MouseDrawCursor = true;

    // 居中显示
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.95f);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20, 20));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.12f, 0.12f, 0.14f, 0.98f));
    ImGui::PushStyleColor(ImGuiCol_Border, COLOR_ACCENT);

    // 标题随语言变，但 ### 后面的 ID 固定，窗口身份不跟着语言漂
    const std::string inventoryTitle = std::string(tr(data, "inventory.title")) + "###inventory";
    if (ImGui::Begin(inventoryTitle.c_str(), nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        const float SLOT_SIZE = 50.0f;
        const float GAP = 4.0f;
        ImDrawList* dl = ImGui::GetWindowDrawList();

        auto DrawSlot = [&](int slotIndex) {
            ImGui::PushID(slotIndex);
            ImVec2 pos = ImGui::GetCursorScreenPos();

            // 背景与边框
            dl->AddRectFilled(pos, ImVec2(pos.x + SLOT_SIZE, pos.y + SLOT_SIZE), IM_COL32(40, 40, 40, 255));
            dl->AddRect(pos, ImVec2(pos.x + SLOT_SIZE, pos.y + SLOT_SIZE), IM_COL32(100, 100, 100, 255), 0.0f, 0, 2.0f);

            ImGui::InvisibleButton("##slot", ImVec2(SLOT_SIZE, SLOT_SIZE));
            bool hovered = ImGui::IsItemHovered();

            if (hovered) {
                dl->AddRect(pos, ImVec2(pos.x + SLOT_SIZE, pos.y + SLOT_SIZE), IM_COL32_WHITE, 0.0f, 0, 2.0f);
            }

            auto& inv = state.inventory[slotIndex];
            auto& held = state.held_item_stack;

            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                if (held.isEmpty()) {
                    held = inv;
                    inv = {};
                } else if (inv.isEmpty()) {
                    inv = held;
                    held = {};
                } else if (inv.type == held.type && inv.count < inv.getMaxStackSize()) {
                    const int move = std::min(inv.getMaxStackSize() - inv.count, held.count);
                    inv.count += move;
                    held.count -= move;
                    if (held.count <= 0)
                        held = {};
                } else {
                    std::swap(inv, held);
                }
                if (actions.send_click_container) {
                    actions.send_click_container(static_cast<std::int16_t>(slotIndex), 0, 0);
                }
            } else if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                if (held.isEmpty()) {
                    int half = (inv.count + 1) / 2;
                    held = inv;
                    held.count = half;
                    inv.count -= half;
                    if (inv.count <= 0)
                        inv = {};
                } else if (inv.isEmpty()) {
                    int half = (held.count + 1) / 2;
                    inv = held;
                    inv.count = half;
                    held.count -= half;
                    if (held.count <= 0)
                        held = {};
                } else if (inv.type == held.type && inv.count < inv.getMaxStackSize()) {
                    inv.count++;
                    held.count--;
                    if (held.count <= 0)
                        held = {};
                }
                if (actions.send_click_container) {
                    actions.send_click_container(static_cast<std::int16_t>(slotIndex), 1, 0);
                }
            }

            if (!inv.isEmpty()) {
                float inset = SLOT_SIZE * 0.15f;
                DrawItemIcon(dl, frame, data, inv, ImVec2(pos.x + inset, pos.y + inset),
                             ImVec2(SLOT_SIZE - inset * 2.0f, SLOT_SIZE - inset * 2.0f));

                if (inv.count > 1) {
                    char cnt[8];
                    std::snprintf(cnt, sizeof(cnt), "%d", inv.count);
                    ImVec2 cntSize = ImGui::CalcTextSize(cnt);
                    dl->AddText(ImVec2(pos.x + SLOT_SIZE - cntSize.x - 4.0f, pos.y + SLOT_SIZE - cntSize.y - 4.0f),
                                IM_COL32_WHITE, cnt);
                }
            }
            ImGui::PopID();
            ImGui::SameLine(0, GAP);
        };

        // 1. 绘制主背包 27 格 (索引 9~35)
        ImGui::TextDisabled("%s", tr(data, "inventory.main"));

        // ★ 增加右上角的关闭按钮
        ImGui::SameLine();
        // 计算网格总宽度：9 * 50 + 8 * 4 = 482。推到最右侧
        float gridWidth = 9 * SLOT_SIZE + 8 * GAP;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + gridWidth - 24.0f - GAP);
        if (ImGui::Button("X", ImVec2(24.0f, 24.0f))) {
            state.inventory_open = false;
            // 如果关闭时鼠标还拿着东西，强制塞回背包或丢弃
            if (!state.held_item_stack.isEmpty()) {
                bool placed = false;
                for (int i = 0; i < kInventorySize; ++i) {
                    if (state.inventory[i].isEmpty()) {
                        state.inventory[i] = state.held_item_stack;
                        state.held_item_stack = {};
                        placed = true;
                        if (actions.send_click_container) {
                            actions.send_click_container(static_cast<std::int16_t>(i), 0, 0);  // 发包给服务端
                        }
                        break;
                    }
                }
                if (!placed) {
                    if (actions.send_click_container) {
                        actions.send_click_container(-1, 0, 4);  // 背包满了，丢出
                    }
                    state.held_item_stack = {};
                }
            }
        }

        ImGui::Spacing();
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 9; ++col) {
                DrawSlot(9 + row * 9 + col);
            }
            ImGui::NewLine();
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        // 2. 绘制快捷栏 9 格 (索引 0~8)
        ImGui::TextDisabled("%s", tr(data, "inventory.hotbar"));
        ImGui::Spacing();
        for (int col = 0; col < 9; ++col) {
            DrawSlot(col);
        }

        // 3. 绘制鼠标跟随物品
        if (!state.held_item_stack.isEmpty()) {
            ImVec2 mousePos = io.MousePos;
            float inset = SLOT_SIZE * 0.3f;
            DrawItemIcon(dl, frame, data, state.held_item_stack,
                         ImVec2(mousePos.x - inset, mousePos.y - inset),
                         ImVec2(inset * 2.0f, inset * 2.0f));

            if (state.held_item_stack.count > 1) {
                char cnt[8];
                std::snprintf(cnt, sizeof(cnt), "%d", state.held_item_stack.count);
                dl->AddText(ImVec2(mousePos.x + inset, mousePos.y + inset), IM_COL32_WHITE, cnt);
            }
        }
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    io.MouseDrawCursor = false;
}

void processTouchInputAndDrawOverlay(State& state, Actions& actions, const Frame& frame, const mc::GameData& data) {
    if (state.inventory_open || state.menu_open) {
        return;
    }

    if (state.active_input_mode != InputMode::Touch && !state.is_editing_layout) {
        return;
    }

    // 统一从 State 取本地玩家，读写朝向/飞行模式
    if (!state.has_local_player) {
        return;
    }

    ImGuiIO& io = ImGui::GetIO();
    ImVec2 sz = io.DisplaySize;
    ImDrawList* fgDraw = ImGui::GetForegroundDrawList();

    // 记录哪些触摸点已经被虚拟按键消耗
    std::unordered_set<std::int64_t> consumedTouches;

    // 1. 绘制并处理虚拟按键
    for (std::size_t i = 0; i < state.virtual_buttons.size(); ++i) {
        auto& btn = state.virtual_buttons[i];
        ImVec2 center(btn.pos.x * sz.x, btn.pos.y * sz.y);
        float rad = btn.radius * sz.x;
        bool isHovered = false;
        bool isActive = false;

        // 视觉层的动态标签
        std::string labelToShow = btn.label;
        if (btn.action_name == "Jump" && state.player_fly_mode)
            labelToShow = "升";

        if (state.is_editing_layout) {
            ImGui::SetCursorScreenPos(ImVec2(center.x - rad, center.y - rad));
            ImGui::InvisibleButton(("##vbtn" + std::to_string(i)).c_str(), ImVec2(rad * 2.0f, rad * 2.0f));
            isHovered = ImGui::IsItemHovered();
            isActive = ImGui::IsItemActive();

            if (isActive) {
                ImVec2 delta = io.MouseDelta;
                btn.pos.x += delta.x / sz.x;
                btn.pos.y += delta.y / sz.y;
                btn.pos.x = glm::clamp(btn.pos.x, 0.05f, 0.95f);
                btn.pos.y = glm::clamp(btn.pos.y, 0.05f, 0.95f);
            }
        } else {
            // 正常模式：仅遍历 Touch 点
            for (const auto& t : state.touches) {
                if (!t.active)
                    continue;
                ImVec2 touchPos(t.pos.x * sz.x, t.pos.y * sz.y);
                float dx = touchPos.x - center.x;
                float dy = touchPos.y - center.y;
                if (dx * dx + dy * dy < rad * rad) {
                    consumedTouches.insert(t.finger_id);
                    isActive = true;

                    // 针对特殊 UI 按键（触发型）：只在手指按下的第一帧触发，防止按住时频繁翻转
                    if (btn.action_name == "OpenMenu") {
                        if (!t.prev_active) {
                            state.menu_open = true;
                        }
                    } else if (btn.action_name == "OpenBackpack") {
                        if (!t.prev_active) {
                            state.inventory_open = !state.inventory_open;
                        }
                    } else if (btn.action_name == "ToggleFly") {
                        if (!t.prev_active) {
                            // 与键盘输入对齐：翻转飞行模式并清空速度/残差，交给回调写回 ECS
                            state.player_fly_mode = !state.player_fly_mode;
                            if (actions.set_player_fly_mode) {
                                actions.set_player_fly_mode(state.player_fly_mode);
                            }
                        }
                    } else {
                        // 持续型按键（Jump, Dig, Place, Sneak）继续走持续注入
                        if (actions.inject_action) {
                            actions.inject_action(btn.action_name, true);
                        }
                    }
                    break;
                }
            }
        }

        // 绘制按键视觉
        ImU32 color = state.is_editing_layout ? IM_COL32(255, 100, 100, 120) : IM_COL32(0, 0, 0, 60);
        if (isActive)
            color = IM_COL32(255, 255, 255, 80);
        else if (isHovered)
            color = IM_COL32(255, 255, 255, 50);

        fgDraw->AddCircleFilled(center, rad, color);
        fgDraw->AddCircle(center, rad, IM_COL32(255, 255, 255, 150), 32, 2.0f);

        ImVec2 textSize = ImGui::CalcTextSize(labelToShow.c_str());
        fgDraw->AddText(ImVec2(center.x - textSize.x * 0.5f, center.y - textSize.y * 0.5f), IM_COL32_WHITE,
                        labelToShow.c_str());
    }

    // 2. 处理摇杆和视角
    float baseRadius = sz.x * 0.12f;
    float stickRadius = sz.x * 0.05f;

    // 计算快捷栏的顶部 Y 坐标，防止摇杆抢占点击
    float fontSize = ImGui::GetFontSize();
    float safeBottom = frame.mobile ? fontSize * SAFE_BOTTOM_RATIO : 0.0f;
    float SLOT = fontSize * 3.5f;
    // 在快捷栏上方留出 20px 的缓冲带，只要手指点到这个区域以下，就绝对不触发摇杆
    float hotbarTopY = sz.y - SLOT - safeBottom - fontSize * 1.5f - 20.0f;

    if (!state.is_editing_layout) {
        // ================= 正常游玩模式 =================
        state.left_touch_id = -1;

        for (const auto& t : state.touches) {
            if (!t.active || consumedTouches.contains(t.finger_id))
                continue;

            ImVec2 touchPos(t.pos.x * sz.x, t.pos.y * sz.y);
            float pxDeltaX = t.delta.x * sz.x;
            float pxDeltaY = t.delta.y * sz.y;

            if (t.pos.x < 0.5f) {
                // 如果触摸点在底部的快捷栏区域，直接跳过，不当作摇杆处理
                if (touchPos.y > hotbarTopY) {
                    continue;
                }

                // 左屏虚拟摇杆
                if (state.left_touch_id == -1) {
                    state.left_touch_id = static_cast<int>(t.finger_id);
                    if (!t.prev_active) {
                        state.joystick_origin_px = {touchPos.x, touchPos.y};
                    }
                }
                if (state.left_touch_id == t.finger_id) {
                    state.joystick_current_px = {touchPos.x, touchPos.y};
                    float diffX = touchPos.x - state.joystick_origin_px.x;
                    float diffY = touchPos.y - state.joystick_origin_px.y;
                    float maxRadius = baseRadius;

                    float lenSqr = diffX * diffX + diffY * diffY;
                    if (lenSqr > maxRadius * maxRadius) {
                        float len = std::sqrt(lenSqr);
                        diffX = (diffX / len) * maxRadius;
                        diffY = (diffY / len) * maxRadius;
                    }
                    if (actions.inject_move_dir) {
                        actions.inject_move_dir(glm::vec2(diffX / maxRadius, -diffY / maxRadius));
                    }
                }
            } else {
                // 右屏视角滑动（写 State，由调用方在 draw 之后同步回 ECS）
                float lenSqr = pxDeltaX * pxDeltaX + pxDeltaY * pxDeltaY;
                if (lenSqr > state.touch_deadzone * state.touch_deadzone) {
                    state.player_yaw += pxDeltaX * state.touch_sensitivity;
                    state.player_pitch -= pxDeltaY * state.touch_sensitivity;
                    state.player_pitch = glm::clamp(state.player_pitch, -89.0f, 89.0f);
                }
            }
        }

        // 绘制摇杆
        if (state.left_touch_id == -1) {
            // 没触摸时：画在固定位置
            ImVec2 defaultCenter(state.joystick_base_pos.x * sz.x, state.joystick_base_pos.y * sz.y);
            fgDraw->AddCircleFilled(defaultCenter, baseRadius, IM_COL32(255, 255, 255, 20));
            fgDraw->AddCircle(defaultCenter, baseRadius, IM_COL32(255, 255, 255, 60), 32, 2.0f);
            fgDraw->AddCircleFilled(defaultCenter, stickRadius, IM_COL32(255, 255, 255, 60));
        } else {
            // 有触摸时：画在手指按下的动态位置
            fgDraw->AddCircleFilled(ImVec2(state.joystick_origin_px.x, state.joystick_origin_px.y), baseRadius,
                                    IM_COL32(255, 255, 255, 40));
            fgDraw->AddCircle(ImVec2(state.joystick_origin_px.x, state.joystick_origin_px.y), baseRadius,
                              IM_COL32(255, 255, 255, 100), 32, 2.0f);
            fgDraw->AddCircleFilled(ImVec2(state.joystick_current_px.x, state.joystick_current_px.y), stickRadius,
                                    IM_COL32(255, 255, 255, 150));
        }
    } else {
        // ================= 编辑布局模式 =================
        // 允许拖拽摇杆的默认位置
        ImVec2 center(state.joystick_base_pos.x * sz.x, state.joystick_base_pos.y * sz.y);

        ImGui::SetCursorScreenPos(ImVec2(center.x - baseRadius, center.y - baseRadius));
        ImGui::InvisibleButton("##joystick_base", ImVec2(baseRadius * 2.0f, baseRadius * 2.0f));

        bool isHovered = ImGui::IsItemHovered();
        bool isActive = ImGui::IsItemActive();

        if (isActive) {
            state.joystick_base_pos.x += io.MouseDelta.x / sz.x;
            state.joystick_base_pos.y += io.MouseDelta.y / sz.y;
            // 限制在左半屏内，防止拖到右边影响按钮
            state.joystick_base_pos.x = glm::clamp(state.joystick_base_pos.x, 0.05f, 0.45f);
            state.joystick_base_pos.y = glm::clamp(state.joystick_base_pos.y, 0.05f, 0.95f);
            center = ImVec2(state.joystick_base_pos.x * sz.x, state.joystick_base_pos.y * sz.y);
        }

        ImU32 color = IM_COL32(255, 100, 100, 120);
        if (isActive)
            color = IM_COL32(255, 255, 255, 80);
        else if (isHovered)
            color = IM_COL32(255, 255, 255, 50);

        fgDraw->AddCircleFilled(center, baseRadius, color);
        fgDraw->AddCircle(center, baseRadius, IM_COL32(255, 255, 255, 150), 32, 2.0f);
        fgDraw->AddCircleFilled(center, stickRadius, IM_COL32(255, 255, 255, 150));
    }

    // 3. 编辑模式 UI 提示（嵌入 ##EditLayoutRoot 内部，中央面板）
    if (state.is_editing_layout) {
        constexpr float kEditPanelWidth = 240.0f;
        constexpr float kEditPanelHeight = 100.0f;
        ImVec2 panelPos(sz.x * 0.5f - kEditPanelWidth * 0.5f, sz.y * 0.5f - kEditPanelHeight * 0.5f);

        // 背景（直接画到当前窗口 DrawList，即 ##EditLayoutRoot 的 DrawList）
        ImGui::GetWindowDrawList()->AddRectFilled(panelPos,
                                                  ImVec2(panelPos.x + kEditPanelWidth, panelPos.y + kEditPanelHeight),
                                                  IM_COL32(20, 20, 20, 220), 4.0f);
        ImGui::GetWindowDrawList()->AddRect(panelPos,
                                            ImVec2(panelPos.x + kEditPanelWidth, panelPos.y + kEditPanelHeight),
                                            IM_COL32(255, 255, 255, 150), 4.0f, 0, 2.0f);

        ImGui::SetCursorScreenPos(ImVec2(panelPos.x + 10.0f, panelPos.y + 8.0f));
        ImGui::TextColored(COLOR_WARNING, "%s", tr(data, "touch_layout.title"));

        ImGui::SetCursorScreenPos(ImVec2(panelPos.x + 10.0f, panelPos.y + 30.0f));
        ImGui::TextUnformatted(tr(data, "touch_layout.hint"));

        ImGui::SetCursorScreenPos(ImVec2(panelPos.x + 10.0f, panelPos.y + 55.0f));
        if (ImGui::Button(tr(data, "touch_layout.done"), ImVec2(kEditPanelWidth - 20.0f, 35.0f))) {
            state.is_editing_layout = false;
            state.menu_open = true;  // 退出编辑模式后，重新打开设置菜单
            if (actions.save_settings) {
                actions.save_settings();
            }
        }
    }
}

}  // namespace

// 游戏内暂停菜单。只做三件事：继续、保存并退出、退出程序——设置页仍然只从
// 主菜单进，因为从游戏内进设置还要处理"关掉设置回哪里"，等真有需要再加。
void drawPauseMenu(State& state, Actions& actions, const mc::GameData& data) {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 120));

    const float buttonHeight = ImGui::GetFontSize() * 2.2f;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(320.0f, 0.0f), ImGuiCond_Always);
    ImGui::Begin("##pause", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextUnformatted(tr(data, "pause.title"));
    ImGui::Separator();
    if (ImGui::Button(tr(data, "pause.resume"), ImVec2(-1.0f, buttonHeight))) {
        state.paused = false;
    }
    if (ImGui::Button(tr(data, "pause.save_quit"), ImVec2(-1.0f, buttonHeight))) {
        state.paused = false;
        if (actions.back_to_menu) {
            actions.back_to_menu();
        }
    }
    if (ImGui::Button(tr(data, "pause.quit"), ImVec2(-1.0f, buttonHeight))) {
        state.should_quit = true;
    }
    ImGui::End();
}

void draw(State& state, Actions& actions, const Frame& frame) {
    // registry 没接时用一个空快照兜底，保证菜单框架仍然能画出来。
    static const mc::GameData kEmptyData;
    const mc::GameData& data = state.registry != nullptr ? *state.registry : kEmptyData;

    // 旧代码在这里调 renderer->ImGuiNewFrame()；新引擎的 NewFrame 由 app 在 draw 之前完成。

    // 每帧必清注入状态（唯一可信的清零点）
    // 原先放在 processTouchInputAndDrawOverlay 里，但那个函数在
    // m_activeInputMode != Touch 时会提前 return，导致 injected 残留。
    if (actions.reset_injected_states) {
        actions.reset_injected_states();
    }

    // 用透明全屏窗口包裹编辑模式，让 InvisibleButton 正常工作
    if (state.is_editing_layout) {
        ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ImGui::GetIO().DisplaySize,
                                                      IM_COL32(40, 40, 40, 255));

        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::Begin("##EditLayoutRoot", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);

        processTouchInputAndDrawOverlay(state, actions, frame, data);

        ImGui::End();
        ImGui::PopStyleVar();
        return;
    }

    if (state.menu_open || state.state == GameState::MainMenu || state.state == GameState::WorldSelect) {
        ImDrawList* bgDrawList = ImGui::GetBackgroundDrawList();
        bgDrawList->AddRectFilled(ImVec2(0, 0), ImGui::GetIO().DisplaySize, IM_COL32(10, 10, 10, 160));
    }

    if (!state.menu_open) {
        if (state.state == GameState::MainMenu) {
            drawMainMenu(state, actions, frame, data);
        } else if (state.state == GameState::WorldSelect) {
            drawWorldSelectMenu(state, actions, frame, data);
        } else if (state.state == GameState::Playing) {
            drawHud(state, frame, data);
            processTouchInputAndDrawOverlay(state, actions, frame, data);  // 在 HUD 之上处理触控
            // 如果背包打开，渲染背包 UI
            drawInventory(state, actions, frame, data);
            // 暂停菜单盖在最上面：暂停时 HUD 留着当背景，但鼠标已经交还给系统。
            if (state.paused) {
                drawPauseMenu(state, actions, data);
            }
        }
    }

    if (state.menu_open) {
        drawSettingsMenu(state, actions, frame, data);
    }
}

}  // namespace game::ui
