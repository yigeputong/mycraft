#!/usr/bin/env bash
# 在 WSL 里做一次完整复验：同步仓库 -> 重新 configure/build -> ctest -> Vulkan 客户端截图。
#
# 用法（PowerShell）：
#   wsl -d Ubuntu -- bash /mnt/c/Dev/projects/mycraft/scripts/wsl-verify.sh
#   wsl -d Ubuntu -- bash .../wsl-verify.sh /mnt/c/Dev/projects/mycraft /home/me/dev/mycraft
#
# 源目录默认取脚本所在仓库根，目标默认 $HOME/dev/mycraft；都可用参数覆盖。
# 环境变量：VCPKG_ROOT（默认 $HOME/dev/vcpkg）、MC_WSL_BUILD_DIR（默认 build/clang）、
#           MC_WSL_PRESET（默认 linux-clang）、MC_WSL_BUILD_PARALLEL（默认 1）。
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(dirname "$SCRIPT_DIR")"

SRC="${1:-$REPO_ROOT}"
DST="${2:-$HOME/dev/mycraft}"
PRESET="${MC_WSL_PRESET:-linux-clang}"
BUILD_DIR="${MC_WSL_BUILD_DIR:-$DST/build/clang}"
PARALLEL="${MC_WSL_BUILD_PARALLEL:-1}"

export VCPKG_ROOT="${VCPKG_ROOT:-$HOME/dev/vcpkg}"
if [ -d /usr/lib/llvm-23/bin ]; then
    export PATH="/usr/lib/llvm-23/bin:$PATH"
fi

echo "== rsync =="
echo "   src=$SRC"
echo "   dst=$DST"
if [ "$(cd "$SRC" && pwd)" = "$(cd "$DST" 2>/dev/null && pwd || true)" ]; then
    echo "src 与 dst 相同，跳过 rsync"
else
    mkdir -p "$DST" || exit 20
    rsync -a --delete --exclude build --exclude .git --exclude .vs "$SRC"/ "$DST"/ || exit 20
fi

cd "$DST" || exit 21

echo "== configure =="
rm -rf "$BUILD_DIR"
cmake --preset "$PRESET" || exit 22

echo "== build =="
cmake --build "$BUILD_DIR" --parallel "$PARALLEL" || exit 23

echo "== ctest =="
ctest --test-dir "$BUILD_DIR" -C Debug --output-on-failure || exit 24

echo "== run =="
BIN="$BUILD_DIR/Debug/mycraft"
if [ ! -x "$BIN" ]; then
    BIN="$BUILD_DIR/mycraft"
fi
"$BIN" --play --headless --vulkan --frames 8 --screenshot /tmp/linux.png
rc=$?
echo "EXIT=$rc"
ls -l /tmp/linux.png
exit 0
