#!/usr/bin/env bash
# 在 WSL 里做一次完整复验：同步仓库 -> 重新 configure/build -> ctest -> Vulkan 客户端截图。
# 用法（PowerShell）：wsl -d Ubuntu -- bash /mnt/c/Dev/projects/mycraft/scripts/wsl-verify.sh
set -uo pipefail

SRC=/mnt/c/Dev/projects/mycraft/
DST=$HOME/dev/mycraft/

export VCPKG_ROOT=$HOME/dev/vcpkg
export PATH=/usr/lib/llvm-23/bin:$PATH

echo "== rsync =="
rsync -a --delete --exclude build --exclude .git --exclude .vs "$SRC" "$DST" || exit 20

cd "$DST" || exit 21

echo "== configure =="
rm -rf build/clang
cmake --preset linux-clang || exit 22

echo "== build =="
cmake --build build/clang --parallel 1 || exit 23

echo "== ctest =="
ctest --test-dir build/clang -C Debug --output-on-failure || exit 24

echo "== run =="
build/clang/Debug/mycraft --play --headless --vulkan --frames 8 --screenshot /tmp/linux.png
rc=$?
echo "EXIT=$rc"
ls -l /tmp/linux.png
exit 0
