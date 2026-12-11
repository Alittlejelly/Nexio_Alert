/*
 * sentAt 溢出回归测试。
 *
 * 真机上「时间基准」显示成 1 月，根因是 sentAt（epoch 毫秒约 1.7e12）
 * 被 na_json_int 以 int32 累加，静默溢出成一个乱值，再当成时间基准。
 * 这里用真实时间戳确认 64 位解析能拿到正确值。
 */
#include "../src/na_json.h"
#include "../src/na_schedule.h"

#include <stdio.h>
#include <string.h>

static int g_fail;

static void check(int cond, const char *what)
{
    if (!cond) {
        printf("FAIL: %s\n", what);
        g_fail++;
    } else {
        printf("ok  : %s\n", what);
    }
    fflush(stdout);
}

/* 2026-12-06 14:11 左右的真实 epoch 毫秒 */
#define REAL_MS 1796537480000LL

int main(void)
{
    char json[512];
    static struct na_schedule sch;
    struct na_json j;

    /* --- 1. 词法层：na_json_i64 要能读大数 --- */
    {
        char numbuf[64];
        int n = 0;
        long long v = REAL_MS;
        char tmp[24];
        int k = 0;
        while (v > 0) { tmp[k++] = (char)('0' + v % 10); v /= 10; }
        numbuf[n++] = '[';
        while (k > 0) numbuf[n++] = tmp[--k];
        numbuf[n++] = ']';
        numbuf[n] = '\0';

        na_json_init(&j, numbuf, (uint32_t)strlen(numbuf));
        na_json_next(&j);                  /* [ */
        na_json_next(&j);                  /* 数字 */
        check(na_json_i64(&j, 0) == REAL_MS, "na_json_i64 reads epoch ms exactly");
        printf("  [dbg] na_json_int gives %d (int32 truncation, expected wrong)\n",
               (int)na_json_int(&j, 0));
    }

    /* --- 2. 装载层：sentAt 要原样进到 sch.sent_at_ms --- */
    snprintf(json, sizeof(json),
             "{\"protocol\":\"nexio.schedule\",\"version\":0,"
             "\"savedAt\":%lld,\"sentAt\":%lld,\"mode\":\"weeks\","
             "\"week\":{\"1\":[{\"name\":\"高数\",\"startTime\":\"08:00\","
             "\"endTime\":\"09:40\"}]},"
             "\"settings\":{\"class_start_time\":\"2026-09-07\","
             "\"teachingWeek\":14}}",
             (long long)REAL_MS, (long long)REAL_MS);

    check(na_schedule_load(&sch, json, (uint32_t)strlen(json)) == 0, "load ok");
    check(sch.sent_at_ms == REAL_MS, "sent_at_ms is exact epoch ms");
    printf("  [dbg] sent_at_ms=%lld expected=%lld\n",
           (long long)sch.sent_at_ms, (long long)REAL_MS);

    /* --- 3. 时间基准拆分：set_clock 内部算法要能还原日期 --- */
    /*
     * 直接验证换算：REAL_MS 对应 2026-12-06。
     * na_remind_set_clock 把 ms 拆成 base_days + base_in_day，
     * 这里用等价公式核对（避免拉进整个 remind 模块）。
     */
    {
        /* 与 na_remind.c 的算法一致：hi/lo 拆分 + 常数折算 */
        unsigned long long ms = (unsigned long long)REAL_MS;
        unsigned int hi = (unsigned int)(ms >> 32);
        unsigned int lo = (unsigned int)ms;
        unsigned int days = 0, in_day = 0, k;
        unsigned int d1 = hi * 49u;
        unsigned int carry = 0, rem = 0;
        for (k = 0; k < hi; k++) {
            rem += 61367296u;
            if (rem >= 86400000u) { rem -= 86400000u; carry++; }
        }
        days = d1 + carry;
        in_day = rem;
        {
            unsigned int d = lo;
            while (d >= 86400000u) { d -= 86400000u; days++; }
            in_day += d;
            if (in_day >= 86400000u) { in_day -= 86400000u; days++; }
        }
        /* 2026-12-06 的日序是 20793；UTC 下 06:11 = 371 分钟 */
        printf("  [dbg] split -> days=%u in_day=%u (minute=%u)\n",
               days, in_day, in_day / 60000u);
        check(days == 20793u, "day index 20793 = 2026-12-06");
        check(in_day / 60000u == 6u * 60u + 11u, "minute of day = 06:11 UTC");
    }

    printf("\n%s\n", g_fail == 0 ? "ALL PASS" : "SOME FAILED");
    return g_fail == 0 ? 0 : 1;
}
