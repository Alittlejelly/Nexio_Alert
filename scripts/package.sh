#!/bin/bash
# 构建 + 打包（两个 target 一起）。
#
# 注意：canopus package 不会自动构建，只打包已有 ELF，
# 所以这里固定用 --build 一次做完。
set -e
cd "/mnt/d/mimoProject/canopus version"
export CANOPUS_ROOT=/mnt/e/Work/canopus/Canopus
export CANOPUS_WERROR=1
"$CANOPUS_ROOT/target/release/canopus" package --build
