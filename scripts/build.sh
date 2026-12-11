#!/bin/bash
# 只构建、只校验，不打包（改完代码想快速看有没有引入 __aeabi_* helper 时用）。
#
# 关键看 summary 里的 "0 undefined"：非 0 说明引入了 libgcc 辅助函数，
# 目标板会加载失败（零导入要求）。
set -e
cd "/mnt/d/mimoProject/canopus version"
export CANOPUS_ROOT=/mnt/e/Work/canopus/Canopus
export CANOPUS_WERROR=1
"$CANOPUS_ROOT/target/release/canopus" build 2>&1 | tail -n 25
