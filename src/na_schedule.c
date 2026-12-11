/*
 * na_schedule.c — 装载 Nexio v4 整表并推算教学周。
 *
 * 算法与快应用 schedule.js 对齐（逐分支语义相同）：
 *   - 教学周 = floor((目标日 - 学期首个周一) / 7) + 1
 *   - selectedWeeks 优先；否则按 startWeek..endWeek + 单双周过滤
 *   - 调休日按 followDate 换课；假期当天不上课
 *
 * 日期一律用「自 1970-01-01 的天数」整数表示，不做时区换算。
 *
 * 解析风格：每个对象顺序扫描一遍，按 key 分派。游标式解析里
 * 反复 na_json_key() 会把同一个对象从当前点再扫一遍，所以这里不那样用。
 */
#include "na_schedule.h"
#include "na_json.h"

/* ---------- 日期工具 ---------- */

/* 公历 -> 自 1970-01-01 的天数（Howard Hinnant 的 days_from_civil） */
static int32_t days_from_civil(int y, int m, int d)
{
    int era, yoe, doy, doe;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void civil_from_days(int32_t z, int *y, int *m, int *d)
{
    int era, doe, yoe, doy, mp;
    int32_t zz = z + 719468;
    era = (zz >= 0 ? zz : zz - 146096) / 146097;
    doe = zz - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp + (mp < 10 ? 3 : -9);
    *y = yoe + era * 400 + (*m <= 2);
}

/* 0=周日 .. 6=周六。1970-01-01 是周四（=4）。 */
static uint8_t weekday_of(int32_t date_days)
{
    int32_t w = (date_days + 4) % 7;
    if (w < 0) w += 7;
    return (uint8_t)w;
}

/* 该日所在周的周一（周一为一周起点，与手机端一致） */
static int32_t monday_of(int32_t date_days)
{
    uint8_t w = weekday_of(date_days);
    int32_t back = (w == 0) ? 6 : (int32_t)w - 1;
    return date_days - back;
}

static int is_digit(char c)
{
    return c >= '0' && c <= '9';
}

/* 校验 "YYYY-MM-DD" / "YYYY/MM/DD"，成功返回 0 并写 *out */
static int parse_ymd_days(const char *text, int32_t *out)
{
    int y = 0, m = 0, d = 0, i, p;
    if (text == 0) return -1;
    for (i = 0; i < 4; i++) {
        if (!is_digit(text[i])) return -1;
        y = y * 10 + (text[i] - '0');
    }
    if (text[4] != '-' && text[4] != '/' && text[4] != '.') return -1;
    if (!is_digit(text[5]) || !is_digit(text[6])) return -1;
    m = (text[5] - '0') * 10 + (text[6] - '0');
    p = (text[7] == '-' || text[7] == '/' || text[7] == '.') ? 8 : 7;
    if (!is_digit(text[p]) || !is_digit(text[p + 1])) return -1;
    d = (text[p] - '0') * 10 + (text[p + 1] - '0');
    if (m < 1 || m > 12 || d < 1 || d > 31) return -1;
    *out = days_from_civil(y, m, d);
    return 0;
}

/* "HH:mm" -> 分钟数，非法返回 -1；store 非空时写入规范化 "HH:mm" */
static int16_t parse_hm(const char *text, char *store)
{
    int h, m, i = 0;
    if (text == 0) return -1;
    while (text[i] == ' ') i++;
    if (!is_digit(text[i])) return -1;
    h = text[i] - '0';
    i++;
    if (is_digit(text[i])) { h = h * 10 + (text[i] - '0'); i++; }
    if (text[i] != ':') return -1;
    i++;
    if (!is_digit(text[i])) return -1;
    m = text[i] - '0';
    i++;
    if (is_digit(text[i])) { m = m * 10 + (text[i] - '0'); i++; }
    if (h > 23 || m > 59) return -1;
    if (store != 0) {
        store[0] = (char)('0' + h / 10);
        store[1] = (char)('0' + h % 10);
        store[2] = ':';
        store[3] = (char)('0' + m / 10);
        store[4] = (char)('0' + m % 10);
        store[5] = '\0';
    }
    return (int16_t)(h * 60 + m);
}

static void format_hm(char *out, int16_t minutes)
{
    if (minutes < 0) { out[0] = '\0'; return; }
    out[0] = (char)('0' + (minutes / 60) / 10);
    out[1] = (char)('0' + (minutes / 60) % 10);
    out[2] = ':';
    out[3] = (char)('0' + (minutes % 60) / 10);
    out[4] = (char)('0' + (minutes % 60) % 10);
    out[5] = '\0';
}

static void copy_str(char *dst, uint32_t cap, const char *src)
{
    uint32_t i = 0u;
    if (cap == 0u) return;
    if (src != 0) {
        while (src[i] != '\0' && i + 1u < cap) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

/* "YYYY-MM-DD" 字典序比较（定长格式，等价于日期序） */
static int str_cmp(const char *a, const char *b)
{
    int i;
    for (i = 0; i < 10; i++) {
        if (a[i] != b[i]) return (a[i] < b[i]) ? -1 : 1;
        if (a[i] == '\0') return 0;
    }
    return 0;
}

/* 日序 -> "YYYY-MM-DD"（11 字节，含 NUL） */
static void days_to_key(int32_t days, char *out)
{
    int y = 0, m = 0, d = 0;
    civil_from_days(days, &y, &m, &d);
    out[0] = (char)('0' + (y / 1000) % 10);
    out[1] = (char)('0' + (y / 100) % 10);
    out[2] = (char)('0' + (y / 10) % 10);
    out[3] = (char)('0' + y % 10);
    out[4] = '-';
    out[5] = (char)('0' + m / 10);
    out[6] = (char)('0' + m % 10);
    out[7] = '-';
    out[8] = (char)('0' + d / 10);
    out[9] = (char)('0' + d % 10);
    out[10] = '\0';
}

void na_schedule_clear(struct na_schedule *sch)
{
    int i;
    if (sch == 0) return;
    sch->course_count = 0;
    sch->holiday_count = 0;
    sch->semester_start_days = 0;
    sch->current_week = 0;
    sch->total_weeks = 0;
    sch->morning_sections = 0;
    sch->afternoon_sections = 0;
    sch->evening_sections = 0;
    sch->pre_class_lead = 15;
    sch->sent_at_ms = 0;
    sch->valid = 0;
    for (i = 0; i < NA_MAX_SECTIONS; i++) sch->section_hm[i][0] = '\0';
}

/* ---------- times ---------- */

/* 当前字符串 token 若是纯数字，返回其值；否则 -1 */
static int32_t digits_key(const struct na_json *j)
{
    int32_t n = 0;
    uint32_t k;
    if (j->str_len == 0u || j->str_len > 4u) return -1;
    for (k = 0u; k < j->str_len; k++) {
        char c = j->scratch[k];
        if (!is_digit(c)) return -1;
        n = n * 10 + (c - '0');
    }
    return n;
}

/*
 * 读 times：{ morning: {"1":"08:00-08:45",...}, afternoon: {...}, evening: {...} }
 * 全局节次号 = 时段起点 + 时段内序号。时段内序号是字符串键，这里手工解析。
 *
 * 一个对象只能顺序扫描一次，所以这里一次遍历 times、按组名分派，
 * 不能对每个组各调一次 na_json_key（第一次之后游标就到对象末尾了）。
 */
static void load_times(struct na_schedule *sch, struct na_json *j)
{
    static const char *const groups[3] = { "morning", "afternoon", "evening" };
    int32_t bases[3];

    if (j->tok != NA_TOK_OBJ_BEGIN) return;

    bases[0] = 0;
    bases[1] = bases[0] + (sch->morning_sections > 0 ? sch->morning_sections : 0);
    bases[2] = bases[1] + (sch->afternoon_sections > 0 ? sch->afternoon_sections : 0);

    for (;;) {
        enum na_tok t = na_json_next(j);
        int g, matched = -1;

        if (t == NA_TOK_OBJ_END) break;
        if (t != NA_TOK_STRING) return;

        for (g = 0; g < 3; g++) {
            if (na_json_streq(j, groups[g])) { matched = g; break; }
        }
        if (na_json_next(j) != NA_TOK_OBJ_BEGIN) {
            if (na_json_skip(j) != 0) return;
            continue;
        }
        if (matched < 0) {
            if (na_json_skip(j) != 0) return;
            continue;
        }
        /* 组内 { "1": "HH:mm-HH:mm", ... } */
        for (;;) {
            int32_t idx, abs_idx;
            char range[24];
            int16_t sm;
            int i;
            const char *dash;
            char head[8];

            t = na_json_next(j);
            if (t == NA_TOK_OBJ_END) break;
            if (t != NA_TOK_STRING) return;
            idx = digits_key(j);
            if (na_json_next(j) != NA_TOK_STRING) {
                if (na_json_skip(j) != 0) return;
                continue;
            }
            if (idx <= 0) continue;
            abs_idx = bases[matched] + idx;
            if (abs_idx <= 0 || abs_idx >= NA_MAX_SECTIONS) continue;
            na_json_copy(j, range, sizeof(range));
            for (dash = range; *dash != '\0' && *dash != '-'; dash++) { }
            i = 0;
            while (range + i < dash && i < 7) { head[i] = range[i]; i++; }
            head[i] = '\0';
            sm = parse_hm(head, 0);
            if (sm >= 0) format_hm(sch->section_hm[abs_idx], sm);
        }
    }
}

/* ---------- settings ---------- */

static void load_settings(struct na_schedule *sch, struct na_json *j)
{
    char buf[24];
    if (j->tok != NA_TOK_OBJ_BEGIN) return;

    for (;;) {
        enum na_tok t = na_json_next(j);
        if (t == NA_TOK_OBJ_END) break;
        if (t != NA_TOK_STRING) return;

        if (na_json_streq(j, "class_start_time") || na_json_streq(j, "classStartTime") ||
            na_json_streq(j, "start_date")) {
            int32_t days;
            if (na_json_next(j) != NA_TOK_STRING) continue;
            na_json_copy(j, buf, sizeof(buf));
            if (parse_ymd_days(buf, &days) == 0) sch->semester_start_days = days;
            continue;
        }
        if (na_json_streq(j, "current_week") || na_json_streq(j, "currentWeek")) {
            na_json_next(j);
            sch->current_week = na_json_int(j, sch->current_week);
            continue;
        }
        if (na_json_streq(j, "total_weeks") || na_json_streq(j, "totalWeeks")) {
            na_json_next(j);
            sch->total_weeks = na_json_int(j, sch->total_weeks);
            continue;
        }
        if (na_json_streq(j, "morning_sections")) {
            na_json_next(j);
            sch->morning_sections = na_json_int(j, 0);
            continue;
        }
        if (na_json_streq(j, "afternoon_sections")) {
            na_json_next(j);
            sch->afternoon_sections = na_json_int(j, 0);
            continue;
        }
        if (na_json_streq(j, "evening_sections")) {
            na_json_next(j);
            sch->evening_sections = na_json_int(j, 0);
            continue;
        }
        if (na_json_streq(j, "pre_class_reminder_minutes") ||
            na_json_streq(j, "preClassReminderMinutes")) {
            int32_t v;
            na_json_next(j);
            v = na_json_int(j, 0);
            if (v > 0 && v <= 120) sch->pre_class_lead = v;
            continue;
        }
        if (na_json_next(j) == NA_TOK_ERROR) return;
        if (na_json_skip(j) != 0) return;
    }
}

/* ---------- courses ---------- */

/* 课程起止时间：优先自定义时间，否则查节次表 */
static void resolve_course_time(const struct na_schedule *sch, struct na_course *c,
                                int is_custom, const char *custom_start,
                                const char *custom_end, int32_t start_section,
                                int32_t end_section)
{
    c->start_min = -1;
    c->end_min = -1;
    c->start_hm[0] = '\0';
    c->end_hm[0] = '\0';

    if (is_custom) {
        int16_t s = parse_hm(custom_start, 0);
        int16_t e = parse_hm(custom_end, 0);
        if (s >= 0) {
            c->start_min = s;
            format_hm(c->start_hm, s);
        }
        if (e >= 0) {
            c->end_min = e;
            format_hm(c->end_hm, e);
        }
        if (c->start_min >= 0) return;
    }
    if (start_section > 0 && start_section < NA_MAX_SECTIONS &&
        sch->section_hm[start_section][0] != '\0') {
        int16_t s = parse_hm(sch->section_hm[start_section], 0);
        if (s >= 0) {
            c->start_min = s;
            copy_str(c->start_hm, 6u, sch->section_hm[start_section]);
        }
    }
    if (end_section > 0 && end_section < NA_MAX_SECTIONS &&
        sch->section_hm[end_section][0] != '\0') {
        /* 节次表存的是该节的开始时间，没有可靠的下课时间，
           所以结束时间只在自定义时间时才有 */
    }
}

/* 解析 courses[] 里的一个对象 */
/*
 * 解析一门课。
 *
 * forced_day >= 0 时用它当星期（来自 week 对象的键），否则读课程自己的
 * dayOfWeek/day。两种缓存形态共用这一份解析：
 *   - full  ：课程带 dayOfWeek + startSection，时间从 times 节次表查
 *   - weeks ：课程在 week[0..6] 下面，直接带 startTime/endTime（"HH:mm"）
 */
static void load_course(struct na_schedule *sch, struct na_json *j, int forced_day)
{
    struct na_course c;
    char name[NA_NAME_MAX];
    int32_t day = forced_day;
    int32_t start_section = 0, end_section = 0;
    int32_t week_type = 0, start_week = 0, end_week = 0;
    int is_custom = 0;
    int16_t direct_start = -1, direct_end = -1;
    int saw_week_fields = 0;
    char custom_start[8], custom_end[8];

    name[0] = '\0';
    c.location[0] = '\0';
    c.week_count = 0;
    custom_start[0] = '\0';
    custom_end[0] = '\0';

    for (;;) {
        enum na_tok t = na_json_next(j);
        if (t == NA_TOK_OBJ_END) break;
        if (t != NA_TOK_STRING) return;

        if (na_json_streq(j, "name")) {
            if (na_json_next(j) == NA_TOK_STRING) na_json_copy(j, name, sizeof(name));
            continue;
        }
        if (na_json_streq(j, "startTime") || na_json_streq(j, "start")) {
            char buf[8];
            if (na_json_next(j) == NA_TOK_STRING) {
                na_json_copy(j, buf, sizeof(buf));
                direct_start = parse_hm(buf, 0);
            }
            continue;
        }
        if (na_json_streq(j, "endTime") || na_json_streq(j, "end")) {
            char buf[8];
            if (na_json_next(j) == NA_TOK_STRING) {
                na_json_copy(j, buf, sizeof(buf));
                direct_end = parse_hm(buf, 0);
            }
            continue;
        }
        if (na_json_streq(j, "dayOfWeek") || na_json_streq(j, "day")) {
            na_json_next(j);
            if (day < 0) day = na_json_int(j, -1);
            continue;
        }
        if (na_json_streq(j, "location") || na_json_streq(j, "classroom")) {
            if (na_json_next(j) == NA_TOK_STRING) na_json_copy(j, c.location, NA_ROOM_MAX);
            continue;
        }
        if (na_json_streq(j, "startSection")) {
            na_json_next(j);
            start_section = na_json_int(j, 0);
            continue;
        }
        if (na_json_streq(j, "endSection")) {
            na_json_next(j);
            end_section = na_json_int(j, 0);
            continue;
        }
        if (na_json_streq(j, "weekType")) {
            na_json_next(j);
            week_type = na_json_int(j, 0);
            saw_week_fields = 1;
            continue;
        }
        if (na_json_streq(j, "startWeek")) {
            na_json_next(j);
            start_week = na_json_int(j, 0);
            saw_week_fields = 1;
            continue;
        }
        if (na_json_streq(j, "endWeek")) {
            na_json_next(j);
            end_week = na_json_int(j, 0);
            saw_week_fields = 1;
            continue;
        }
        if (na_json_streq(j, "isCustomTime")) {
            na_json_next(j);
            is_custom = (j->tok == NA_TOK_TRUE);
            continue;
        }
        if (na_json_streq(j, "customStartTime")) {
            if (na_json_next(j) == NA_TOK_STRING) {
                na_json_copy(j, custom_start, sizeof(custom_start));
            }
            continue;
        }
        if (na_json_streq(j, "customEndTime")) {
            if (na_json_next(j) == NA_TOK_STRING) {
                na_json_copy(j, custom_end, sizeof(custom_end));
            }
            continue;
        }
        if (na_json_streq(j, "selectedWeeks")) {
            if (na_json_next(j) == NA_TOK_ARR_BEGIN) {
                int first = 1;
                saw_week_fields = 1;
                while (na_json_array_step(j, &first) == 1) {
                    int32_t w = na_json_int(j, -1);
                    if (w > 0 && c.week_count < NA_MAX_WEEKS) {
                        c.weeks[c.week_count++] = (uint16_t)w;
                    }
                }
            }
            continue;
        }
        if (na_json_next(j) == NA_TOK_ERROR) return;
        if (na_json_skip(j) != 0) return;
    }

    if (name[0] == '\0') return;
    /* 手机 dayOfWeek: 1=周一..7=周日（0 也按周日容错）-> 手表 0=周日..6=周六 */
    if (day == 0 || day == 7) day = 0;
    else if (day < 1 || day > 6) return;

    if (sch->course_count >= NA_MAX_COURSES) return;

    c.day = (uint8_t)day;
    c.week_type = (uint8_t)((week_type == 1 || week_type == 2) ? week_type : 0);
    c.start_week = (uint16_t)(start_week > 0 ? start_week : 0);
    c.end_week = (uint16_t)(end_week > 0 ? end_week : 0);
    copy_str(c.name, NA_NAME_MAX, name);

    /* weeks 缓存直接给 "HH:mm"，优先用它；没有再退回节次表 */
    if (direct_start >= 0) {
        c.start_min = direct_start;
        format_hm(c.start_hm, direct_start);
    }
    if (direct_end >= 0) {
        c.end_min = direct_end;
        format_hm(c.end_hm, direct_end);
    }
    if (direct_start < 0) {
        resolve_course_time(sch, &c, is_custom, custom_start, custom_end,
                            start_section, end_section);
    }

    /*
     * 这门课是否「每周都上」。
     *
     * 不能只看「周次字段是否为 0」——两种来源语义相反：
     *   - weeks 缓存：课程根本不含 startWeek/endWeek 字段 → 每周都上
     *   - v4 整表：字段存在但为 0，表示「教务未解析出周次」→ 手机端隐藏
     * 所以用 saw_week_fields 记录「是否出现过这两个字段」来区分。
     */
    if (c.week_count > 0) {
        c.every_week = 0;
    } else if (!saw_week_fields) {
        c.every_week = 1;
    } else {
        c.every_week = 0;
    }

    sch->courses[sch->course_count] = c;
    sch->course_count++;
}

/* ---------- holidays ---------- */

static void load_holiday(struct na_schedule *sch, struct na_json *j)
{
    struct na_holiday h;
    int has_start = 0;

    h.start[0] = '\0';
    h.end[0] = '\0';
    h.type = 0;
    h.follow_day = -1;

    for (;;) {
        enum na_tok t = na_json_next(j);
        if (t == NA_TOK_OBJ_END) break;
        if (t != NA_TOK_STRING) return;

        if (na_json_streq(j, "start")) {
            if (na_json_next(j) == NA_TOK_STRING) {
                na_json_copy(j, h.start, sizeof(h.start));
                has_start = 1;
            }
            continue;
        }
        if (na_json_streq(j, "end")) {
            if (na_json_next(j) == NA_TOK_STRING) na_json_copy(j, h.end, sizeof(h.end));
            continue;
        }
        if (na_json_streq(j, "type")) {
            na_json_next(j);
            h.type = (uint8_t)(na_json_int(j, 0) == 1 ? 1 : 0);
            continue;
        }
        if (na_json_streq(j, "followDate")) {
            char buf[16];
            int32_t days;
            if (na_json_next(j) == NA_TOK_STRING) {
                na_json_copy(j, buf, sizeof(buf));
                if (parse_ymd_days(buf, &days) == 0) {
                    h.follow_day = (int8_t)weekday_of(days);
                }
            }
            continue;
        }
        if (na_json_next(j) == NA_TOK_ERROR) return;
        if (na_json_skip(j) != 0) return;
    }

    if (!has_start || sch->holiday_count >= NA_MAX_HOLIDAY) return;
    if (h.end[0] == '\0') copy_str(h.end, sizeof(h.end), h.start);
    sch->holidays[sch->holiday_count] = h;
    sch->holiday_count++;
}

/* ---------- week（按周缓存） ---------- */

/*
 * 读 week 对象：{ "0": [课程…], "1": [课程…], …, "6": [...] }
 * 键是 0=周日 .. 6=周六（快应用内部星期），每个值是一个课程数组。
 * 课程本身不带 dayOfWeek，星期由键给出（forced_day）。
 */
static void load_week(struct na_schedule *sch, struct na_json *j)
{
    if (j->tok != NA_TOK_OBJ_BEGIN) return;

    for (;;) {
        enum na_tok t = na_json_next(j);
        int32_t day_key;

        if (t == NA_TOK_OBJ_END) break;
        if (t != NA_TOK_STRING) return;

        day_key = digits_key(j);
        if (na_json_next(j) != NA_TOK_ARR_BEGIN) {
            if (na_json_skip(j) != 0) return;
            continue;
        }
        {
            int first = 1;
            while (na_json_array_step(j, &first) == 1) {
                if (j->tok != NA_TOK_OBJ_BEGIN) {
                    if (na_json_skip(j) != 0) return;
                    continue;
                }
                load_course(sch, j, day_key >= 0 && day_key <= 6 ? day_key : -1);
            }
        }
    }
}

/* ---------- 顶层 ---------- */

/*
 * 扫描一个 JSON 对象的成员，按 key 分派。
 *
 * 进入时 j->tok 必须是该对象的 OBJ_BEGIN。返回 0 成功。
 * 递归一小层：导出文件是 {"exportedAt":..,"payload":{整表}}，
 * 里面的 payload 也用同一套分派，所以这里做成函数而不是内联循环。
 */
static int load_object_body(struct na_schedule *sch, struct na_json *j, int *saw_courses);

static int load_object_body(struct na_schedule *sch, struct na_json *j, int *saw_courses)
{
    if (j->tok != NA_TOK_OBJ_BEGIN) return -1;

    for (;;) {
        enum na_tok t = na_json_next(j);
        if (t == NA_TOK_OBJ_END) return 0;
        if (t == NA_TOK_NONE) return -1;
        if (t != NA_TOK_STRING) return -1;

        if (na_json_streq(j, "settings")) {
            if (na_json_next(j) == NA_TOK_OBJ_BEGIN) load_settings(sch, j);
            continue;
        }
        if (na_json_streq(j, "times")) {
            if (na_json_next(j) == NA_TOK_OBJ_BEGIN) load_times(sch, j);
            continue;
        }
        if (na_json_streq(j, "exportedAt")) {
            /*
             * 快应用导出文件时写下的「导出这一刻」的真实 epoch 毫秒。
             *
             * 这是最可靠的时间锚点：sentAt 是手机推送课表的时刻，距导出
             * 可能过了很久，那段流逝时间模块无从得知，内部时钟会永久慢那么多。
             * exportedAt 与模块读取之间只差几秒，误差可以忽略。
             * 用最高优先级，覆盖任何 sentAt/savedAt。
             */
            if (na_json_next(j) == NA_TOK_ERROR) return -1;
            if (na_json_is_number(j)) {
                int64_t v = na_json_i64(j, 0);
                if (v > 1000000000000LL) {
                    sch->sent_at_ms = v;
                    sch->has_exported_at = 1;   /* 来自导出文件的真实时刻 */
                }
            }
            if (na_json_skip(j) != 0) return -1;
            continue;
        }
        if (na_json_streq(j, "payload")) {
            /* 导出文件的外层包装：递归进 payload 对象 */
            if (na_json_next(j) == NA_TOK_OBJ_BEGIN) {
                if (load_object_body(sch, j, saw_courses) != 0) return -1;
            }
            continue;
        }
        if (na_json_streq(j, "exportedAt")) {
            /*
             * 快应用导出文件时写下的「导出这一刻」的真实 epoch 毫秒。
             *
             * 这是最可靠的时间锚点：sentAt 是手机推送课表的时刻，距导出
             * 可能过了很久，那段流逝时间模块无从得知，内部时钟会永久慢那么多。
             * exportedAt 与模块读取之间只差几秒，误差可以忽略。
             * 用最高优先级，覆盖任何 sentAt/savedAt。
             */
            if (na_json_next(j) == NA_TOK_ERROR) return -1;
            if (na_json_is_number(j)) {
                int64_t v = na_json_i64(j, 0);
                if (v > 1000000000000LL) sch->sent_at_ms = v;
            }
            if (na_json_skip(j) != 0) return -1;
            continue;
        }
        if (na_json_streq(j, "sentAt") || na_json_streq(j, "savedAt")) {
            /*
             * 记住数据生成时刻。Canopus 没有真实时钟（realtime_ms 实际返回
             * 开机单调毫秒），所以模块靠
             *     now = sent_at_ms + (单调时钟增量)
             * 推算「现在几点」。
             * 只接受看起来像 epoch 毫秒的值（2001 年之后），防止某些实现
             * 写成小整数把时间整体带偏；sentAt 优先，savedAt 只在它是第一个
             * 出现的时间戳时才被采用。
             */
            int is_sent = (j->scratch[0] == 's' && j->scratch[1] == 'e');
            if (na_json_next(j) == NA_TOK_ERROR) return -1;
            if (na_json_is_number(j)) {
                /*
                 * 必须用 64 位解析：epoch 毫秒约 1.7e12，远超 int32 上限
                 * （2.1e9）。早期用 na_json_int 会静默溢出，得到一个乱值，
                 * 再被当成时间基准，导致「现在」算成 1970 年附近（显示成 1 月）。
                 */
                int64_t v = na_json_i64(j, 0);
                /* 只接受看起来像 epoch 毫秒的值（2001-09 之后） */
                if (v > 1000000000000LL && (is_sent || sch->sent_at_ms == 0)) {
                    sch->sent_at_ms = v;
                }
            }
            if (na_json_skip(j) != 0) return -1;
            continue;
        }
        if (na_json_streq(j, "courses")) {
            if (na_json_next(j) == NA_TOK_ARR_BEGIN) {
                int first = 1;
                while (na_json_array_step(j, &first) == 1) {
                    load_course(sch, j, -1);
                }
                *saw_courses = 1;
            }
            continue;
        }
        if (na_json_streq(j, "week")) {
            /*
             * 按周缓存（快应用的 weeks 模式）：week 是 { "0": [...], ... }。
             * 顶层 week 只在没有顶层 courses 时才当成课程来源。
             */
            if (na_json_next(j) == NA_TOK_OBJ_BEGIN) {
                load_week(sch, j);
                *saw_courses = 1;
            }
            continue;
        }
        if (na_json_streq(j, "holidays")) {
            if (na_json_next(j) == NA_TOK_ARR_BEGIN) {
                int first = 1;
                while (na_json_array_step(j, &first) == 1) {
                    load_holiday(sch, j);
                }
            }
            continue;
        }
        if (na_json_next(j) == NA_TOK_ERROR) return -1;
        if (na_json_skip(j) != 0) return -1;
    }
}

int na_schedule_load(struct na_schedule *sch, const char *json, uint32_t len)
{
    struct na_json j;
    int saw_courses = 0;

    if (sch == 0 || json == 0 || len == 0u) return -1;
    na_schedule_clear(sch);

    na_json_init(&j, json, len);
    if (na_json_next(&j) != NA_TOK_OBJ_BEGIN) return -1;
    if (load_object_body(sch, &j, &saw_courses) != 0) return -1;

    sch->valid = saw_courses && sch->course_count > 0;
    return sch->valid ? 0 : -1;
}

/* ---------- 周次推算 ---------- */

static int32_t calendar_week_of(const struct na_schedule *sch, int32_t date_days)
{
    int32_t first_monday, diff;
    if (sch->semester_start_days == 0) return 0;
    first_monday = monday_of(sch->semester_start_days);
    diff = date_days - first_monday;
    if (diff < 0) return 0;
    return diff / 7 + 1;
}

int32_t na_schedule_week_of(const struct na_schedule *sch, int32_t date_days)
{
    /*
     * 只按学期起始日推算，不用 current_week 校准：
     *   - 主路径用绝对日期，本身不随时间漂移；
     *   - 校准原本为「调休合并周」补偿，而调休已由 holidays[].followDate
     *     在 na_schedule_effective_weekday() 里按绝对日期换课处理；
     *   - 校准需要把 epoch 毫秒换算成日序，会引入 64 位除法
     *     （__aeabi_uldivmod），而目标是零导入。
     *
     * 代价：若手机端因调休把 current_week 整体偏移了，本模块不跟随。
     */
    return calendar_week_of(sch, date_days);
}

int na_schedule_effective_weekday(const struct na_schedule *sch, int32_t date_days,
                                  uint8_t real_weekday)
{
    char key[11];
    int i;

    if (sch->holiday_count > 0) {
        days_to_key(date_days, key);
        for (i = 0; i < sch->holiday_count; i++) {
            const struct na_holiday *h = &sch->holidays[i];
            if (str_cmp(key, h->start) < 0 || str_cmp(key, h->end) > 0) continue;
            if (h->type == 0) return -1;                   /* 假期 */
            if (h->follow_day >= 0) return h->follow_day;  /* 调休 */
        }
    }
    return (int)real_weekday;
}

int na_course_active_in_week(const struct na_course *c, int32_t week)
{
    if (week <= 0) return 0;
    if (c->week_count > 0) {
        uint8_t i;
        for (i = 0; i < c->week_count; i++) {
            if ((int32_t)c->weeks[i] == week) return 1;
        }
        return 0;
    }
    /* 按周缓存里的课程不带周次字段，语义是「每周都上」 */
    if (c->every_week) return 1;
    /* 与手机端一致：endWeek=0（未解析出周次）在手机端任何一周都不显示 */
    if (week < (int32_t)c->start_week || week > (int32_t)c->end_week) return 0;
    if (c->week_type == 1) return (week % 2) == 1;
    if (c->week_type == 2) return (week % 2) == 0;
    return 1;
}

int na_schedule_courses_on(const struct na_schedule *sch, int32_t date_days,
                           uint8_t real_weekday, int32_t week,
                           const struct na_course *out[], int cap)
{
    int weekday, i, n = 0;

    weekday = na_schedule_effective_weekday(sch, date_days, real_weekday);
    if (weekday < 0) return 0;  /* 假期 */

    for (i = 0; i < sch->course_count; i++) {
        const struct na_course *c = &sch->courses[i];
        int pos;

        if ((int)c->day != weekday) continue;
        if (!na_course_active_in_week(c, week)) continue;
        if (c->start_min < 0) continue;
        if (n >= cap) break;

        /* 插入排序：把 c 放到第一个开始时间比它晚的位置 */
        pos = n;
        while (pos > 0 && out[pos - 1]->start_min > c->start_min) pos--;
        {
            int k;
            for (k = n; k > pos; k--) out[k] = out[k - 1];
        }
        out[pos] = c;
        n++;
    }
    return n;
}
