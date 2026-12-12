/*
 * clock_addr_test.c — 验证 clock_gettime 地址表的解析与选择。
 *
 * 为什么单独测这块：na_clock.c 把固件地址存成十六进制字符串，
 * 运行期按 target_id 选中后解析。解析错一位 → 调到固件里完全不相干的
 * 函数 → Cortex-M 上通常是 HardFault。模块跑在固件进程内，
 * 那是整机风险，所以这里必须逐字符验证。
 *
 * 同时验证"认不出的 target 一律返回 0"——不认识的固件绝不能猜地址。
 */
#include <stdio.h>
#include <stdint.h>

static int g_fail;
static int g_total;

/* ---- 与 na_clock.c 的 parse_hex_addr 逐字一致 ---- */
static uintptr_t parse_hex_addr(const char *s)
{
    uintptr_t v = 0u;
    uint32_t n = 0u;

    if (s == 0) return (uintptr_t)0;
    while (s[n] != '\0' && n < 16u) {
        uint32_t d;
        char c = s[n];
        if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (uint32_t)(c - 'a') + 10u;
        else if (c >= 'A' && c <= 'F') d = (uint32_t)(c - 'A') + 10u;
        else return (uintptr_t)0;
        v = (v << 4) | d;
        n++;
    }
    return v;
}

struct ent { const char *id; const char *hex; };

/* 与 na_clock.c 的 kClockTargets 一致 */
static const struct ent kTable[] = {
    { "xiaomi-band-11-4.100.155", "c34d58d" },
    { "xiaomi-band-11-4.100.179", "c34d4dd" },
    { "xiaomi-band-10-3.1.33", "c0ea201" },
    { "xiaomi-band-9-pro-3.1.190", "c0bb095" },
};

static int same_str(const char *a, const char *b)
{
    uint32_t i;
    if (a == 0 || b == 0) return 0;
    for (i = 0u; a[i] != '\0' && b[i] != '\0'; i++) {
        if (a[i] != b[i]) return 0;
    }
    return a[i] == b[i];
}

static uintptr_t resolve(const char *target_id)
{
    uint32_t i;
    for (i = 0u; i < sizeof(kTable) / sizeof(kTable[0]); i++) {
        if (same_str(kTable[i].id, target_id)) {
            return parse_hex_addr(kTable[i].hex);
        }
    }
    return (uintptr_t)0;
}

static void expect_hex(const char *hex, uintptr_t want)
{
    uintptr_t got = parse_hex_addr(hex);
    g_total++;
    if (got != want) {
        printf("FAIL parse(\"%s\") = 0x%x, 期望 0x%x\n",
               hex, (unsigned)got, (unsigned)want);
        g_fail++;
    }
}

static void expect_target(const char *id, uintptr_t want)
{
    uintptr_t got = resolve(id);
    g_total++;
    if (got != want) {
        printf("FAIL resolve(\"%s\") = 0x%x, 期望 0x%x\n",
               id ? id : "(null)", (unsigned)got, (unsigned)want);
        g_fail++;
    }
}

int main(void)
{
    /* 真实地址，逐位确认 */
    expect_hex("c34d58d", (uintptr_t)0x0c34d58d);
    expect_hex("c34d4dd", (uintptr_t)0x0c34d4dd);
    expect_hex("c0ea201", (uintptr_t)0x0c0ea201);
    expect_hex("c0bb095", (uintptr_t)0x0c0bb095);

    /* 大小写都要能吃 */
    expect_hex("C34D58D", (uintptr_t)0x0c34d58d);
    expect_hex("c34D58d", (uintptr_t)0x0c34d58d);

    /* 末位必须是 1（Thumb）。这两个地址末位都是 d = 1101，bit0=1 */
    g_total++;
    if ((parse_hex_addr("c34d58d") & 1u) != 1u) {
        printf("FAIL .155 地址末位不是 1，不是 Thumb 地址\n");
        g_fail++;
    }
    g_total++;
    if ((parse_hex_addr("c34d4dd") & 1u) != 1u) {
        printf("FAIL .179 地址末位不是 1，不是 Thumb 地址\n");
        g_fail++;
    }

    /* 非法输入必须返回 0，绝不能凑出一个"看起来能用"的地址 */
    expect_hex("", (uintptr_t)0);
    expect_hex("xyz", (uintptr_t)0);
    expect_hex("c34d58z", (uintptr_t)0);
    expect_hex("0xc34d58d", (uintptr_t)0);   /* 带 0x 前缀也不接受，防止误写 */

    /* target 选择 */
    expect_target("xiaomi-band-11-4.100.155", (uintptr_t)0x0c34d58d);
    expect_target("xiaomi-band-11-4.100.179", (uintptr_t)0x0c34d4dd);
    expect_target("xiaomi-band-10-3.1.33", (uintptr_t)0x0c0ea201);
    expect_target("xiaomi-band-9-pro-3.1.190", (uintptr_t)0x0c0bb095);

    /* 认不出的固件：必须是 0（宁可不调用，也不能猜） */
    expect_target("xiaomi-band-11-4.100.188", (uintptr_t)0);
    expect_target("xiaomi-band-10-3.1.28", (uintptr_t)0);
    expect_target("xiaomi-band-11-4.100.1550", (uintptr_t)0);  /* 多一位 */
    expect_target("xiaomi-band-11-4.100.15", (uintptr_t)0);    /* 少一位 */
    expect_target("", (uintptr_t)0);
    expect_target(0, (uintptr_t)0);

    printf("%d/%d 通过\n", g_total - g_fail, g_total);
    return g_fail == 0 ? 0 : 1;
}
