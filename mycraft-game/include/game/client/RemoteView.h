// 联机远端视图的纯值类型：渲染只读消费，联机账本只写，不携带任何资源或规则。
#pragma once

#include <glm/vec3.hpp>

namespace mg::client {

// 远端玩家插值：网络 20Hz，直接画会抖。每次收到新状态把 from 推到"此刻正在
// 显示的点"，再用 0.1 秒线性追 target。
struct RemotePlayerView {
    bool has_position = false;
    glm::vec3 from{0.0F};
    glm::vec3 to{0.0F};
    float from_yaw = 0.0F;
    float to_yaw = 0.0F;
    float t = 1.0F;
};

// 联机猪：host 分配 net_id 并广播，客户端只镜像位置/朝向；AI 只在 host 上跑。
struct RemotePigView {
    glm::vec3 position{0.0F};
    float yaw_degrees = 0.0F;
    float animation_seconds = 0.0F;
};

}  // namespace mg::client
