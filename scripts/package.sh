#!/usr/bin/env sh
# Mycraft 的 Linux/macOS 打包脚本（Windows 用 scripts/package.ps1）。
#
# 用法：./scripts/package.sh [构建目录] [构建配置]
#   ./scripts/package.sh                       # 默认 build/clang + Release
#   ./scripts/package.sh build/appleclang Release
#
# 产物：dist/mycraft-v<版本>-<os>-<arch>.tar.gz
# 契约：归档根只有 assets/ 和两个入口二进制；Windows 另有 MyCraft.dll。不附带文档或通配 DLL。
set -eu

BUILD_DIR="${1:-build/clang}"
CONFIG="${2:-Release}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

# 版本号以根 CMakeLists.txt 为准，避免脚本里再维护一份。
VERSION="$(sed -n 's/^ *project(mycraft VERSION \([0-9][0-9.]*\).*/\1/p' CMakeLists.txt | head -n 1)"
if [ -z "$VERSION" ]; then
    echo "无法从 CMakeLists.txt 解析版本号" >&2
    exit 1
fi

case "$(uname -s)" in
    Darwin) OS=macos ;;
    Linux)  OS=linux ;;
    MINGW*|MSYS*|CYGWIN*) OS=windows ;;
    *)      OS="$(uname -s | tr '[:upper:]' '[:lower:]')" ;;
esac
case "$(uname -m)" in
    x86_64|amd64) ARCH=x86_64 ;;
    arm64|aarch64) ARCH=arm64 ;;
    *) ARCH="$(uname -m)" ;;
esac

OUT="$BUILD_DIR/$CONFIG"
if [ "$OS" = windows ]; then
    CLIENT_NAME="MyCraftGame.exe"
    SERVER_NAME="MyCraftGameServer.exe"
    ENGINE_NAME="MyCraft.dll"
else
    CLIENT_NAME="MyCraftGame"
    SERVER_NAME="MyCraftGameServer"
    # Linux/macOS 仍把引擎静态链进入口，不与 Windows 共用 DLL 发布契约。
    ENGINE_NAME=""
fi

# 只接受白名单里的入口文件与 assets 目录，任何一项缺失都失败。
for name in "$CLIENT_NAME" "$SERVER_NAME" ${ENGINE_NAME:+"$ENGINE_NAME"}; do
    if [ ! -f "$OUT/$name" ]; then
        echo "找不到 $OUT/$name；先构建共享引擎、MyCraftGame 与 MyCraftGameServer" >&2
        exit 1
    fi
done
if [ ! -d "$OUT/assets" ] || [ ! -d "$OUT/assets/data" ]; then
    echo "找不到完整的运行期资产 $OUT/assets/data" >&2
    exit 1
fi

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT
cp "$OUT/$CLIENT_NAME" "$STAGE/$CLIENT_NAME"
cp "$OUT/$SERVER_NAME" "$STAGE/$SERVER_NAME"
if [ -n "$ENGINE_NAME" ]; then
    cp "$OUT/$ENGINE_NAME" "$STAGE/$ENGINE_NAME"
fi
cp -R "$OUT/assets" "$STAGE/assets"

# staging 顶层必须严格等于白名单，防止旧产物或文档混入。
STAGED="$(ls -A "$STAGE" | sort | tr '\n' ' ')"
EXPECTED="$(printf '%s\n' "$CLIENT_NAME" "$SERVER_NAME" ${ENGINE_NAME:+"$ENGINE_NAME"} assets | sort | tr '\n' ' ')"
if [ "$STAGED" != "$EXPECTED" ]; then
    echo "staging 顶层不符合发布契约：$STAGED" >&2
    exit 1
fi

mkdir -p dist
NAME="mycraft-v${VERSION}-${OS}-${ARCH}"
tar -C "$STAGE" -czf "dist/${NAME}.tar.gz" .
echo "已生成 dist/${NAME}.tar.gz"
