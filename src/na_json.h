/*
 * na_json.h — 极简只读 JSON 游标。
 *
 * 只服务 Nexio v4 整表这一个输入：不建文档树、不做浮点、不支持注释。
 * 游标式遍历让调用方按字段取数，所以解析一整个学期也不随课程条数占内存。
 *
 * 约定：na_json_next() 之后，当前 token 由 j->tok 表示；
 * 字符串内容在 j->str（长度 j->str_len，不保证 NUL 结尾）里。
 */
#ifndef NA_JSON_H
#define NA_JSON_H

#include <stdint.h>

enum na_tok {
    NA_TOK_NONE = 0,
    NA_TOK_OBJ_BEGIN,
    NA_TOK_OBJ_END,
    NA_TOK_ARR_BEGIN,
    NA_TOK_ARR_END,
    NA_TOK_STRING,
    NA_TOK_NUMBER,
    NA_TOK_TRUE,
    NA_TOK_FALSE,
    NA_TOK_NULL,
    NA_TOK_ERROR,
};

#define NA_JSON_MAX_DEPTH 12

struct na_json {
    const char *p;
    const char *end;
    enum na_tok tok;
    /* 字符串 token 已解码的内容（指向 j->scratch） */
    char scratch[160];
    uint32_t str_len;
    /* 数字 token 的原始文本 */
    const char *num;
    uint32_t num_len;
    int32_t depth;
};

void na_json_init(struct na_json *j, const char *text, uint32_t len);

/* 读下一个 token；到达末尾返回 NA_TOK_NONE，语法错误返回 NA_TOK_ERROR。 */
enum na_tok na_json_next(struct na_json *j);

/* 当前字符串 token 是否等于 text（区分大小写）。 */
int na_json_streq(const struct na_json *j, const char *text);

/* 当前数字 token 的整数值；非数字返回 fallback。 */
int32_t na_json_int(const struct na_json *j, int32_t fallback);

/*
 * 当前数字 token 的 64 位整数值。用于 epoch 毫秒这类超出 int32 的字段
 * （na_json_int 会静默溢出，绝不能拿来读时间戳）。
 * 只解析到小数点前；非数字返回 fallback。
 */
int64_t na_json_i64(const struct na_json *j, int64_t fallback);

/* 当前 token 是否为数字（含小数/指数，按数字接受）。 */
int na_json_is_number(const struct na_json *j);

/*
 * 复制当前字符串 token 到 dst（截断到 cap-1，总补 NUL），返回写入长度。
 * 当前 token 不是字符串时写入空串并返回 0。
 */
uint32_t na_json_copy(struct na_json *j, char *dst, uint32_t cap);

/*
 * 跳过当前 token 所代表的整个值。调用时 j->tok 必须已读到该值的第一个 token。
 * 返回 0 成功，-1 语法错误。
 */
int na_json_skip(struct na_json *j);

/*
 * 对象内查找 key。调用时对象刚读入 '{'（或某个成员的值刚被跳过）。
 * 找到：返回 1，j->tok 为该 key 对应的值 token（已读到）。
 * 未找到：返回 0，游标停在 '}'（即 j->tok == NA_TOK_OBJ_END）。
 * 语法错误：返回 -1。
 */
int na_json_key(struct na_json *j, const char *key);

/*
 * 数组迭代。首次调用前数组刚读入 '['。每次返回 1 表示 j->tok 是一个元素的第一个 token；
 * 返回 0 表示数组结束（已消费 ']'）；返回 -1 语法错误。
 * 调用方处理完一个元素后直接再次调用本函数（未消费的剩余部分会被跳过）。
 */
int na_json_array_step(struct na_json *j, int *first);

#endif /* NA_JSON_H */
