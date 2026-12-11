/*
 * na_summary.c — 「今天剩余的课」轻量摘要解析。
 *
 * 只解析快应用写出的固定结构：
 *   {"v":1,"exportedAt":<ms>,"lead":<分钟>,"classes":[
 *      {"at":<epoch_ms>,"name":"...","loc":"..."}, ...]}
 *
 * 不做任何周次/时区推算 —— 那些快应用已经算好了，at 就是上课的绝对时刻。
 * 全程用 na_json 游标，不建文档树，不引入 64 位除法。
 */
#include "na_summary.h"
#include "na_json.h"

/* 字符串相等（避免引入 strcmp） */
static int sum_streq(const struct na_json *j, const char *text)
{
    return na_json_streq(j, text);
}

/* 复制当前字符串 token 到 dst，截断到 cap-1 并补 NUL */
static void sum_copy(struct na_json *j, char *dst, uint32_t cap)
{
    (void)na_json_copy(j, dst, cap);
}

/* 解析一个 class 对象：{"at":<num>,"name":"...","loc":"..."} */
static void load_class(struct na_summary *s, struct na_json *j)
{
    struct na_sum_class *c;

    if (s->count >= NA_SUM_MAX_CLASSES) return;
    if (j->tok != NA_TOK_OBJ_BEGIN) return;

    c = &s->classes[s->count];
    c->at_ms = 0;
    c->name[0] = '\0';
    c->loc[0] = '\0';

    for (;;) {
        enum na_tok t = na_json_next(j);
        if (t == NA_TOK_OBJ_END) break;
        if (t == NA_TOK_NONE || t == NA_TOK_ERROR) return;
        if (t != NA_TOK_STRING) return;

        if (sum_streq(j, "at")) {
            if (na_json_next(j) == NA_TOK_ERROR) return;
            if (na_json_is_number(j)) c->at_ms = na_json_i64(j, 0);
            if (na_json_skip(j) != 0) return;
            continue;
        }
        if (sum_streq(j, "name")) {
            if (na_json_next(j) == NA_TOK_ERROR) return;
            sum_copy(j, c->name, sizeof(c->name));
            if (na_json_skip(j) != 0) return;
            continue;
        }
        if (sum_streq(j, "loc")) {
            if (na_json_next(j) == NA_TOK_ERROR) return;
            sum_copy(j, c->loc, sizeof(c->loc));
            if (na_json_skip(j) != 0) return;
            continue;
        }
        /* 未知字段：跳过它的值 */
        if (na_json_next(j) == NA_TOK_ERROR) return;
        if (na_json_skip(j) != 0) return;
    }

    /* 只收有合法时刻的课（at 必须像 epoch 毫秒，2001 年之后） */
    if (c->at_ms > 1000000000000LL) {
        s->count++;
    }
}

int na_summary_load(struct na_summary *s, const char *json, uint32_t len)
{
    struct na_json j;
    int saw_classes = 0;

    na_summary_clear(s);
    if (json == 0 || len == 0u) return -1;

    na_json_init(&j, json, len);
    if (na_json_next(&j) != NA_TOK_OBJ_BEGIN) return -1;

    for (;;) {
        enum na_tok t = na_json_next(&j);
        if (t == NA_TOK_OBJ_END) break;
        if (t == NA_TOK_NONE || t == NA_TOK_ERROR) return -1;
        if (t != NA_TOK_STRING) return -1;

        if (sum_streq(&j, "lead")) {
            if (na_json_next(&j) == NA_TOK_ERROR) return -1;
            if (na_json_is_number(&j)) {
                int32_t v = na_json_int(&j, 0);
                if (v > 0 && v <= 120) s->lead = v;
            }
            if (na_json_skip(&j) != 0) return -1;
            continue;
        }
        if (sum_streq(&j, "exportedAt")) {
            if (na_json_next(&j) == NA_TOK_ERROR) return -1;
            if (na_json_is_number(&j)) s->exported_at_ms = na_json_i64(&j, 0);
            if (na_json_skip(&j) != 0) return -1;
            continue;
        }
        if (sum_streq(&j, "classes")) {
            if (na_json_next(&j) == NA_TOK_ARR_BEGIN) {
                int first = 1;
                while (na_json_array_step(&j, &first) == 1) {
                    load_class(s, &j);
                }
                saw_classes = 1;
            }
            continue;
        }
        /* 未知字段（如 "v"）：跳过 */
        if (na_json_next(&j) == NA_TOK_ERROR) return -1;
        if (na_json_skip(&j) != 0) return -1;
    }

    if (!saw_classes) return -1;
    if (s->lead <= 0) s->lead = 15;
    s->valid = 1;
    return 0;
}

void na_summary_clear(struct na_summary *s)
{
    unsigned char *p = (unsigned char *)s;
    uint32_t i;
    for (i = 0u; i < (uint32_t)sizeof(*s); i++) p[i] = 0u;
    s->valid = 0;
}
