#!/usr/bin/env bash
# 在 WSL2 / Ubuntu 里准备 nuwa 移植的构建依赖。
#
# 用法（装完 WSL 后，在 Ubuntu 终端里）：
#   bash /mnt/c/Users/L1872/Desktop/nuwa\ ios/scripts/wsl-setup.sh
#
# 覆盖：EDK2 固件（package / firmware）、payload、bootimg。
# 不覆盖：build kernel（要 macOS 的 Xcode iPhoneOS SDK）、userdata（要 hdiutil）。
set -euo pipefail

SUDO=""
if [ "$(id -u)" -ne 0 ]; then SUDO="sudo"; fi

echo "==> apt 源与基础包"
$SUDO apt-get update
$SUDO apt-get install -y --no-install-recommends \
  build-essential ca-certificates curl git unzip p7zip-full \
  python3 python3-venv python3-pip \
  uuid-dev nasm iasl \
  clang lld llvm \
  cmake ninja-build bison flex libssl-dev \
  device-tree-compiler unifdef \
  mtools dosfstools e2fsprogs \
  zstd lz4 \
  android-sdk-platform-tools-common fastboot

# ---- EDK2 侧：Mu-Silicium 常用 CLANGPDB + GCC 工具链 ----
# 交叉编译器不是必须（Mu 用 CLANGPDB + clang/lld），装了也不亏，方便编 BootShim
$SUDO apt-get install -y --no-install-recommends gcc-aarch64-linux-gnu || true

# ---- lzfse：替代 macOS 的 /usr/bin/compression_tool 解 kernelcache ----
if ! command -v lzfse >/dev/null 2>&1; then
  echo "==> 编译 lzfse（开源实现，用来解 IPSW 里的 LZFSE kernelcache）"
  tmp=$(mktemp -d)
  git clone --depth=1 https://github.com/lzfse/lzfse "$tmp/lzfse"
  cmake -S "$tmp/lzfse" -B "$tmp/lzfse/build" -DCMAKE_BUILD_TYPE=Release >/dev/null
  cmake --build "$tmp/lzfse/build" -j"$(nproc)" >/dev/null
  $SUDO install -m 0755 "$tmp/lzfse/build/lzfse" /usr/local/bin/lzfse
  rm -rf "$tmp"
fi

echo
echo "==> 版本自检"
for t in python3 clang lld ld.lld nasm iasl dtc mformat mcopy unifdef lzfse fastboot; do
  if command -v "$t" >/dev/null 2>&1; then
    printf '  %-12s ok\n' "$t"
  else
    printf '  %-12s MISSING\n' "$t"
  fi
done

cat <<'EOF'

完成。下一步（在 WSL 里）：
  cd ~
  bash "/mnt/c/Users/L1872/Desktop/nuwa ios/scripts/clone-sources.sh" ~/nuwa-src

注意：WSL 的 /mnt/c 对 git 极慢，源码务必放在 WSL 自己的文件系统（~/ 下），不要放 /mnt/c。
EOF
