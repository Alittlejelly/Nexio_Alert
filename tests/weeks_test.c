/*
 * weeks 模式自测：快应用 MI Band 版的缓存是 { mode:"weeks", week:{0..6:[课程]} }，
 * 课程直接带 startTime/endTime，不带 dayOfWeek。验证解析器能认这种形状。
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

/* 贴近真机：860 字左右的 weeks 缓存，学期 2026-09-07 开学，当前第 14 周 */
static const char *kWeeks =
"{"
"  \"protocol\":\"nexio.schedule\",\"version\":0,\"action\":\"replace\","
"  \"savedAt\":1796534880000,\"sentAt\":1796534880000,"
"  \"mode\":\"weeks\","
"  \"week\":{"
"    \"1\":["
"      {\"id\":\"1-0800-0\",\"name\":\"高等数学\",\"startTime\":\"08:00\",\"endTime\":\"09:40\","
"       \"periods\":\"1-2节\",\"location\":\"A101\",\"teacher\":\"张老师\",\"section\":\"morning\"},"
"      {\"id\":\"1-1400-1\",\"name\":\"大学英语\",\"startTime\":\"14:00\",\"endTime\":\"15:40\","
"       \"periods\":\"5-6节\",\"location\":\"B202\",\"section\":\"afternoon\"}"
"    ],"
"    \"3\":["
"      {\"id\":\"3-1630-0\",\"name\":\"体育\",\"startTime\":\"16:30\",\"endTime\":\"17:15\","
"       \"location\":\"操场\",\"section\":\"afternoon\"}"
"    ]"
"  },"
"  \"settings\":{"
"    \"class_start_time\":\"2026-09-07\","
"    \"teachingWeek\":14,"
"    \"total_weeks\":20,"
"    \"morning_sections\":4,\"afternoon_sections\":4,\"evening_sections\":2"
"  },"
"  \"times\":{"
"    \"morning\":{\"1\":\"08:00-08:45\",\"2\":\"08:55-09:40\"},"
"    \"afternoon\":{\"1\":\"14:00-14:45\",\"2\":\"14:55-15:40\"}"
"  }"
"}";

int main(void)
{
    static struct na_schedule sch;
    const struct na_course *list[8];
    int n;

    /* 2026-12-07 是周一，日序 20794 */
    int32_t monday = 20794;
    /* 2026-12-09 是周三，日序 20796 */
    int32_t wed = 20796;

    check(na_schedule_load(&sch, kWeeks, (uint32_t)strlen(kWeeks)) == 0, "load weeks ok");
    printf("  [dbg] courses=%d valid=%d sentAt=%d\n",
           sch.course_count, sch.valid, (int)sch.sent_at_ms);
    check(sch.valid == 1, "valid");
    check(sch.course_count == 3, "3 courses from week map");
    check(sch.sent_at_ms > 1000000000, "sentAt captured");

    /* 周次：2026-09-07 起第 1 周，2026-12-07 应是第 14 周 */
    check(na_schedule_week_of(&sch, monday) == 14, "2026-12-07 is week 14");

    /* 周一：高数 + 英语，按时间升序 */
    n = na_schedule_courses_on(&sch, monday, 1, 14, list, 8);
    check(n == 2, "monday has 2 courses");
    if (n == 2) {
        check(strcmp(list[0]->name, "高等数学") == 0, "first is 高等数学");
        check(list[0]->start_min == 8 * 60, "高等数学 starts 08:00");
        check(strcmp(list[0]->start_hm, "08:00") == 0, "高等数学 hm");
        check(strcmp(list[1]->name, "大学英语") == 0, "second is 大学英语");
        check(list[1]->start_min == 14 * 60, "大学英语 starts 14:00");
        check(strcmp(list[1]->location, "B202") == 0, "location parsed");
    }

    /* 周三：体育 */
    n = na_schedule_courses_on(&sch, wed, 3, 14, list, 8);
    check(n == 1, "wednesday has 1 course");
    if (n == 1) {
        check(strcmp(list[0]->name, "体育") == 0, "wed is 体育");
        check(list[0]->start_min == 16 * 60 + 30, "体育 starts 16:30");
    }

    /* 周次过滤：weeks 模式的课没有 weekType/startWeek，应当每周都上 */
    check(na_schedule_courses_on(&sch, monday + 7, 1, 15, list, 8) == 2,
          "monday week15 still has 2 courses");

    printf("\n%s\n", g_fail == 0 ? "ALL PASS" : "SOME FAILED");
    return g_fail == 0 ? 0 : 1;
}
