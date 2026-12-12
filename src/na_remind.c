/*
 * na_remind.c — 课前提醒调度。
 *
 * 时间来源有两条，优先用第一条：
 *
 *   1. 系统实时时钟（na_clock.c 直接调固件 clock_gettime(CLOCK_REALTIME)）。
 *      每次轮询都重新读一次，所以误差不累积 —— 这是现在的主路径。
 *   2. 快应用导出的 exportedAt + 单调时钟增量。仅当第 1 条不可用时使用
 *      （固件不认识、或调用失败），此时误差恒等于「从导出到现在」。
 *
 * 两条路都失败时基准无效，提醒静默 —— 宁可不提醒，也不在错的时间弹。
 *
 * 提醒判定本身不依赖时钟精度：窗口是 [提醒时刻, 提醒时刻 + 轮询周期)，
 * 命中即弹，同一节课用 (日期, 课程下标, 提醒时刻) 去重，不会跨周期重复。
 */
#include "na_remind.h"
#include "na_schedule.h"
#include "na_clock.h"
#include "na_summary.h"

#include "canopus_services.h"

#define NA_MAX_DAY_COURSES 16
#define NA_TITLE_MAX 64
#define NA_BODY_MAX  256

/* 一次提醒的去重键 */
struct na_last_fire {
    int32_t date_days;
    int32_t course_slot;
    int16_t remind_min;
    int valid;
};

static struct {
    const struct canopus_context_v1 *ctx;
    const struct na_schedule *sch;
    int32_t timer_id;
    int timer_running;
    struct na_last_fire fired[NA_MAX_DAY_COURSES];
    int fired_count;
} s_rem;

/* 课表实体由主模块持有；本文件只读它 */
static const struct na_schedule *g_schedule_for_remind;

/* 前向声明：推算「现在」的 epoch 毫秒（定义在时间换算一节） */
static int64_t now_epoch_ms(void);
/* 前向声明：用户设置（提醒开关 / 提前量覆盖），定义在 timer 一节 */
static int remind_enabled(void);
static int16_t effective_lead(int16_t schedule_lead);

void na_remind_bind_schedule(const struct na_schedule *sch)
{
    g_schedule_for_remind = sch;
    s_rem.sch = sch;
}

/* ---------- 摘要模式（优先于整表） ---------- */

/*
 * 快应用写出的「今天剩余的课」摘要。有效时，tick 直接按摘要里的绝对时刻
 * 判断要不要提醒，完全不碰整表 / 周次 / 时区 —— 那些快应用已经算好了。
 *
 * 摘要与整表的关系：摘要有效就用摘要；摘要无效（文件没写、解析失败）
 * 才退回整表模式。两者互不依赖。
 */
static struct na_summary s_sum;

void na_remind_set_summary(const struct na_summary *sum)
{
    if (sum == 0) {
        na_summary_clear(&s_sum);
        return;
    }
    s_sum = *sum;
    /* 摘要换了，之前的去重记录作废（新课表可能改了提醒时刻） */
    {
        int i;
        for (i = 0; i < s_rem.fired_count; i++) s_rem.fired[i].valid = 0;
        s_rem.fired_count = 0;
    }
}


/* 诊断计数：tick 调用次数 / 通知成功 / 通知失败 */
static uint32_t s_diag_tick_count;
static uint32_t s_diag_post_ok;
static uint32_t s_diag_post_fail;
/*
 * TIME 服务版本 / 后台 timer 是否生效。
 *
 * 为什么值得记：timer 的投递在 LVGL 挂起（含息屏）时会暂停，除非把 timer
 * 设成 background timer（TIME 组版本 2 才有）。也就是说 —— 没有 TIME v2，
 * 「课前提醒」只会在亮屏时才有可能弹，息屏时一律不响，看起来就是「发不出通知」。
 */
static int s_time_ver = -1;
static int s_bg_ok = -1;
uint32_t na_remind_diag_tick_count(void) { return s_diag_tick_count; }
uint32_t na_remind_diag_post_ok(void) { return s_diag_post_ok; }
uint32_t na_remind_diag_post_fail(void) { return s_diag_post_fail; }
/* 诊断：TIME 组版本（1/2），-1 = 还没起过 timer */
int na_remind_time_ver(void) { return s_time_ver; }
/* 诊断：后台 timer 是否设成功（1 成功 / 0 失败 / -1 没试） */
int na_remind_bg_ok(void) { return s_bg_ok; }

/* 诊断用：摘要里的课程数（-1 = 非摘要模式）。 */
int na_remind_summary_count(void)
{
    return s_sum.valid ? s_sum.count : -1;
}

/* 诊断用：摘要的提前量（分钟，0 = 非摘要模式）。 */
int na_remind_summary_lead(void)
{
    return s_sum.valid ? s_sum.lead : 0;
}

/* 诊断用：摘要里第一节课的「距现在还有多少分钟」（<0 = 无/已过）。 */
int32_t na_remind_summary_first_in_min(void)
{
    int64_t now, delta_ms;
    if (!s_sum.valid || s_sum.count <= 0) return -1;
    now = now_epoch_ms();
    if (now <= 0) return -1;
    delta_ms = s_sum.classes[0].at_ms - now;
    if (delta_ms <= 0) return -1;
    if (delta_ms > 86400000LL) delta_ms = 86400000LL;
    return (int32_t)((uint32_t)delta_ms / 60000u);
}

/* ---------- 时间换算 ---------- */

/*
 * Canopus 没有暴露真实墙上时钟：
 *   - ctx->time->realtime_ms() 的实现是 return (uint64_t)monotonic_ms()，
 *     即「开机以来的毫秒」，不是 UTC（manager/service/canopus_supervisor_services.c）；
 *   - .155 的 clock_gettime 仍是 restricted / PENDING / not_probed，不予使用。
 *
 * 所以「现在几点」由两部分合成：
 *      now = base_ms + (单调时钟当前值 - 装载时的单调时钟值)
 * 其中 base_ms 来自快应用缓存里的 sentAt（手机生成这份课表的 epoch 毫秒）。
 *
 * 误差来源只有一个：缓存本身的年龄。如果手机昨天推过课表、之后没再推，
 * 那 base_ms 就是昨天那个时刻，推算出的「现在」会少掉这一天 —— 周次可能偏一周。
 * 每次成功读取缓存都会重设基准，所以只要缓存会被更新，误差就只在一个同步周期内。
 *
 * 全程避免 64 位除法（目标零导入）：所有换算走 32 位毫秒/秒。
 */
#define NA_MS_PER_DAY     86400000u
#define NA_MS_PER_MIN     60000u

/*
 * 本地时区偏移（毫秒）。sentAt 是 UTC epoch 毫秒，课表时间是本地时间，
 * 中间必须补上这段差。Canopus 不提供设备时区，所以写死为东八区。
 * 用户在别的时区时需要改这里（或后续接一个可配置项）。
 */
#define NA_TZ_OFFSET_MS   (8LL * 3600LL * 1000LL)

/*
 * 时间基准。valid = 0 时无法推算「现在」，提醒功能直接停摆（宁可不提醒，
 * 也不在错误的时间弹通知）。
 */
static struct {
    int32_t base_days;       /* base_ms 所在的日序 */
    int32_t base_in_day;     /* base_ms 在当天内的毫秒偏移（0..86399999） */
    uint32_t base_mono_ms;   /* 设基准时的单调时钟读数 */
    int valid;
} s_clock;

/* 单调时钟当前值（开机毫秒；32 位约 49.7 天回绕，差值用无符号减法天然处理） */
static uint32_t mono_ms(void)
{
    if (s_rem.ctx == 0 || s_rem.ctx->time == 0) return 0u;
    return s_rem.ctx->time->monotonic_ms(s_rem.ctx);
}

/*
 * 用系统实时时钟设置基准（秒级 epoch）。
 *
 * 这条路和上面的 na_remind_set_clock(ms) 的区别：
 *   - set_clock 的输入是「快应用导出那一刻」，之后靠单调时钟往前推，
 *     误差 = 从导出到现在；
 *   - 本函数的输入是**此刻**的真实时间，所以只要还能再读到，就没有漂移。
 *
 * 为什么不复用 set_clock：那里要算 epoch毫秒 / 86400000 的 64 位除法，
 * 靠 hi*49 + hi*R 技巧绕开 __aeabi_uldivmod。而这里输入是秒，
 * 最大约 4.1e9，用 uint32 的 32 位除/模就够了，简单且不会引入 helper。
 *
 * 时区：epoch 秒是 UTC，课表时间是本地时间，同样要补 NA_TZ_OFFSET_MS。
 * 这里先转成秒再加，最后乘回毫秒（86400*1000 仍在 32 位内）。
 */
void na_remind_set_clock_sec(uint32_t epoch_sec)
{
    const uint32_t offset_sec = (uint32_t)(NA_TZ_OFFSET_MS / 1000LL);
    uint32_t local;
    uint32_t days;
    uint32_t in_day_sec;

    if (epoch_sec == 0u) {
        s_clock.valid = 0;
        return;
    }

    local = epoch_sec + offset_sec;
    /*
     * 溢出不处理：epoch 秒 + 8 小时要到 2106-02-07 之后才会超过 2^32，
     * 而调用方已经限制过上限（na_clock.c 的 NA_CLOCK_MAX_SEC = 2100 年）。
     */
    days = local / 86400u;
    in_day_sec = local % 86400u;

    s_clock.base_days = (int32_t)days;
    s_clock.base_in_day = (int32_t)(in_day_sec * 1000u);   /* 最大 86,400,000，安全 */
    s_clock.base_mono_ms = mono_ms();
    s_clock.valid = 1;
}

/*
 * 从系统实时时钟重新对表。成功返回 0，失败返回 -1（保留原基准不动）。
 *
 * 为什么每次轮询都对：这是唯一能真正消除漂移的手段。
 * exportedAt 方案的误差恒等于「从导出到现在」，而系统时钟每次读到的
 * 都是当前时刻，所以对表一次就清零一次。
 *
 * 失败时绝不覆盖已有基准 —— 读不到就用旧的继续推，总比没有基准强。
 */
int na_remind_sync_system_clock(void)
{
    uint32_t sec;

    if (na_clock_realtime_sec(&sec) != 0) return -1;
    na_remind_set_clock_sec(sec);
    return 0;
}

/*
 * 设置时间基准。cache_ms 是快应用生成这份课表的 epoch 毫秒（payload 的 sentAt）。
 *
 * 需要把它拆成「日序 + 当天内偏移」，而日序要做 64 位除 86400000，
 * 目标禁止 __aeabi_uldivmod。技巧：以 1970 年为起点，
 * 每 10000 天（= 864000000000 ms）先整体扣掉，这部分用常数乘法即可；
 * 剩下的商一定 < 10000，可以用 32 位除法完成。
 * 这样不引入任何 64 位除法，且结果是精确的。
 */
/*
 * 设置时间基准。cache_ms 是快应用生成这份课表的 epoch 毫秒（payload 的 sentAt）。
 *
 * 需要把 epoch 毫秒拆成「日序 + 当天内偏移」，但 64 位除法会导入
 * __aeabi_uldivmod（目标零导入，禁止）。所以：
 *
 *   1. 先按 2^32 把毫秒拆成 hi/lo 两个 32 位分量；
 *   2. 对每个分量单独做「按天累减」，且让被减数是 32 位变量 ——
 *      这样编译器不会把循环强度削减成 64 位除法；
 *   3. 逐次累加日序与当天内偏移。
 *
 * 循环次数：lo 分量最多 49 天（2^32 ms / 86400000），可接受且只在读缓存时跑一次。
 */
void na_remind_set_clock(int64_t cache_ms)
{
    uint32_t hi, lo;
    uint32_t days = 0u;
    uint32_t in_day = 0u;
    uint64_t ms;

    if (cache_ms <= 0) {
        s_clock.valid = 0;
        return;
    }

    /*
     * 时区：sentAt 是 UTC 的 epoch 毫秒，而课表里的上课时间（08:00 等）
     * 是设备本地时间。Canopus 拿不到设备时区，所以按固定的本地偏移换算，
     * 默认东八区（+8h = 28800000 ms）。
     *
     * 不加这一步，UTC 06:11 会被当成 06:11，而设备上明明是 14:11 ——
     * 提醒会整体早 8 小时，等于完全失效。
     */
    ms = (uint64_t)cache_ms + (uint64_t)NA_TZ_OFFSET_MS;
    hi = (uint32_t)(ms >> 32);
    lo = (uint32_t)ms;

    /*
     * 把 64 位的 ms 拆成「日序 + 当天内毫秒」，全程不做 64 位除法
     * （目标零导入，禁止 __aeabi_uldivmod）。
     *
     * 精确做法：对 hi 和 lo 两个 32 位分量分别求「除以 86400000 的商与余数」，
     * 因为 2^32 mod 86400000 是常数，可以把它并进低位再算：
     *   ms = hi * 2^32 + lo
     *      = hi * (49*D + R) + lo       其中 D = 86400000, R = 2^32 mod D
     *      = hi*49*D + hi*R + lo
     * 所以 商 = hi*49 + (hi*R + lo)/D，余数 = (hi*R + lo) mod D。
     *
     * hi*R 会超出 32 位，所以对 hi 逐位累加时每次都把余数规约到 < D
     * （用 while 而不是 if，避免一次加完超过 2D 时漏减 —— 这正是
     *  早期版本差整整 1 小时的原因）。
     */
    {
        const uint32_t D = NA_MS_PER_DAY;
        const uint32_t R = 61367296u;        /* 2^32 mod 86400000 */
        uint32_t q = 0u;                      /* 商：天数 */
        uint32_t rem = 0u;                    /* 余数：当天内毫秒 */
        uint32_t k;

        /* hi * 49 天 */
        q = hi * 49u;

        /*
         * hi * R：逐次加 R，每次把 rem 规约到 < D。
         * R < D 且 rem < D，所以 rem + R < 2D，用 while 减一次即可；
         * 写成 while 是为了对将来的常数变化也安全。
         */
        for (k = 0u; k < hi; k++) {
            rem += R;
            while (rem >= D) {
                rem -= D;
                q++;
            }
        }

        /*
         * 再加上 lo：lo < 2^32 ≈ 49.7*D，最多进位 50 次。
         * 这里用 32 位减法循环，量很小。
         */
        {
            uint32_t add = lo;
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

        days = q;
        in_day = rem;
    }

    s_clock.base_days = (int32_t)days;
    s_clock.base_in_day = (int32_t)in_day;
    s_clock.base_mono_ms = mono_ms();
    s_clock.valid = 1;
}

/*
 * 供诊断界面显示：当前单调时钟读数（开机毫秒，32 位）。
 * 把「时间基准」行和这一行放在一起看，能区分是基准错了还是增量错了。
 */

/*
 * 供诊断界面显示：基准时刻本身换算出的「日序 + 当天分钟」。
 *
 * 和 na_remind_now 的区别：那个会叠加单调时钟增量（是推算的「现在」），
 * 这个只反映基准值 —— 即模块读到的 exportedAt 到底是哪一刻。
 * 两者对照就能判断是「输入错」还是「增量错」。
 */
int na_remind_base_clock(int32_t *date_days, int16_t *minute_of_day)
{
    if (!s_clock.valid) return -1;
    *date_days = s_clock.base_days;
    *minute_of_day = (int16_t)(s_clock.base_in_day / NA_MS_PER_MIN);
    return 0;
}

/*
 * 供诊断界面显示：基准时刻在「当天内的第几秒」（0..86399）。
 *
 * 为什么需要这个：分钟级精度分不清「刚导出的这份」和「两分钟前的同一分钟」。
 * 秒级值可以直接和快应用界面上的「导出于 HH:MM:SS」逐位对照，
 * 对不上就说明模块读的不是刚写出的那份文件。
 *
 * base_in_day 早就在 set_clock 里算好了，这里只是换个单位取出，不做除法以外
 * 的运算，且全是 32 位。
 */
int na_remind_base_second(int32_t *second_of_day)
{
    if (!s_clock.valid) return -1;
    *second_of_day = s_clock.base_in_day / 1000;
    return 0;
}

/*
 * 推算现在：日序 + 当天分钟。
 * 返回 0 成功；基准无效时返回 -1（调用方应放弃本次提醒）。
 * 只对 u32 做除/模。
 */
static int split_now(int32_t *date_days, int16_t *minute_of_day)
{
    uint32_t elapsed;
    uint32_t in_day;

    if (!s_clock.valid) return -1;

    elapsed = mono_ms() - s_clock.base_mono_ms;   /* 无符号差，天然处理回绕 */
    in_day = (uint32_t)s_clock.base_in_day + elapsed;

    *date_days = s_clock.base_days + (int32_t)(in_day / NA_MS_PER_DAY);
    in_day %= NA_MS_PER_DAY;
    *minute_of_day = (int16_t)(in_day / NA_MS_PER_MIN);
    return 0;
}

/*
 * 推算「现在」的 epoch 毫秒（UTC）。
 *
 * 摘要模式用绝对时刻（epoch 毫秒）判断提醒，所以需要当前 epoch 毫秒。
 * 由 s_clock（日序 + 当天内毫秒，已含 +8h 本地偏移）叠加单调增量得到。
 * 注意：s_clock 存的是「本地时间」，这里减回 NA_TZ_OFFSET_MS 得到 UTC epoch，
 * 与快应用写的 at（Date.getTime()，UTC epoch 毫秒）对齐。
 *
 * 全程 32 位运算 + int64 常数乘，不引入 64 位除法。
 */
static int64_t now_epoch_ms(void)
{
    uint32_t elapsed;
    uint32_t in_day;
    int32_t days;
    int64_t local_ms;

    if (!s_clock.valid) return 0;

    elapsed = mono_ms() - s_clock.base_mono_ms;
    in_day = (uint32_t)s_clock.base_in_day + elapsed;
    days = s_clock.base_days + (int32_t)(in_day / NA_MS_PER_DAY);
    in_day %= NA_MS_PER_DAY;

    /* local_ms = days*86400000 + in_day。常数乘法不引入 64 位除法 helper。 */
    local_ms = (int64_t)days * 86400000LL + (int64_t)in_day;
    /* 本地 -> UTC */
    return local_ms - NA_TZ_OFFSET_MS;
}

/* 校验日期序对应的星期（0=周日..6=周六） */
static uint8_t weekday_of_days(int32_t days){
    int32_t w = (days + 4) % 7;  /* 1970-01-01 是周四 */
    if (w < 0) w += 7;
    return (uint8_t)w;
}

/* ---------- 去重 ---------- */

static int already_fired(int32_t date_days, int32_t slot, int16_t remind_min)
{
    int i;
    for (i = 0; i < s_rem.fired_count; i++) {
        const struct na_last_fire *f = &s_rem.fired[i];
        if (f->valid && f->date_days == date_days && f->course_slot == slot &&
            f->remind_min == remind_min) {
            return 1;
        }
    }
    return 0;
}

static void mark_fired(int32_t date_days, int32_t slot, int16_t remind_min)
{
    int i;
    /* 先找空位或同日期同课的空位复用 */
    for (i = 0; i < s_rem.fired_count; i++) {
        struct na_last_fire *f = &s_rem.fired[i];
        if (f->date_days == date_days && f->course_slot == slot) {
            f->remind_min = remind_min;
            f->valid = 1;
            return;
        }
    }
    if (s_rem.fired_count < NA_MAX_DAY_COURSES) {
        struct na_last_fire *f = &s_rem.fired[s_rem.fired_count++];
        f->date_days = date_days;
        f->course_slot = slot;
        f->remind_min = remind_min;
        f->valid = 1;
        return;
    }
    /* 满了：整体左移一格，丢掉最旧的 */
    for (i = 1; i < NA_MAX_DAY_COURSES; i++) s_rem.fired[i - 1] = s_rem.fired[i];
    {
        struct na_last_fire *f = &s_rem.fired[NA_MAX_DAY_COURSES - 1];
        f->date_days = date_days;
        f->course_slot = slot;
        f->remind_min = remind_min;
        f->valid = 1;
    }
}

static void clear_fired(void)
{
    int i;
    for (i = 0; i < NA_MAX_DAY_COURSES; i++) s_rem.fired[i].valid = 0;
    s_rem.fired_count = 0;
}

/* ---------- 通知 ---------- */

static void build_body(char *out, uint32_t cap, const struct na_course *c,
                       int16_t remind_min)
{
    uint32_t n = 0u;
    uint32_t i;

    /* "08:00 高等数学 / A101" —— 超过 cap 就截断在分数之后 */
    for (i = 0u; c->start_hm[i] != '\0' && n + 1u < cap; i++) out[n++] = c->start_hm[i];
    if (n + 1u < cap) out[n++] = ' ';
    for (i = 0u; c->name[i] != '\0' && n + 1u < cap; i++) out[n++] = c->name[i];
    if (c->location[0] != '\0' && n + 3u < cap) {
        out[n++] = ' ';
        out[n++] = '/';
        out[n++] = ' ';
        for (i = 0u; c->location[i] != '\0' && n + 1u < cap; i++) out[n++] = c->location[i];
    }
    if (n + 1u < cap) out[n++] = '\0';
    else out[cap - 1u] = '\0';
    (void)remind_min;
}

static void build_title(char *out, uint32_t cap, int16_t remind_min)
{
    /* "15 分钟后上课" */
    static const char suffix[] = " 分钟后上课";
    uint32_t n = 0u;
    char digits[4];
    uint32_t d = 0u;
    uint32_t i;

    if (remind_min <= 0) remind_min = 1;
    while (remind_min > 0 && d < sizeof(digits)) {
        digits[d++] = (char)('0' + remind_min % 10);
        remind_min = (int16_t)(remind_min / 10);
    }
    while (d > 0u && n + 1u < cap) out[n++] = digits[--d];
    for (i = 0u; suffix[i] != '\0' && n + 1u < cap; i++) out[n++] = suffix[i];
    out[n < cap ? n : cap - 1u] = '\0';
}

/* ---------- 核心：轮询一次 ---------- */

/*
 * 摘要模式的去重：按「上课时刻 at_ms」记已弹过的。
 * at_ms 每节课唯一，比 (日期,下标) 更直接。容量与摘要课程数一致。
 */
static int64_t s_sum_fired[NA_SUM_MAX_CLASSES];
static int s_sum_fired_count;

static int sum_already_fired(int64_t at_ms)
{
    int i;
    for (i = 0; i < s_sum_fired_count; i++) {
        if (s_sum_fired[i] == at_ms) return 1;
    }
    return 0;
}

static void sum_mark_fired(int64_t at_ms)
{
    if (s_sum_fired_count < NA_SUM_MAX_CLASSES) {
        s_sum_fired[s_sum_fired_count++] = at_ms;
    } else {
        /* 满了：整体左移，丢掉最旧的 */
        int i;
        for (i = 1; i < NA_SUM_MAX_CLASSES; i++) s_sum_fired[i - 1] = s_sum_fired[i];
        s_sum_fired[NA_SUM_MAX_CLASSES - 1] = at_ms;
    }
}

/*
 * 摘要模式轮询：按摘要里的绝对时刻判断。命中窗口就弹通知。
 * 返回弹出的条数。
 *
 * 窗口：[at - lead*60000, at - lead*60000 + 轮询周期)。
 * 与整表模式一致：错过不补发。
 */
static int summary_tick(void)
{
    int64_t now;
    int64_t lead_ms;
    int i, fired = 0;

    s_diag_tick_count++;
    if (!s_sum.valid) return 0;
    if (!remind_enabled()) return 0;
    if (s_rem.ctx == 0 || s_rem.ctx->notify == 0) return 0;

    now = now_epoch_ms();
    if (now <= 0) return 0;

    lead_ms = (int64_t)effective_lead((int16_t)s_sum.lead) * 60000LL;
    /*
     * 提醒窗口：[remind_at, at_ms) —— 从「上课前 lead 分钟」一直持续到「上课时刻」。
     *
     * 为什么不用固定 60/120 秒窗口：timer 每 60 秒跑一次，相位不保证对齐到
     * 提醒时刻，窄窗口会因相位错开而整段错过（实测「到了 15 分钟前也没弹」）。
     * 把窗口放宽到「提醒时刻 → 上课时刻」整段（通常 lead 分钟宽，如 15 分钟），
     * 任何 timer 相位都必有一次落在窗口内；去重保证同一节课只弹一次。
     *
     * 上限保护：若 lead 异常大（如 120 分钟），窗口也不至于跨到别的课 ——
     * 因为每节课各自判断，且 now < at_ms 保证只在该课上课前弹。
     */

    for (i = 0; i < s_sum.count; i++) {
        const struct na_sum_class *c = &s_sum.classes[i];
        int64_t remind_at = c->at_ms - lead_ms;

        if (now < remind_at) continue;      /* 还没到提醒时刻 */
        if (now >= c->at_ms) continue;      /* 已上课，不补发 */
        if (sum_already_fired(c->at_ms)) continue;

        {
            char title[NA_TITLE_MAX];
            char body[NA_BODY_MAX];
            build_title(title, sizeof(title), effective_lead((int16_t)s_sum.lead));
            /* body: "08:00 高等数学 / A101" —— 从 at_ms 反推 HH:MM 需要时区，
               这里直接用快应用给的 name/loc，时间用提醒提前量表达即可。
               为了和整表模式一致，仍拼上课程名与地点。 */
            {
                uint32_t n = 0u, k;
                for (k = 0u; c->name[k] != '\0' && n + 1u < sizeof(body); k++) body[n++] = c->name[k];
                if (c->loc[0] != '\0' && n + 3u < sizeof(body)) {
                    body[n++] = ' ';
                    body[n++] = '/';
                    body[n++] = ' ';
                    for (k = 0u; c->loc[k] != '\0' && n + 1u < sizeof(body); k++) body[n++] = c->loc[k];
                }
                body[n < sizeof(body) ? n : sizeof(body) - 1u] = '\0';
            }
            if (s_rem.ctx->notify->post(s_rem.ctx, title, body) == 0) {
                sum_mark_fired(c->at_ms);
                s_diag_post_ok++;
                fired++;
            } else {
                s_diag_post_fail++;
            }
        }
    }
    return fired;
}

int na_remind_tick(void)
{
    const struct na_schedule *sch = s_rem.sch;
    const struct na_course *list[NA_MAX_DAY_COURSES];
    int32_t date_days, week;
    int16_t now_min;
    uint8_t wd;
    int count, i, fired = 0;
    int16_t lead;

    /* 摘要有效时优先走摘要（不碰整表/周次/时区） */
    if (s_sum.valid) return summary_tick();

    if (sch == 0 || !sch->valid) return 0;
    if (!remind_enabled()) return 0;
    if (s_rem.ctx == 0 || s_rem.ctx->notify == 0) return 0;

    /* 没有时间基准就不知道「现在几点」，此时不提醒比乱提醒好 */
    if (split_now(&date_days, &now_min) != 0) return 0;

    wd = weekday_of_days(date_days);
    week = na_schedule_week_of(sch, date_days);
    count = na_schedule_courses_on(sch, date_days, wd, week, list, NA_MAX_DAY_COURSES);

    lead = effective_lead((int16_t)sch->pre_class_lead);

    for (i = 0; i < count; i++) {
        const struct na_course *c = list[i];
        int16_t remind_at = (int16_t)(c->start_min - lead);
        int window;
        int32_t slot;

        if (remind_at < 0) continue;
        /* 提醒窗口：[remind_at, remind_at + 轮询周期)。
           轮询周期是 1 分钟，所以窗口就是那 1 分钟；错过了本次窗口就跳过，
           下一节课会重新算，不做补发（补发一条已经过时的提醒没有意义）。 */
        window = (int)(NA_POLL_MS / 60000u);
        if (window < 1) window = 1;
        if (now_min < remind_at) continue;
        if (now_min >= remind_at + window) continue;

        slot = (int32_t)(c - sch->courses);
        if (already_fired(date_days, slot, remind_at)) continue;

        {
            char title[NA_TITLE_MAX];
            char body[NA_BODY_MAX];
            build_title(title, sizeof(title), lead);
            build_body(body, sizeof(body), c, lead);
            if (s_rem.ctx->notify->post(s_rem.ctx, title, body) == 0) {
                mark_fired(date_days, slot, remind_at);
                fired++;
            }
        }
    }
    return fired;
}

int32_t na_remind_seconds_to_next(void)
{
    const struct na_schedule *sch = s_rem.sch;
    const struct na_course *list[NA_MAX_DAY_COURSES];
    int32_t date_days, week;
    int16_t now_min;
    uint8_t wd;
    int count, i;
    int16_t lead;
    int32_t best = -1;

    /*
     * 摘要模式：按摘要里的绝对时刻算最近的下一次提醒。
     *
     * 之前这里只实现了整表模式，摘要模式下整表是空的，于是诊断页
     * 「下次提醒」永远显示「无」—— 但 tick 其实能正常弹。补上这个分支，
     * 让诊断显示与实际行为一致。
     */
    if (s_sum.valid) {
        int64_t now = now_epoch_ms();
        int64_t lead_ms = (int64_t)effective_lead((int16_t)s_sum.lead) * 60000LL;
        int64_t best_ms = -1;
        if (!remind_enabled()) return -1;
        if (now <= 0) return -1;
        for (i = 0; i < s_sum.count; i++) {
            int64_t remind_at = s_sum.classes[i].at_ms - lead_ms;
            int64_t delta_ms;
            if (remind_at <= now) continue;      /* 已过提醒时刻 */
            delta_ms = remind_at - now;
            if (best_ms < 0 || delta_ms < best_ms) best_ms = delta_ms;
        }
        if (best_ms < 0) return -1;
        /* 毫秒 -> 秒：不直接做 64 位除法（会引入 __aeabi_ldivmod）。
           先降到 32 位：差值最大约 24 小时 = 8.64e7 ms，仍在 uint32 内。 */
        if (best_ms > 86400000LL) best_ms = 86400000LL;
        return (int32_t)((uint32_t)best_ms / 1000u);
    }

    if (sch == 0 || !sch->valid) return -1;
    if (!remind_enabled()) return -1;
    if (split_now(&date_days, &now_min) != 0) return -1;

    lead = effective_lead((int16_t)sch->pre_class_lead);

    /* 看今天剩下的，以及明天（跨零点后仍能算准） */
    for (int day_off = 0; day_off < 2; day_off++) {
        int32_t d = date_days + day_off;
        int16_t now_eff = (day_off == 0) ? now_min : (int16_t)-1;
        wd = weekday_of_days(d);
        week = na_schedule_week_of(sch, d);
        count = na_schedule_courses_on(sch, d, wd, week, list, NA_MAX_DAY_COURSES);
        for (i = 0; i < count; i++) {
            int16_t remind_at = (int16_t)(list[i]->start_min - lead);
            int32_t delta;
            if (remind_at < 0) continue;
            if (day_off == 0 && remind_at <= now_eff) continue;
            delta = (int32_t)(remind_at - (day_off == 0 ? now_eff : 0));
            if (day_off == 1) delta += 24 * 60;
            if (best < 0 || delta < best) best = delta;
        }
    }
    return best < 0 ? -1 : best * 60;
}

/* ---------- timer ---------- */

/*
 * 每次轮询前的可选钩子：让主模块重新读一次导出文件。
 *
 * 为什么需要：Canopus 模块的 activate 只在启动/启用时跑一次，
 * 之后快应用重新导出课表，模块是看不到的 —— 这就是「每次都要重启
 * 才能更新数据」的原因。挂在每分钟的轮询上，就不用重启了。
 *
 * 钩子自己决定要不要真的重读（比如按文件 mtime 判断是否变过），
 * 这里只负责调用，不关心细节。
 */
static void (*s_reload_hook)(void);

void na_remind_set_reload_hook(void (*hook)(void))
{
    s_reload_hook = hook;
}

/* 用户设置钩子：提醒总开关 + 提前量覆盖（0=用课表值）。由主模块注入。 */
static int (*s_enabled_fn)(void);
static int32_t (*s_lead_fn)(void);

void na_remind_bind_settings(int (*enabled_fn)(void), int32_t (*lead_fn)(void))
{
    s_enabled_fn = enabled_fn;
    s_lead_fn = lead_fn;
}

/* 提醒是否启用（无钩子时默认启用）。 */
static int remind_enabled(void)
{
    return (s_enabled_fn == 0) ? 1 : (s_enabled_fn() != 0);
}

/* 实际使用的提前量：用户覆盖优先，否则用课表值，最后兜底 15。 */
static int16_t effective_lead(int16_t schedule_lead)
{
    int32_t ov = (s_lead_fn != 0) ? s_lead_fn() : 0;
    if (ov > 0 && ov <= 120) return (int16_t)ov;
    return (schedule_lead > 0) ? schedule_lead : 15;
}

static void on_timer(const struct canopus_context_v1 *ctx, int32_t timer_id, void *user)
{
    (void)ctx;
    (void)timer_id;
    (void)user;
    /* 先重读数据源，再判断有没有要提醒的 */
    if (s_reload_hook != 0) s_reload_hook();
    /* 每次轮询重新对一次系统时钟：成功就清零漂移，失败就沿用旧基准 */
    na_remind_sync_system_clock();
    (void)na_remind_tick();
}

int na_remind_init(void *ctx)
{
    /* 不用 memset：freestanding 目标没有 <string.h> */
    unsigned char *p = (unsigned char *)&s_rem;
    uint32_t i;
    for (i = 0u; i < (uint32_t)sizeof(s_rem); i++) p[i] = 0u;
    s_rem.ctx = (const struct canopus_context_v1 *)ctx;
    s_rem.sch = g_schedule_for_remind;
    s_rem.timer_id = -1;
    return 0;
}

void na_remind_reload(void)
{
    clear_fired();
    s_rem.sch = g_schedule_for_remind;
}

int na_remind_start(void)
{
    int32_t id;
    if (s_rem.ctx == 0 || s_rem.ctx->time == 0) return -1;
    if (s_rem.timer_running) return 0;

    id = s_rem.ctx->time->timer_create(s_rem.ctx, NA_POLL_MS, 1, on_timer, 0);
    if (id < 0) return -1;
    s_rem.timer_id = id;
    /* 息屏也要能提醒：time 组版本 2 才支持后台 timer */
    s_time_ver = canopus_services_has(s_rem.ctx, CANOPUS_SVC_TIME, 2) ? 2 : 1;
    if (s_time_ver >= 2) {
        s_bg_ok = (s_rem.ctx->time->timer_set_background(s_rem.ctx, id, 1) == 0) ? 1 : 0;
    }
    if (s_rem.ctx->time->timer_start(s_rem.ctx, id) != 0) return -1;
    s_rem.timer_running = 1;
    return 0;
}

void na_remind_stop(void)
{
    if (s_rem.ctx == 0 || s_rem.ctx->time == 0) return;
    if (s_rem.timer_id >= 0) {
        (void)s_rem.ctx->time->timer_stop(s_rem.ctx, s_rem.timer_id);
        (void)s_rem.ctx->time->timer_destroy(s_rem.ctx, s_rem.timer_id);
        s_rem.timer_id = -1;
    }
    s_rem.timer_running = 0;
}

/*
 * 供诊断界面显示：把推算出的「现在」拆成日序与当天分钟。
 * 返回 0 成功；没有时间基准返回 -1。
 */
int na_remind_now(int32_t *date_days, int16_t *minute_of_day)
{
    return split_now(date_days, minute_of_day);
}
