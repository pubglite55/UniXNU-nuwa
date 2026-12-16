#!/usr/bin/env bash
# 在 Linux 构建机上一次性拉齐 nuwa 移植需要的源码。
#
#   bash scripts/clone-sources.sh /data/nuwa-src
#
# 说明：
#   - 全部用 --depth=1（只取最新树，构建够用；需要历史时单独 git fetch --unshallow）
#   - UniXNU 主仓必须带子模块，设备仓靠 .gitmodules 引入驱动
#   - 预估总量 40–60 GB，留够磁盘再跑
set -euo pipefail

ROOT=${1:-$HOME/nuwa-src}
mkdir -p "$ROOT"
cd "$ROOT"

clone() {   # clone <dir> <url> [branch]
  local dir=$1 url=$2 branch=${3:-}
  if [ -d "$dir/.git" ]; then
    echo "[skip] $dir 已存在"
    return
  fi
  echo "[clone] $dir"
  if [ -n "$branch" ]; then
    git clone --depth=1 --recurse-submodules --shallow-submodules -b "$branch" "$url" "$dir"
  else
    git clone --depth=1 --recurse-submodules --shallow-submodules "$url" "$dir"
  fi
}

# --- UniXNU 本体与官方参考设备（同 SM8550） ---
clone UniXNU            https://github.com/UniXNU/UniXNU
clone UniXNU-sheng      https://github.com/UniXNU/UniXNU-sheng
clone uefi-sheng        https://github.com/UniXNU/uefi-sheng main

# uefi-sheng 的 sheng 分支带 shengPkg，是 uefi-nuwa 的直接参照；main 上只有 nuwaPkg
echo "[clone] uefi-sheng@sheng（只取分支，供对照）"
git -C uefi-sheng fetch --depth=1 origin sheng:sheng || true

# --- 社区同 SoC 手机移植（红米 K70），手机形态的模板 ---
clone UniXNU-vermeer    https://github.com/yyx2025/UniXNU-vermeer

# --- nuwa 的设备树与内核（事实标准） ---
clone kernel-nuwa       https://github.com/LineageOS/android_kernel_xiaomi_sm8550 -b lineage-22.2
clone kernel-nuwa-mod   https://github.com/LineageOS/android_kernel_xiaomi_sm8550-modules -b lineage-22.2
clone kernel-nuwa-dt    https://github.com/LineageOS/android_kernel_xiaomi_sm8550-devicetrees -b lineage-22.2

# --- 厂商源码参照（官方 sheng 分支，SM8550） ---
clone micode-sm8550     https://github.com/MiCode/Xiaomi_Kernel_OpenSource -b sheng-u-oss

# --- UEFI 上游（nuwaPkg 出处；uefi-sheng 已经是它的 fork，留一份对照） ---
clone Mu-Silicium       https://github.com/Project-Silicium/Mu-Silicium

# --- 可选：没有 Mac 时补 hdiutil 用（阶段 8 才需要） ---
if [ "${WITH_OSX_KVM:-0}" = "1" ]; then
  clone OSX-KVM         https://github.com/kholia/OSX-KVM
fi

echo
echo "完成，占用：$(du -sh "$ROOT" | cut -f1)"
echo "下一步："
echo "  cd $ROOT/UniXNU-sheng && python3 scripts/check-sheng.py   # 看 sheng 的预检长什么样"
echo "  diff -u $ROOT/UniXNU-sheng/board.toml <项目>/ports/UniXNU-nuwa/board.toml"
