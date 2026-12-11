/*
 * summary_remind_test.c — 摘要模式下 na_remind_seconds_to_next 的逻辑自测。
 *
 * 验证：摘要里有一节「未来」的课时，能算出正的下次提醒秒数；
 * 已经过了提醒时刻的课返回 -1（无）。
 *
 * 做法：用 na_remind_set_clock_sec 设一个已知「现在」，用 na_remind_set_summary
 * 塞一节 at_ms = 现在 + N 分钟的课，看返回值。
 */
#include <stdio.h>
#include <string.h>
#include "na_remind.h"
#include "na_summary.h"

static int fails = 0;
static void ck(int cond, const char *msg)
{
    if (cond) printf("ok  : %s\n", msg);
    else { printf("FAIL: %s\n", msg); fails++; }
}

/* 2026-12-09 14:34:00 UTC+8 的 epoch 秒 */
#define NOW_SEC 1796798040u  /* 14:34:00 +8 */

int main(void)
{
    struct na_summary s;
    int32_t secs;

    /* 设「现在」= 14:34 */
    na_remind_set_clock_sec(NOW_SEC);

    /* 1. 未来 20 分钟的课，提前 15 分 -> 提醒时刻 = 现在 + 5 分 -> 应返回约 300 秒 */
    {
        memset(&s, 0, sizeof(s));
        s.valid = 1;
        s.lead = 15;
        s.count = 1;
        /* at = 现在 + 20 分钟（epoch 毫秒，UTC）。
           NOW_SEC 是 UTC 秒（14:34+8 = 06:34 UTC），at = now + 20min。 */
        s.classes[0].at_ms = (int64_t)NOW_SEC * 1000LL + 20LL * 60000LL;
        strcpy(s.classes[0].name, "语文");
        na_remind_set_summary(&s);
        secs = na_remind_seconds_to_next();
        printf("  [dbg] future20 secs=%d (expect ~300)\n", secs);
        ck(secs >= 290 && secs <= 310, "future 20min, lead15 -> ~300s");
    }

    /* 2. 未来 10 分钟的课，提前 15 分 -> 提醒时刻已过 -> 返回 -1 */
    {
        memset(&s, 0, sizeof(s));
        s.valid = 1;
        s.lead = 15;
        s.count = 1;
        s.classes[0].at_ms = (int64_t)NOW_SEC * 1000LL + 10LL * 60000LL;
        na_remind_set_summary(&s);
        secs = na_remind_seconds_to_next();
        printf("  [dbg] future10 secs=%d (expect -1)\n", secs);
        ck(secs == -1, "future 10min, lead15 -> reminder passed -> -1");
    }

    /* 3. 未来 30 分钟的课，提前 10 分 -> 提醒时刻 = 现在 + 20 分 -> 约 1200 秒 */
    {
        memset(&s, 0, sizeof(s));
        s.valid = 1;
        s.lead = 10;
        s.count = 1;
        s.classes[0].at_ms = (int64_t)NOW_SEC * 1000LL + 30LL * 60000LL;
        na_remind_set_summary(&s);
        secs = na_remind_seconds_to_next();
        printf("  [dbg] future30 lead10 secs=%d (expect ~1200)\n", secs);
        ck(secs >= 1190 && secs <= 1210, "future 30min, lead10 -> ~1200s");
    }

    /* 4. 摘要 0 节 -> -1 */
    {
        memset(&s, 0, sizeof(s));
        s.valid = 1;
        s.lead = 15;
        s.count = 0;
        na_remind_set_summary(&s);
        secs = na_remind_seconds_to_next();
        ck(secs == -1, "0 classes -> -1");
    }

    printf(fails ? "\n%d FAILED\n" : "\nALL PASS\n", fails);
    return fails ? 1 : 0;
}
