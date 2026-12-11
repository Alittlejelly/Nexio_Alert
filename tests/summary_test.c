/*
 * summary_test.c — 「今天剩余的课」摘要解析自测。
 *
 * 覆盖：正常解析、字段顺序无关、缺 loc、count=0（今天没课）、
 * 非法 at（太小被丢弃）、lead 越界回落、空/坏 JSON。
 */
#include <stdio.h>
#include <string.h>
#include "na_summary.h"

static int fails = 0;
static void ck(int cond, const char *msg)
{
    if (cond) printf("ok  : %s\n", msg);
    else { printf("FAIL: %s\n", msg); fails++; }
}

int main(void)
{
    struct na_summary s;

    /* 1. 正常：两节课，lead=10 */
    {
        const char *js =
            "{\"v\":1,\"exportedAt\":1765000000000,\"lead\":10,\"classes\":["
            "{\"at\":1765000800000,\"name\":\"高等数学\",\"loc\":\"A101\"},"
            "{\"at\":1765008000000,\"name\":\"大学英语\",\"loc\":\"B203\"}]}";
        int r = na_summary_load(&s, js, (uint32_t)strlen(js));
        ck(r == 0 && s.valid == 1, "load ok");
        ck(s.count == 2, "count 2");
        ck(s.lead == 10, "lead 10");
        ck(s.classes[0].at_ms == 1765000800000LL, "class0 at");
        ck(strcmp(s.classes[0].name, "高等数学") == 0, "class0 name");
        ck(strcmp(s.classes[0].loc, "A101") == 0, "class0 loc");
        ck(s.classes[1].at_ms == 1765008000000LL, "class1 at");
    }

    /* 2. 字段顺序无关 + 缺 loc */
    {
        const char *js =
            "{\"classes\":[{\"name\":\"体育\",\"at\":1765000800000}],"
            "\"lead\":15,\"exportedAt\":1765000000000,\"v\":1}";
        int r = na_summary_load(&s, js, (uint32_t)strlen(js));
        ck(r == 0 && s.count == 1, "reorder + no loc ok");
        ck(s.classes[0].loc[0] == '\0', "missing loc empty");
    }

    /* 3. 今天没课：classes 为空数组仍算成功 */
    {
        const char *js = "{\"v\":1,\"exportedAt\":1765000000000,\"lead\":15,\"classes\":[]}";
        int r = na_summary_load(&s, js, (uint32_t)strlen(js));
        ck(r == 0 && s.valid == 1, "empty classes valid");
        ck(s.count == 0, "empty classes count 0");
    }

    /* 4. at 太小（非 epoch）被丢弃 */
    {
        const char *js = "{\"lead\":15,\"classes\":[{\"at\":123,\"name\":\"x\"}]}";
        int r = na_summary_load(&s, js, (uint32_t)strlen(js));
        ck(r == 0 && s.count == 0, "tiny at dropped");
    }

    /* 5. lead 越界回落 15 */
    {
        const char *js = "{\"lead\":999,\"classes\":[{\"at\":1765000800000,\"name\":\"x\"}]}";
        int r = na_summary_load(&s, js, (uint32_t)strlen(js));
        ck(r == 0 && s.lead == 15, "lead out of range -> 15");
    }

    /* 6. 坏 JSON */
    {
        const char *js = "not json";
        int r = na_summary_load(&s, js, (uint32_t)strlen(js));
        ck(r == -1 && s.valid == 0, "bad json rejected");
    }

    /* 7. 缺 classes 字段 */
    {
        const char *js = "{\"lead\":15,\"exportedAt\":1765000000000}";
        int r = na_summary_load(&s, js, (uint32_t)strlen(js));
        ck(r == -1, "no classes rejected");
    }

    printf(fails ? "\n%d FAILED\n" : "\nALL PASS\n", fails);
    return fails ? 1 : 0;
}
