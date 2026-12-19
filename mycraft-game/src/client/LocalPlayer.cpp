#include "game/client/LocalPlayer.h"

namespace mg::client {

mg::player::State& LocalPlayer::state() noexcept {
    return m_player_state;
}

const mg::player::State& LocalPlayer::state() const noexcept {
    return m_player_state;
}

std::vector<mc::BlockId>& LocalPlayer::palette() noexcept {
    return m_block_palette;
}

const std::vector<mc::BlockId>& LocalPlayer::palette() const noexcept {
    return m_block_palette;
}

float LocalPlayer::handSwing() const noexcept {
    return m_swing;
}

void LocalPlayer::setHandSwing(float swing) noexcept {
    m_swing = swing;
}

bool LocalPlayer::breakRequested() const noexcept {
    return m_pending_break;
}

void LocalPlayer::requestBreak() noexcept {
    m_pending_break = true;
}

void LocalPlayer::clearBreak() noexcept {
    m_pending_break = false;
}

bool LocalPlayer::placeRequested() const noexcept {
    return m_pending_place;
}

void LocalPlayer::requestPlace() noexcept {
    m_pending_place = true;
}

void LocalPlayer::clearPlace() noexcept {
    m_pending_place = false;
}

bool LocalPlayer::dropRequested() const noexcept {
    return m_pending_drop;
}

bool LocalPlayer::dropAllRequested() const noexcept {
    return m_pending_drop_all;
}

void LocalPlayer::requestDrop(bool all) noexcept {
    m_pending_drop = true;
    m_pending_drop_all = all;
}

void LocalPlayer::clearDrop() noexcept {
    m_pending_drop = false;
    m_pending_drop_all = false;
}

void LocalPlayer::clearRequests() noexcept {
    clearBreak();
    clearPlace();
    clearDrop();
}

}  // namespace mg::client
