// Mycraft 客户端入口：只负责构造客户端并交给 MyCraftClient 跑完整生命周期。
#include "game/client/MyCraftClient.hpp"

int main(int argc, char* argv[]) {
    mg::MyCraftClient client;
    return client.run(argc, argv);
}
