#!/usr/bin/env bash
# 在 Linux 上做一次"能编译能跑"的验证（WSL/原生都适用）。
#
# 不依赖 vcpkg：依赖从发行版仓库用 apt-get download 解到用户目录（不需要 root），
# 缺的 SDL3_net 从源码编。图形后端只开 Vulkan（软件 lavapipe 也能跑），
# 这样不需要 glad；要 GL 后端请用 vcpkg 的 x64-linux-static 三元组。
#
# 用法：scripts/verify-linux.sh [--deps-only|--full]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEPS="${MC_LINUX_DEPS:-$HOME/mc-deps}"
PREFIX="$DEPS/root"
BUILD="$ROOT/build/linux-verify"
MODE="${1:---full}"

mkdir -p "$DEPS/debs" "$PREFIX"

fetch_debs() {
    # dpkg -x 保留 usr/ 前缀；平铺成 <prefix>/{include,lib} 让 CMAKE_PREFIX_PATH 生效。
    ln -sfn usr/include "$PREFIX/include"
    ln -sfn usr/lib/x86_64-linux-gnu "$PREFIX/lib"
    mkdir -p "$PREFIX/share"
    ln -sfn ../usr/share/cmake "$PREFIX/share/cmake"
    if [ -d "$PREFIX/usr/lib/x86_64-linux-gnu/cmake/SDL3" ]; then
        echo "依赖已存在：$PREFIX"
        return
    fi
    cd "$DEPS/debs"
    apt-get download \
        libsdl3-dev libsdl3-0 libsdl3-image-dev libsdl3-image0 \
        libglm-dev nlohmann-json3-dev doctest-dev \
        libvulkan-memory-allocator-dev \
        libvulkan-dev libvulkan1
    for f in ./*.deb; do dpkg -x "$f" "$PREFIX"; done
    ln -sfn usr/include "$PREFIX/include"
    ln -sfn usr/lib/x86_64-linux-gnu "$PREFIX/lib"
    mkdir -p "$PREFIX/share"
    ln -sfn ../usr/share/cmake "$PREFIX/share/cmake"
    echo "依赖解压到 $PREFIX"
}

build_sdl3_net() {
    if [ -f "$PREFIX/lib/libSDL3_net.a" ] || [ -f "$PREFIX/lib64/libSDL3_net.a" ]; then
        echo "SDL3_net 已存在"
        return
    fi
    cd "$DEPS"
    [ -d SDL_net ] || git clone --depth 1 https://github.com/libsdl-org/SDL_net
    cd SDL_net
    cmake -S . -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$PREFIX" \
        -DCMAKE_PREFIX_PATH="$PREFIX" \
        -DBUILD_SHARED_LIBS=OFF \
        -DSDLNET_TESTS=OFF
    cmake --build build --parallel "$(nproc)"
    cmake --install build
}

build_volk() {
    # Debian 的 libvolk-dev 是 GNU Radio 的向量库，和 Vulkan 的 volk 同名；
    # 发行版没有 Vulkan volk，只能从源码装到私有前缀。
    if [ -f "$PREFIX/lib/libvolk.a" ] || [ -f "$PREFIX/lib64/libvolk.a" ]; then
        echo "volk 已存在"
        return
    fi
    cd "$DEPS"
    [ -d volk ] || git clone --depth 1 https://github.com/zeux/volk
    cd volk
    cmake -S . -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$PREFIX" \
        -DVOLK_INSTALL=ON \
        -DVOLK_STATIC_DEFINES=ON
    cmake --build build --parallel "$(nproc)"
    cmake --install build
}

configure_and_build() {
    cmake -S "$ROOT" -B "$BUILD" -G Ninja \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DCMAKE_PREFIX_PATH="$PREFIX" \
        -DMC_ENABLE_RHI_GL=OFF \
        -DMC_ENABLE_RHI_VK=ON \
        -DMC_ENABLE_NET=ON \
        -DMYCRAFT_BUILD_GAME=ON \
        -DMYCRAFT_BUILD_TESTS=ON \
        -DMYCRAFT_BUILD_UNIT_TESTS=ON \
        -DMYCRAFT_USE_SCCACHE=OFF
    cmake --build "$BUILD" --parallel "$(nproc)"
}

run_tests() {
    ctest --test-dir "$BUILD" --output-on-failure
    if [ -x "$BUILD/RelWithDebInfo/mycraft-server" ]; then
        echo "服务端二进制存在：$BUILD/RelWithDebInfo/mycraft-server"
    fi
}

fetch_debs
build_sdl3_net
build_volk
if [ "$MODE" = "--deps-only" ]; then
    echo "只装依赖，结束"
    exit 0
fi
configure_and_build
run_tests
