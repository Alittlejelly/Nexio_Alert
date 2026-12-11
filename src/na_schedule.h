/*
 * na_schedule.h — 课程数据模型与周次推算。
 *
 * 对应快应用 src/common/schedule.js 的核心语义：v4 整表按 class_start_time
 * 推算任意日期的教学周，再按 selectedWeeks / 单双周 / 起止周过滤。
 * 这里只保留「找出某天要上的课」这一条路径，渲染相关的部分都不要。
 */
#ifndef NA_SCHEDULE_H
#define NA_SCHEDULE_H

#include <stdint.h>

#define NA_MAX_COURSES 96
#define NA_NAME_MAX    64
#define NA_ROOM_MAX    32
#define NA_MAX_WEEKS   32
#define NA_MAX_HOLIDAY 32

/* 一天内的节次时间表：全局节次号 1..(M+A+E) -> "HH:mm-HH:mm" */
#define NA_MAX_SECTIONS 16

struct na_course {
    char name[NA_NAME_MAX];
    char location[NA_ROOM_MAX];
    /* 0=周日 .. 6=周六（JS Date.getDay() 语义） */
    uint8_t day;
    uint8_t week_type;     /* 0=全周 1=单周 2=双周 */
    uint16_t start_week;
    uint16_t end_week;
    uint16_t weeks[NA_MAX_WEEKS];
    uint8_t week_count;    /* >0 时优先于 start/end/week_type */
    /*
     * 1 = 这门课没有周次规则，每周都上。
     *
     * 两种缓存来源语义不同：
     *   - v4 整表（mode:"full"）：endWeek=0 表示「教务未解析出周次」，
     *     手机端任何一周都不显示 —— 必须保持严格语义，否则非本周课程会泄漏；
     *   - 按周缓存（mode:"weeks"）：课程根本不带周次字段，本来就是每周都上，
     *     若套用上面的规则会被全部过滤掉。
     */
    uint8_t every_week;
    /* 起止时间，分钟数；-1 表示未解析出来 */
    int16_t start_min;
    int16_t end_min;
    /* 供通知显示的原文时间 'HH:mm' */
    char start_hm[6];
    char end_hm[6];
};

struct na_holiday {
    char start[11];   /* "YYYY-MM-DD" */
    char end[11];
    uint8_t type;     /* 0=假期 1=调休 */
    int8_t follow_day; /* 调休那天上星期几的课，-1=未配置 */
};

struct na_schedule {
    struct na_course courses[NA_MAX_COURSES];
    int course_count;

    /* settings */
    int32_t semester_start_days;  /* 自 1970-01-01 的天数，0=未设置 */
    int32_t current_week;         /* 手机推送那一刻的周次 */
    int32_t total_weeks;
    int32_t morning_sections;
    int32_t afternoon_sections;
    int32_t evening_sections;
    int32_t pre_class_lead;       /* 课前提醒提前量（分钟） */

    /* 节次时间表，按全局节次号索引 1..NA_MAX_SECTIONS-1 */
    char section_hm[NA_MAX_SECTIONS][6];

    struct na_holiday holidays[NA_MAX_HOLIDAY];
    int holiday_count;

    /*
     * 数据生成时刻（epoch 毫秒），来自 payload 的 sentAt/savedAt。
     * 0 表示快应用没给——此时提醒无法定位「现在」，模块会退化为不提醒。
     *
     * 用途：Canopus 没有暴露真实时钟（realtime_ms 实际返回开机单调毫秒），
     * 所以「现在几点」= sent_at_ms + 自读取以来的单调时钟增量。
     */
    int64_t sent_at_ms;

    /*
     * 1 = sent_at_ms 来自导出文件的 exportedAt（快应用导出那一刻，
     * 最可靠）；0 = 来自 payload 的 sentAt/savedAt（手机推送时刻，可能很旧）。
     * 诊断界面据此区分「读的是导出文件」还是「读的是 storage 缓存」。
     */
    uint8_t has_exported_at;

    int valid;  /* 是否已装载可用课表 */
};

/* 从 Nexio v4 整表 JSON 装载。返回 0 成功。失败时 sch->valid = 0。 */
int na_schedule_load(struct na_schedule *sch, const char *json, uint32_t len);

void na_schedule_clear(struct na_schedule *sch);

/*
 * 推算 date_days（自 1970-01-01 的本地日序）所在的教学周。
 * 无法推算返回 0。
 */
int32_t na_schedule_week_of(const struct na_schedule *sch, int32_t date_days);

/*
 * 某天实际生效的「星期几」（0=周日..6=周六）。调休日返回 follow_day。
 * 假期返回 -1。
 */
int na_schedule_effective_weekday(const struct na_schedule *sch, int32_t date_days,
                                  uint8_t real_weekday);

/* 该课在指定教学周是否要上（与手机端 isActiveInWeek 逐分支一致）。 */
int na_course_active_in_week(const struct na_course *c, int32_t week);

/*
 * 找出 date_days 那天、教学周 week 下所有生效的课，按下节课时间升序排列。
 * out 最多容纳 cap 项，返回实际条数。
 */
int na_schedule_courses_on(const struct na_schedule *sch, int32_t date_days,
                           uint8_t real_weekday, int32_t week,
                           const struct na_course *out[], int cap);

#endif /* NA_SCHEDULE_H */
