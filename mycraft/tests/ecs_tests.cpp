#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <MyCraft/ecs.hpp>

#include <vector>

namespace {

struct Health {
    int hp = 10;
};

struct TestEntity {
    mc::ECSEntityId id = mc::ECS_INVALID_ENTITY;
    bool active = true;
    Health health;
    int* resets = nullptr;

    void ResetComponents() {
        health = Health{};
        if (resets != nullptr) {
            ++*resets;
        }
    }
};

struct TestWorld {
    std::vector<int> order;
};

struct TickContext {
    float delta = 1.0F;
};

struct SystemA final : mc::ECSISystemT<TestWorld, TickContext> {
    void Update(TestWorld& world, const TickContext&) override { world.order.push_back(1); }
};

struct SystemB final : mc::ECSISystemT<TestWorld, TickContext> {
    void Update(TestWorld& world, const TickContext&) override { world.order.push_back(2); }
};

}  // namespace

TEST_CASE("实体：创建、取回与 ID 组成") {
    mc::ECSEntityStore<TestEntity> store;

    const mc::ECSEntityId first = store.CreateEntity();
    CHECK(first != mc::ECS_INVALID_ENTITY);
    CHECK(mc::ECSEntityIndex(first) == 0);
    CHECK(mc::ECSEntityGeneration(first) == 1);

    TestEntity* entity = store.GetEntity(first);
    REQUIRE(entity != nullptr);
    CHECK(entity->id == first);
    CHECK(entity->active);
    CHECK(entity->health.hp == 10);

    const mc::ECSEntityId second = store.CreateEntity();
    CHECK(second != mc::ECS_INVALID_ENTITY);
    CHECK(mc::ECSEntityIndex(second) == 1);
    CHECK(store.GetEntities().size() == 2);
}

TEST_CASE("实体：销毁后槽位复用且版本号递增") {
    mc::ECSEntityStore<TestEntity> store;

    const mc::ECSEntityId first = store.CreateEntity();
    store.DestroyEntity(first);
    CHECK(store.GetEntity(first) == nullptr);
    REQUIRE(store.GetEntities().size() == 1);
    CHECK_FALSE(store.GetEntities().front().active);

    // 旧 ID 在复用后仍必须失效——generation 就是为了这个。
    const mc::ECSEntityId reused = store.CreateEntity();
    CHECK(reused != first);
    CHECK(mc::ECSEntityIndex(reused) == 0);
    CHECK(mc::ECSEntityGeneration(reused) == 2);
    CHECK(store.GetEntity(first) == nullptr);
    CHECK(store.GetEntity(reused) != nullptr);
}

TEST_CASE("实体：销毁会清空组件并调用 ResetComponents") {
    mc::ECSEntityStore<TestEntity> store;

    int resets = 0;
    const mc::ECSEntityId id = store.CreateEntity();
    TestEntity* entity = store.GetEntity(id);
    REQUIRE(entity != nullptr);
    entity->resets = &resets;
    entity->health.hp = 5;

    CHECK(resets == 0);
    store.DestroyEntity(id);
    CHECK(resets == 1);
    CHECK(entity->health.hp == 10);
    CHECK_FALSE(entity->active);

    // 复用槽位时再造一次，同样走 ResetComponents。
    const mc::ECSEntityId reused = store.CreateEntity();
    CHECK(reused != mc::ECS_INVALID_ENTITY);
    CHECK(resets == 2);
    REQUIRE(store.GetEntity(reused) != nullptr);
    CHECK(store.GetEntity(reused)->health.hp == 10);
}

TEST_CASE("实体：无效 ID 与重复销毁被静默忽略") {
    mc::ECSEntityStore<TestEntity> store;

    store.DestroyEntity(mc::ECS_INVALID_ENTITY);
    store.DestroyEntity(999999);
    CHECK(store.GetEntity(mc::ECS_INVALID_ENTITY) == nullptr);
    CHECK(store.GetEntities().empty());

    const mc::ECSEntityId id = store.CreateEntity();
    store.DestroyEntity(id);
    store.DestroyEntity(id);
    CHECK(store.GetEntities().size() == 1);
    CHECK_FALSE(store.GetEntities().front().active);
}

TEST_CASE("实体：GetEntities 包含 inactive 槽位，Clear 全部清空") {
    mc::ECSEntityStore<TestEntity> store;

    const mc::ECSEntityId first = store.CreateEntity();
    const mc::ECSEntityId second = store.CreateEntity();
    store.DestroyEntity(first);
    CHECK(store.GetEntities().size() == 2);
    CHECK(store.GetEntities().front().id == first);
    CHECK_FALSE(store.GetEntities().front().active);
    CHECK(store.GetEntities().back().id == second);
    CHECK(store.GetEntities().back().active);

    store.Clear();
    CHECK(store.GetEntities().empty());
    CHECK(store.GetEntity(second) == nullptr);

    // Clear 之后从 0 号槽位、generation 1 重新开始。
    const mc::ECSEntityId fresh = store.CreateEntity();
    CHECK(mc::ECSEntityIndex(fresh) == 0);
    CHECK(mc::ECSEntityGeneration(fresh) == 1);
}

TEST_CASE("调度器：按注册顺序执行 Update") {
    mc::ECSSystemScheduler<TestWorld, TickContext> scheduler;
    CHECK(scheduler.Empty());
    CHECK(scheduler.Size() == 0);

    auto& first = scheduler.Add<SystemA>();
    scheduler.Add<SystemB>();
    CHECK(scheduler.Size() == 2);
    CHECK_FALSE(scheduler.Empty());

    TestWorld world;
    const TickContext context;
    scheduler.UpdateAll(world, context);

    REQUIRE(world.order.size() == 2);
    CHECK(world.order[0] == 1);
    CHECK(world.order[1] == 2);

    scheduler.Clear();
    CHECK(scheduler.Empty());
    (void)first;
}
