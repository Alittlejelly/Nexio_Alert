/*
 * na_clock.h — 直接读固件的系统实时时钟（CLOCK_REALTIME）。
 *
 * ⚠️ 当前默认关闭（NA_CLOCK_ENABLE=0）。
 *
 * 2026-12-09 实测：按符号表地址调用 clock_gettime 后模块黑屏，
 * 即静态推断的地址在该固件上不能这样调用（HardFault 或返回值异常）。
 * 在真机探测确认之前，本模块退回到 exportedAt + 单调时钟方案，
 * 行为与 1.2.1 一致。
 *
 * 保留代码是为了等 Canopus 侧真机探测（proof.device = probed）之后
 * 能直接打开开关，而不是重写。见 NOTES-2026-12-09.md。
 *
 * 背景（为什么曾经值得一试）：Canopus 的 ctx->time->realtime_ms() 实际返回
 * 开机单调毫秒（manager/service/canopus_supervisor_services.c 里
 * svc_time_realtime_ms 就一行 return (uint64_t)svc_time_monotonic_ms(ctx)）。
 * 固件本身有真实时间，但 Canopus 把 clock_gettime 标为 restricted，
 * 且 .155/.179 的 proof.device 都是 not_probed。
 */
#ifndef NA_CLOCK_H
#define NA_CLOCK_H

#include <stdint.h>

/*
 * 是否启用「直接调用固件 clock_gettime」这条路径。
 *
 * 1 = 启用。只在用户打开诊断页时试一次（见 na_clock_try_once），
 *     这样万一地址不对，也能立刻被看到，而不是在后台悄悄崩。
 *
 * 历史：1.3.0 曾把这里设为 1 并黑屏，当时误判为 clock_gettime 引发的
 * HardFault，于是退回 0。后来查明黑屏真因是 UI 的 DUP_KEY(-4)，
 * 且 12/09 当天没有任何 minidump —— 说明那次调用其实没崩。
 * 所以这条路从未被真正验证过，现在重新测试。
 */
#ifndef NA_CLOCK_ENABLE
#define NA_CLOCK_ENABLE 1
#endif

/* 绑定模块上下文（activate 时调用一次）。之后 probe / realtime 才能工作。 */
void na_clock_bind(void *ctx);

/* 探测并读取系统实时时钟，返回 0 成功，epoch 秒写入 *out_epoch_sec。
 *
 * 失败的情形（都返回 -1，调用方应退回 exportedAt 方案）：
 *   - 拿不到 target_id
 *   - target 不在已知地址表里（没验证过的固件）
 *   - clock_gettime 返回非 0
 *   - 返回值不合理（不在 2020..2106 之间）
 */
int na_clock_realtime_sec(uint32_t *out_epoch_sec);

/* 上一次成功读取的时刻与当时的单调毫秒，用于在两次成功之间推算。
 * 成功读取时会自动记录。 */
void na_clock_mark(uint32_t epoch_sec);

/* 首次启用 / 重新读取后调用，设置内部基准。 */
int na_clock_probe(void);

/*
 * 只尝试一次：解析地址 + 读一次系统时间，成功返回 0。
 *
 * 之后的调用直接返回上次结果，不再碰固件地址 —— 用来避免每次打开
 * 诊断页都重复调用。tick 里的周期对表走 na_remind_sync_system_clock。
 */
int na_clock_try_once(void);

/* 诊断用：上次尝试的结果（0 = 成功；负 = 失败原因）。 */

/* 是否已经拿到过有效的实时时钟。诊断页用。 */
int na_clock_valid(void);

/* 诊断用：返回选中的 clock_gettime 地址（0 表示没选中）。 */
uint32_t na_clock_addr(void);

/* 诊断用：最近一次读取的原始返回值（0 = 成功）。 */
int32_t na_clock_last_rc(void);

#endif /* NA_CLOCK_H */
