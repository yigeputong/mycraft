#include "game/client/ClientUI.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <string>

#include "MyCraft/service/InputService.hpp"
#include "MyCraft/tool/Platform.hpp"
#include "MyCraft/tool/Window.hpp"

#include "game/Game.h"
#include "game/server/WorldSave.h"

#include "imgui.h"

namespace game::client {

namespace {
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
const char* Tr(const game::data::GameData& data, const char* key) {
    return data.LangCStr(key);
}

// 格式化时间戳为可读字符串
std::string FormatTimeAgo(int64_t timestamp, const game::data::GameData& data) {
    if (timestamp <= 0)
        return std::string(data.Lang("time.never"));

    // 统一使用毫秒来计算，彻底规避不同平台 count() 精度不一致的问题
    auto now_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();

    int64_t diff_ms = now_ms - timestamp;
    if (diff_ms < 0)
        diff_ms = 0;  // 防止系统时间往回改导致负数

    int64_t diff_sec = diff_ms / 1000LL;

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
std::string EllipsizeToWidth(const std::string& text, float maxWidth) {
    if (ImGui::CalcTextSize(text.c_str()).x <= maxWidth)
        return text;

    constexpr const char* kEllipsis = "...";
    const float ellipsisWidth = ImGui::CalcTextSize(kEllipsis).x;

    std::string out = text;
    while (!out.empty() && ImGui::CalcTextSize(out.c_str()).x + ellipsisWidth > maxWidth) {
        // 按 UTF-8 码点回退，避免把中文切成半个字符
        size_t cut = out.size() - 1;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) {
            --cut;
        }
        out.erase(cut);
    }
    return out + kEllipsis;
}

}  // namespace

// ==========================================
// UI 辅助工具实现
// ==========================================
void ClientUI::DrawTextWithShadow(ImDrawList* dl, ImVec2 pos, ImU32 color, const char* text) {
    // 获取当前的全局 Alpha（BeginDisabled 会把它调低）
    float alpha = ImGui::GetStyle().Alpha;

    // 处理阴影（应用 Alpha）
    ImVec4 shadowV = ImVec4(30.0f / 255.0f, 30.0f / 255.0f, 30.0f / 255.0f, alpha);
    ImU32 shadowColor = ImGui::ColorConvertFloat4ToU32(shadowV);

    // 处理文字（应用 Alpha）
    ImVec4 textV = ImGui::ColorConvertU32ToFloat4(color);
    textV.w *= alpha;
    ImU32 textColor = ImGui::ColorConvertFloat4ToU32(textV);

    float offset = ImGui::GetFontSize() * 0.1f;
    dl->AddText(ImVec2(pos.x + offset, pos.y + offset), shadowColor, text);
    dl->AddText(pos, textColor, text);
}

bool ClientUI::DrawButton(const char* label, ImVec2 size) {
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

    // 内部调用 DrawTextWithShadow 已经自动处理了 Alpha
    DrawTextWithShadow(dl, textPos, IM_COL32(255, 255, 255, 255), label);

    return clicked;
}

void ClientUI::DrawRotatedText(ImDrawList* dl, ImVec2 center, const char* text, float angleRad, ImU32 color) {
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

void ClientUI::DrawIsometricBlock(ImDrawList* dl, ImVec2 center, float size, BlockId id, ImTextureID /*texId*/,
                                  const BlockRegistry& reg) {
    if (id == AIR_ID || id == UNKNOWN_ID)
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

// 主入口
void ClientUI::Draw(Eng::Engine& engine, MyGame& game) {
    game.renderer->ImGuiNewFrame();

    //   每帧必清注入状态（唯一可信的清零点）
    //   原先放在 ProcessTouchInputAndDrawOverlay 里，但那个函数在
    //   m_activeInputMode != Touch 时会提前 return，导致 injected 残留。
    if (game.m_inputService) {
        game.m_inputService->ResetInjectedStates();
    }

    // 用透明全屏窗口包裹编辑模式，让 InvisibleButton 正常工作
    if (game.m_isEditingLayout) {
        ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ImGui::GetIO().DisplaySize,
                                                      IM_COL32(40, 40, 40, 255));

        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::Begin("##EditLayoutRoot", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);

        ProcessTouchInputAndDrawOverlay(engine, game);

        ImGui::End();
        ImGui::PopStyleVar();
        return;
    }

    if (game.m_menuOpen || game.m_state == MyGame::GameState::MainMenu ||
        game.m_state == MyGame::GameState::WorldSelect) {
        ImDrawList* bgDrawList = ImGui::GetBackgroundDrawList();
        bgDrawList->AddRectFilled(ImVec2(0, 0), ImGui::GetIO().DisplaySize, IM_COL32(10, 10, 10, 160));
    }

    if (!game.m_menuOpen) {
        if (game.m_state == MyGame::GameState::MainMenu) {
            DrawMainMenu(engine, game);
        } else if (game.m_state == MyGame::GameState::WorldSelect) {
            DrawWorldSelectMenu(engine, game);
        } else if (game.m_state == MyGame::GameState::Playing) {
            DrawHUD(engine, game);
            ProcessTouchInputAndDrawOverlay(engine, game);  // 在 HUD 之上处理触控
            // 如果背包打开，渲染背包 UI
            DrawInventory(engine, game);
        }
    }

    if (game.m_menuOpen) {
        DrawSettingsMenu(engine, game);
    }
}

void ClientUI::DrawMainMenu([[maybe_unused]] Eng::Engine& engine, MyGame& game) {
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
    if (Eng::tool::IsMobilePlatform()) {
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

    ImGui::PushFont(ImGui::GetFont(), fontSize * desiredScale);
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
    ImVec2 titlePos = ImVec2((io.DisplaySize.x - titleSize.x) * 0.5f, blockStartY);

    ImGui::PushFont(ImGui::GetFont(), fontSize * desiredScale);
    DrawTextWithShadow(ImGui::GetWindowDrawList(), titlePos, IM_COL32(200, 200, 200, 255), "MYCRAFT");
    ImGui::PopFont();

    const char* splash = Tr(game.m_blockRegistry, "menu.splash");
    float splashAngle = -0.3f;
    ImVec2 splashCenter(titlePos.x + titleSize.x - fontSize * 2.0f, titlePos.y + titleSize.y - fontSize * 0.5f);
    DrawRotatedText(ImGui::GetWindowDrawList(), splashCenter, splash, splashAngle, IM_COL32(255, 255, 0, 255));

    float buttonsStartY = blockStartY + titleSize.y + titleToButtonsSpace;

    ImGui::SetCursorScreenPos(ImVec2(startX, buttonsStartY));
    if (DrawButton(Tr(game.m_blockRegistry, "menu.single_player"), ImVec2(menuWidth, buttonHeight))) {
        game.RefreshWorldList();
        game.m_state = MyGame::GameState::WorldSelect;
    }

    ImGui::SetCursorScreenPos(ImVec2(startX, buttonsStartY + buttonHeight + buttonGap));
    if (DrawButton(Tr(game.m_blockRegistry, "menu.multiplayer"), ImVec2(menuWidth, buttonHeight))) {
        game.m_showMultiplayerDialog = true;
    }

    ImGui::SetCursorScreenPos(ImVec2(startX, buttonsStartY + (buttonHeight + buttonGap) * 2));
    if (DrawButton(Tr(game.m_blockRegistry, "menu.options"), ImVec2(menuWidth * 0.48f, buttonHeight))) {
        game.m_menuOpen = true;
    }
    ImGui::SetCursorScreenPos(ImVec2(startX + menuWidth * 0.52f, buttonsStartY + (buttonHeight + buttonGap) * 2));
    if (DrawButton(Tr(game.m_blockRegistry, "menu.quit"), ImVec2(menuWidth * 0.48f, buttonHeight))) {
        game.m_shouldQuit = true;
    }

    // 启动失败原因：单行显示，鼠标悬停看完整内容。
    // 完整原因（例如缺少哪几个方块该怎么修）放在 tooltip 里，面板高度不随文案变化。
    if (!game.m_statusText.empty()) {
        ImGui::Spacing();
        const float availableWidth = ImGui::GetContentRegionAvail().x;
        const std::string oneLine = EllipsizeToWidth(game.m_statusText, availableWidth);
        ImGui::TextColored(COLOR_ERROR, "%s", oneLine.c_str());

        if (oneLine != game.m_statusText && ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
            ImGui::TextUnformatted(game.m_statusText.c_str());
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
    if (game.m_showMultiplayerDialog)
        ImGui::OpenPopup(Tr(game.m_blockRegistry, "connect.title"));
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(fontSize * 25.0f, 0), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal(Tr(game.m_blockRegistry, "connect.title"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::InputText(Tr(game.m_blockRegistry, "connect.address"), game.m_ipBuffer, sizeof(game.m_ipBuffer));
        ImGui::InputInt(Tr(game.m_blockRegistry, "connect.port"), &game.m_portInput);
        ImGui::Spacing();
        if (ImGui::Button(Tr(game.m_blockRegistry, "connect.connect"), ImVec2(fontSize * 6.0f, buttonHeight))) {
            if (game.ConnectToServer(game.m_ipBuffer, (uint16_t)game.m_portInput)) {
                game.EnterGame();
                game.m_showMultiplayerDialog = false;
                game.m_statusText.clear();
                ImGui::CloseCurrentPopup();
            } else {
                game.m_statusText = Tr(game.m_blockRegistry, "connect.failed");
            }
        }
        ImGui::SameLine();
        if (ImGui::Button(Tr(game.m_blockRegistry, "connect.cancel"), ImVec2(fontSize * 6.0f, buttonHeight))) {
            game.m_showMultiplayerDialog = false;
            game.m_statusText.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void ClientUI::DrawWorldSelectMenu([[maybe_unused]] Eng::Engine& engine, MyGame& game) {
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
    if (Eng::tool::IsMobilePlatform()) {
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
        if (!game.m_selectedWorldId.empty()) {
            auto it = std::find_if(game.m_savedWorlds.begin(), game.m_savedWorlds.end(),
                                   [&](const auto& w) { return w.worldId == game.m_selectedWorldId; });

            if (it != game.m_savedWorlds.end()) {
                ImGui::PushTextWrapPos(leftPanelWidth - spacing * 2.0f);
                ImGui::TextColored(COLOR_ACCENT, "%s", it->displayName.c_str());
                ImGui::Spacing();
                ImGui::TextColored(ImVec4(0.8f, 0.8f, 0.8f, 1.0f), "%s",
                                   game.m_blockRegistry.LangF("world.seed", it->seed).c_str());
                ImGui::TextColored(
                    ImVec4(0.8f, 0.8f, 0.8f, 1.0f), "%s",
                    game.m_blockRegistry
                        .LangF("world.last_played", FormatTimeAgo(it->lastPlayedTime, game.m_blockRegistry))
                        .c_str());
                ImGui::PopTextWrapPos();
            }
        } else {
            ImGui::TextDisabled("%s", Tr(game.m_blockRegistry, "world.no_selection"));
        }

        // 启动失败原因：必须画在面板内部。
        // 旧代码用 rootPos.y - fontSize * 2 定位，那是内容区上方，早被窗口裁掉了。
        if (!game.m_statusText.empty()) {
            ImGui::Spacing();
            ImGui::PushTextWrapPos(leftPanelWidth - spacing * 4.0f);
            ImGui::TextColored(COLOR_ERROR, "%s", game.m_statusText.c_str());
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
        bool hasSelection = !game.m_selectedWorldId.empty();

        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(spacing, btnGap));

        // 按钮 1: Play
        ImGui::BeginDisabled(!hasSelection);
        if (DrawButton(Tr(game.m_blockRegistry, "world.play"), ImVec2(btnWidth, btnHeight))) {
            if (game.StartLocalServer(true, true, game.m_selectedWorldId)) {
                game.EnterGame();
            }
        }
        ImGui::EndDisabled();

        // 按钮 2: Create a New World
        if (DrawButton(Tr(game.m_blockRegistry, "world.create"), ImVec2(btnWidth, btnHeight))) {
            game.m_showNewWorldDialog = true;
            game.m_newWorldNameBuffer[0] = '\0';
            game.m_newWorldSeedBuffer[0] = '\0';
        }

        // 按钮 3: Delete World
        ImGui::BeginDisabled(!hasSelection);
        if (DrawButton(Tr(game.m_blockRegistry, "world.delete"), ImVec2(btnWidth, btnHeight))) {
            game.m_worldToDelete = game.m_selectedWorldId;
            game.m_showDeleteConfirmDialog = true;
        }
        ImGui::EndDisabled();

        // 按钮 4: Back to Menu
        if (DrawButton(Tr(game.m_blockRegistry, "world.back"), ImVec2(btnWidth, btnHeight))) {
            game.m_state = MyGame::GameState::MainMenu;
            game.m_selectedWorldId.clear();
            game.m_statusText.clear();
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
        ImGui::InputTextWithHint("##Search", Tr(game.m_blockRegistry, "world.search"), game.m_searchBuffer,
                                 sizeof(game.m_searchBuffer));

        ImGui::Separator();
        ImGui::Spacing();

        ImGui::BeginChild("##ListScroll", ImVec2(0, 0), false);
        {
            ImDrawList* dl = ImGui::GetWindowDrawList();

            std::string searchStr = game.m_searchBuffer;
            std::transform(searchStr.begin(), searchStr.end(), searchStr.begin(), ::tolower);

            for (size_t i = 0; i < game.m_savedWorlds.size(); ++i) {
                const auto& meta = game.m_savedWorlds[i];

                std::string worldNameStr = meta.displayName;
                std::transform(worldNameStr.begin(), worldNameStr.end(), worldNameStr.begin(), ::tolower);
                if (!searchStr.empty() && worldNameStr.find(searchStr) == std::string::npos) {
                    continue;
                }

                float itemHeight = fontSize * 4.5f;
                float itemWidth = ImGui::GetContentRegionAvail().x;
                ImGui::PushID(static_cast<int>(i));

                ImVec2 cardPos = ImGui::GetCursorScreenPos();
                if (ImGui::InvisibleButton("##card", ImVec2(itemWidth, itemHeight))) {
                    game.m_selectedWorldId = meta.worldId;
                    game.m_statusText.clear();
                }

                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {
                    game.m_selectedWorldId = meta.worldId;
                    if (game.StartLocalServer(true, true, game.m_selectedWorldId)) {
                        game.EnterGame();
                    }
                }

                bool hovered = ImGui::IsItemHovered();
                bool selected = (game.m_selectedWorldId == meta.worldId);

                ImU32 cardBg = selected ? IM_COL32(80, 80, 80, 255)
                                        : (hovered ? IM_COL32(60, 60, 60, 255) : IM_COL32(30, 30, 30, 255));
                dl->AddRectFilled(cardPos, ImVec2(cardPos.x + itemWidth, cardPos.y + itemHeight), cardBg);

                if (selected) {
                    dl->AddRect(cardPos, ImVec2(cardPos.x + itemWidth, cardPos.y + itemHeight),
                                IM_COL32(255, 255, 255, 255), 0.0f, 0, 3.0f);
                }

                float textX = cardPos.x + spacing;
                dl->AddText(ImVec2(textX, cardPos.y + fontSize * 0.8f), IM_COL32(255, 255, 255, 255),
                            meta.displayName.c_str());

                std::string details = game.m_blockRegistry.LangF(
                    "world.summary", meta.seed, FormatTimeAgo(meta.lastPlayedTime, game.m_blockRegistry));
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
    if (game.m_showNewWorldDialog)
        ImGui::OpenPopup(Tr(game.m_blockRegistry, "world.create"));
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(Tr(game.m_blockRegistry, "world.create"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        // 加一点内边距，让界面不那么挤
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8, 8));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 12));

        ImGui::TextUnformatted(Tr(game.m_blockRegistry, "world.name_label"));
        ImGui::SetNextItemWidth(fontSize * 20.0f);
        ImGui::InputText("##WorldName", game.m_newWorldNameBuffer, sizeof(game.m_newWorldNameBuffer));

        ImGui::Spacing();

        ImGui::TextUnformatted(Tr(game.m_blockRegistry, "world.seed_label"));
        ImGui::SetNextItemWidth(fontSize * 20.0f);
        ImGui::InputText("##WorldSeed", game.m_newWorldSeedBuffer, sizeof(game.m_newWorldSeedBuffer));

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (ImGui::Button(Tr(game.m_blockRegistry, "world.create_btn"), ImVec2(fontSize * 8.0f, fontSize * 2.5f))) {
            std::string newId =
                game::server::WorldSave::CreateNewWorld(game.m_newWorldNameBuffer, game.m_newWorldSeedBuffer);
            if (!newId.empty()) {
                game.RefreshWorldList();
                game.m_selectedWorldId = newId;
                game.m_statusText.clear();
                game.m_showNewWorldDialog = false;
                ImGui::CloseCurrentPopup();
            } else {
                game.m_statusText = Tr(game.m_blockRegistry, "world.failed_create");
            }
        }
        ImGui::SameLine();
        if (ImGui::Button(Tr(game.m_blockRegistry, "world.cancel"), ImVec2(fontSize * 8.0f, fontSize * 2.5f))) {
            game.m_showNewWorldDialog = false;
            game.m_statusText.clear();
            ImGui::CloseCurrentPopup();
        }

        ImGui::PopStyleVar(2);
        ImGui::EndPopup();
    }

    if (game.m_showDeleteConfirmDialog) {
        ImGui::OpenPopup(Tr(game.m_blockRegistry, "world.delete"));
    }
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(Tr(game.m_blockRegistry, "world.delete"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(COLOR_ERROR, "%s", Tr(game.m_blockRegistry, "world.delete_confirm"));
        ImGui::TextUnformatted(Tr(game.m_blockRegistry, "world.delete_warning"));
        ImGui::Spacing();

        if (ImGui::Button(Tr(game.m_blockRegistry, "world.delete_btn"), ImVec2(fontSize * 8.0f, fontSize * 2.5f))) {
            if (game::server::WorldSave::DeleteWorld(game.m_worldToDelete)) {
                game.RefreshWorldList();
                if (game.m_selectedWorldId == game.m_worldToDelete) {
                    game.m_selectedWorldId.clear();
                }
                game.m_statusText.clear();
            } else {
                game.m_statusText = Tr(game.m_blockRegistry, "world.failed_delete");
            }
            game.m_showDeleteConfirmDialog = false;
            game.m_worldToDelete.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(Tr(game.m_blockRegistry, "world.cancel"), ImVec2(fontSize * 8.0f, fontSize * 2.5f))) {
            game.m_showDeleteConfirmDialog = false;
            game.m_worldToDelete.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void ClientUI::DrawSettingsMenu(Eng::Engine& engine, MyGame& game) {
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
    if (Eng::tool::IsMobilePlatform()) {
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

    const char* leftBtnText = (game.m_state == MyGame::GameState::Playing)
                                  ? Tr(game.m_blockRegistry, "options.save_quit")
                                  : Tr(game.m_blockRegistry, "options.back_to_menu");
    float leftBtnWidth = ImGui::CalcTextSize(leftBtnText).x + padding * 2.0f;
    if (leftBtnWidth < fontSize * ITEM_WIDTH_RATIO)
        leftBtnWidth = fontSize * ITEM_WIDTH_RATIO;
    if (ImGui::Button(leftBtnText, ImVec2(leftBtnWidth, buttonHeight))) {
        if (game.m_state == MyGame::GameState::Playing)
            game.m_returnToMenuPending = true;
        else
            game.m_menuOpen = false;
    }

    ImGui::SameLine();
    float applyWidth = ImGui::CalcTextSize(Tr(game.m_blockRegistry, "options.apply")).x + padding * 2.0f;
    if (applyWidth < fontSize * MIN_BTN_WIDTH_RATIO)
        applyWidth = fontSize * MIN_BTN_WIDTH_RATIO;
    if (ImGui::Button(Tr(game.m_blockRegistry, "options.apply"), ImVec2(applyWidth, buttonHeight))) {
        game.m_applyPending = true;
        game.SaveSettings(engine);
    }

    ImGui::SameLine();
    float doneWidth = ImGui::CalcTextSize(Tr(game.m_blockRegistry, "options.done")).x + padding * 2.0f;
    if (doneWidth < fontSize * MIN_BTN_WIDTH_RATIO)
        doneWidth = fontSize * MIN_BTN_WIDTH_RATIO;
    if (ImGui::Button(Tr(game.m_blockRegistry, "options.done"), ImVec2(doneWidth, buttonHeight))) {
        game.m_applyPending = true;
        game.m_menuOpen = false;
        game.SaveSettings(engine);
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
        static char searchBuf[128] = "";
        ImGui::InputTextWithHint("##Search", Tr(game.m_blockRegistry, "options.search"), searchBuf, sizeof(searchBuf));
        ImGui::PopStyleVar();
        ImGui::SameLine();
    } else {
        ImGui::SetCursorPosX(rightEdgeX);
    }

    if (ImGui::Button("X", ImVec2(xBtnWidth, buttonHeight)))
        game.m_menuOpen = false;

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
            if (game.m_settingsTab == tabId)
                ImGui::PushStyleColor(ImGuiCol_Text, COLOR_TEXT_ACTIVE);
            else
                ImGui::PushStyleColor(ImGuiCol_Text, COLOR_TEXT_MUTED);
            if (ImGui::Selectable(label, game.m_settingsTab == tabId))
                game.m_settingsTab = tabId;
            ImGui::PopStyleColor();
        };
        DrawTab(Tr(game.m_blockRegistry, "options.video"), 0);
        DrawTab(Tr(game.m_blockRegistry, "options.audio"), 1);
        DrawTab(Tr(game.m_blockRegistry, "options.controls"), 2);
        DrawTab(Tr(game.m_blockRegistry, "options.language"), 3);
        DrawTab(Tr(game.m_blockRegistry, "options.about"), 4);
    }
    ImGui::EndChild();

    // 右侧面板
    ImGui::SetCursorPos(ImVec2(marginX + leftWidth + spacing, contentStartY));
    ImGui::BeginChild("##RightPanel", ImVec2(rightPanelWidth, contentHeight), true);
    {
        auto& wcfg = game.mainWin->GetConfigs();
        auto& rcfg = engine.GetConfig().render;
        auto& ecfg = engine.GetConfig().window;

        // 获取内部可用宽度（剔除滚动条和 Padding）
        float innerAvailWidth = ImGui::GetContentRegionAvail().x;
        const game::data::GameData& data = game.m_blockRegistry;

        // 比例分配：标签占 40%，控件占剩余空间（扣除间距），实现右侧严格对齐
        const float textOffset = innerAvailWidth * 0.40f;
        const float controlWidth = innerAvailWidth - textOffset - ImGui::GetStyle().ItemSpacing.x;
        const float textWrapWidth = innerAvailWidth;

        if (game.m_settingsTab == 0) {
            ImGui::Spacing();
            ImGui::TextUnformatted(Tr(data, "options.video.render_distance"));
            ImGui::SameLine(textOffset);
            ImGui::SetNextItemWidth(controlWidth);
            // 单位进标签，格式串只留 %d —— 翻译文本永远不当格式串
            ImGui::SliderInt("##rd", &game.m_renderDistance, 2, 32, "%d");
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::Checkbox(Tr(data, "options.video.enable_lod"), &game.m_enableLod);
            ImGui::BeginDisabled(!game.m_enableLod);
            ImGui::TextUnformatted(Tr(data, "options.video.lod_distance"));
            ImGui::SameLine(textOffset);
            ImGui::SetNextItemWidth(controlWidth);
            ImGui::InputInt("##lrd", &game.m_lodRenderDistance, 1, 10);
            int minLodDist = game.m_renderDistance;
            int maxLodDist = game.m_renderDistance * 16;
            if (game.m_lodRenderDistance < minLodDist)
                game.m_lodRenderDistance = minLodDist;
            if (game.m_lodRenderDistance > maxLodDist)
                game.m_lodRenderDistance = maxLodDist;
            ImGui::EndDisabled();
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::TextUnformatted(Tr(data, "options.video.fullscreen"));
            ImGui::SameLine(textOffset);
            bool fs = wcfg.fullscreen;
            if (ImGui::Checkbox("##fs", &fs)) {
                wcfg.fullscreen = fs;
                game.mainWin->SetFullscreen(fs);
                game.renderer->WaitIdle();
                game.RecreateFBOs(game.mainWin->GetConfigs().windowPixelWidth,
                                  game.mainWin->GetConfigs().windowPixelHeight);
            }
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::TextUnformatted(Tr(data, "options.video.vsync"));
            ImGui::SameLine(textOffset);
            if (ImGui::Checkbox("##vsync", &wcfg.vsync))
                game.m_applyPending = true;
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::TextUnformatted(Tr(data, "options.video.ambient_occlusion"));
            ImGui::SameLine(textOffset);
            bool ao = rcfg.m_aoStrength > 0.5f;
            if (ImGui::Checkbox("##ao", &ao))
                rcfg.m_aoStrength = ao ? 1.0f : 0.0f;
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::TextUnformatted(Tr(data, "options.video.mipmap_levels"));
            ImGui::SameLine(textOffset);
            ImGui::SetNextItemWidth(controlWidth);
            if (ImGui::SliderInt("##mipmap", &rcfg.mipmapLevels, 0, 4, "%d")) {
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", Tr(data, "options.video.mipmap_tooltip"));
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::TextUnformatted(Tr(data, "options.video.anisotropic"));
            ImGui::SameLine(textOffset);
            ImGui::Checkbox("##aniso", &rcfg.enableAnisotropic);
            if (rcfg.enableAnisotropic) {
                ImGui::TextUnformatted(Tr(data, "options.video.aniso_level"));
                ImGui::SameLine(textOffset);
                ImGui::SetNextItemWidth(controlWidth);
                const char* anisoItems[] = {"1x", "2x", "4x", "8x", "16x"};
                int anisoIndex = 4;
                if (rcfg.maxAnisotropy <= 1.0f)
                    anisoIndex = 0;
                else if (rcfg.maxAnisotropy <= 2.0f)
                    anisoIndex = 1;
                else if (rcfg.maxAnisotropy <= 4.0f)
                    anisoIndex = 2;
                else if (rcfg.maxAnisotropy <= 8.0f)
                    anisoIndex = 3;
                if (ImGui::Combo("##anisolevel", &anisoIndex, anisoItems, IM_ARRAYSIZE(anisoItems))) {
                    static constexpr float anisoValues[] = {1.0f, 2.0f, 4.0f, 8.0f, 16.0f};
                    rcfg.maxAnisotropy = anisoValues[anisoIndex];
                }
            }

            ImGui::Spacing();
            ImGui::PushTextWrapPos(textWrapWidth);
            ImGui::TextColored(COLOR_WARNING, "%s", Tr(data, "options.video.texture_restart_note"));
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::TextUnformatted(Tr(data, "options.video.fov"));
            ImGui::SameLine(textOffset);
            ImGui::SetNextItemWidth(controlWidth);
            ImGui::SliderFloat("##fov", &rcfg.fov, 30.0f, 120.0f, "%.0f");
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            const char* apiDesc = Tr(data, "options.video.api_desc_default");
            ImVec4 descColor = ImVec4(0.8f, 0.8f, 0.8f, 1.0f);
            if (ecfg.apitype == Eng::tool::RenderAPItype::VULKAN) {
                apiDesc = Tr(data, "options.video.api_desc_vulkan");
                descColor = COLOR_WARNING;
            }
            ImGui::PushTextWrapPos(textWrapWidth);
            ImGui::TextColored(descColor, "%s", apiDesc);
            ImGui::PopTextWrapPos();
            ImGui::Spacing();

            ImGui::TextUnformatted(Tr(data, "options.video.api"));
            ImGui::SameLine(textOffset);
            ImGui::SetNextItemWidth(controlWidth);
            int currentApi = static_cast<int>(ecfg.apitype);
            const char* apiItems[] = {
                Tr(data, "options.video.api_default"),
                Tr(data, "options.video.api_opengl"),
                Tr(data, "options.video.api_vulkan"),
            };
            if (ImGui::Combo("##api", &currentApi, apiItems, IM_ARRAYSIZE(apiItems))) {
                wcfg.apitype = static_cast<Eng::tool::RenderAPItype>(currentApi);
                engine.GetConfig().window.apitype = wcfg.apitype;
                game.m_apiChanged = true;
            }
            if (game.m_apiChanged)
                ImGui::TextColored(COLOR_ERROR, "%s", Tr(data, "options.video.api_restart"));
            ImGui::Dummy(ImVec2(0, fontSize * 2.0f));
        } else if (game.m_settingsTab == 1) {
            ImGui::Spacing();
            ImGui::TextDisabled("%s", Tr(data, "options.audio.coming_soon"));
        } else if (game.m_settingsTab == 2) {
            ImGui::Spacing();

            // "自动" 后面挂当前生效的模式：括号里的词也来自语言表
            std::string autoLabel(Tr(data, "options.controls.auto"));
            autoLabel += " (";
            autoLabel += (game.m_activeInputMode == MyGame::InputMode::Touch) ? Tr(data, "options.controls.touch")
                                                                              : Tr(data, "options.controls.keyboard");
            autoLabel += ")";

            const char* modes[] = {autoLabel.c_str(), Tr(data, "options.controls.keyboard"),
                                   Tr(data, "options.controls.touch")};
            int currentMode = static_cast<int>(game.m_inputMode);
            ImGui::TextUnformatted(Tr(data, "options.controls.input_pref"));
            ImGui::SameLine(textOffset);
            ImGui::SetNextItemWidth(controlWidth);
            if (ImGui::Combo("##inputmode", &currentMode, modes, IM_ARRAYSIZE(modes))) {
                game.m_inputMode = static_cast<MyGame::InputMode>(currentMode);
                if (game.m_inputMode != MyGame::InputMode::Auto) {
                    game.m_activeInputMode = game.m_inputMode;
                }
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            bool showTouchSettings =
                (game.m_inputMode == MyGame::InputMode::Touch) ||
                (game.m_inputMode == MyGame::InputMode::Auto && game.m_activeInputMode == MyGame::InputMode::Touch);
            if (showTouchSettings) {
                ImGui::TextUnformatted(Tr(data, "options.controls.touch_sensitivity"));
                ImGui::SameLine(textOffset);
                ImGui::SetNextItemWidth(controlWidth);
                ImGui::SliderFloat("##touchsens", &game.m_touchSensitivity, 0.05f, 0.50f, "%.2f");

                ImGui::Spacing();
                ImGui::TextUnformatted(Tr(data, "options.controls.touch_deadzone"));
                ImGui::SameLine(textOffset);
                ImGui::SetNextItemWidth(controlWidth);
                ImGui::SliderFloat("##touchdeadzone", &game.m_touchDeadzone, 0.0f, 20.0f, "%.0f px");

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                if (ImGui::Button(Tr(data, "options.controls.edit_layout"), ImVec2(controlWidth, buttonHeight))) {
                    game.m_isEditingLayout = true;
                    game.m_menuOpen = false;
                }
            } else {
                ImGui::TextDisabled("%s", Tr(data, "options.controls.touch_hidden"));
            }
            ImGui::Dummy(ImVec2(0, fontSize * 2.0f));
        } else if (game.m_settingsTab == 3) {
            ImGui::Spacing();
            ImGui::TextColored(COLOR_ACCENT, "Mycraft Engine v" MYCRAFT_VERSION);
            ImGui::Separator();
            ImGui::Spacing();
            ImGui::Text("%s", Tr(data, "options.about.repository"));
            ImGui::SameLine();
            ImGui::TextLinkOpenURL("yigeputong/mycraft", "https://github.com/yigeputong/mycraft");
            ImGui::Spacing();
            ImGui::Text("%s", Tr(data, "options.about.credits"));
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
            ImGui::TextColored(COLOR_TEXT_MUTED, "%s", Tr(data, "options.about.footer"));
            ImGui::Dummy(ImVec2(0, fontSize * 2.0f));
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();  // 恢复 WindowPadding

    ImGui::End();
    ImGui::PopStyleVar(5);
    ImGui::PopStyleColor(11);
}

void ClientUI::DrawHUD([[maybe_unused]] Eng::Engine& engine, MyGame& game) {
    ImGuiIO& io = ImGui::GetIO();
    float fontSize = ImGui::GetFontSize();
    float safeTop = 0.0f, safeBottom = 0.0f, safeSide = 0.0f;
    if (Eng::tool::IsMobilePlatform()) {
        safeTop = fontSize * SAFE_TOP_RATIO;
        safeBottom = fontSize * SAFE_BOTTOM_RATIO;
        safeSide = fontSize * SAFE_SIDE_RATIO;
    }
    ImDrawList* dl = ImGui::GetForegroundDrawList();

    // 统一从 ECS 取本地玩家状态，避免 Debug 段多处判空
    const auto* localPlayer = game.m_entityManager.GetEntity(game.m_localPlayerEntity);
    const glm::vec3 playerPos = localPlayer ? localPlayer->transform.position : glm::vec3(0.0f);
    const float playerYaw = localPlayer ? localPlayer->transform.yaw : 0.0f;
    const float playerPitch = localPlayer ? localPlayer->transform.pitch : 0.0f;

    if (!game.m_inventoryOpen) {
        ImVec2 center(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);
        float LEN = fontSize * 0.6f, THICK = fontSize * 0.15f, GAP = fontSize * 0.15f;
        ImU32 color = IM_COL32(255, 255, 255, 200);
        dl->AddLine(ImVec2(center.x - GAP - LEN, center.y), ImVec2(center.x - GAP, center.y), color, THICK);
        dl->AddLine(ImVec2(center.x + GAP, center.y), ImVec2(center.x + GAP + LEN, center.y), color, THICK);
        dl->AddLine(ImVec2(center.x, center.y - GAP - LEN), ImVec2(center.x, center.y - GAP), color, THICK);
        dl->AddLine(ImVec2(center.x, center.y + GAP), ImVec2(center.x, center.y + GAP + LEN), color, THICK);

        if (game.m_currentRayHit.hit) {
            BlockId targetId =
                game.GetBlockAt(game.m_currentRayHit.bx, game.m_currentRayHit.by, game.m_currentRayHit.bz);
            if (targetId != AIR_ID && targetId != UNKNOWN_ID) {
                const std::string& name = game.m_blockRegistry.Get(targetId).displayName;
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
    float totalW = MyGame::kHotbarSize * SLOT + (MyGame::kHotbarSize - 1) * GAP_ITEM;
    float startX = (io.DisplaySize.x - totalW) * 0.5f;
    float y = io.DisplaySize.y - SLOT - safeBottom - fontSize * 1.5f;

    const game::data::ItemId dirtItem =
        game.m_blockRegistry.GetItemForBlock(game.m_blockRegistry.Get("mycraft:dirt").id);
    const game::data::ItemId grassItem =
        game.m_blockRegistry.GetItemForBlock(game.m_blockRegistry.Get("mycraft:grass_block").id);
    const game::data::ItemId sandItem =
        game.m_blockRegistry.GetItemForBlock(game.m_blockRegistry.Get("mycraft:sand").id);
    const game::data::ItemId stoneItem =
        game.m_blockRegistry.GetItemForBlock(game.m_blockRegistry.Get("mycraft:stone").id);

    // DrawHUD 没有 ImGui::Begin 包裹，
    // 不能调用 InvisibleButton 等需要窗口上下文的 API。
    // 这里改为直接通过鼠标坐标和触摸点手动判定点击，彻底消除 FallbackWindow。
    ImVec2 mousePos = ImGui::GetIO().MousePos;
    bool isMouseClicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::GetIO().WantCaptureMouse;

    // 查找是否有新的触摸点落在了物品栏区域（针对移动端）
    ImVec2 touchClickPos(-1.0f, -1.0f);
    if (game.m_activeInputMode == MyGame::InputMode::Touch) {
        for (const auto& t : game.m_inputService->GetAllTouches()) {
            if (t.active && !t.prevActive) {
                touchClickPos = ImVec2(t.pos.x * io.DisplaySize.x, t.pos.y * io.DisplaySize.y);
                break;
            }
        }
    }

    for (int i = 0; i < MyGame::kHotbarSize; ++i) {
        float x = startX + i * (SLOT + GAP_ITEM);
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
            game.m_hotbarIndex = i;
        }

        ImU32 bg = (i == game.m_hotbarIndex) ? IM_COL32(255, 255, 255, 200) : IM_COL32(0, 0, 0, 120);
        dl->AddRectFilled(p0, p1, bg);
        dl->AddRect(p0, p1, IM_COL32(255, 255, 255, 255), 0, 0, 2.0f);

        // 从合并后的 m_inventory 读取前 9 格
        const auto& slot = game.m_inventory[i];
        if (slot.isEmpty())
            continue;

        ImU32 itemColor = IM_COL32(150, 150, 150, 255);
        if (slot.type == dirtItem)
            itemColor = IM_COL32(110, 75, 50, 255);
        else if (slot.type == grassItem)
            itemColor = IM_COL32(88, 160, 70, 255);
        else if (slot.type == sandItem)
            itemColor = IM_COL32(220, 210, 160, 255);
        else if (slot.type == stoneItem)
            itemColor = IM_COL32(128, 128, 128, 255);

        const float inset = SLOT * 0.15f;
        dl->AddRectFilled(ImVec2(p0.x + inset, p0.y + inset), ImVec2(p1.x - inset, p1.y - inset), itemColor);

        // 显示名走物品表：缺 display_name 时它会自动落到 i18n 键，再落到 path
        const std::string itemName = game.m_blockRegistry.DisplayNameForItem(slot.type);
        const char firstLetter[2] = {itemName.empty() ? '?' : itemName[0], '\0'};
        const ImVec2 textSize = ImGui::CalcTextSize(firstLetter);
        dl->AddText(ImVec2(p0.x + SLOT * 0.5f - textSize.x * 0.5f, p0.y + SLOT * 0.5f - textSize.y * 0.5f),
                    IM_COL32(255, 255, 255, 255), firstLetter);

        if (slot.count > 1) {
            char cnt[8];
            std::snprintf(cnt, sizeof(cnt), "%d", slot.count);
            dl->AddText(ImVec2(x + SLOT - textSize.x * 2.0f, y + fontSize * 0.2f), IM_COL32(255, 255, 255, 255), cnt);
        }
    }

    if (game.m_showDebug) {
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
        DrawLineBgLeft(leftX, dbgY, white, "%.0f fps | Frame: %.2f ms", game.m_fpsDisplay, game.m_frameMsDisplay);
        dbgY += lineHeight;
        DrawLineBgLeft(leftX, dbgY, white, "Server tick: %.2f ms", game.m_serverTickMs);
        dbgY += lineHeight;
        dbgY += lineHeight * 0.5f;

        // ★ ECS 玩家位置
        int bx = (int)std::floor(playerPos.x);
        int by = (int)std::floor(playerPos.y);
        int bz = (int)std::floor(playerPos.z);
        DrawLineBgLeft(leftX, dbgY, white, "XYZ: %.2f / %.2f / %.2f", playerPos.x, playerPos.y, playerPos.z);
        dbgY += lineHeight;
        DrawLineBgLeft(leftX, dbgY, white, "Block: %d, %d, %d", bx, by, bz);
        dbgY += lineHeight;
        DrawLineBgLeft(leftX, dbgY, white, "Chunk: %d, %d", bx >> 4, bz >> 4);
        dbgY += lineHeight;
        // ★ ECS 玩家朝向
        DrawLineBgLeft(leftX, dbgY, white, "Yaw / Pitch: %.1f / %.1f", playerYaw, playerPitch);
        dbgY += lineHeight;
        dbgY += lineHeight * 0.5f;

        DrawLineBgLeft(leftX, dbgY, white, "Data Chunks: %zu", game.m_world.GetChunks().size());
        dbgY += lineHeight;
        DrawLineBgLeft(leftX, dbgY, white, "Requests In Flight: %zu", game.m_world.GetOutstandingCount());
        dbgY += lineHeight;
        if (game.m_server)
            DrawLineBgLeft(leftX, dbgY, white, "Server Chunks: %zu", game.m_server->GetChunkCount());
        dbgY += lineHeight;
        dbgY += lineHeight * 0.5f;

        DrawLineBgLeft(leftX, dbgY, white, "Native Distance: %d chunks", game.m_renderDistance);
        dbgY += lineHeight;
        if (game.m_enableLod) {
            DrawLineBgLeft(leftX, dbgY, yellow, "LOD Distance: %d chunks", game.m_lodRenderDistance);
            dbgY += lineHeight;
            DrawLineBgLeft(leftX, dbgY, yellow, "LOD Units: %zu", game.m_lodManager.GetLodUnitCount());
            dbgY += lineHeight;
        } else {
            DrawLineBgLeft(leftX, dbgY, yellow, "LOD: Disabled");
            dbgY += lineHeight;
        }
        dbgY += lineHeight * 0.5f;

        DrawLineBgLeft(leftX, dbgY, white, "Player ID: %d", game.m_myClientId);
        dbgY += lineHeight;

        int hh = static_cast<int>(game.m_timeOfDay);
        int mm = static_cast<int>((game.m_timeOfDay - hh) * 60);
        DrawLineBgLeft(leftX, dbgY, white, "Time: %02d:%02d", hh, mm);
        dbgY += lineHeight;

        DrawLineBgLeft(leftX, dbgY, green, "Seed: %u", game.m_worldSeed);
        dbgY += lineHeight;

        float rightX = io.DisplaySize.x - safeSide - fontSize * 0.8f;
        dbgY = safeTop + fontSize * 0.5f;
        DrawLineBgRight(rightX, dbgY, white, "Backend: %s", game.m_deviceInfo.backend.c_str());
        dbgY += lineHeight;
        DrawLineBgRight(rightX, dbgY, white, "GPU: %s", game.m_deviceInfo.deviceName.c_str());
        dbgY += lineHeight;
        DrawLineBgRight(rightX, dbgY, white, "Vendor: %s", game.m_deviceInfo.vendor.c_str());
        dbgY += lineHeight;
        DrawLineBgRight(rightX, dbgY, white, "API: %s", game.m_deviceInfo.apiVersion.c_str());
        dbgY += lineHeight;
        DrawLineBgRight(rightX, dbgY, white, "Driver: %s", game.m_deviceInfo.driverVersion.c_str());
        dbgY += lineHeight;
        DrawLineBgRight(rightX, dbgY, white, "Shader: %s", game.m_deviceInfo.shadingLanguage.c_str());
    }
}

void ClientUI::DrawInventory([[maybe_unused]] Eng::Engine& engine, MyGame& game) {
    if (!game.m_inventoryOpen)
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
    const std::string inventoryTitle = std::string(Tr(game.m_blockRegistry, "inventory.title")) + "###inventory";
    if (ImGui::Begin(inventoryTitle.c_str(), nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        const float SLOT_SIZE = 50.0f;
        const float GAP = 4.0f;
        ImDrawList* dl = ImGui::GetWindowDrawList();

        // 物品颜色映射（按物品 id，不是方块 id）
        const game::data::ItemId dirtyItem =
            game.m_blockRegistry.GetItemForBlock(game.m_blockRegistry.Get("mycraft:dirt").id);
        const game::data::ItemId grassBlockItem =
            game.m_blockRegistry.GetItemForBlock(game.m_blockRegistry.Get("mycraft:grass_block").id);
        const game::data::ItemId sandBlockItem =
            game.m_blockRegistry.GetItemForBlock(game.m_blockRegistry.Get("mycraft:sand").id);
        const game::data::ItemId stoneBlockItem =
            game.m_blockRegistry.GetItemForBlock(game.m_blockRegistry.Get("mycraft:stone").id);

        auto GetItemColor = [&](game::data::ItemId type) {
            if (type == dirtyItem)
                return IM_COL32(110, 75, 50, 255);
            if (type == grassBlockItem)
                return IM_COL32(88, 160, 70, 255);
            if (type == sandBlockItem)
                return IM_COL32(220, 210, 160, 255);
            if (type == stoneBlockItem)
                return IM_COL32(128, 128, 128, 255);
            return IM_COL32(150, 150, 150, 255);
        };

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

            auto& inv = game.m_inventory[slotIndex];
            auto& held = game.m_heldItemStack;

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
                game.SendClickContainer(slotIndex, 0, 0);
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
                game.SendClickContainer(slotIndex, 1, 0);
            }

            if (!inv.isEmpty()) {
                ImU32 itemColor = GetItemColor(inv.type);
                float inset = SLOT_SIZE * 0.15f;
                dl->AddRectFilled(ImVec2(pos.x + inset, pos.y + inset),
                                  ImVec2(pos.x + SLOT_SIZE - inset, pos.y + SLOT_SIZE - inset), itemColor);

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
        ImGui::TextDisabled("%s", Tr(game.m_blockRegistry, "inventory.main"));

        // ★ 增加右上角的关闭按钮
        ImGui::SameLine();
        // 计算网格总宽度：9 * 50 + 8 * 4 = 482。推到最右侧
        float gridWidth = 9 * SLOT_SIZE + 8 * GAP;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + gridWidth - 24.0f - GAP);
        if (ImGui::Button("X", ImVec2(24.0f, 24.0f))) {
            game.m_inventoryOpen = false;
            // 如果关闭时鼠标还拿着东西，强制塞回背包或丢弃
            if (!game.m_heldItemStack.isEmpty()) {
                bool placed = false;
                for (int i = 0; i < 36; ++i) {
                    if (game.m_inventory[i].isEmpty()) {
                        game.m_inventory[i] = game.m_heldItemStack;
                        game.m_heldItemStack = {};
                        placed = true;
                        game.SendClickContainer(i, 0, 0);  // 发包给服务端
                        break;
                    }
                }
                if (!placed) {
                    game.SendClickContainer(-1, 0, 4);  // 背包满了，丢出
                    game.m_heldItemStack = {};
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
        ImGui::TextDisabled("%s", Tr(game.m_blockRegistry, "inventory.hotbar"));
        ImGui::Spacing();
        for (int col = 0; col < 9; ++col) {
            DrawSlot(col);
        }

        // 3. 绘制鼠标跟随物品
        if (!game.m_heldItemStack.isEmpty()) {
            ImVec2 mousePos = io.MousePos;
            float inset = SLOT_SIZE * 0.3f;
            ImU32 itemColor = GetItemColor(game.m_heldItemStack.type);

            dl->AddRectFilled(ImVec2(mousePos.x - inset, mousePos.y - inset),
                              ImVec2(mousePos.x + inset, mousePos.y + inset), itemColor);

            if (game.m_heldItemStack.count > 1) {
                char cnt[8];
                std::snprintf(cnt, sizeof(cnt), "%d", game.m_heldItemStack.count);
                dl->AddText(ImVec2(mousePos.x + inset, mousePos.y + inset), IM_COL32_WHITE, cnt);
            }
        }
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    io.MouseDrawCursor = false;
}

void ClientUI::ProcessTouchInputAndDrawOverlay(Eng::Engine& engine, MyGame& game) {
    if (game.m_inventoryOpen || game.m_menuOpen) {
        return;
    }

    if (game.m_activeInputMode != MyGame::InputMode::Touch && !game.m_isEditingLayout) {
        return;
    }

    // ★ 统一从 ECS 取本地玩家，读写朝向/飞行模式
    auto* localPlayer = game.m_entityManager.GetEntity(game.m_localPlayerEntity);
    if (!localPlayer || !localPlayer->player) {
        return;
    }

    ImGuiIO& io = ImGui::GetIO();
    ImVec2 sz = io.DisplaySize;
    ImDrawList* fgDraw = ImGui::GetForegroundDrawList();

    // 记录哪些触摸点已经被虚拟按键消耗
    std::unordered_set<int64_t> consumedTouches;

    // 1. 绘制并处理虚拟按键
    for (size_t i = 0; i < game.m_virtualButtons.size(); ++i) {
        auto& btn = game.m_virtualButtons[i];
        ImVec2 center(btn.pos.x * sz.x, btn.pos.y * sz.y);
        float rad = btn.radius * sz.x;
        bool isHovered = false;
        bool isActive = false;

        // 视觉层的动态标签（★ 读 ECS 飞行模式）
        std::string labelToShow = btn.label;
        if (btn.actionName == "Jump" && localPlayer->player->flyMode)
            labelToShow = "升";

        if (game.m_isEditingLayout) {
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
            for (const auto& t : game.m_inputService->GetAllTouches()) {
                if (!t.active)
                    continue;
                ImVec2 touchPos(t.pos.x * sz.x, t.pos.y * sz.y);
                float dx = touchPos.x - center.x;
                float dy = touchPos.y - center.y;
                if (dx * dx + dy * dy < rad * rad) {
                    consumedTouches.insert(t.fingerId);
                    isActive = true;

                    // 针对特殊 UI 按键（触发型）：只在手指按下的第一帧触发，防止按住时频繁翻转
                    if (btn.actionName == "OpenMenu") {
                        if (!t.prevActive) {
                            game.m_menuOpen = true;
                        }
                    } else if (btn.actionName == "OpenBackpack") {
                        if (!t.prevActive) {
                            game.m_inventoryOpen = !game.m_inventoryOpen;
                        }
                    } else if (btn.actionName == "ToggleFly") {
                        if (!t.prevActive) {
                            // ★ 与键盘 GetInput 对齐：翻转飞行模式并清空速度/残差
                            localPlayer->player->flyMode = !localPlayer->player->flyMode;
                            localPlayer->player->positionError = glm::vec3(0.0f);
                            localPlayer->player->velocity = glm::vec3(0.0f);
                        }
                    } else {
                        // 持续型按键（Jump, Dig, Place, Sneak）继续走持续注入
                        game.m_inputService->InjectActionState(Eng::service::HashActionName(btn.actionName), true);
                    }
                    break;
                }
            }
        }

        // 绘制按键视觉
        ImU32 color = game.m_isEditingLayout ? IM_COL32(255, 100, 100, 120) : IM_COL32(0, 0, 0, 60);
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
    float safeBottom = Eng::tool::IsMobilePlatform() ? fontSize * SAFE_BOTTOM_RATIO : 0.0f;
    float SLOT = fontSize * 3.5f;
    // 在快捷栏上方留出 20px 的缓冲带，只要手指点到这个区域以下，就绝对不触发摇杆
    float hotbarTopY = sz.y - SLOT - safeBottom - fontSize * 1.5f - 20.0f;

    if (!game.m_isEditingLayout) {
        // ================= 正常游玩模式 =================
        game.m_leftTouchId = -1;

        for (const auto& t : game.m_inputService->GetAllTouches()) {
            if (!t.active || consumedTouches.contains(t.fingerId))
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
                if (game.m_leftTouchId == -1) {
                    game.m_leftTouchId = static_cast<int>(t.fingerId);
                    if (!t.prevActive) {
                        game.m_joystickOriginPx = {touchPos.x, touchPos.y};
                    }
                }
                if (game.m_leftTouchId == t.fingerId) {
                    game.m_joystickCurrentPx = {touchPos.x, touchPos.y};
                    float diffX = touchPos.x - game.m_joystickOriginPx.x;
                    float diffY = touchPos.y - game.m_joystickOriginPx.y;
                    float maxRadius = baseRadius;

                    float lenSqr = diffX * diffX + diffY * diffY;
                    if (lenSqr > maxRadius * maxRadius) {
                        float len = std::sqrt(lenSqr);
                        diffX = (diffX / len) * maxRadius;
                        diffY = (diffY / len) * maxRadius;
                    }
                    game.m_inputService->InjectMoveDir(glm::vec2(diffX / maxRadius, -diffY / maxRadius));
                }
            } else {
                // 右屏视角滑动（★ 写 ECS transform）
                float lenSqr = pxDeltaX * pxDeltaX + pxDeltaY * pxDeltaY;
                if (lenSqr > game.m_touchDeadzone * game.m_touchDeadzone) {
                    localPlayer->transform.yaw += pxDeltaX * game.m_touchSensitivity;
                    localPlayer->transform.pitch -= pxDeltaY * game.m_touchSensitivity;
                    localPlayer->transform.pitch = glm::clamp(localPlayer->transform.pitch, -89.0f, 89.0f);
                }
            }
        }

        // 绘制摇杆
        if (game.m_leftTouchId == -1) {
            // 没触摸时：画在固定位置
            ImVec2 defaultCenter(game.m_joystickBasePos.x * sz.x, game.m_joystickBasePos.y * sz.y);
            fgDraw->AddCircleFilled(defaultCenter, baseRadius, IM_COL32(255, 255, 255, 20));
            fgDraw->AddCircle(defaultCenter, baseRadius, IM_COL32(255, 255, 255, 60), 32, 2.0f);
            fgDraw->AddCircleFilled(defaultCenter, stickRadius, IM_COL32(255, 255, 255, 60));
        } else {
            // 有触摸时：画在手指按下的动态位置
            fgDraw->AddCircleFilled(ImVec2(game.m_joystickOriginPx.x, game.m_joystickOriginPx.y), baseRadius,
                                    IM_COL32(255, 255, 255, 40));
            fgDraw->AddCircle(ImVec2(game.m_joystickOriginPx.x, game.m_joystickOriginPx.y), baseRadius,
                              IM_COL32(255, 255, 255, 100), 32, 2.0f);
            fgDraw->AddCircleFilled(ImVec2(game.m_joystickCurrentPx.x, game.m_joystickCurrentPx.y), stickRadius,
                                    IM_COL32(255, 255, 255, 150));
        }
    } else {
        // ================= 编辑布局模式 =================
        // 允许拖拽摇杆的默认位置
        ImVec2 center(game.m_joystickBasePos.x * sz.x, game.m_joystickBasePos.y * sz.y);

        ImGui::SetCursorScreenPos(ImVec2(center.x - baseRadius, center.y - baseRadius));
        ImGui::InvisibleButton("##joystick_base", ImVec2(baseRadius * 2.0f, baseRadius * 2.0f));

        bool isHovered = ImGui::IsItemHovered();
        bool isActive = ImGui::IsItemActive();

        if (isActive) {
            game.m_joystickBasePos.x += io.MouseDelta.x / sz.x;
            game.m_joystickBasePos.y += io.MouseDelta.y / sz.y;
            // 限制在左半屏内，防止拖到右边影响按钮
            game.m_joystickBasePos.x = glm::clamp(game.m_joystickBasePos.x, 0.05f, 0.45f);
            game.m_joystickBasePos.y = glm::clamp(game.m_joystickBasePos.y, 0.05f, 0.95f);
            center = ImVec2(game.m_joystickBasePos.x * sz.x, game.m_joystickBasePos.y * sz.y);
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
    if (game.m_isEditingLayout) {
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
        ImGui::TextColored(COLOR_WARNING, "%s", Tr(game.m_blockRegistry, "touch_layout.title"));

        ImGui::SetCursorScreenPos(ImVec2(panelPos.x + 10.0f, panelPos.y + 30.0f));
        ImGui::TextUnformatted(Tr(game.m_blockRegistry, "touch_layout.hint"));

        ImGui::SetCursorScreenPos(ImVec2(panelPos.x + 10.0f, panelPos.y + 55.0f));
        if (ImGui::Button(Tr(game.m_blockRegistry, "touch_layout.done"), ImVec2(kEditPanelWidth - 20.0f, 35.0f))) {
            game.m_isEditingLayout = false;
            game.m_menuOpen = true;  // 退出编辑模式后，重新打开设置菜单
            game.SaveSettings(engine);
        }
    }
}

}  // namespace game::client