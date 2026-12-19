#include "game/client/Replication.h"

namespace mg::client {

Replication::Replication() noexcept = default;
Replication::~Replication() = default;

std::uint32_t Replication::connectedSeed() const noexcept {
    return m_seed;
}

void Replication::setConnectedSeed(std::uint32_t seed) noexcept {
    m_seed = seed;
}

const glm::vec3& Replication::connectedSpawn() const noexcept {
    return m_spawn;
}

void Replication::setConnectedSpawn(const glm::vec3& spawn) noexcept {
    m_spawn = spawn;
}

std::uint16_t Replication::localPlayerId() const noexcept {
    return m_player_id;
}

void Replication::setLocalPlayerId(std::uint16_t id) noexcept {
    m_player_id = id;
}

Replication::RemotePlayers& Replication::remotePlayers() noexcept {
    return m_players;
}

const Replication::RemotePlayers& Replication::remotePlayers() const noexcept {
    return m_players;
}

Replication::RemotePlayerViews& Replication::remotePlayerViews() noexcept {
    return m_views;
}

const Replication::RemotePlayerViews& Replication::remotePlayerViews() const noexcept {
    return m_views;
}

Replication::PlayerNames& Replication::playerNames() noexcept {
    return m_names;
}

const Replication::PlayerNames& Replication::playerNames() const noexcept {
    return m_names;
}

Replication::RemotePigs& Replication::remotePigs() noexcept {
    return m_pigs;
}

const Replication::RemotePigs& Replication::remotePigs() const noexcept {
    return m_pigs;
}

Replication::PigIds& Replication::announcedPigs() noexcept {
    return m_announced;
}

const Replication::PigIds& Replication::announcedPigs() const noexcept {
    return m_announced;
}

std::uint16_t Replication::allocatePigId() noexcept {
    return m_pig_id_counter++;
}

float Replication::pigStateTimer() const noexcept {
    return m_pig_timer;
}

void Replication::setPigStateTimer(float seconds) noexcept {
    m_pig_timer = seconds;
}

float Replication::netStateTimer() const noexcept {
    return m_net_timer;
}

void Replication::setNetStateTimer(float seconds) noexcept {
    m_net_timer = seconds;
}

Replication::PendingEdits& Replication::pendingEdits() noexcept {
    return m_edit_ledger;
}

const Replication::PendingEdits& Replication::pendingEdits() const noexcept {
    return m_edit_ledger;
}

Replication::PendingPickups& Replication::pendingPickups() noexcept {
    return m_pickup_ledger;
}

const Replication::PendingPickups& Replication::pendingPickups() const noexcept {
    return m_pickup_ledger;
}

}  // namespace mg::client
