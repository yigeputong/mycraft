#include "game/client/MyCraftClient.hpp"

#include <MyCraft/core.hpp>
#include <MyCraft/main.hpp>
#include <MyCraft/platform.hpp>
#include <memory>
#include <string>

#include "game/app/AppOptions.h"
#include "game/app/GameApp.hpp"

namespace mg {

MyCraftClient::MyCraftClient() = default;
MyCraftClient::~MyCraftClient() = default;

int MyCraftClient::run(int argc, char* argv[]) {
    if (!start(argc, argv)) {
        return 1;
    }

    while (m_is_running) {
        update();
        render();
    }
    shutdown();
    return 0;
}

bool MyCraftClient::start(int argc, char* argv[]) {
    // --help/参数错误也要走这里：控制台默认代码页可能是 936，帮助文字是 UTF-8。
    mc::useUtf8Console();
    mc::addSink(std::make_shared<mc::ConsoleSink>(true));

    const mg::app::Options options = mg::app::parseOptions(argc, argv);
    if (options.help) {
        mg::app::printUsage();
        // 不需要初始化引擎，也不需要进入帧循环；m_is_running 保持 false。
        return true;
    }

    const std::string assets_root = mg::app::resolveAssetsRoot(options.assets_root);

    mc::Config config;
    config.app_name = "Mycraft";
    config.assets_root = assets_root;
    config.features = mc::Feature::Video;
    config.log_level = mc::LogLevel::Info;
    if (const mc::Status status = mc::init(config); !status) {
        mc::shutdown();
        return false;
    }

    m_app = mg::app::GameApp::Create(options);
    if (!m_app) {
        mc::shutdown();
        return false;
    }

    m_is_running = true;
    return true;
}

void MyCraftClient::update() {
    m_app->pollEvents();
    m_app->update(m_app->deltaTime());
}

void MyCraftClient::render() {
    m_app->render();
    // 与原来的 while (app->isRunning()) 等价：退出信号可能来自本帧的
    // pollEvents/update，也可能来自 render 里的 UI 退出按钮。
    m_is_running = m_app->isRunning();
}

void MyCraftClient::shutdown() {
    if (m_app) {
        m_app->saveAndShutdown();
        m_app.reset();
    }
    m_is_running = false;
}

}  // namespace mg
