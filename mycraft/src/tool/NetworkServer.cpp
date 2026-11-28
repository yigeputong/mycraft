#include "MyCraft/tool/NetworkServer.hpp"
#include "MyCraft/tool/Log.hpp"

namespace Eng::tool {

bool NetworkServer::Listen(uint16_t port) {
    m_addr = NET_ResolveHostname("localhost");
    if (!m_addr) return false;
    if (NET_WaitUntilResolved(m_addr, 5000) != NET_SUCCESS) return false;

    m_server = NET_CreateServer(m_addr, port, 0);
    return m_server != nullptr;
}

bool NetworkServer::PollAccept() {
    if (!m_server) return false;

    NET_StreamSocket* socket = nullptr;
    NET_AcceptClient(m_server, &socket);
    if (!socket) return false;

    Client client;
    client.id = m_nextClientId++;
    const int id = client.id;
    client.channel = NetworkChannel::FromAccepted(socket);
    m_clients.push_back(std::move(client));

    logInfo(m_logger, "[NetworkServer] Client " << id << " connected");
    if (m_connectCb) m_connectCb(id);
    return true;
}

void NetworkServer::Update() {
    // ① 收集所有待处理消息
    std::vector<std::pair<int, std::vector<uint8_t>>> pending;
    for (auto& c : m_clients) {
        std::vector<uint8_t> data;
        while (c.channel.Receive(data)) {
            pending.emplace_back(c.id, std::move(data));
        }
    }

    // ② 分发（此时不在遍历 m_clients）
    for (auto& [id, data] : pending) {
        if (m_messageCb) m_messageCb(id, data);
        else logError(m_logger, "[NetworkServer] m_messageCb is NULL!");
    }

    // ③ 清理断线
    std::erase_if(m_clients, [this](Client& c) {
        if (!c.channel.IsConnected()) {
            if (m_disconnectCb) m_disconnectCb(c.id);
            logInfo(m_logger, "[NetworkServer] Client " << c.id << " disconnected");
            return true;
        }
        return false;
    });
}

void NetworkServer::Broadcast(std::span<const uint8_t> data) {
    for (auto& client : m_clients) {
        client.channel.Send(data);
    }
}

bool NetworkServer::SendTo(int clientId, std::span<const uint8_t> data) {
    auto it = std::find_if(m_clients.begin(), m_clients.end(),
        [clientId](const Client& c) { return c.id == clientId; });

    if (it == m_clients.end()) {
        logDebug(m_logger, "[NetworkServer] SendTo: client " << clientId << " not found");
        return false;
    }
    return it->channel.Send(data);
}

void NetworkServer::Shutdown() {
    m_clients.clear();
    if (m_server) { NET_DestroyServer(m_server); m_server = nullptr; }
    if (m_addr) { NET_UnrefAddress(m_addr); m_addr = nullptr; }
}

}