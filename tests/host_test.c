/*
 * 宿主机自测：用一份贴近真实下发的 v4 整表验证解析与周次推算。
 * 不属于模块构建（Canopus.toml 的 sources 不含它）。
 */
#include "../src/na_schedule.h"

#include <stdio.h>
#include <string.h>

static int g_fail;

static void check(int cond, const char *what)
{
    if (!cond) {
        printf("FAIL: %s\n", what);
        g_fail++;
    } else {
        printf("ok  : %s\n", what);
    }
    fflush(stdout);
}

/* 2026-09-07 是周一 */
static const char *kJson =
"{"
"  \"protocol\":\"nexio.schedule\","
"  \"version\":0,"
"  \"action\":\"replace\","
"  \"sentAt\":1790000000000,"
"  \"settings\":{"
"     \"class_start_time\":\"2026/09/07\","
"     \"current_week\":3,"
"     \"total_weeks\":20,"
"     \"morning_sections\":4,"
"     \"afternoon_sections\":4,"
"     \"evening_sections\":2,"
"     \"pre_class_reminder_minutes\":20"
"  },"
"  \"times\":{"
"     \"morning\":{\"1\":\"08:00-08:45\",\"2\":\"08:55-09:40\",\"3\":\"10:00-10:45\",\"4\":\"10:55-11:40\"},"
"     \"afternoon\":{\"1\":\"14:00-14:45\",\"2\":\"14:55-15:40\"},"
"     \"evening\":{\"1\":\"19:00-19:45\"}"
"  },"
"  \"courses\":["
"     {\"id\":\"a\",\"name\":\"高等数学\",\"dayOfWeek\":1,\"startSection\":1,\"endSection\":2,"
"      \"startWeek\":1,\"endWeek\":16,\"weekType\":0,\"location\":\"A101\",\"teacher\":\"张\"},"
"     {\"id\":\"b\",\"name\":\"大学英语\",\"dayOfWeek\":1,\"startSection\":5,\"endSection\":6,"
"      \"startWeek\":1,\"endWeek\":16,\"weekType\":1,\"location\":\"B202\"},"
"     {\"id\":\"c\",\"name\":\"体育\",\"dayOfWeek\":3,\"startSection\":9,\"endSection\":9,"
"      \"startWeek\":2,\"endWeek\":10,\"weekType\":0,\"isCustomTime\":true,"
"      \"customStartTime\":\"16:30\",\"customEndTime\":\"17:15\"},"
"     {\"id\":\"d\",\"name\":\"选修\",\"dayOfWeek\":5,\"startSection\":1,\"endSection\":1,"
"      \"selectedWeeks\":[2,4,6]}"
"  ],"
"  \"holidays\":["
"     {\"start\":\"2026-10-01\",\"end\":\"2026-10-07\",\"name\":\"国庆\",\"type\":0},"
"     {\"start\":\"2026-09-27\",\"end\":\"2026-09-27\",\"name\":\"调休\",\"type\":1,"
"      \"followDate\":\"2026-09-28\"}"
"  ]"
"}";

int main(void)
{
    static struct na_schedule sch;
    const struct na_course *list[8];
    int n;
    int32_t monday, wed, thu;

    /* 日序由 python 精确核算：2026-09-07=20703(周一) 09-09=20705(周三)
       09-14=20710(周一) 09-27=20723(周日) 10-01=20727(周四) */
    monday = 20703;  /* 2026-09-07，学期第一周周一 */
    wed = 20705;     /* 2026-09-09，周三 */
    thu = 20727;     /* 2026-10-01，国庆假期内 */

    check(na_schedule_load(&sch, kJson, (uint32_t)strlen(kJson)) == 0, "load ok");
    printf("  [dbg] course_count=%d valid=%d lead=%d semester_start=%d\n",
           sch.course_count, sch.valid, (int)sch.pre_class_lead,
           (int)sch.semester_start_days);
    fflush(stdout);
    check(sch.valid == 1, "valid flag");
    check(sch.course_count == 4, "4 courses");
    check(sch.pre_class_lead == 20, "lead from phone = 20");
    check(sch.morning_sections == 4, "morning sections = 4");
    check(strcmp(sch.section_hm[1], "08:00") == 0, "section 1 = 08:00");
    check(strcmp(sch.section_hm[5], "14:00") == 0, "section 5 = 14:00 (afternoon 1)");
    check(strcmp(sch.section_hm[9], "19:00") == 0, "section 9 = 19:00 (evening 1)");

    /* 开学第一周周一 = 第 1 周 */
    check(na_schedule_week_of(&sch, monday) == 1, "2026-09-07 is week 1");
    check(na_schedule_week_of(&sch, monday + 7) == 2, "next monday is week 2");
    /* sentAt 校准：current_week=3 与 sentAt 周次一致时 offset 应为 0 或很小 */
    check(na_schedule_week_of(&sch, monday + 14) == 3, "week 3");

    /* 周一第 1 周：高数 + 英语（单周） */
    n = na_schedule_courses_on(&sch, monday, 1, 1, list, 8);
    check(n == 2, "monday week1 has 2 courses");
    check(strcmp(list[0]->name, "高等数学") == 0, "first is 高数");
    check(list[0]->start_min == 8 * 60, "高数 starts 08:00");
    check(strcmp(list[1]->name, "大学英语") == 0, "second is 英语");
    check(list[1]->start_min == 14 * 60, "英语 starts 14:00");

    /* 第 2 周：英语是单周课，应消失 */
    n = na_schedule_courses_on(&sch, monday + 7, 1, 2, list, 8);
    check(n == 1, "monday week2 only 高数");
    check(strcmp(list[0]->name, "高等数学") == 0, "week2 first is 高数");

    /* 周三：体育用自定义时间 16:30 */
    n = na_schedule_courses_on(&sch, wed, 3, 3, list, 8);
    check(n == 1, "wednesday has 体育");
    check(list[0]->start_min == 16 * 60 + 30, "体育 starts 16:30");
    check(strcmp(list[0]->start_hm, "16:30") == 0, "体育 hm text");

    /* 国庆假期期间不上课 */
    n = na_schedule_courses_on(&sch, thu, 4, 5, list, 8);
    check(n == 0, "holiday gap: no courses on 2026-10-01");

    /* 调休 09-27（周日）上 09-28（周一）的课 */
    check(na_schedule_effective_weekday(&sch, 20723, 0) == 1,
          "2026-09-27 调休 follows monday");
    check(na_schedule_effective_weekday(&sch, 20724, 1) == 1,
          "normal monday stays monday");

    printf("\n%s\n", g_fail == 0 ? "ALL PASS" : "SOME FAILED");
    return g_fail == 0 ? 0 : 1;
}
