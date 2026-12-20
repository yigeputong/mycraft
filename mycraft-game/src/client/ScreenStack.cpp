// 顶层画面切换只是纯状态赋值；进入/离开画面的副作用由 MyCraftClient 的回调执行。
#include "game/client/ScreenStack.h"

namespace mg::client {

Screen ScreenStack::current() const noexcept {
    return m_current;
}

bool ScreenStack::is(Screen screen) const noexcept {
    return m_current == screen;
}

void ScreenStack::show(Screen screen) noexcept {
    m_current = screen;
}

}  // namespace mg::client
