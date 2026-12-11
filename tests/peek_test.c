/*
 * peek_test.c — 验证 exportedAt 的解析与跨路径选新逻辑。
 *
 * 这两个逻辑现在决定「模块用哪份课表」，错了整个模块就按错时间提醒，
 * 而界面上还照样显示「导出文件」让人以为正常 —— 所以单独测。
 *
 * peek_exported_at 依赖 fs 服务，不能在主机上直接跑文件读写，
 * 这里把它的数字解析部分照抄成 decode（同样的分段拼接算法），
 * 用一批真实长度的字符串验证；另外测 same_path 的边界。
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>

static int g_fail;
static int g_total;

/* ---- 与 nexio_alert.c 中 peek_exported_at 的数字解析一致 ---- */
static int64_t decode_digits(const char *q, int32_t avail)
{
    int32_t hi = 0;
    int32_t lo = 0;
    int32_t digits = 0;
    int32_t k;
    int64_t v;

    while (digits < avail && q[digits] >= '0' && q[digits] <= '9' && digits < 18) {
        if (digits < 6) {
            hi = hi * 10 + (q[digits] - '0');
        } else {
            lo = lo * 10 + (q[digits] - '0');
        }
        digits++;
    }
    if (digits < 10) return 0;
    v = (int64_t)hi;
    for (k = 0; k < digits - 6; k++) v = v * 10;
    v = v + (int64_t)lo;
    return v;
}

static void expect(const char *digits, int64_t want)
{
    int64_t got = decode_digits(digits, (int32_t)strlen(digits));
    g_total++;
    if (got != want) {
        printf("FAIL decode(\"%s\") = %lld, 期望 %lld\n",
               digits, (long long)got, (long long)want);
        g_fail++;
    }
}

/* ---- same_path ---- */
static int same_path(const char *a, const char *b)
{
    uint32_t i;
    for (i = 0u; a[i] != '\0' && b[i] != '\0'; i++) {
        if (a[i] != b[i]) return 0;
    }
    return (a[i] == b[i]);
}

static void same(const char *a, const char *b, int want)
{
    int got = same_path(a, b);
    g_total++;
    if (got != want) {
        printf("FAIL same_path(\"%s\",\"%s\") = %d, 期望 %d\n", a, b, got, want);
        g_fail++;
    }
}

int main(void)
{
    /* 真实的 exportedAt（13 位） */
    expect("1796543183000", 1796543183000LL);
    expect("1765000000000", 1765000000000LL);
    expect("1600000000000", 1600000000000LL);
    expect("9999999999999", 9999999999999LL);

    /* 关键回归：13 位里高 6 位与低 7 位的拼接不能错位 */
    expect("1234567890123", 1234567890123LL);
    expect("1000000000001", 1000000000001LL);

    /* 12 位的秒级时间戳（某些来源会写秒而不是毫秒） */
    expect("179654318300", 179654318300LL);

    /* 太少位数应当视为无效 */
    expect("123", 0);
    expect("123456789", 0);

    /* same_path：完全一致 / 前缀不同 / 长度不同 */
    same("/data/a.json", "/data/a.json", 1);
    same("/data/a.json", "/data/b.json", 0);
    same("/data/a.json", "/data/a.json.bak", 0);
    same("", "", 1);

    printf("%d/%d 通过\n", g_total - g_fail, g_total);
    return g_fail == 0 ? 0 : 1;
}
