// MyCraft Engine
// Copyright (c) 2026 yigeputong <https://github.com/yigeputong/mycraft>
// SPDX-License-Identifier: MIT

/**
 * # CategoryECS
 *
 * 轻量 ECS：实体句柄、实体存储、系统接口、线性调度器。
 *
 * 引擎不认识任何组件，也不认识渲染：ECSISystemT 只有 Update，没有 Render。
 * 把渲染塞进系统基类，等于让引擎的 ECS 依赖渲染后端，那样服务端就永远裁不掉
 * 渲染代码。
 *
 * 组件就是业务结构体的字段，没有任何注册表：EntityT 提供什么成员，系统就能用
 * 什么成员。
 *
 * ## 线程安全
 *
 * 不是线程安全的。ECSEntityStore 里的 freelist、generation 表与组件容器都没有锁，
 * 所有创建 / 销毁 / 遍历必须在同一线程；系统调度器也是线性执行，不并行。
 *
 * 这是刻意的：客户端与服务端都是单线程推世界，加锁只会让每条路径都变慢。真要
 * 并行更新，正确做法是按实体分片、每片独占一部分实体，而不是给存储加锁。
 */

#pragma once

#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace mc {

/**
 * 实体句柄，64 位打包 ID。
 *
 * 位布局：
 *
 * ```
 * [ 高 32 位 Generation 版本号 ][ 低 32 位 Index 槽位索引 ]
 * ```
 *
 * Generation 在每次销毁时自增，用来把「已经失效的旧 ID」和「复用同一槽位的
 * 新实体」彻底区分开：旧 ID 查不到新实体。
 */
using ECSEntityId = uint64_t;

/**
 * 空句柄，恒为 0。
 *
 * 因此槽位的初始 generation 必须从 1 开始（见 ECSEntityStore::CreateEntity），
 * 否则 index 0 的首个实体会拿到 ID == 0，与空句柄撞值。
 */
constexpr ECSEntityId ECS_INVALID_ENTITY = 0;

/**
 * \param id 实体 ID。
 * \returns 槽位下标。
 */
[[nodiscard]] constexpr uint32_t ECSEntityIndex(ECSEntityId id) noexcept {
    return static_cast<uint32_t>(id & 0xFFFFFFFFull);
}

/**
 * \param id 实体 ID。
 * \returns 版本号。
 */
[[nodiscard]] constexpr uint32_t ECSEntityGeneration(ECSEntityId id) noexcept {
    // 位移量写 32u：字面量 32 是 int，会被 bugprone-signed-bitwise 判成有符号操作数
    return static_cast<uint32_t>(id >> 32u);
}

/**
 * 把下标与版本号打包成实体 ID。
 *
 * \param index 槽位下标。
 * \param generation 版本号，不要传 0。
 * \returns 打包后的 ID。
 */
[[nodiscard]] constexpr ECSEntityId ECSMakeEntityId(uint32_t index, uint32_t generation) noexcept {
    return (static_cast<uint64_t>(generation) << 32u) | static_cast<uint64_t>(index);
}

/**
 * 系统基类。
 *
 * 两个模板参数把「世界长什么样」和「tick 上下文长什么样」全部交给业务决定。
 * 引擎不认识任何组件，也不认识渲染：这里**没有** Render。
 *
 * \param WorldT 世界类型，通常是业务自己的 World 或 ECSEntityStore<EntityT>。
 * \param TickContextT 每 tick 传给系统的只读上下文。
 */
template <typename WorldT, typename TickContextT>
class ECSISystemT {
public:
    virtual ~ECSISystemT() = default;

    /**
     * 执行一次 tick。
     *
     * \param world 世界，系统按需原地修改。
     * \param ctx 本 tick 的只读上下文。
     */
    virtual void Update(WorldT& world, const TickContextT& ctx) = 0;
};

namespace detail {

/**
 * 可选断言钩子：EntityT 提供 IsPristine() 就会被检查。
 *
 * 不提供也能正常编译——引擎不应该强制业务实现一个调试方法。
 */
template <typename T>
concept HasPristineCheck = requires(const T& e) {
    { e.IsPristine() } -> std::convertible_to<bool>;
};

}  // namespace detail

/**
 * 实体存储。
 *
 * 只认识三件事：EntityT 有 id / active 字段，有 ResetComponents() 方法，可默认
 * 构造。它不认识任何组件，也不知道 EntityT 长什么样。
 *
 * 对 EntityT 的契约：
 *
 * 1. `mc::ECSEntityId id;` 默认 ECS_INVALID_ENTITY
 * 2. `bool active;` 默认 true
 * 3. `void ResetComponents();` 幂等；清空全部可选组件，但不碰 id / active
 * 4. 可默认构造
 *
 * 线程模型：本类**不是**线程安全的。容器是 std::deque：push_back 不会让已有
 * 元素的引用失效，但会让全部迭代器失效。因此「一边遍历一边在别的线程创建实体」
 * 仍然是未定义行为，跨线程访问必须由调用方自己加锁。
 *
 * \param EntityT 业务实体类型。
 */
template <typename EntityT>
class ECSEntityStore {
public:
    ECSEntityStore() = default;

    // 世界是唯一权威数据，禁止拷贝：拷贝出来的两个世界会各自分发相同的 ID。
    ECSEntityStore(const ECSEntityStore&) = delete;
    ECSEntityStore& operator=(const ECSEntityStore&) = delete;

    /**
     * 创建实体，优先复用 free list 里的槽位。
     *
     * 复用槽位前会断言 IsPristine()（如果 EntityT 提供），再调用
     * ResetComponents()：断言失败说明有路径绕过 DestroyEntity 释放了槽位，或者
     * 新增组件忘了在 ResetComponents() 里补一行。
     *
     * \returns 新实体的 ID，保证不为 0。
     */
    ECSEntityId CreateEntity() {
        uint32_t index = 0;
        uint32_t generation = 0;

        if (!m_freeIndices.empty()) {
            index = m_freeIndices.back();
            m_freeIndices.pop_back();
            generation = m_generations[index];
        } else {
            index = static_cast<uint32_t>(m_entities.size());
            m_entities.emplace_back();
            // 初始 generation 从 1 开始，保证首个实体的 ID 不为 0
            m_generations.push_back(1);
            generation = 1;
        }

        EntityT& e = m_entities[index];

        if constexpr (detail::HasPristineCheck<EntityT>) {
            assert(e.IsPristine() && "Entity slot is not pristine before reuse");
        }

        e.ResetComponents();
        e.id = ECSMakeEntityId(index, generation);
        e.active = true;
        return e.id;
    }

    /**
     * 销毁实体。
     *
     * 立即清空组件：EntityT 可能持有大块资源（例如区块实体持有 shared_ptr<
     * Chunk>，每块约 320KB），若等到槽位复用时才释放，卸载后的内存会在 free
     * list 里长期滞留。
     *
     * 无效 ID 与已销毁的旧 ID 会被静默忽略，因为销毁路径常常是「可能已经没了」
     * 的场景，报错只会制造噪声。
     *
     * \param id 实体 ID。
     */
    void DestroyEntity(ECSEntityId id) {
        const uint32_t index = ECSEntityIndex(id);
        if (index >= m_entities.size()) {
            return;  // 无效 ID
        }

        EntityT& e = m_entities[index];
        if (e.id != id || !e.active) {
            return;  // 已销毁，或已被复用的旧 ID
        }

        e.active = false;

        e.ResetComponents();

        // 注意：e.id 保持原值不清空。调用方可能在销毁之后仍用实体指针读取
        // e->id（例如先 erase 映射再销毁）。失效判定由 active 负责。
        m_generations[index]++;
        m_freeIndices.push_back(index);
    }

    /**
     * 按 ID 取实体。
     *
     * 只有 active 且 generation 匹配才返回非空。返回可写指针是刻意的：系统需要
     * 原地修改组件。
     *
     * \param id 实体 ID。
     * \returns 实体指针；无效、已销毁或版本不匹配时返回 nullptr。
     */
    [[nodiscard]] EntityT* GetEntity(ECSEntityId id) const {
        const uint32_t index = ECSEntityIndex(id);
        if (index >= m_entities.size()) {
            return nullptr;
        }

        const EntityT& e = m_entities[index];
        if (e.active && m_generations[index] == ECSEntityGeneration(id)) {
            return const_cast<EntityT*>(&e);
        }
        return nullptr;
    }

    /**
     * 全部槽位，包含 inactive 的。
     *
     * 调用方必须自己检查 active。遍历期间禁止创建实体（会扩容并让迭代器失效）。
     *
     * \returns 槽位容器的引用。
     */
    std::deque<EntityT>& GetEntities() { return m_entities; }

    /** \copydoc GetEntities() */
    const std::deque<EntityT>& GetEntities() const { return m_entities; }

    /** 清空全部实体与内部簿记。 */
    void Clear() {
        m_entities.clear();
        m_freeIndices.clear();
        m_generations.clear();
    }

private:
    std::deque<EntityT> m_entities;
    std::vector<uint32_t> m_freeIndices;
    std::vector<uint32_t> m_generations;
};

/**
 * 线性调度器：按注册顺序依次 Update。
 *
 * 不做依赖图、不做分组、不做并行。之所以只做到这一步：执行顺序本身就是语义
 * （先拾取再物理，还是先物理再拾取，结果不同），显式注册只是把这条隐式规则挪
 * 到一个看得见的地方，不改变它。
 *
 * 系统对象由调度器独占持有，业务拿到的是引用，生命周期与调度器一致。
 * 调度器不是线程安全的，必须与它驱动的世界在同一线程使用。
 *
 * \param WorldT 世界类型。
 * \param TickContextT 每 tick 的只读上下文。
 */
template <typename WorldT, typename TickContextT>
class ECSSystemScheduler {
public:
    using SystemT = ECSISystemT<WorldT, TickContextT>;

    ECSSystemScheduler() = default;
    ECSSystemScheduler(const ECSSystemScheduler&) = delete;
    ECSSystemScheduler& operator=(const ECSSystemScheduler&) = delete;

    /**
     * 注册一个系统。
     *
     * \param args 转发给系统构造函数。
     * \returns 系统引用，便于在外部配置状态。
     */
    template <typename T, typename... Args>
    T& Add(Args&&... args) {
        static_assert(std::is_base_of_v<SystemT, T>,
                      "System must derive from mc::ECSISystemT<WorldT, TickContextT>");

        auto owned = std::make_unique<T>(std::forward<Args>(args)...);
        T& ref = *owned;
        m_systems.push_back(std::move(owned));
        return ref;
    }

    /**
     * 按注册顺序执行全部系统。
     *
     * \param world 世界。
     * \param ctx 本 tick 的只读上下文。
     */
    void UpdateAll(WorldT& world, const TickContextT& ctx) {
        for (const auto& system : m_systems) {
            system->Update(world, ctx);
        }
    }

    /** 注销全部系统。 */
    void Clear() noexcept { m_systems.clear(); }

    /** \returns 已注册的系统数。 */
    [[nodiscard]] std::size_t Size() const noexcept { return m_systems.size(); }

    /** \returns 是否没有注册任何系统。 */
    [[nodiscard]] bool Empty() const noexcept { return m_systems.empty(); }

private:
    std::vector<std::unique_ptr<SystemT>> m_systems;
};

}  // namespace mc
