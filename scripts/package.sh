#!/usr/bin/env sh
# Mycraft 的 Linux/macOS 打包脚本（对应 scripts/package.ps1 的 Windows 版）。
#
# 用法：./scripts/package.sh [构建目录] [构建配置]
#   ./scripts/package.sh                       # 默认 build/clang + RelWithDebInfo
#   ./scripts/package.sh build/appleclang Release
#
# 产物：dist/mycraft-v<版本>-<os>-<arch>.tar.gz
set -eu

BUILD_DIR="${1:-build/clang}"
CONFIG="${2:-RelWithDebInfo}"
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
    *)      OS="$(uname -s | tr '[:upper:]' '[:lower:]')" ;;
esac
case "$(uname -m)" in
    x86_64|amd64) ARCH=x86_64 ;;
    arm64|aarch64) ARCH=arm64 ;;
    *) ARCH="$(uname -m)" ;;
esac

OUT="$BUILD_DIR/$CONFIG"
if [ ! -f "$OUT/mycraft-next" ]; then
    echo "找不到 $OUT/mycraft-next，先构建：cmake --build --preset ..." >&2
    exit 1
fi

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

cp "$OUT/mycraft-next" "$STAGE/"
[ -f "$OUT/mycraft-server" ] && cp "$OUT/mycraft-server" "$STAGE/"
cp -R "$OUT/assets" "$STAGE/assets"
cp README.md CHANGELOG.md "$STAGE/"

mkdir -p dist
NAME="mycraft-v${VERSION}-${OS}-${ARCH}"
tar -C "$STAGE" -czf "dist/${NAME}.tar.gz" .
echo "已生成 dist/${NAME}.tar.gz"
