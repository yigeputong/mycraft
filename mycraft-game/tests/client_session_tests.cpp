/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "game/client/Session.h"

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

namespace {

using mg::client::Session;
using mg::client::SessionSaveCallbacks;

// 用记录回调替代磁盘：事件顺序同时证明写了什么、没写什么以及在哪个状态下写。
struct Recorder {
    std::vector<std::string> events;
    Session* session = nullptr;
    std::uint64_t revision_during_blocks = 0U;
    float timer_during_blocks = -1.0F;
    bool active_during_touch = false;
};

SessionSaveCallbacks makeCallbacks(Recorder& recorder) {
    return {
        .save_blocks =
            [&recorder]() {
                recorder.events.emplace_back("blocks");
                if (recorder.session != nullptr) {
                    recorder.revision_during_blocks = recorder.session->lastSavedRevision();
                    recorder.timer_during_blocks = recorder.session->autosaveTimer();
                }
            },
        .save_player = [&recorder]() { recorder.events.emplace_back("player"); },
        .touch_world =
            [&recorder]() {
                recorder.events.emplace_back("touch");
                if (recorder.session != nullptr) {
                    recorder.active_during_touch = recorder.session->isActive();
                }
            },
    };
}

void activate(Session& session, const char* id = "world-a", const char* directory = "saves/world-a",
              std::uint32_t seed = 1234U, std::uint64_t revision = 5U) {
    session.setCurrentWorld(id, directory, seed);
    session.setLastSavedRevision(revision);
    session.setActive(true);
}

}  // namespace

TEST_CASE("Session：初始状态为空且没有待切换世界") {
    Recorder recorder;
    Session session(makeCallbacks(recorder));
    CHECK(session.worldSeed() == 0U);
    CHECK(session.currentWorldId().empty());
    CHECK(session.currentWorldDir().empty());
    CHECK_FALSE(session.isActive());
    CHECK(session.lastSavedRevision() == 0U);
    CHECK(session.autosaveTimer() == 0.0F);
    CHECK_FALSE(session.takePendingWorld().has_value());
    CHECK(recorder.events.empty());
}

TEST_CASE("Session：待切换世界后者覆盖前者，帧边界取走一次后清空") {
    Recorder recorder;
    Session session(makeCallbacks(recorder));
    session.requestWorld("first");
    session.requestWorld("second");
    const auto overwritten = session.takePendingWorld();
    REQUIRE(overwritten.has_value());
    CHECK(*overwritten == "second");
    CHECK_FALSE(session.takePendingWorld().has_value());

    session.requestWorld("third");
    const auto next_frame = session.takePendingWorld();
    REQUIRE(next_frame.has_value());
    CHECK(*next_frame == "third");
    CHECK_FALSE(session.takePendingWorld().has_value());
    CHECK(recorder.events.empty());
}

TEST_CASE("Session：非活动或空目录时三种策略都不落盘") {
    Recorder recorder;
    Session session(makeCallbacks(recorder));
    session.updateAutosave(20.0F, 9U);
    session.saveBeforeSwitch();
    session.saveOnLeave();
    CHECK(recorder.events.empty());
    CHECK(session.autosaveTimer() == 20.0F);
    CHECK(session.lastSavedRevision() == 0U);

    // 有目录但从未激活：计时仍照常累计，但不会因 revision 不同而写盘。
    session.setCurrentWorld("world-a", "saves/world-a", 7U);
    session.setLastSavedRevision(3U);
    session.updateAutosave(10.0F, 4U);
    session.saveBeforeSwitch();
    session.saveOnLeave();
    CHECK(recorder.events.empty());
    CHECK(session.autosaveTimer() == 30.0F);
    CHECK(session.lastSavedRevision() == 3U);
    CHECK_FALSE(session.isActive());

    // 临时世界即使激活也没有目录可写，不凭空创建存档。
    session.setCurrentWorld("temporary", "", 8U);
    session.setActive(true);
    session.updateAutosave(10.0F, 4U);
    session.saveBeforeSwitch();
    session.saveOnLeave();
    CHECK(recorder.events.empty());
    CHECK(session.autosaveTimer() == 40.0F);
    CHECK(session.lastSavedRevision() == 3U);
}

TEST_CASE("Session：离开按 blocks→player→touch 写盘后才失活，重复离开不再写") {
    Recorder recorder;
    Session session(makeCallbacks(recorder));
    recorder.session = &session;
    activate(session);

    session.saveOnLeave();
    CHECK(recorder.events == std::vector<std::string>{"blocks", "player", "touch"});
    CHECK(recorder.active_during_touch);
    CHECK_FALSE(session.isActive());
    CHECK(session.currentWorldId() == "world-a");
    CHECK(session.currentWorldDir() == "saves/world-a");
    CHECK(session.worldSeed() == 1234U);
    CHECK(session.lastSavedRevision() == 5U);

    session.saveOnLeave();
    CHECK(recorder.events.size() == 3U);
}

TEST_CASE("Session：切换前保存按同样顺序写盘但不改变活动标记") {
    Recorder recorder;
    Session session(makeCallbacks(recorder));
    recorder.session = &session;
    activate(session, "world-b", "saves/world-b", 4321U, 11U);

    session.saveBeforeSwitch();
    CHECK(recorder.events == std::vector<std::string>{"blocks", "player", "touch"});
    CHECK(recorder.active_during_touch);
    CHECK(session.isActive());
    CHECK(session.lastSavedRevision() == 11U);

    session.saveBeforeSwitch();
    CHECK(recorder.events.size() == 6U);
    CHECK(session.isActive());

    session.setActive(false);
    recorder.events.clear();
    session.saveBeforeSwitch();
    CHECK(recorder.events.empty());
}

TEST_CASE("Session：自动保存满 10 秒且 revision 变了才只写 blocks，先清计时后更新 revision") {
    Recorder recorder;
    Session session(makeCallbacks(recorder));
    recorder.session = &session;
    activate(session, "world-a", "saves/world-a", 1234U, 5U);

    session.updateAutosave(9.0F, 6U);
    CHECK(recorder.events.empty());
    CHECK(session.autosaveTimer() == 9.0F);
    CHECK(session.lastSavedRevision() == 5U);

    session.updateAutosave(1.0F, 6U);
    CHECK(recorder.events == std::vector<std::string>{"blocks"});
    CHECK(recorder.timer_during_blocks == 0.0F);
    CHECK(recorder.revision_during_blocks == 5U);
    CHECK(session.autosaveTimer() == 0.0F);
    CHECK(session.lastSavedRevision() == 6U);
    CHECK(session.isActive());
    CHECK(session.currentWorldId() == "world-a");
    CHECK(session.currentWorldDir() == "saves/world-a");
    CHECK(session.worldSeed() == 1234U);
}

TEST_CASE("Session：自动保存没有 revision 变化时不写也不清零，改过后再触发") {
    Recorder recorder;
    Session session(makeCallbacks(recorder));
    activate(session, "world-a", "saves/world-a", 1234U, 7U);

    session.updateAutosave(10.0F, 7U);
    CHECK(recorder.events.empty());
    CHECK(session.autosaveTimer() == 10.0F);
    CHECK(session.lastSavedRevision() == 7U);

    session.updateAutosave(1.0F, 7U);
    CHECK(recorder.events.empty());
    CHECK(session.autosaveTimer() == 11.0F);

    session.updateAutosave(0.5F, 8U);
    CHECK(recorder.events == std::vector<std::string>{"blocks"});
    CHECK(session.autosaveTimer() == 0.0F);
    CHECK(session.lastSavedRevision() == 8U);
    CHECK(session.isActive());
}

TEST_CASE("Session：进入、切换与离开都不重置自动保存计时") {
    Recorder recorder;
    Session session(makeCallbacks(recorder));
    activate(session, "world-a", "saves/world-a", 100U, 10U);
    session.updateAutosave(4.0F, 10U);
    CHECK(session.autosaveTimer() == 4.0F);

    session.saveBeforeSwitch();
    CHECK(session.autosaveTimer() == 4.0F);
    CHECK(recorder.events == std::vector<std::string>{"blocks", "player", "touch"});

    activate(session, "world-b", "saves/world-b", 200U, 20U);
    CHECK(session.autosaveTimer() == 4.0F);
    CHECK(session.worldSeed() == 200U);
    CHECK(session.currentWorldId() == "world-b");
    CHECK(session.currentWorldDir() == "saves/world-b");

    session.saveOnLeave();
    CHECK_FALSE(session.isActive());
    CHECK(session.autosaveTimer() == 4.0F);
    recorder.events.clear();

    activate(session, "world-c", "saves/world-c", 300U, 30U);
    CHECK(session.autosaveTimer() == 4.0F);
    session.updateAutosave(5.5F, 31U);
    CHECK(recorder.events.empty());
    CHECK(session.autosaveTimer() == 9.5F);
    session.updateAutosave(0.5F, 31U);
    CHECK(recorder.events == std::vector<std::string>{"blocks"});
    CHECK(session.autosaveTimer() == 0.0F);
    CHECK(session.lastSavedRevision() == 31U);
    CHECK(session.isActive());
}
