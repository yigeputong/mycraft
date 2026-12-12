// Mycraft 客户端入口：解析参数、装日志、转交 runApp。
#include <MyCraft/core.hpp>
#include <MyCraft/main.hpp>
#include <memory>

#include "game/app/AppOptions.h"
#include "game/app/AppRun.h"

int main(int argc, char* argv[]) {
    mc::addSink(std::make_shared<mc::ConsoleSink>(true));

    const game::app::Options options = game::app::parseOptions(argc, argv);
    if (options.help) {
        game::app::printUsage();
        return 0;
    }
    return game::app::runApp(options);
}