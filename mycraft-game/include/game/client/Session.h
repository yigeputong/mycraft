// 客户端当前世界的身份与存档节奏；只做状态决策，不依赖窗口、渲染、日志或应用层。
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace mg::client {

// 调用方提供真实落盘动作；何时写、写哪些、写完如何改状态由 Session 的策略决定。
struct SessionSaveCallbacks {
    std::function<void()> save_blocks;
    std::function<void()> save_player;
    std::function<void()> touch_world;
};

class Session {
public:
    explicit Session(SessionSaveCallbacks callbacks);
    ~Session() = default;

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    // 临时世界在进入档案前先由启动参数或服务器 Welcome 确定种子。
    void setWorldSeed(std::uint32_t seed) noexcept { m_world_seed = seed; }
    [[nodiscard]] std::uint32_t worldSeed() const noexcept { return m_world_seed; }

    // 读档成功后整体替换身份；目录为空等同于临时世界，不读写档案。
    void setCurrentWorld(std::string id, std::string directory, std::uint32_t seed);
    [[nodiscard]] const std::string& currentWorldId() const noexcept { return m_current_world_id; }
    [[nodiscard]] const std::string& currentWorldDir() const noexcept { return m_current_world_dir; }

    [[nodiscard]] bool isActive() const noexcept { return m_world_active; }
    void setActive(bool active) noexcept { m_world_active = active; }

    void setLastSavedRevision(std::uint64_t revision) noexcept { m_last_saved_revision = revision; }
    [[nodiscard]] std::uint64_t lastSavedRevision() const noexcept { return m_last_saved_revision; }
    [[nodiscard]] float autosaveTimer() const noexcept { return m_autosave_timer; }

    // 菜单/联机请求只登记，帧边界由 takePendingWorld 取走一次后执行。
    void requestWorld(std::string_view id);
    [[nodiscard]] std::optional<std::string> takePendingWorld();

    // 返回菜单与保存退出共用：写完后才标记失活；非活动或空目录不落盘。
    void saveOnLeave();
    // 切换前只保存，不改活动标记；随后 enterWorld 负责重设新世界状态。
    void saveBeforeSwitch();
    // 每帧累计 dt；满 10 秒、活动、目录非空且 revision 有变化时才写 blocks。
    void updateAutosave(float dt, std::uint64_t current_revision);

private:
    void saveWorld();

    SessionSaveCallbacks m_callbacks;
    std::string m_current_world_id;
    std::string m_current_world_dir;
    std::uint32_t m_world_seed = 0U;
    bool m_world_active = false;
    std::uint64_t m_last_saved_revision = 0U;
    float m_autosave_timer = 0.0F;
    std::string m_pending_world_id;
};

}  // namespace mg::client
