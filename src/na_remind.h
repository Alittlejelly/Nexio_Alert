/*
 * na_remind.h — 课前提醒调度。
 *
 * 每逢「某节课开始前 lead 分钟」弹一条通知。调度靠后台 timer 轮询，
 * 不依赖精确的墙上时钟：每次轮询重新算「现在离下一次提醒还有多久」，
 * 所以即使时钟漂了几分钟，也只影响这一次提醒的准点，不会累积。
 */
#ifndef NA_REMIND_H
#define NA_REMIND_H

#include <stdint.h>

struct na_schedule;
struct na_summary;
struct na_remind_state;

/* 提醒的判定粒度：轮询周期。1 分钟足够（提醒精度本身就是分钟级）。 */
#define NA_POLL_MS (60u * 1000u)

/* 同一条提醒的静音窗口：同一节课在同一分钟内只弹一次。 */
#define NA_DEDUPE_SECONDS 180

/*
 * 绑定课表（只读）。必须在 na_remind_init 之前或之后调用都行，
 * 但课表实体须长于调度状态。
 */
void na_remind_bind_schedule(const struct na_schedule *sch);

/*
 * 设置「今天剩余的课」摘要（轻量模式）。
 *
 * 摘要有效时，na_remind_tick 直接按摘要里的绝对时刻提醒，不再解析整表、
 * 不算周次/时区。传 NULL 表示清除摘要，退回整表模式。
 * 摘要实体由调用方持有，本函数只拷贝。
 */
void na_remind_set_summary(const struct na_summary *sum);

/* 诊断用：摘要课程数（-1 = 非摘要模式）。 */
int na_remind_summary_count(void);

/* 诊断用：摘要提前量分钟（0 = 非摘要模式）。 */
int na_remind_summary_lead(void);

/* 诊断用：摘要首节课距现在多少分钟（<0 = 无/已过）。 */
int32_t na_remind_summary_first_in_min(void);

/* 诊断计数：tick 调用次数 / 通知成功 / 通知失败。 */
uint32_t na_remind_diag_tick_count(void);
uint32_t na_remind_diag_post_ok(void);
uint32_t na_remind_diag_post_fail(void);
/* 诊断：TIME 组版本（1/2，-1 = 未起 timer）与后台 timer 是否设成功 */
int na_remind_time_ver(void);
int na_remind_bg_ok(void);

/*
 * 设置时间基准。
 *
 * Canopus 没有暴露真实墙上时钟：ctx->time->realtime_ms() 实际返回的是开机
 * 单调毫秒，.155 的 clock_gettime 也还是 restricted / not_probed。
 * 所以「现在几点」= cache_ms + 自设置以来的单调时钟增量，
 * cache_ms 取快应用缓存 payload 里的 sentAt（手机生成课表的 epoch 毫秒）。
 *
 * 每次成功读取缓存都应调用一次。cache_ms <= 0 表示没有基准，
 * 此后 na_remind_tick() 不会弹任何通知。
 */
void na_remind_set_clock(int64_t cache_ms);

/*
 * 用系统实时时钟设置基准（epoch 秒，UTC）。
 *
 * 与 na_remind_set_clock 的差别：那个的输入是「导出那一刻」，
 * 之后靠单调时钟往前推，误差恒等于「从导出到现在」；
 * 这个的输入是**此刻**的真实时间，所以每次成功读取都清零误差。
 *
 * epoch_sec == 0 表示没有基准。
 */
void na_remind_set_clock_sec(uint32_t epoch_sec);

/*
 * 从系统实时时钟重新对表（内部调 na_clock_realtime_sec）。
 * 成功 0，失败 -1；失败时保留原基准不变。
 * on_timer 每轮都会调一次，所以漂移最多累积一个轮询周期。
 */
int na_remind_sync_system_clock(void);

/*
 * 初始化调度状态。ctx 与 sch 的生命周期须长于本状态。
 * 返回 0 成功。
 */
int na_remind_init(void *ctx);

/* 课表更新后调用，重算「下一次提醒」。 */
void na_remind_reload(void);

/*
 * 设置「每轮轮询前同步重载数据」的钩子。
 *
 * Canopus 的 activate 只在启用时跑一次，之后数据源（快应用导出的文件）
 * 更新了模块也看不到 —— 这就是「每次都要重启才能更新」的根源。
 * 把重载挂到每分钟的轮询上即可免重启更新。
 *
 * 钩子在 timer 回调里同步执行，必须尽快返回。
 */
void na_remind_set_reload_hook(void (*hook)(void));

/*
 * 绑定用户设置钩子：提醒总开关 + 提前量覆盖（0=用课表值）。
 * 由主模块注入，tick / seconds_to_next 会读取。
 */
void na_remind_bind_settings(int (*enabled_fn)(void), int32_t (*lead_fn)(void));

/* 开始/停止轮询 timer。 */
int na_remind_start(void);
void na_remind_stop(void);

/*
 * 供 timer 回调调用：检查当前时刻是否命中某节课的提醒窗口，
 * 命中则弹出通知。返回弹出的条数。
 */
int na_remind_tick(void);

/*
 * 计算「距离下一次提醒还有多少秒」（用于内部诊断与测试）。
 * 没有下一次时返回 -1。
 */
int32_t na_remind_seconds_to_next(void);

/*
 * 读取推算出的「现在」：日序（自 1970-01-01）+ 当天分钟。
 * 返回 0 成功；没有时间基准（缺 sentAt）时返回 -1。
 */
int na_remind_now(int32_t *date_days, int16_t *minute_of_day);

/* 当前单调时钟读数（开机毫秒）。诊断用。 */

/*
 * 基准时刻本身换算出的「日序 + 当天分钟」（不含单调时钟增量）。诊断用。
 * 与 na_remind_now 对照可区分「基准输入错」和「增量算错」。
 */
int na_remind_base_clock(int32_t *date_days, int16_t *minute_of_day);

/*
 * 基准时刻在「当天内的第几秒」（0..86399）。诊断用。
 *
 * 秒级精度是为了和快应用界面上的「导出于 HH:MM:SS」逐位对照 ——
 * 只看到分钟时，无法分辨模块读的是刚写出的那份还是上一次的旧文件。
 */
int na_remind_base_second(int32_t *second_of_day);

#endif /* NA_REMIND_H */
