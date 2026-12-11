/*
 * na_summary.h — 「今天剩余的课」轻量摘要。
 *
 * 快应用（rpk）在课前提醒开关打开时，会把「今天剩余的课」写成一个小 JSON
 * （几十~几百字节），模块只读它、按里面的绝对时刻到点弹通知。
 *
 * 为什么要有这条路：
 *   - 整表模式要把整张课表交给模块，模块再自己算周次/单双周/调休/时区，
 *     逻辑重、数据大。
 *   - 摘要模式把「算哪天有课」留在快应用（它本来就有完整逻辑），
 *     只把「哪一刻要提醒、提醒什么」这一小段交给模块。
 *   - 文件小、解析快、模块逻辑简单。
 *
 * 摘要文件格式（快应用 sync.js buildSummaryJson 生成）：
 *   {"v":1,"exportedAt":<ms>,"lead":<分钟>,"classes":[
 *      {"at":<上课时刻 epoch_ms>,"name":"高等数学","loc":"A101"}, ...]}
 *
 * 摘要与整表二选一：摘要文件存在且有效时优先用摘要；否则退回整表。
 */
#ifndef NA_SUMMARY_H
#define NA_SUMMARY_H

#include <stdint.h>

#define NA_SUM_MAX_CLASSES 32
#define NA_SUM_NAME_MAX    64
#define NA_SUM_LOC_MAX     32

struct na_sum_class {
    int64_t at_ms;                 /* 上课时刻（epoch 毫秒，本地时区已由快应用算好） */
    char name[NA_SUM_NAME_MAX];
    char loc[NA_SUM_LOC_MAX];
};

struct na_summary {
    struct na_sum_class classes[NA_SUM_MAX_CLASSES];
    int count;
    int32_t lead;                  /* 课前提前量（分钟） */
    int64_t exported_at_ms;        /* 快应用写这份摘要的时刻 */
    int valid;
};

/*
 * 解析摘要 JSON。返回 0 成功（count 可能为 0，表示今天没课了），
 * 失败返回 -1 且 sch->valid = 0。
 */
int na_summary_load(struct na_summary *s, const char *json, uint32_t len);

void na_summary_clear(struct na_summary *s);

#endif /* NA_SUMMARY_H */
