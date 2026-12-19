/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include <array>

#include "game/client/ScreenStack.h"

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

namespace {

using mg::client::Screen;
using mg::client::ScreenStack;

constexpr std::array<Screen, 4> kScreens{Screen::MainMenu, Screen::WorldSelect, Screen::Connecting, Screen::Playing};

}  // namespace

TEST_CASE("ScreenStack：默认位于主菜单") {
    ScreenStack screens;
    CHECK(screens.current() == Screen::MainMenu);
    CHECK(screens.is(Screen::MainMenu));
    CHECK_FALSE(screens.is(Screen::WorldSelect));
    CHECK_FALSE(screens.is(Screen::Connecting));
    CHECK_FALSE(screens.is(Screen::Playing));
}

TEST_CASE("ScreenStack：四个顶层画面各自可达且只有自身匹配") {
    for (const Screen screen : kScreens) {
        ScreenStack screens;
        screens.show(screen);
        CHECK(screens.current() == screen);
        for (const Screen candidate : kScreens) {
            CHECK(screens.is(candidate) == (candidate == screen));
        }
    }
}

TEST_CASE("ScreenStack：任意两个画面之间可直接切换") {
    for (const Screen from : kScreens) {
        ScreenStack screens;
        screens.show(from);
        for (const Screen to : kScreens) {
            screens.show(to);
            CHECK(screens.current() == to);
            for (const Screen candidate : kScreens) {
                CHECK(screens.is(candidate) == (candidate == to));
            }
        }
    }
}

TEST_CASE("ScreenStack：重复设置同一画面保持幂等") {
    for (const Screen screen : kScreens) {
        ScreenStack screens;
        screens.show(screen);
        screens.show(screen);
        screens.show(screen);
        CHECK(screens.current() == screen);
        for (const Screen candidate : kScreens) {
            CHECK(screens.is(candidate) == (candidate == screen));
        }
    }
}

TEST_CASE("ScreenStack：实例之间互不影响") {
    ScreenStack first;
    ScreenStack second;

    first.show(Screen::Playing);
    CHECK(first.current() == Screen::Playing);
    CHECK(second.current() == Screen::MainMenu);

    second.show(Screen::WorldSelect);
    CHECK(first.current() == Screen::Playing);
    CHECK(second.current() == Screen::WorldSelect);

    first.show(Screen::Connecting);
    CHECK(first.current() == Screen::Connecting);
    CHECK(second.current() == Screen::WorldSelect);
    CHECK(second.is(Screen::WorldSelect));
}
