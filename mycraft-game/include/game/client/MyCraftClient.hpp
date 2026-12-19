// 客户端生命周期：引擎初始化、帧循环、收尾。业务状态仍然全部在 GameApp 里。
#pragma once

#include <memory>

namespace mg::app {
class GameApp;
}

namespace mg {

class MyCraftClient {
public:
    MyCraftClient();
    ~MyCraftClient();
    MyCraftClient(const MyCraftClient&) = delete;
    MyCraftClient& operator=(const MyCraftClient&) = delete;

    int run(int argc, char* argv[]);

private:
    bool start(int argc, char* argv[]);
    void update();
    void render();
    void shutdown();

    std::unique_ptr<mg::app::GameApp> m_app;
    bool m_is_running = false;
};

}  // namespace mg
