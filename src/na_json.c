/*
 * na_json.c — 极简只读 JSON 游标实现。
 *
 * 字符串解码处理 \" \\ \/ \b \f \n \r \t 与 \uXXXX（含代理对），
 * 输出 UTF-8。超出 scratch 的部分被截断但游标仍完整前进，
 * 因为课程名只是用来显示，截断比对不上更糟的是解析跑偏。
 */
#include "na_json.h"

static int is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static void skip_space(struct na_json *j)
{
    while (j->p < j->end && is_space(*j->p)) j->p++;
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int read_hex4(struct na_json *j, uint32_t *out)
{
    uint32_t v = 0u;
    int i;
    if (j->end - j->p < 4) return -1;
    for (i = 0; i < 4; i++) {
        int h = hex_val(j->p[i]);
        if (h < 0) return -1;
        v = (v << 4) | (uint32_t)h;
    }
    j->p += 4;
    *out = v;
    return 0;
}

static uint32_t put_utf8(char *dst, uint32_t pos, uint32_t cap, uint32_t cp)
{
    if (cp < 0x80u) {
        if (pos + 1u < cap) dst[pos] = (char)cp;
        return pos + 1u;
    }
    if (cp < 0x800u) {
        if (pos + 2u < cap) {
            dst[pos] = (char)(0xC0u | (cp >> 6));
            dst[pos + 1u] = (char)(0x80u | (cp & 0x3Fu));
        }
        return pos + 2u;
    }
    if (cp < 0x10000u) {
        if (pos + 3u < cap) {
            dst[pos] = (char)(0xE0u | (cp >> 12));
            dst[pos + 1u] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[pos + 2u] = (char)(0x80u | (cp & 0x3Fu));
        }
        return pos + 3u;
    }
    if (pos + 4u < cap) {
        dst[pos] = (char)(0xF0u | (cp >> 18));
        dst[pos + 1u] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        dst[pos + 2u] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        dst[pos + 3u] = (char)(0x80u | (cp & 0x3Fu));
    }
    return pos + 4u;
}

/* 解析一个带引号的字符串，解码进 j->scratch。 */
static int parse_string(struct na_json *j)
{
    uint32_t pos = 0u;
    const uint32_t cap = sizeof(j->scratch);
    j->p++; /* 跳过开引号 */
    while (j->p < j->end) {
        unsigned char c = (unsigned char)*j->p;
        if (c == '"') {
            j->p++;
            j->str_len = pos < cap ? pos : cap - 1u;
            j->scratch[j->str_len] = '\0';
            return 0;
        }
        if (c == '\\') {
            j->p++;
            if (j->p >= j->end) return -1;
            switch (*j->p) {
            case '"':  j->p++; pos = put_utf8(j->scratch, pos, cap, '"'); break;
            case '\\': j->p++; pos = put_utf8(j->scratch, pos, cap, '\\'); break;
            case '/':  j->p++; pos = put_utf8(j->scratch, pos, cap, '/'); break;
            case 'b':  j->p++; pos = put_utf8(j->scratch, pos, cap, '\b'); break;
            case 'f':  j->p++; pos = put_utf8(j->scratch, pos, cap, '\f'); break;
            case 'n':  j->p++; pos = put_utf8(j->scratch, pos, cap, '\n'); break;
            case 'r':  j->p++; pos = put_utf8(j->scratch, pos, cap, '\r'); break;
            case 't':  j->p++; pos = put_utf8(j->scratch, pos, cap, '\t'); break;
            case 'u': {
                uint32_t cp, lo;
                j->p++;
                if (read_hex4(j, &cp) != 0) return -1;
                /* UTF-16 代理对 */
                if (cp >= 0xD800u && cp <= 0xDBFFu &&
                    j->end - j->p >= 6 && j->p[0] == '\\' && j->p[1] == 'u') {
                    const char *save = j->p;
                    j->p += 2;
                    if (read_hex4(j, &lo) == 0 && lo >= 0xDC00u && lo <= 0xDFFFu) {
                        cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                    } else {
                        j->p = save;
                    }
                }
                pos = put_utf8(j->scratch, pos, cap, cp);
                break;
            }
            default:
                return -1;
            }
            continue;
        }
        if (c < 0x20u) return -1; /* 原始控制字符非法 */
        /* 非 ASCII 字节原样透传（输入本身是 UTF-8） */
        if (pos + 1u < cap) j->scratch[pos] = (char)c;
        pos++;
        j->p++;
    }
    return -1;
}

void na_json_init(struct na_json *j, const char *text, uint32_t len)
{
    j->p = text;
    j->end = text + len;
    j->tok = NA_TOK_NONE;
    j->scratch[0] = '\0';
    j->str_len = 0u;
    j->num = 0;
    j->num_len = 0u;
    j->depth = 0;
}

enum na_tok na_json_next(struct na_json *j)
{
    skip_space(j);
    if (j->p >= j->end) {
        j->tok = NA_TOK_NONE;
        return j->tok;
    }
    switch (*j->p) {
    case '{': j->p++; j->depth++; j->tok = NA_TOK_OBJ_BEGIN; return j->tok;
    case '}': j->p++; if (j->depth > 0) j->depth--; j->tok = NA_TOK_OBJ_END; return j->tok;
    case '[': j->p++; j->depth++; j->tok = NA_TOK_ARR_BEGIN; return j->tok;
    case ']': j->p++; if (j->depth > 0) j->depth--; j->tok = NA_TOK_ARR_END; return j->tok;
    case ',':
        j->p++; j->tok = NA_TOK_NONE; /* 逗号不是有意义的 token，跳过继续 */
        return na_json_next(j);
    case ':':
        j->p++;
        return na_json_next(j);
    case '"':
        if (parse_string(j) != 0) { j->tok = NA_TOK_ERROR; return j->tok; }
        j->tok = NA_TOK_STRING;
        return j->tok;
    default:
        break;
    }
    if (*j->p == 't' && j->end - j->p >= 4 && j->p[1] == 'r' && j->p[2] == 'u' && j->p[3] == 'e') {
        j->p += 4; j->tok = NA_TOK_TRUE; return j->tok;
    }
    if (*j->p == 'f' && j->end - j->p >= 5 && j->p[1] == 'a' && j->p[2] == 'l' &&
        j->p[3] == 's' && j->p[4] == 'e') {
        j->p += 5; j->tok = NA_TOK_FALSE; return j->tok;
    }
    if (*j->p == 'n' && j->end - j->p >= 4 && j->p[1] == 'u' && j->p[2] == 'l' && j->p[3] == 'l') {
        j->p += 4; j->tok = NA_TOK_NULL; return j->tok;
    }
    /* 数字 */
    if (*j->p == '-' || (*j->p >= '0' && *j->p <= '9')) {
        const char *start = j->p;
        if (*j->p == '-') j->p++;
        while (j->p < j->end) {
            char c = *j->p;
            if ((c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' ||
                c == '+' || c == '-') {
                j->p++;
                continue;
            }
            break;
        }
        j->num = start;
        j->num_len = (uint32_t)(j->p - start);
        j->tok = NA_TOK_NUMBER;
        return j->tok;
    }
    j->tok = NA_TOK_ERROR;
    return j->tok;
}

int na_json_streq(const struct na_json *j, const char *text)
{
    uint32_t n = 0u;
    if (j->tok != NA_TOK_STRING) return 0;
    while (text[n] != '\0') n++;
    if (n != j->str_len) return 0;
    for (n = 0u; n < j->str_len; n++) {
        if (j->scratch[n] != text[n]) return 0;
    }
    return 1;
}

int na_json_is_number(const struct na_json *j)
{
    return j->tok == NA_TOK_NUMBER;
}

int32_t na_json_int(const struct na_json *j, int32_t fallback)
{
    uint32_t i = 0u;
    int32_t v = 0;
    int neg = 0;
    if (j->tok != NA_TOK_NUMBER || j->num_len == 0u) return fallback;
    if (j->num[0] == '-') { neg = 1; i = 1u; }
    if (i >= j->num_len) return fallback;
    for (; i < j->num_len; i++) {
        char c = j->num[i];
        if (c < '0' || c > '9') break; /* 小数点/指数之后的部分不属于整数 */
        v = v * 10 + (c - '0');
    }
    return neg ? -v : v;
}

int64_t na_json_i64(const struct na_json *j, int64_t fallback)
{
    uint32_t i = 0u;
    int64_t v = 0;
    int neg = 0;
    if (j->tok != NA_TOK_NUMBER || j->num_len == 0u) return fallback;
    if (j->num[0] == '-') { neg = 1; i = 1u; }
    if (i >= j->num_len) return fallback;
    for (; i < j->num_len; i++) {
        char c = j->num[i];
        if (c < '0' || c > '9') break; /* 小数点/指数之后的部分不属于整数 */
        v = v * 10 + (c - '0');
    }
    return neg ? -v : v;
}

uint32_t na_json_copy(struct na_json *j, char *dst, uint32_t cap)
{
    uint32_t n;
    if (cap == 0u) return 0u;
    if (j->tok != NA_TOK_STRING || j->str_len == 0u) {
        dst[0] = '\0';
        return 0u;
    }
    n = j->str_len < cap - 1u ? j->str_len : cap - 1u;
    for (uint32_t i = 0u; i < n; i++) dst[i] = j->scratch[i];
    dst[n] = '\0';
    return n;
}

int na_json_skip(struct na_json *j)
{
    if (j->tok == NA_TOK_OBJ_BEGIN || j->tok == NA_TOK_ARR_BEGIN) {
        enum na_tok want = (j->tok == NA_TOK_OBJ_BEGIN) ? NA_TOK_OBJ_END : NA_TOK_ARR_END;
        int level = 1;
        while (level > 0) {
            enum na_tok t = na_json_next(j);
            if (t == NA_TOK_ERROR || t == NA_TOK_NONE) return -1;
            if (t == NA_TOK_OBJ_BEGIN || t == NA_TOK_ARR_BEGIN) {
                level++;
            } else if (t == want) {
                level--;
            } else if (t == NA_TOK_OBJ_END || t == NA_TOK_ARR_END) {
                /* 嵌套关闭与本层不匹配：视为错误 */
                return -1;
            }
        }
        return 0;
    }
    if (j->tok == NA_TOK_ERROR) return -1;
    return 0; /* 标量：已经读完 */
}

int na_json_key(struct na_json *j, const char *key)
{
    for (;;) {
        enum na_tok t = na_json_next(j);
        if (t == NA_TOK_OBJ_END) return 0;
        if (t != NA_TOK_STRING) return -1; /* 期望 key 字符串 */
        {
            int match = na_json_streq(j, key);
            t = na_json_next(j); /* 冒号（被跳过）后是值 */
            if (t == NA_TOK_ERROR || t == NA_TOK_NONE) return -1;
            if (match) return 1;
            if (na_json_skip(j) != 0) return -1;
        }
    }
}

int na_json_array_step(struct na_json *j, int *first)
{
    enum na_tok t;
    if (!*first) {
        if (na_json_skip(j) != 0) return -1; /* 跳过上一个元素剩余部分 */
    }
    *first = 0;
    t = na_json_next(j);
    if (t == NA_TOK_ARR_END) return 0;
    if (t == NA_TOK_ERROR || t == NA_TOK_NONE) return -1;
    return 1;
}
