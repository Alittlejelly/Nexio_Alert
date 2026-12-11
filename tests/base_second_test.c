/*
 * base_second_test.c — 验证基准时刻的秒级换算。
 *
 * 为什么单独建这个测试：诊断界面上「基准」那一行现在显示 HH:MM:SS，
 * 用户要拿它和快应用的「导出于 HH:MM:SS」逐位比对。如果秒数算错，
 * 比对结果就会误导人 —— 明明读对了文件，却因为显示错误去查别的地方。
 *
 * 这里的做法是把 na_remind_set_clock 的换算逻辑抄一份「参考实现」
 * （直接用 64 位除法，主机上没有零导入限制），然后对一批真实 epoch
 * 毫秒逐一比对日序、分钟、秒三项。
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "na_remind.h"

static int g_fail;
static int g_total;

static void check(int64_t cache_ms, int32_t want_days, int32_t want_sec)
{
    int32_t days = 0;
    int16_t minute = 0;
    int32_t sec = 0;
    int rc1;
    int rc2;

    na_remind_set_clock(cache_ms);
    rc1 = na_remind_base_clock(&days, &minute);
    rc2 = na_remind_base_second(&sec);

    g_total++;
    if (rc1 != 0 || rc2 != 0) {
        printf("FAIL %lld: 取基准失败 rc=%d/%d\n", (long long)cache_ms, rc1, rc2);
        g_fail++;
        return;
    }
    if (days != want_days) {
        printf("FAIL %lld: days=%d 期望 %d\n",
               (long long)cache_ms, days, want_days);
        g_fail++;
        return;
    }
    if (sec != want_sec) {
        printf("FAIL %lld: sec=%d 期望 %d\n", (long long)cache_ms, sec, want_sec);
        g_fail++;
        return;
    }
    /* 分钟和秒必须自洽：sec/60 == minute */
    if (sec / 60 != (int32_t)minute) {
        printf("FAIL %lld: sec=%d 与 minute=%d 不自洽\n",
               (long long)cache_ms, sec, minute);
        g_fail++;
        return;
    }
}

int main(void)
{
    /* 参考实现：直接用 64 位除，主机上允许。 */
    const int64_t cases[] = {
        1765000000000LL,   /* 2025-12-06 12:26:40 UTC */
        1796552240000LL,   /* 2026-12-06 左右 */
        1796552240000LL + 3725000LL,  /* 加 1h2m5s，验证秒不丢 */
        1893456000000LL,   /* 2030-01-01 */
        1600000000000LL,   /* 2020-09-13 */
        1700000000000LL,
        1200000000000LL,
        -1,                /* 占位，见下 */
    };

    int i;
    for (i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); i++) {
        int64_t ms = cases[i];
        uint64_t local;
        int32_t want_days;
        int32_t want_sec;

        if (ms < 0) continue;

        /* 加东八区偏移，和 na_remind_set_clock 内部一致 */
        local = (uint64_t)ms + 28800000ULL;
        want_days = (int32_t)(local / 86400000ULL);
        want_sec = (int32_t)((local % 86400000ULL) / 1000ULL);
        check(ms, want_days, want_sec);
    }

    /* 边界：<= 0 时基准无效 */
    na_remind_set_clock(0);
    {
        int32_t s = 12345;
        g_total++;
        if (na_remind_base_second(&s) == 0) {
            printf("FAIL 0: 基准应无效，却返回成功\n");
            g_fail++;
        }
    }

    /*
     * 同一天内连续秒的单调性：adjacent 秒必须相邻，
     * 中间不能出现跳变（这是「显示对齐」的前提）。
     */
    {
        const int64_t base = 1796552240000LL;
        int64_t k;
        int prev = -1;
        for (k = 0; k < 5; k++) {
            int32_t s = 0;
            na_remind_set_clock(base + k * 1000LL);
            if (na_remind_base_second(&s) != 0) continue;
            g_total++;
            if (prev >= 0 && s != prev + 1) {
                printf("FAIL 单调性: %lld 处 %d -> %d\n", (long long)k, prev, s);
                g_fail++;
            }
            prev = s;
        }
    }

    printf("%d/%d 通过\n", g_total - g_fail, g_total);
    return g_fail == 0 ? 0 : 1;
}
