/*
 * 时间基准拆分自测：验证 na_remind_set_clock 把 epoch 毫秒拆成
 * 「日序 + 当天内偏移」的结果与精确除法一致。
 *
 * 因为 na_remind.c 依赖 Canopus 服务表，这里把拆分逻辑单独复制了一份
 * （与 src/na_remind.c 的 na_remind_set_clock 保持同步），
 * 只验证算术，不链接 Canopus。
 */
#include <stdint.h>
#include <stdio.h>

typedef unsigned long long u64;

static int32_t s_base_days;
static int32_t s_base_in_day;

/* ==== 与 src/na_remind.c 的 na_remind_set_clock 中的拆分部分一致 ==== */
static void split_epoch(int64_t cache_ms)
{
    u64 ms = (u64)cache_ms;
    uint32_t hi = (uint32_t)(ms >> 32);
    uint32_t lo = (uint32_t)ms;
    uint32_t days = 0u;
    uint32_t in_day = 0u;

    {
        uint32_t d1 = hi * 49u;
        uint32_t carry_days = 0u;
        uint32_t rem_ms = 0u;
        uint32_t k;
        for (k = 0u; k < hi; k++) {
            rem_ms += 61367296u;
            if (rem_ms >= 86400000u) {
                rem_ms -= 86400000u;
                carry_days++;
            }
        }
        days = d1 + carry_days;
        in_day = rem_ms;
    }
    {
        uint32_t d = lo;
        while (d >= 86400000u) {
            d -= 86400000u;
            days++;
        }
        in_day += d;
        if (in_day >= 86400000u) {
            in_day -= 86400000u;
            days++;
        }
    }
    s_base_days = (int32_t)days;
    s_base_in_day = (int32_t)in_day;
}
/* ==== 结束 ==== */

static int g_fail;

static void check_ms(long long ms_val, const char *label)
{
    long long exact_days = ms_val / 86400000LL;
    long long exact_in = ms_val % 86400000LL;

    split_epoch(ms_val);
    if ((long long)s_base_days != exact_days || (long long)s_base_in_day != exact_in) {
        printf("FAIL %-22s in=%lld  got days=%d in_day=%d  want days=%lld in_day=%lld\n",
               label, ms_val, s_base_days, s_base_in_day, exact_days, exact_in);
        g_fail++;
    } else {
        printf("ok   %-22s days=%d in_day=%d\n", label, s_base_days, s_base_in_day);
    }
}

int main(void)
{
    check_ms(0, "epoch");
    check_ms(1000000000LL, "2001-09-09");
    check_ms(1700000000000LL, "2023-11");
    check_ms(1767225600000LL, "2026-01-01");
    check_ms(1790000000000LL, "sentAt sample");
    check_ms(1795999999999LL, "2026-12-06 near");
    check_ms(1900000000000LL, "2030");
    check_ms(4102444799000LL, "2100");
    check_ms(4294967295000LL, "past 2^32 ms");
    check_ms(4294967296LL, "2^32 exactly");
    check_ms(86400000LL, "exactly 1 day");
    check_ms(86400001LL, "1 day + 1ms");

    printf("\n%s\n", g_fail == 0 ? "ALL PASS" : "SOME FAILED");
    return g_fail == 0 ? 0 : 1;
}
