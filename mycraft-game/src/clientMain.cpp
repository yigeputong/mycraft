// Mycraft 客户端入口：剧本式主干。业务状态在 GameApp 里，这里只负责
// 引擎初始化、参数解析、帧循环与收尾。
#include <MyCraft/core.hpp>
#include <MyCraft/main.hpp>
#include <MyCraft/platform.hpp>
#include <memory>

#include "game/app/AppOptions.h"
#include "game/app/GameApp.hpp"
#include "game/app/WorldStore.h"

int main(int argc, char* argv[]) {
    // --help/参数错误也要走这里：控制台默认代码页可能是 936，帮助文字是 UTF-8。
    mc::useUtf8Console();
    mc::addSink(std::make_shared<mc::ConsoleSink>(true));

    const game::app::Options options = game::app::parseOptions(argc, argv);
    if (options.help) {
        game::app::printUsage();
        return 0;
    }

    const std::string assets_root = game::app::resolveAssetsRoot(options.assets_root);

    mc::Config config;
    config.app_name = "Mycraft";
    config.assets_root = assets_root;
    config.features = mc::Feature::Video;
    config.log_level = mc::LogLevel::Info;
    if (const mc::Status status = mc::init(config); !status) {
        mc::shutdown();
        return 1;
    }

    const std::unique_ptr<game::app::GameApp> app = game::app::GameApp::Create(options);
    if (!app) {
        mc::shutdown();
        return 1;
    }

    while (app->isRunning()) {
        app->pollEvents();
        app->update(app->deltaTime());
        app->render();
    }
    app->saveAndShutdown();
    return 0;
}