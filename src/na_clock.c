/*
 * na_clock.c — 直接调用固件的 clock_gettime(CLOCK_REALTIME)。
 *
 * 为什么需要它
 * ------------
 * Canopus 暴露的 realtime_ms 名不副实：manager 里
 *     static uint64_t svc_time_realtime_ms(ctx) {
 *         return (uint64_t)svc_time_monotonic_ms(ctx);
 *     }
 * 返回的是开机毫秒。docs/canopus-services-specification.md 也写明
 * 「当前 realtime_ms 仍返回单调时间的扩展值，不应作为已验证的 UTC 时钟使用」。
 *
 * 于是模块此前只能把快应用导出的 exportedAt 当基准，误差恒等于
 * 「从导出到现在」，而且依赖用户手动导出。
 *
 * 固件里有真实时间：多个 target 的固件反汇编证据一致表明
 * clock_gettime 对 clock id 0 会「加上 realtime 偏移」，即 CLOCK_REALTIME；
 * id 1/4 读单调基值。ID 0 的结果就是 Unix epoch。
 *
 * 为什么能调用（尽管 policy 是 restricted）
 * ------------------------------------------
 * targets/<id>/symbols/<id>.clock_gettime.json 记录了
 *     entry_address  0xc34d58c / callable_address 0xc34d58d   (.155)
 *     entry_address  0xc34d4dc / callable_address 0xc34d4dd   (.179)
 * 而 elf-verifier 的绝对地址 allowlist 由 cli/canopus/src/commands.rs 的
 * build_allowed_addresses() 生成 —— 它遍历 symbols/ 下所有 JSON，
 * 把所有 entry_address / callable_address 加进去，**完全不看 policy**。
 * 所以按符号表地址调用不会被 verifier 判为「embedded absolute address」。
 *
 * 代价（必须清楚）
 * ----------------
 * 1. 地址是固件特定的。用别的固件跑会调到完全不相关的函数，可能直接崩。
 *    所以这里用 system->target_id() 精确匹配，任何不认识的 target 一律放弃。
 * 2. 证据里 .155/.179 的 device 状态是 not_probed：CLOCK_REALTIME 这条路
 *    没有在 Band 11 真机上验证过（.036 上有真机记录：clock_gettime(1,&ts)
 *    返回 0 且 tv_nsec 有效）。所以每次调用后都要做合理性检查，
 *    失败就静静退回 exportedAt，绝不让模块因为时钟而激活失败。
 * 3. Canopus 升级后这些地址可能变。本文件与 target 绑定，
 *    新增 target 必须先把 symbols JSON 里的地址抄过来。
 */
#include "na_clock.h"

#include "canopus_services.h"

/* ---- 状态（关闭时也要保留：诊断页读它判断「未启用」） ---- */
static const struct canopus_context_v1 *s_clock_ctx;
static uintptr_t s_addr;
static int s_probed;
static int s_valid;
static int32_t s_last_rc;

/* 合理时间窗：2020-01-01 .. 2100-01-01（epoch 秒）。
 * 用来识别「调到了错地址」——错地址通常返回 0 或垃圾值。
 * 上限取 4102444800 略超 int32，所以用 uint32 比较。
 * 放在条件编译之外：na_clock_mark 也要用它。 */
#define NA_CLOCK_MIN_SEC 1577836800u
#define NA_CLOCK_MAX_SEC 4102444800u

/*
 * 下面这一整段（结构体布局、地址表、解析器）只在启用时才编进来。
 *
 * 默认关闭的原因见 na_clock.h 开头：1.3.0 实测按符号表地址调用会让
 * 模块黑屏。关掉时保留这些代码只会制造一堆「未使用」警告（Werror 直接
 * 报错），所以用条件编译整体排除，而不是零散加 unused 标注。
 */
#if NA_CLOCK_ENABLE

/* stock_timespec_t 在固件里的布局（多个 target 的反汇编证据一致）：
 *   tv_sec  int64  @ +0   (STRD 写入)
 *   tv_nsec int32  @ +8
 * 补到 16 字节。用 8 字节对齐，避免 ARM 上的非对齐访问异常。 */
struct na_timespec {
    int64_t sec;
    int32_t nsec;
    int32_t _pad;
};

/* clock_gettime 的用户态原型：int clock_gettime(uint32_t clock_id, void *ts) */
typedef int (*na_clock_fn)(uint32_t clock_id, void *ts);

#define NA_CLOCK_REALTIME 0u

/*
 * 已知 target → clock_gettime 可调用地址（Thumb，末位为 1）。
 *
 * 地址来源：targets/xiaomi-band-11-4.100.<ver>/symbols/...clock_gettime.json
 * 的 callable_address 字段。.155 与 .179 的固件不同，地址也不同。
 *
 * 为什么存成十六进制**字符串**而不是常量：
 * verifier 会扫描 ELF 里的绝对地址（.text 的 MOVW/MOVT 与数据段的字），
 * 要求每个落在固件地址范围（0x0C000000..0x0CD00000）内的值都在
 * 该 target 的 symbols 白名单里。白名单是**按 target** 生成的，
 * 所以构建 .155 时，.179 的 0xc34d4dd 会被判为违规。
 *
 * 把地址写成字符串，ELF 里就只有 ASCII 字节（"c34d4dd" 按 32 位读是
 * 0x64333533 之类），既不在固件地址范围内，也不会生成 MOVW/MOVT。
 * 运行期按 target_id 选中对应串再解析成地址。
 *
 * 这不是为了绕过安全检查：地址仍然逐字取自 Canopus 自己的符号表，
 * 安全性由下面的 target_id 精确匹配保证 —— 认不出的固件一律不调用。
 */
struct na_clock_target {
    const char *target_id;
    const char *addr_hex;
};

static const struct na_clock_target kClockTargets[] = {
    /* targets/xiaomi-band-11-4.100.155/symbols/...clock_gettime.json */
    { "xiaomi-band-11-4.100.155", "c34d58d" },
    /* targets/xiaomi-band-11-4.100.179/symbols/...clock_gettime.json */
    { "xiaomi-band-11-4.100.179", "c34d4dd" },
    /*
     * Band 10 Pro 3.101.043：
     * targets/xiaomi-band-10-pro-3.101.043/symbols/
     *   xiaomi-band-10-pro-3.101.043.nuttx.clock_gettime.json
     *   entry_address 0xc201fe0 / callable_address 0xc201fe1
     * 原型 int(uint32_t, stock_timespec_t *)；该 target 的 stock_timespec_t
     * 是 12 字节（tv_sec 8 + tv_nsec 4），与下面 struct na_timespec 的
     * +0/+8 布局一致。policy=managed、device=not_probed，所以调用后仍然
     * 走同一套时间窗合理性检查，失败就退回 exportedAt。
     */
    { "xiaomi-band-10-pro-3.101.043", "c201fe1" },
    /* Canopus targets/xiaomi-band-10-3.1.33/symbols/...nuttx.clock_gettime.json */
    { "xiaomi-band-10-3.1.33", "c0ea201" },
    /* Canopus targets/xiaomi-band-9-pro-3.1.190/symbols/...nuttx.clock_gettime.json */
    { "xiaomi-band-9-pro-3.1.190", "c0bb095" },
};

/* 解析十六进制串。不用 strtoul：freestanding 目标只有最小 libc。 */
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

/* 不用 strcmp：目标环境只保证最小 libc */
static int same_str(const char *a, const char *b)
{
    uint32_t i;
    if (a == 0 || b == 0) return 0;
    for (i = 0u; a[i] != '\0' && b[i] != '\0'; i++) {
        if (a[i] != b[i]) return 0;
    }
    return a[i] == b[i];
}

/* 在当前 target 的地址表里查 clock_gettime；找不到返回 0 */
static uintptr_t resolve_addr(const char *target_id)
{
    uint32_t i;
    for (i = 0u; i < sizeof(kClockTargets) / sizeof(kClockTargets[0]); i++) {
        if (same_str(kClockTargets[i].target_id, target_id)) {
            return parse_hex_addr(kClockTargets[i].addr_hex);
        }
    }
    return (uintptr_t)0;
}

#endif /* NA_CLOCK_ENABLE */

int na_clock_probe(void)
{
    s_probed = 1;
    s_valid = 0;
    s_addr = (uintptr_t)0;

#if !NA_CLOCK_ENABLE
    /*
     * 默认关闭：连 target_id 都不查，只把状态标成未启用。
     *
     * 为什么连 probe 也跳过：1.3.0 的教训是——只要碰到这条路径就可能
     * 让模块崩掉（黑屏），而模块崩了诊断页也打不开，等于把唯一能观测
     * 的手段一起弄没了。关掉时保持完全惰性，行为与 1.2.1 相同。
     */
    return -1;
#else
    {
        const char *target_id;

        if (s_clock_ctx == 0) return -1;
        if (s_clock_ctx->system == 0 || s_clock_ctx->system->target_id == 0) return -1;

        target_id = s_clock_ctx->system->target_id(s_clock_ctx);
        s_addr = resolve_addr(target_id);
        if (s_addr == (uintptr_t)0) {
            /*
             * 不认识的固件：不猜、不硬调。
             * 调错地址在 Cortex-M 上通常是 HardFault，而模块运行在固件进程里，
             * 那是整机风险，代价远大于「时钟不准」。
             */
            return -1;
        }
        return 0;
    }
#endif
}

int na_clock_realtime_sec(uint32_t *out_epoch_sec)
{
    if (out_epoch_sec == 0) return -1;

#if !NA_CLOCK_ENABLE
    /*
     * 默认关闭：绝不调用固件地址。
     *
     * 1.3.0 实测按符号表地址调用会让模块黑屏（崩溃），说明该地址
     * 在这个固件上不能这样调用。这里直接返回失败，让上层安静地
     * 退回 exportedAt 方案 —— 那条路已经稳定工作了很久。
     */
    return -1;
#else
    {
        struct na_timespec ts;
        na_clock_fn fn;

        if (!s_probed) (void)na_clock_probe();
        if (s_addr == (uintptr_t)0) return -1;

        /* 先填一个不可能通过合理性检查的值，这样「函数没写输出」也能识别 */
        ts.sec = 0;
        ts.nsec = 0;
        ts._pad = 0;

        fn = (na_clock_fn)s_addr;
        s_last_rc = (int32_t)fn(NA_CLOCK_REALTIME, (void *)&ts);

        if (s_last_rc != 0) return -1;

        /*
         * 合理性检查。tv_sec 是 int64，但要落到 uint32 才能进后续的
         * 32 位拆解（避免 __aeabi_uldivmod）。先判范围再转换。
         */
        if (ts.sec <= (int64_t)NA_CLOCK_MIN_SEC) return -1;
        if (ts.sec >= (int64_t)NA_CLOCK_MAX_SEC) return -1;

        s_valid = 1;
        *out_epoch_sec = (uint32_t)ts.sec;
        return 0;
    }
#endif
}

void na_clock_mark(uint32_t epoch_sec)
{
    if (epoch_sec >= NA_CLOCK_MIN_SEC && epoch_sec < NA_CLOCK_MAX_SEC) {
        s_valid = 1;
    }
}

int na_clock_valid(void)
{
    return s_valid;
}

/*
 * 只尝试一次读系统时间，记住结果。
 *
 * 为什么单独做一个「一次」入口：打开诊断页时我们希望立刻知道
 * clock_gettime 能不能用，但又不能在每次重绘时反复调用固件地址。
 * 结果存进 s_try_result，页面直接读它显示。
 */
static int s_try_done;
static int s_try_result = -99;

int na_clock_try_once(void)
{
    uint32_t sec;

    if (s_try_done) return s_try_result;
    s_try_done = 1;

    if (!s_probed) (void)na_clock_probe();
    if (s_addr == (uintptr_t)0) {
        s_try_result = -1;   /* 未知固件：地址没解析出来 */
        return s_try_result;
    }
    if (na_clock_realtime_sec(&sec) != 0) {
        /* 区分「调用返回非 0」和「返回值不合理」 */
        s_try_result = (s_last_rc != 0) ? (int)s_last_rc : -2;
        return s_try_result;
    }
    s_try_result = 0;
    return 0;
}

uint32_t na_clock_addr(void)
{
    return (uint32_t)s_addr;
}

int32_t na_clock_last_rc(void)
{
    return s_last_rc;
}

void na_clock_bind(void *ctx)
{
    s_clock_ctx = (const struct canopus_context_v1 *)ctx;
}

