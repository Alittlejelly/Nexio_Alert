#!/bin/bash
# 一次跑完所有宿主机自测。
#
# 这些测试不参与模块构建（目标板跑不了 stdio），只用来在改代码后
# 快速确认解析、周次、时间换算、选路解析没有被改坏。
set -e
cd "/mnt/d/mimoProject/canopus version"
mkdir -p /tmp/nab
SDK=/mnt/e/Work/canopus/Canopus/sdk/c
OUT=/tmp/nab

fail=0
run() {
    local name="$1"; shift
    echo "--- $name ---"
    if "$@"; then
        :
    else
        echo "!! $name 失败"
        fail=1
    fi
}

# 解析 / 周次 / 调休
gcc -std=c99 -Wall -Wextra -I src -I "$SDK" -o "$OUT/host_test" \
    tests/host_test.c src/na_json.c src/na_schedule.c
run host_test "$OUT/host_test"

# 周次边界
gcc -std=c99 -Wall -Wextra -I src -I "$SDK" -o "$OUT/weeks_test" \
    tests/weeks_test.c src/na_json.c src/na_schedule.c
run weeks_test "$OUT/weeks_test"

# sentAt 大整数
gcc -std=c99 -Wall -Wextra -I src -I "$SDK" -o "$OUT/sentat_test" \
    tests/sentat_test.c src/na_json.c src/na_schedule.c
run sentat_test "$OUT/sentat_test"

# 时间拆分（含参考 64 位除法比对）
# 注意要带 na_clock.c：na_remind.c 现在依赖它做系统时钟对表。
# na_summary.c：na_remind.c 的摘要模式依赖它。
gcc -std=c99 -Wall -Wextra -I src -I "$SDK" -o "$OUT/clock_exact_test" \
    tests/clock_exact_test.c src/na_remind.c src/na_clock.c \
    src/na_schedule.c src/na_json.c src/na_summary.c
run clock_exact_test "$OUT/clock_exact_test"

# 基准秒级换算（诊断页对账用）
gcc -std=c99 -Wall -Wextra -I src -I "$SDK" -o "$OUT/base_second_test" \
    tests/base_second_test.c src/na_remind.c src/na_clock.c \
    src/na_schedule.c src/na_json.c src/na_summary.c
run base_second_test "$OUT/base_second_test"

# exportedAt 解析与路径比较（选路用）
gcc -std=c99 -Wall -Wextra -o "$OUT/peek_test" tests/peek_test.c
run peek_test "$OUT/peek_test"

# clock_gettime 地址表解析（错一位就是 HardFault）
gcc -std=c99 -Wall -Wextra -I src -I "$SDK" -o "$OUT/clock_addr_test" tests/clock_addr_test.c src/na_clock.c
run clock_addr_test "$OUT/clock_addr_test"

# 「今天剩余的课」摘要解析
gcc -std=c99 -Wall -Wextra -I src -o "$OUT/summary_test" \
    tests/summary_test.c src/na_summary.c src/na_json.c
run summary_test "$OUT/summary_test"

# 界面树：节点 key 唯一（DUP_KEY 会整页黑屏）、深度/数量上限、
# 后端字段合法性，设计稿（112:285 / 111:176 / 118:494）的坐标与取色，
# 徽标位图写入，以及点击判定。需要真实 UI runtime + 内嵌位图。
CANOPUS_ROOT=${CANOPUS_ROOT:-/mnt/e/Work/canopus/Canopus}
gcc -std=c99 -Wall -Wextra -I src -I "$SDK" -o "$OUT/ui_tree_test" \
    tests/ui_tree_test.c src/na_icons.c "$CANOPUS_ROOT/runtime/ui/canopus_ui.c"
run ui_tree_test "$OUT/ui_tree_test"

echo
if [ "$fail" -ne 0 ]; then
    echo "有测试失败"
    exit 1
fi
echo "全部通过"
