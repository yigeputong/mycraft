#include "game/client/Session.h"

#include <utility>

namespace mg::client {

namespace {
constexpr float kAutosaveIntervalSeconds = 10.0F;
}  // namespace

Session::Session(SessionSaveCallbacks callbacks) : m_callbacks(std::move(callbacks)) {}

void Session::setCurrentWorld(std::string id, std::string directory, std::uint32_t seed) {
    m_current_world_id = std::move(id);
    m_current_world_dir = std::move(directory);
    m_world_seed = seed;
}

void Session::requestWorld(std::string_view id) {
    m_pending_world_id.assign(id);
}

std::optional<std::string> Session::takePendingWorld() {
    if (m_pending_world_id.empty()) {
        return std::nullopt;
    }
    std::string next = std::move(m_pending_world_id);
    m_pending_world_id.clear();
    return next;
}

void Session::saveWorld() {
    if (m_callbacks.save_blocks) {
        m_callbacks.save_blocks();
    }
    if (m_callbacks.save_player) {
        m_callbacks.save_player();
    }
    if (m_callbacks.touch_world) {
        m_callbacks.touch_world();
    }
}

void Session::saveOnLeave() {
    if (!m_world_active || m_current_world_dir.empty()) {
        return;
    }
    saveWorld();
    m_world_active = false;
}

void Session::saveBeforeSwitch() {
    if (!m_world_active || m_current_world_dir.empty()) {
        return;
    }
    saveWorld();
}

void Session::updateAutosave(float dt, std::uint64_t current_revision) {
    m_autosave_timer += dt;
    if (m_autosave_timer < kAutosaveIntervalSeconds || !m_world_active || m_current_world_dir.empty() ||
        current_revision == m_last_saved_revision) {
        return;
    }
    m_autosave_timer = 0.0F;
    if (m_callbacks.save_blocks) {
        m_callbacks.save_blocks();
    }
    m_last_saved_revision = current_revision;
}

}  // namespace mg::client
