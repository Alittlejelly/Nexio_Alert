/*
 * na_ui.h — 模块界面（跑道屏 212×520，按 Figma 设计稿）。
 *
 * 三个页面（单页模式，靠 s_route 切换内容）：
 *   0 主页：状态卡（运行中绿 / 错误红 + 时间 + 系统时间校准 + 徽标）、
 *           提醒卡（提前量，点进设置分钟页）、查看运行日志卡
 *   1 运行日志：只读诊断卡（摘要节数 / 源路径 / 时钟 / tick 与通知计数）
 *   2 设置分钟：分钟选项列表 + 确认
 *
 * 所有状态由主模块注入；本文件只负责画和转发事件。
 */
#ifndef NA_UI_H
#define NA_UI_H

#include <stdint.h>

struct na_schedule;
struct canopus_context_v1;

/* 只读状态源：课表、命中路径、定时器是否启动。 */
void na_ui_bind(const struct na_schedule *sch, const char *volatile *active_path,
                int *started);

/* 系统时钟状态：是否有效 / 地址 / 最近返回码。 */
void na_ui_bind_clock(int (*valid_fn)(void), uint32_t (*addr_fn)(void),
                      int32_t (*rc_fn)(void));
/* 打开页面时试一次系统时钟。 */
void na_ui_bind_clock_try(int (*try_fn)(void));

/* 摘要状态：课程数（-1=非摘要）/ 提前量 / 首节距现在分钟。 */
void na_ui_bind_summary(int (*count_fn)(void), int (*lead_fn)(void),
                        int32_t (*first_min_fn)(void));
/* 摘要读取的诊断码（0=未试 1=成功 2=读不到 3=解析失败），日志页「摘要」行用。 */
void na_ui_bind_summary_rc(int32_t (*rc_fn)(void));

/* 摘要源路径（日志页显示）。 */
void na_ui_bind_summary_path(const char *(*path_fn)(void));

/* 提醒诊断计数：tick / 通知成功 / 通知失败。 */
/* 诊断：后台 timer 是否设成功（1/0，-1 没试）。绑了才在「时钟」行末尾显示 bg。 */
void na_ui_bind_bg(int (*bg_ok_fn)(void));

void na_ui_bind_diag(uint32_t (*tick_fn)(void), uint32_t (*ok_fn)(void),
                     uint32_t (*fail_fn)(void));

/*
 * 找文件的诊断计数：试过几个候选 / 其中几个能打开。
 *
 * 「源 未找到」这一行只说明结果，说明不了原因 —— 是文件根本没写出来
 * （快应用侧没导出），还是写到了模块没覆盖的目录（换设备 / 换固件）。
 * 这两个数能把两者分开：试了 N 个、能开 0 个 → 文件不在这些地方。
 */
void na_ui_bind_scan(uint32_t (*tried_fn)(void), uint32_t (*opened_fn)(void));

/*
 * 目录探针：模块能看到 /data/app、/data/quickapp 各几项，以及重扫用掉几个目录访问。
 * 日志页最后一行显示成 `探 a12 q0 v40`：
 *   a=/data/app 项数（0 表示打不开，99 表示封顶）
 *   h=是否认出包目录
 *   v=本轮重扫访问过的目录数（撞到上限说明预算又不够了）
 */
void na_ui_bind_probe(uint32_t (*app_fn)(void), uint32_t (*pkg_fn)(void),
                      uint32_t (*visits_fn)(void), uint32_t (*dirs_fn)(void),
                      uint32_t (*dirs2_fn)(void), uint32_t (*code_fn)(uint32_t));

/*
 * 用户设置读写：提前量（分钟）。
 *   get_lead 返回当前提前量（分钟）；set_lead 写入并持久化。
 * （提醒总开关不在这里——开关在 rpk，模块默认开启提醒。）
 */
void na_ui_bind_settings(int32_t (*get_lead)(void), void (*set_lead)(int32_t));

/* 登记 / 注销页面入口。 */
void na_ui_set_entry(const struct canopus_context_v1 *ctx);
void na_ui_clear_entry(const struct canopus_context_v1 *ctx);

/*
 * 激活时调用：把内嵌的徽标位图写到模块私有目录并缓存绝对路径。
 * 放在 activate 里做，界面打开时就不用再做文件 I/O。
 */
void na_ui_prepare_assets(const struct canopus_context_v1 *ctx);

#endif /* NA_UI_H */
