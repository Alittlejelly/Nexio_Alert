/*
 * 时间基准换算的精确性测试。
 *
 * 真机上出现「显示 13:34，实际 14:34」——正好差 1 小时。根因是
 * na_remind_set_clock 把 64 位毫秒拆成「日序 + 天内毫秒」时，
 * 逐次累加 2^32 mod 86400000 的余数只做了 if 而不是 while，
 * 余数累加到超过 2D 时少减一次，误差逐次累积成小时级。
 *
 * 这里把修复后的算法与「用 64 位除法算出的精确值」逐个比对，
 * 覆盖多个真实时间戳，确保任何一次都不会偏。
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>

static int g_fail;

static void check(int cond, const char *what, long long got, long long want)
{
    if (!cond) {
        printf("FAIL: %s  got=%lld want=%lld\n", what, got, want);
        g_fail++;
    } else {
        printf("ok  : %s\n", what);
    }
    fflush(stdout);
}

/* ==== 被测算法：与 src/na_remind.c 的 na_remind_set_clock 保持一致 ==== */
#define NA_MS_PER_DAY 86400000u

static void split_ms(unsigned long long ms, unsigned int *out_days, unsigned int *out_in_day)
{
    unsigned int hi = (unsigned int)(ms >> 32);
    unsigned int lo = (unsigned int)ms;
    const unsigned int D = NA_MS_PER_DAY;
    const unsigned int R = 61367296u;   /* 2^32 mod 86400000 */
    unsigned int q = 0u, rem = 0u, k;

    q = hi * 49u;

    for (k = 0u; k < hi; k++) {
        rem += R;
        while (rem >= D) {
            rem -= D;
            q++;
        }
    }

    {
        unsigned int add = lo;
        while (add >= D) {
            add -= D;
            q++;
        }
        rem += add;
        while (rem >= D) {
            rem -= D;
            q++;
        }
    }

    *out_days = q;
    *out_in_day = rem;
}
/* ==== 结束 ==== */

static void verify(unsigned long long ms, const char *label)
{
    unsigned int days = 0, in_day = 0;
    /* 精确参考：这里可以用 64 位除法（宿主机测试，不是目标固件） */
    unsigned long long want_days = ms / NA_MS_PER_DAY;
    unsigned long long want_in = ms % NA_MS_PER_DAY;

    split_ms(ms, &days, &in_day);
    check((unsigned long long)days == want_days &&
          (unsigned long long)in_day == want_in,
          label, (long long)in_day, (long long)want_in);
    if ((unsigned long long)days != want_days) {
        printf("       days got=%u want=%llu\n", days, want_days);
    }
}

int main(void)
{
    /* 真实 epoch 毫秒（含时区偏移后的值也和这里一样处理） */
    verify(0ULL, "epoch");
    verify(1796537480000ULL, "2026-12-06 14:11 (+8)");
    verify(1796537480000ULL + 8ULL * 3600ULL * 1000ULL, "with +8h offset");
    verify(1796540400000ULL, "2026-12-06 15:00 (+8)");
    verify(4294967296000ULL, "past 2^32 ms");
    verify(86400000000ULL, "exactly 1000 days");
    verify(86400001ULL, "1 day + 1ms");
    verify(1767225600000ULL, "2026-01-01 UTC");

    /* 连续一小时的每个分钟点：逐次累加误差最容易在这里暴露 */
    {
        unsigned long long base = 1796537480000ULL;
        int m;
        int bad_before = g_fail;
        for (m = 0; m < 120; m++) {
            verify(base + (unsigned long long)m * 60000ULL, "minute sweep");
        }
        if (g_fail == bad_before) {
            printf("ok  : 120-minute sweep all exact\n");
        }
    }

    printf("\n%s\n", g_fail == 0 ? "ALL PASS" : "SOME FAILED");
    return g_fail == 0 ? 0 : 1;
}
