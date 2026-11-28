#include "game/client/RenderSystem.h"

#include <cmath>
#include <span>
#include <unordered_map>
#include <vector>

#include "MyCraft/ecs/Entity.hpp"

#include "game/client/RenderTypes.h"

namespace game::client {

void RenderSystem::Render(ClientEntityManager& world, const RenderContext& ctx) {
    // 掉落物按"物品 id"分组：同一件物品的十几个掉落物合成一次实例化绘制
    std::unordered_map<game::data::ItemId, std::vector<EntityInstanceData>> itemInstances;

    for (auto& e : world.GetEntities()) {
        if (!e.active)
            continue;

        // 1. 渲染模型（猪）
        if (e.renderable && e.renderable->model) {
            auto& rc = *e.renderable;
            glm::mat4 worldMat = glm::translate(glm::mat4(1.0f), e.transform.position);
            worldMat = glm::rotate(worldMat, glm::radians(e.transform.yaw), glm::vec3(0, 1, 0));
            auto it = rc.model->clips.find(rc.currentClip);
            if (it != rc.model->clips.end()) {
                const auto& clip = it->second;
                float loopTime = (clip.duration > 0.0f) ? std::fmod(rc.animTime, clip.duration) : 0.0f;
                ApplyAnimationToNodes(rc.model->rootNode.get(), clip, loopTime);
            }
            RenderNode(rc.model->rootNode.get(), worldMat, rc, ctx.renderer, ctx.entityShader);
        }

        // 2. 收集掉落物实例化数据
        if (e.item && e.item->itemType != game::data::NO_ITEM) {
            const float entityPhase = static_cast<float>(Eng::ecs::GetEntityIndex(e.id)) * 0.5f;

            EntityInstanceData data;
            data.model = glm::translate(glm::mat4(1.0f), e.transform.position);
            data.model = glm::rotate(data.model, e.item->bobTime * 2.0f, glm::vec3(0, 1, 0));
            data.model = glm::translate(
                data.model, glm::vec3(0.0f, std::sin(e.item->bobTime * 3.0f + entityPhase) * 0.1f + 0.1f, 0.0f));

            if (e.item->isPickingUp) {
                const float scale = 1.0f - e.item->pickupT;
                data.model = glm::scale(data.model, glm::vec3(0.25f * scale));
            } else {
                data.model = glm::scale(data.model, glm::vec3(0.25f));
            }

            itemInstances[e.item->itemType].push_back(data);
        }
    }

    // 3. 提交掉落物批量渲染
    constexpr uint32_t instanceStride = static_cast<uint32_t>(sizeof(EntityInstanceData));
    for (const auto& [itemId, perObjects] : itemInstances) {
        const auto& mesh = ctx.getItemMeshFunc(itemId);
        if (mesh.vbo) {
            ctx.renderer->SubmitInstancedMesh(mesh, ctx.entityShader, ctx.atlasTexture,
                                              std::as_bytes(std::span<const EntityInstanceData>(perObjects)),
                                              instanceStride);
        }
    }
}

void RenderSystem::RenderNode(ModelNode* node, const glm::mat4& parentTransform, const RenderableComponent& rc,
                              Eng::client::SceneRenderer* renderer, const Eng::service::ShaderPtr& entityShader) {
    const glm::mat4 localMat = node->baseTransform * node->currentAnimTransform;
    const glm::mat4 worldMat = parentTransform * localMat;
    for (uint32_t idx : node->meshIndices) {
        const EntityInstanceData data{.model = worldMat};
        renderer->SubmitMesh(rc.model->meshes[idx], entityShader, rc.model->texture, AsBytes(data));
    }
    for (const auto& child : node->children)
        RenderNode(child.get(), worldMat, rc, renderer, entityShader);
}

void RenderSystem::ApplyAnimationToNodes(ModelNode* node, const AnimationClip& clip, float animTime) {
    node->currentAnimTransform = glm::mat4(1.0f);
    for (const auto& channel : clip.channels) {
        if (channel.nodeName == node->name && channel.keyframes.size() >= 2) {
            size_t idx1 = 0;
            for (size_t i = 0; i < channel.keyframes.size(); ++i) {
                if (channel.keyframes[i].time <= animTime)
                    idx1 = i;
                else
                    break;
            }
            const size_t idx2 = (idx1 + 1) % channel.keyframes.size();
            const auto& k1 = channel.keyframes[idx1];
            const auto& k2 = channel.keyframes[idx2];
            float timeDiff = k2.time - k1.time;
            if (timeDiff < 0.0f && clip.duration > 0.0f)
                timeDiff += clip.duration;
            float t = (timeDiff > 0.0f) ? (animTime - k1.time) / timeDiff : 0.0f;
            if (t < 0.0f)
                t += 1.0f;
            const glm::quat finalRot = glm::slerp(k1.rotation, k2.rotation, t);
            node->currentAnimTransform = glm::mat4_cast(finalRot);
            break;
        }
    }
    for (const auto& child : node->children)
        ApplyAnimationToNodes(child.get(), clip, animTime);
}

}  // namespace game::client