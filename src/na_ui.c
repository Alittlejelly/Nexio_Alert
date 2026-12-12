/*
 * na_ui.c — 模块界面（跑道屏 212×520），按 Figma 设计稿实现。
 *
 * 设计稿（Nexio课程表 / q8xkBUxvYTPuFrgN6SHgw3）：
 *   112:285  主页「运行中」——绿色状态卡 + 提醒卡 + 日志卡
 *   111:176  主页「错误」  ——红色状态卡 + 同样两张卡
 *
 * 三个页面（单页模式，靠 s_route 切换内容，只依赖 tree_begin/commit）：
 *   0 主页     状态卡（运行中绿 / 错误红 + 时间 + 系统时间校准 + 徽标）
 *              提醒卡（点进设置分钟页）、查看运行日志卡（进日志页）
 *   1 运行日志 只读诊断卡（摘要 / 源 / 时钟 / tick）
 *   2 设置分钟 8 个分钟选项 + 确认
 *
 * 设计稿与固件能力之间的取舍（都在用到的地方标了「设计稿降级」）：
 *
 *   1. 图标：没有 ICON 组件，但**图片可以**——两个徽标位图直接编进 ELF
 *      （src/na_icons.c，LVGL v9 I8），激活时用 FS 服务写到模块私有目录，
 *      再把真实绝对路径交给 IMAGE 节点。拿不到位图时退回「同心圆环」。
 *   2. 点击归属：Band 11 把原生事件只投给手指落到的那个节点，卡片里的 TEXT
 *      会自己吃掉点击（它的 event_id 为 0，事件不会冒泡到父节点）。所以
 *      可点的卡片 = SECTION 画外观 + 透明 ACTION_ROW 盖在上面收事件。
 *
 * 点击语义见文件下半部分「点击判定」：按下 + 抬起才算一次点击。
 *
 * 所有状态由主模块注入（见 na_ui_bind*），本文件只画和转发事件。
 */
#include "na_ui.h"
#include "na_remind.h"
#include "na_schedule.h"

#include "canopus_ui.h"
#include "na_icons.h"
#include "canopus_module_entry.h"

#define NA_UI_MAX_STR 128u

/* ---------------------------------------------------------------- 路由 --- */

/*
 * 三个路由的 page key（也是根 NAVIGATION_PAGE 的 key，区分路由身份）。
 * 注意：page key 必须 >= 1（0 是无效/保留节点 id，navigation_page 会返回
 * ARGUMENT(-1) → 黑屏）。实测踩过：用 0 时 rc=-1 @nav。
 */
/* 界面对外的名字：Canopus 列表里的入口 label + 页面标题都用它 */
#define NA_ENTRY_NAME "Nexio_Alert"

#define NA_ROUTE_MAIN 1u
#define NA_ROUTE_LOG  2u
#define NA_ROUTE_MIN  3u

/* String helper declaration appears later with the drawing helpers. */
static int str_prefix(const char *s, const char *prefix);

/*
 * 跑道屏谱系：Band 10 Pro（336×480）与 Band 11（212×520）是两套完全不同的
 * 版面，所有 DS_* 常量都要按谱系取，不能把一个设备的坐标缩放过去。
 *
 * 按**前缀**匹配 family 而不是写死 `xiaomi-band-10-pro-3.101.043`：
 * 10 Pro 还有 3.101.036 等同族固件，写死精确 id 时它们会掉到 Band 11 版面
 * 上去（卡片 197 宽挤在 336 的屏上，右边一大片空白）。谱系内的差异只有
 * 时钟地址表那类 per-target 数据，版面是共用的。
 */
#define NA_TARGET_PRO_PREFIX "xiaomi-band-10-pro"
#define NA_TARGET_BAND9_PRO_PREFIX "xiaomi-band-9-pro-"

static int is_pro_target(const struct canopus_context_v1 *ctx)
{
    const char *target = ctx != 0 ? ctx->target_id : 0;
    /* Band 10 uses Band 11 layout; Band 9 Pro uses the 10 Pro layout per request. */
    return target != 0 &&
           (str_prefix(target, NA_TARGET_PRO_PREFIX) ||
            str_prefix(target, NA_TARGET_BAND9_PRO_PREFIX));
}

#define DS_CARD_W(ctx) (is_pro_target(ctx) ? DS_PRO_CARD_W : DS_B11_CARD_W)
#define DS_CARD_X(ctx) (is_pro_target(ctx) ? DS_PRO_CARD_X : DS_B11_CARD_X)
#define DS_RADIUS(ctx) (is_pro_target(ctx) ? DS_PRO_RADIUS : DS_B11_RADIUS)

/* 节点 key：同一棵树内唯一即可（page key 之外的都从 10 起） */
#define NK_ROOT      10u
#define NK_STATUS    11u
#define NK_NAME      12u
#define NK_BADGE     13u
#define NK_GLYPH     14u
#define NK_TIME      15u
#define NK_CLOCK     16u
#define NK_REMIND    17u
#define NK_REMIND_TP 18u
#define NK_LOG_CARD  19u
#define NK_LOG_TP    20u
#define NK_REMIND_L1 21u
#define NK_REMIND_L2 22u
#define NK_LOG_LABEL 23u

#define NK_LOG_ROOT  30u
#define NK_LOG_BODY  31u
#define NK_LOG_L1    32u
#define NK_LOG_L2    33u
#define NK_LOG_L3    34u
#define NK_LOG_L4    35u
#define NK_LOG_L5    36u   /* 旧版 6 行布局的 key，留作内容行复用 */
#define NK_LOG_L6    37u
/* 折行布局：每个字段 = 标题一行（NK_LOG_L1..L4）+ 内容（NK_LOG_V1..V4，可折 2 行） */
#define NK_LOG_V1    36u
#define NK_LOG_V2    37u
#define NK_LOG_V3    38u
#define NK_LOG_V4    39u

#define NK_MIN_ROOT  40u
#define NK_MIN_OPT   50u   /* +i：行底色卡片 */
#define NK_MIN_LBL   60u   /* +i：行内文字 */
#define NK_MIN_TAP   70u   /* +i：透明接收层 */

/* 事件 id（on_event 按这个分发） */
#define EV_REMIND 21u      /* 提醒卡 → 设置分钟页 */
#define EV_LOG    30u      /* 日志卡 → 运行日志页 */
#define EV_OPT    60u      /* +i：选中第 i 个分钟值（选中即生效并返回主页） */

/* ------------------------------------------------------- 设计稿尺寸 --- */

/*
 * 两种跑道屏对应两套目标设计：
 *
 * Band 11：212×520，内容原点 68（+4 内边距 → 72），坐标在下面的 DS_B11_*。
 * Band 10 Pro：即时设计 `Pro设计稿1`(3:1) / `Pro设计稿2`(3:20)，336×480 整屏
 *   （含 56px 页头「Nexio_alert / 9:28」）。固件把模块树的根放在
 *   内容区原点 y=56（CANOPUS_UI_HOST 的 HOST_CONTENT_TOP_OFFSET，内容区
 *   336×424），所以设计稿里的绝对 y 必须减去 56 才是树里的坐标 ——
 *   直接把 62/208/284 写进树里会让整页下移 56px，并在底部顶到屏幕边缘。
 *
 * 两个目标共享绘制逻辑，但绝不把一个设备的坐标缩放到另一设备；图片尺寸、
 * 字号和卡片布局分别按各自设计稿设置。
 */
#define DS_ROOT_W_B11 212
#define DS_ROOT_H_B11 320
#define DS_ROOT_W_PRO 336
#define DS_ROOT_H_PRO 424
#define DS_B11_CARD_W 197
#define DS_B11_CARD_X 7
#define DS_B11_RADIUS 22
#define DS_B11_STATUS_Y 25
#define DS_B11_STATUS_H 112
#define DS_B11_REMIND_Y 148
#define DS_B11_REMIND_H 90
#define DS_B11_LOG_Y 249
#define DS_B11_LOG_H 48
#define DS_B11_PAD_X 14
#define DS_B11_NAME_Y 10
#define DS_B11_TIME_Y 56
#define DS_B11_CLOCK_Y 80
#define DS_B11_BADGE_X 110
#define DS_B11_BADGE_Y 7
#define DS_B11_BADGE_D 78
#define DS_B11_BADGE_RING 7
#define DS_B11_SUB_Y 43
#define DS_B11_F_NAME 27
#define DS_B11_F_TIME 23
#define DS_B11_F_CLOCK 17
#define DS_B11_F_CARD 25

/*
 * Pro 的数值全部按即时设计导出图逐像素量的（2 倍导出 → 量到的墨迹框再 ÷2），
 * 列的是「卡片内坐标」= 设计稿坐标 − 卡片原点(4,62)。
 *
 *   状态卡 4,62 328×138 r22；提醒卡 4,208 328×68；日志卡 4,284 328×68
 *   标题「运行中」墨迹 (20,78.5) 90.5×29 → 字号 = 每个汉字 30.2px
 *   时间「14:45」  墨迹 (19,132)  69×20   → 5 个 ASCII → 27.6px
 *   副行「系统时间校准」墨迹 (19,165) 129.6×20.5 → 6 字 → 21.6px
 *   卡片文字「提醒 / 查看运行日志」墨迹 26.5~27.4px/字
 *
 * 注意字号只能用 **字宽** 反推（汉字进 = 1em），不能用墨迹高度：
 * 设计稿的字体汉字墨迹高 ≈ 0.95em，比固件 MiSans 高一大截，按高度定字号
 * 会整体偏大 20%（旧值 40/38/25/34 就是这么来的）。
 *
 * 文字 y 上另外减了 PRO_INK_TRIM：设计稿的坐标是**墨迹框**，而 text 节点的 y
 * 是**文字盒顶**，两者差一个 ascent 上的空白（字体相关，MiSans 约 0.1~0.25em）。
 * 这里取 4px（≈0.15em）折中：真机上文字若明显偏低/偏高，把这几个 *_Y 一起
 * 微调即可，别再动字号。
 */
#define PRO_INK_TRIM 4
#define DS_PRO_CARD_X 4
#define DS_PRO_CARD_W 328
#define DS_PRO_RADIUS 22
#define DS_PRO_STATUS_Y 6            /* 62 - 56 */
#define DS_PRO_STATUS_H 138
#define DS_PRO_REMIND_Y 152          /* 208 - 56 */
#define DS_PRO_REMIND_H 68
#define DS_PRO_LOG_Y 228             /* 284 - 56 */
#define DS_PRO_LOG_H 68
#define DS_PRO_PAD_X 16              /* 设计稿墨迹 x=20 − 卡片 4 − 汉字左侧 bearing */
#define DS_PRO_NAME_Y (16 - PRO_INK_TRIM)
#define DS_PRO_TIME_Y (70 - PRO_INK_TRIM)
#define DS_PRO_CLOCK_Y (103 - PRO_INK_TRIM)
#define DS_PRO_BADGE_X 230
#define DS_PRO_BADGE_Y 8
#define DS_PRO_BADGE_D 80
#define DS_PRO_BADGE_RING 7
#define DS_PRO_F_NAME 30
#define DS_PRO_F_TIME 28
#define DS_PRO_F_CLOCK 22
#define DS_PRO_F_CARD 27
/* 提醒卡在 Pro 设计稿里是**单行**：左边「提醒」、右边「提前N分钟」 */
#define DS_PRO_REMIND_LABEL_X 19     /* 墨迹 23.5 − 卡片 4 − bearing */
#define DS_PRO_REMIND_PAD_R 28       /* 数值右端 = 卡片宽 − 28 */
#define DS_PRO_REMIND_TEXT_Y (20 - PRO_INK_TRIM)  /* 68 高卡片里 27px 单行居中 */
#define DS_PRO_LOG_LABEL_Y (21 - PRO_INK_TRIM)
/* 诊断页的 Pro 版行高/卡高在下面 NA_LOG_*_PRO（那页没有设计稿，按字号反算） */
#define DS_PRO_ROW_X 4
#define DS_PRO_ROW_W 328
#define DS_PRO_ROW_H 68
#define DS_PRO_ROW_GAP 8
#define DS_PRO_ROW_Y0 12
#define DS_PRO_ROW_RADIUS 22

#define DS_B11_ROW_X 7
#define DS_B11_ROW_W 197
#define DS_B11_ROW_H 53
#define DS_B11_ROW_GAP 8
#define DS_B11_ROW_Y0 13
#define DS_B11_ROW_RADIUS 24
#define DS_F_ROW 25

/*
 * 状态徽标位图：序列化在 ELF 里（src/na_icons.c，由 scripts/make_ui_icons.py
 * 从设计稿导出的 PNG 生成），激活时由模块自己写到模块私有目录，再把真实
 * 绝对路径交给 LVGL 的 IMAGE 节点。
 *
 * 为什么不用 Canopus.toml 的 `[resources]`：那条路要安装器把包内资源释放到
 * 模块资源目录，实测不一定发生（1.9.0 日志页显示「图标 无文件（资源缺失）」）。
 * 自己写文件只依赖 FS 服务，一定能成。
 *
 * 尺寸/位置是设计稿原始尺寸（含底部投影），沿用设计稿的内嵌关系：
 * CheckCircle 80×89 落卡片内 (110,7)，SealWarning 85×91 落 (107,7)。
 */
static const char *const kIconName[2] = { "status-ok.bin", "status-err.bin" };
/*
 * Band 10 Pro：设计稿给了独立的两枚徽标（配色不同、尺寸相同），随包发在
 * Canopus.toml 的 [resources].files 里；命中不了时退回上面那两枚内嵌位图
 * （见 icon_path 的说明）。
 */
static const char *const kProIconName[2] = { "pro-ok.bin", "pro-error.bin" };

/* 位图按原尺寸画（NATIVE），落点是设计稿里的卡片内坐标 */
struct na_icon_fit { int16_t w, h, x, y; };
static const struct na_icon_fit kProIconFit[2] = {
    { 80, 89, 230, 8 }, { 85, 91, 231, 8 },
};
static const struct na_icon_fit kB11IconFit[2] = {
    { 80, 89, 110, 7 }, { 85, 91, 107, 7 },
};

/*
 * 徽标用图片还是形状兜底。默认用图片；万一某台设备上 LVGL 读不到这个资源
 * 路径（图标位置一片空白），把这里改成 0 就整体退回圆环兜底，不用改别的代码。
 */
#define NA_UI_BADGE_IMAGE 1

/* 设计稿取色（2026-12-09 改版：状态卡改成纯色，卡里文字全部白色） */
#define NA_C_OK_BG     0x278561u   /* 112:292 纯色 rgb(39,133,97)  */
#define NA_C_ERR_BG    0xC75037u   /* 111:223 纯色 rgb(199,80,55)  */
#define NA_C_TIME      0xFFFFFFu   /* 23px 时间：两种状态都是白字 */
#define NA_C_CLOCK_OK  0xC9E0D7u   /* rgba(255,255,255,.75) 压到绿底上的实色 */
#define NA_C_CLOCK_ERR 0xF1D3CDu   /* 同上，压到红底上 */
/* 下面是「图片资源读不到」时兜底圆环的取色（环色压在白字上要够亮） */
#define NA_C_OK_DISC   0xE9F7EEu
#define NA_C_ERR_DISC  0xFFE0D8u
#define NA_C_CARD      0x222222u
#define NA_C_TEXT      0xFFFFFFu
#define NA_C_DIM       0xAAAAAAu
#define NA_C_SEL       0x3773FFu   /* 设置页选中行：整行蓝底（设计稿 118:494） */

/*
 * 自定义字号开关：设计稿用了 17/23/25/27px，只有 CANOPUS_UI_CAP_FONT
 * 存在时才允许（走固件字体工厂）。若某天固件上该能力缺失或表现异常，
 * 把这里改成 0 —— 字号会就近收敛到 24/28，版面其余部分不变。
 */
#define NA_UI_CUSTOM_FONT 1

static int s_entry_set;

/* 注入的只读状态 */
static const struct na_schedule *s_ui_schedule;
static const char *volatile *s_ui_path;
static int *s_ui_started;
static int (*s_ui_clock_valid)(void);
static uint32_t (*s_ui_clock_addr)(void);
static int32_t (*s_ui_clock_rc)(void);
static int (*s_ui_clock_try)(void);
static int (*s_ui_sum_count)(void);
static int32_t (*s_ui_sum_rc)(void);
static int (*s_ui_sum_lead)(void);
static int32_t (*s_ui_sum_first_min)(void);
static const char *(*s_ui_sum_path)(void);
static uint32_t (*s_ui_diag_tick)(void);
/* 诊断：后台 timer 状态（-1 没试 / 0 失败 / 1 成功）。没绑就不显示这一段。 */
static int (*s_ui_bg_ok)(void);
static uint32_t (*s_ui_diag_post_ok)(void);
static uint32_t (*s_ui_diag_post_fail)(void);
static uint32_t (*s_ui_scan_tried)(void);
static uint32_t (*s_ui_scan_opened)(void);
static uint32_t (*s_ui_probe_app)(void);
static uint32_t (*s_ui_probe_pkg)(void);
static uint32_t (*s_ui_probe_visits)(void);
static uint32_t (*s_ui_probe_dirs)(void);
static uint32_t (*s_ui_probe_dirs2)(void);
static uint32_t (*s_ui_probe_code)(uint32_t);
static int32_t (*s_ui_get_lead)(void);
static void (*s_ui_set_lead)(int32_t);
/* 当前路由（单页模式） */
static uint32_t s_route = NA_ROUTE_MAIN;
/* 1 = 多页入口已登记（跳页走固件页栈，有转场动画）；0 = 退回单页原地重画 */
static uint8_t s_page_mode;
/* 设置分钟页临时选中的分钟（确认前） */
static int32_t s_pick_min = 15;
/* 诊断：最后一个尝试的组件名（渲染失败时定位是哪一步） */
static const char *s_fail_step = "?";
/* 后端能力位（每次 on_open 刷新） */
static uint32_t s_caps;

/* 点击判定状态（见文件下半部分「点击判定」） */
static struct {
    uint32_t key, event_id, time_ms, generation;
    int32_t x, y;
    int32_t path;
    canopus_ui_node_id target;   /* 按下时被位移的那张卡片（0＝没有） */
    uint8_t active;
} s_press;
static uint8_t s_saw_pointer;          /* 收到过 PRESS/RELEASE → 走按下/抬起判定 */
/* 上一次靠按下/抬起处理掉的那一代：同代的 ACTIVATE 不再重复触发 */
static uint32_t s_pointer_generation = UINT32_C(0xFFFFFFFF);
static uint32_t s_last_tap_ms;
/* 点击链路诊断：ACTIVATE 到达次数 / 其中带有效 event_id 的次数 */
static uint32_t s_diag_activate;
static uint32_t s_diag_ev_used;

#define NA_HAS(bit) ((s_caps & (uint32_t)(bit)) != 0u)

void na_ui_bind(const struct na_schedule *sch, const char *volatile *active_path,
                int *started)
{
    s_ui_schedule = sch;
    s_ui_path = active_path;
    s_ui_started = started;
}
void na_ui_bind_clock(int (*v)(void), uint32_t (*a)(void), int32_t (*r)(void))
{
    s_ui_clock_valid = v; s_ui_clock_addr = a; s_ui_clock_rc = r;
}
void na_ui_bind_clock_try(int (*t)(void)) { s_ui_clock_try = t; }
void na_ui_bind_summary(int (*c)(void), int (*l)(void), int32_t (*f)(void))
{
    s_ui_sum_count = c; s_ui_sum_lead = l; s_ui_sum_first_min = f;
}
void na_ui_bind_summary_rc(int32_t (*rc)(void)) { s_ui_sum_rc = rc; }
void na_ui_bind_summary_path(const char *(*p)(void)) { s_ui_sum_path = p; }
void na_ui_bind_bg(int (*bg_ok_fn)(void))
{
    s_ui_bg_ok = bg_ok_fn;
}

void na_ui_bind_diag(uint32_t (*t)(void), uint32_t (*o)(void), uint32_t (*f)(void))
{
    s_ui_diag_tick = t; s_ui_diag_post_ok = o; s_ui_diag_post_fail = f;
}
void na_ui_bind_scan(uint32_t (*tried)(void), uint32_t (*opened)(void))
{
    s_ui_scan_tried = tried; s_ui_scan_opened = opened;
}
void na_ui_bind_probe(uint32_t (*app)(void), uint32_t (*pkg)(void), uint32_t (*visits)(void),
                      uint32_t (*dirs)(void), uint32_t (*dirs2)(void),
                      uint32_t (*code)(uint32_t))
{
    s_ui_probe_app = app; s_ui_probe_pkg = pkg; s_ui_probe_visits = visits;
    s_ui_probe_dirs = dirs; s_ui_probe_dirs2 = dirs2; s_ui_probe_code = code;
}
void na_ui_bind_settings(int32_t (*gl)(void), void (*sl)(int32_t))
{
    s_ui_get_lead = gl; s_ui_set_lead = sl;
}

/* ------------------------------------------------------------ 小工具 --- */

static uint32_t str_len(const char *s)
{
    uint32_t n = 0u;
    while (s[n] != '\0') n++;
    return n;
}

/* s 是否以 prefix 开头（两个指针都非空，调用方保证） */
static int str_prefix(const char *s, const char *prefix)
{
    while (*prefix != '\0') {
        if (*s != *prefix) return 0;
        s++; prefix++;
    }
    return 1;
}

static char *append_str(char *p, const char *s)
{
    while (*s != '\0') *p++ = *s++;
    return p;
}

static char *append_u32(char *p, uint32_t v)
{
    char d[12];
    int n = 0;
    if (v == 0u) { *p++ = '0'; return p; }
    while (v > 0u && n < 12) { d[n++] = (char)('0' + v % 10u); v /= 10u; }
    while (n > 0) *p++ = d[--n];
    return p;
}

static char *append_d2(char *p, uint32_t v)
{
    *p++ = (char)('0' + (v / 10u) % 10u);
    *p++ = (char)('0' + v % 10u);
    return p;
}

/*
 * 文字宽度估算：和后端 host_label_height() 用的是同一套度量
 * （ASCII 半个字号、全角一个字号），所以算出来的居中位置与设计稿一致
 * ——设计稿里「提前15分钟」x=35、「查看运行日志」x=23.5、「提醒」x=73.5
 * 都能用这个式子复现（125/150/50 宽，在 197 宽卡里居中）。
 */
static int32_t text_w(const char *s, uint16_t font)
{
    int32_t w = 0;
    const uint8_t *p = (const uint8_t *)s;
    uint32_t f = (font != 0u) ? (uint32_t)font : 24u;
    while (*p != 0u) {
        if ((*p & 0xc0u) == 0x80u) { p++; continue; }      /* 续字节 */
        if (*p < 0x80u) { w += (int32_t)(f / 2u); p++; }
        else {
            /* 多字节（中文 / ✓ 等符号）按全角算 */
            p += ((*p & 0xe0u) == 0xc0u) ? 2
               : ((*p & 0xf0u) == 0xe0u) ? 3 : 4;
            w += (int32_t)f;
        }
    }
    return w;
}

/* 在 w 宽的框里水平居中：与设计稿的绝对坐标算法一致 */
static int16_t center_x(int16_t box, const char *s, uint16_t font)
{
    int32_t x = ((int32_t)box - text_w(s, font)) / 2;
    return (int16_t)(x > 0 ? x : 0);
}

/* 设计稿字号 → 实际可下发字号（无 CAP_FONT 时收敛到 24/28） */
static uint16_t na_font(uint16_t px)
{
    if (px == 0u || px == 24u || px == 28u) return px;
#if NA_UI_CUSTOM_FONT
    if (NA_HAS(CANOPUS_UI_CAP_FONT)) return px;
#endif
    return (px >= 26u) ? 28u : 24u;
}

/*
 * 状态：运行中 / 错误。
 * 判据：定时器已启动 + 系统时钟有效 + 有课表（摘要或整表）→ 运行中；否则错误。
 */
static int is_running(void)
{
    int started = (s_ui_started != 0 && *s_ui_started);
    int clock_ok = (s_ui_clock_valid != 0 && s_ui_clock_valid());
    int has_data = 0;
    if (s_ui_sum_count != 0 && s_ui_sum_count() >= 0) has_data = 1;
    if (!has_data && s_ui_schedule != 0 && s_ui_schedule->valid) has_data = 1;
    return started && clock_ok && has_data;
}

/* 当前时间 "HH:MM"（无基准时 "无基准"）。 */
static void now_hhmm(char *out, uint32_t cap)
{
    int32_t days;
    int16_t now_min;
    char *p = out;
    if (out == 0 || cap < 8u) return;
    if (na_remind_now(&days, &now_min) != 0) {
        p = append_str(p, "无基准");
        *p = '\0';
        return;
    }
    p = append_d2(p, (uint32_t)(now_min / 60));
    *p++ = ':';
    p = append_d2(p, (uint32_t)(now_min % 60));
    *p = '\0';
}

/* 当前提前量（分钟）：用户覆盖优先，否则课表值，兜底 15。 */
static int32_t current_lead(void)
{
    if (s_ui_get_lead != 0) {
        int32_t v = s_ui_get_lead();
        if (v > 0 && v <= 120) return v;
    }
    if (s_ui_sum_lead != 0) {
        int v = s_ui_sum_lead();
        if (v > 0 && v <= 120) return v;
    }
    if (s_ui_schedule != 0 && s_ui_schedule->pre_class_lead > 0) {
        return s_ui_schedule->pre_class_lead;
    }
    return 15;
}

/* ------------------------------------------------ 样式 / 布局下发 --- */

/*
 * 一个节点的外观：底色 / 前景 / 字号 / 圆角 / 绝对位置。
 * 全部按后端能力下发，缺哪项能力就跳过哪项（**不能**让 SDK 返回
 * UNSUPPORTED —— 那会让整棵树被拒，页面全黑）。
 */
struct na_look {
    uint32_t bg;       /* 0 = 不改底色 */
    uint32_t fg;       /* 0 = 继承 */
    uint16_t font;     /* 0 = 继承 */
    int16_t radius;    /* < 0 = 不改圆角 */
    int16_t x, y;      /* absolute 时生效 */
    uint8_t absolute;
    uint8_t clear_bg;  /* 1 = 底色显式透明（透明接收层） */
    uint8_t variant;   /* 0xFF = 不改，否则 CANOPUS_UI_VARIANT_* */
};

/*
 * 把模块的 RGB 底色/前景折算成 ABI 的语义色。
 *
 * 为什么需要：LVGL v8 后端（Band 9 Pro / Band 10）不声明 CAP_VISUAL，
 * 颜色只能走 STYLE 的 foreground / background 字段，而那套是**枚举角色**
 * 不是 RGB。所以按亮度/色相粗分一下，挑最接近的角色 —— 精确配色本来也
 * 传不进去，能区分「卡片底 / 主文字 / 成功 / 警告 / 危险」就够用了。
 */
static uint16_t na_role_of_bg(uint32_t rgb)
{
    uint32_t r = (rgb >> 16) & 0xFFu;
    uint32_t g = (rgb >> 8) & 0xFFu;
    uint32_t b = rgb & 0xFFu;
    uint32_t lum = (r * 299u + g * 587u + b * 114u) / 1000u;

    /*
     * 先按色相认「有语义的颜色」，否则它们在亮度兜底里都会掉进 SURFACE（白）。
     *
     * 三个要区分的来源：
     *   状态卡 运行中 0x278561 绿 / 错误 0xC75037 红 —— 亮度都在 90 以上，
     *     只按亮度会被一起折成白，状态就看不出来；后端色表的
     *     SUCCESS=0x43D17B、DANGER=0xFF5C5C 正好对应。
     *   设置页选中行 0x3773FF 蓝 —— 蓝通道最大，既不是绿也不是红，
     *     必须单独认出来映射到 ACCENT(0x3498FF)，不然选中行和普通行一个样。
     *
     * 判据都用「主通道是否显著大于其它两个」，避免深灰(0x222222)被误判。
     */
    if (b > r + 24u && b > g + 24u) return CANOPUS_UI_COLOR_ACCENT;    /* 偏蓝 */
    if (g > r + 24u && g > b + 16u) return CANOPUS_UI_COLOR_SUCCESS;   /* 偏绿 */
    if (r > g + 40u && r > b + 24u) return CANOPUS_UI_COLOR_DANGER;    /* 偏红 */

    /*
     * 注意 SURFACE 在这个后端上映射成 0xFFFFFF（白），和页面背景同色 ——
     * 深色卡片底如果折成 SURFACE 就彻底看不见了（白底白字）。
     * 所以深色一律走 SURFACE_ALT（0x222222 深灰），卡片边界才看得出来。
     */
    if (lum < 90u) return CANOPUS_UI_COLOR_SURFACE_ALT;      /* 深色 = 卡片底 */
    return CANOPUS_UI_COLOR_SURFACE;                         /* 浅色 = 高亮面 */
}

static uint16_t na_role_of_fg(uint32_t rgb)
{
    uint32_t r = (rgb >> 16) & 0xFFu;
    uint32_t g = (rgb >> 8) & 0xFFu;
    uint32_t b = rgb & 0xFFu;
    uint32_t lum = (r * 299u + g * 587u + b * 114u) / 1000u;

    /*
     * 先认状态色（和 na_role_of_bg 同样的顺序）。
     *
     * 状态卡的文案是 0xC9E0D7（浅绿）/ 0xF1D3CD（浅红），两者亮度都在 180
     * 以上，只按亮度会被一起判成 TEXT_PRIMARY（白）—— 手环 10 上就看不出
     * 运行中还是错误。这里按色相先分出来，映射到 SUCCESS / WARNING。
     */
    if (g > r + 8u && g > b + 4u) return CANOPUS_UI_COLOR_SUCCESS;   /* 浅绿字 */
    if (r > g + 12u && r > b + 8u) return CANOPUS_UI_COLOR_WARNING;  /* 浅红字 */

    if (lum >= 180u) return CANOPUS_UI_COLOR_TEXT_PRIMARY;   /* 白/浅色文字 */
    if (lum >= 90u) return CANOPUS_UI_COLOR_TEXT_SECONDARY;  /* 灰字 */
    /* 偏红/橙的低亮度色：报错与提醒文案 */
    if (r > b + 20u && r > 80u) return CANOPUS_UI_COLOR_WARNING;
    return CANOPUS_UI_COLOR_TEXT_SECONDARY;
}

static void look_apply(const struct canopus_context_v1 *ctx,
                       struct canopus_ui_tree_v1 *tree,
                       canopus_ui_node_id key, const struct na_look *lk)
{
    struct canopus_ui_style_v1 st = CANOPUS_UI_STYLE_DEFAULT;
    struct canopus_ui_visual_v1 v = CANOPUS_UI_VISUAL_DEFAULT;
    int has_visual = NA_HAS(CANOPUS_UI_CAP_VISUAL);
    /* 没有 VISUAL 时，颜色改走 STYLE 的语义色字段，否则整页只剩默认白字 */
    int style_colors = !has_visual && NA_HAS(CANOPUS_UI_CAP_STYLE);
    int need_style = (lk->radius >= 0) || lk->clear_bg ||
                     (lk->variant != 0xFFu) || style_colors;
    int need_visual = (lk->bg != 0u) || (lk->fg != 0u) || lk->absolute ||
                      (lk->font != 0u && na_font(lk->font) != 0u);

    if (need_style && NA_HAS(CANOPUS_UI_CAP_STYLE)) {
        if (lk->radius >= 0) st.corner_radius = lk->radius;
        if (lk->variant != 0xFFu) st.variant = lk->variant;
        if (lk->clear_bg) st.background = CANOPUS_UI_COLOR_TRANSPARENT;
        if (style_colors) {
            if (lk->clear_bg) {
                /* 透明层：保留上面的 TRANS 角色，别被下面的映射覆盖 */
            } else if (lk->bg != 0u) {
                st.background = na_role_of_bg(lk->bg);
            }
            if (lk->fg != 0u) st.foreground = na_role_of_fg(lk->fg);
        }
        (void)ctx->ui->node_set_style(tree, key, &st);
    }
    if (need_visual && has_visual) {
        if (lk->bg != 0u) {
            v.flags |= CANOPUS_UI_VISUAL_FLAG_BACKGROUND_RGB;
            v.background_rgb = lk->bg;
        }
        if (lk->fg != 0u) {
            v.flags |= CANOPUS_UI_VISUAL_FLAG_FOREGROUND_RGB;
            v.foreground_rgb = lk->fg;
        }
        v.font_px = na_font(lk->font);
        if (lk->absolute) {
            v.flags |= CANOPUS_UI_VISUAL_FLAG_ABSOLUTE;
            v.x = lk->x;
            v.y = lk->y;
        }
        (void)ctx->ui->node_set_visual(tree, key, &v);
    }
}

/* 盒子：宽高 + 内边距（上 / 左右分开）+ 间距 + 交叉轴对齐（-1 = 自动） */
static void box_apply(const struct canopus_context_v1 *ctx,
                      struct canopus_ui_tree_v1 *tree, canopus_ui_node_id key,
                      int16_t w, int16_t h, int16_t pad_top, int16_t pad_side,
                      int16_t gap, uint8_t align)
{
    struct canopus_ui_layout_v1 l = CANOPUS_UI_LAYOUT_DEFAULT;
    if (!NA_HAS(CANOPUS_UI_CAP_LAYOUT)) return;
    l.width = w;
    l.height = h;
    l.padding_top = pad_top;
    l.padding_bottom = 0;
    l.padding_left = pad_side;
    l.padding_right = pad_side;
    l.gap = gap;
    l.align = align;
    (void)ctx->ui->node_set_layout(tree, key, &l);
}

/*
 * 卡片里的一行字：绝对定位到设计稿坐标，宽度给到卡片右边缘
 * （宁可宽一点也不给窄 —— 窄了固件会折行，再被卡片高度裁掉）。
 */
static int32_t put_text_ex(const struct canopus_context_v1 *ctx,
                           struct canopus_ui_tree_v1 *tree, canopus_ui_node_id key,
                           const char *text, uint16_t font, uint32_t fg,
                           int16_t x, int16_t y, int16_t box_w, uint32_t plain);

static int32_t put_text(const struct canopus_context_v1 *ctx,
                        struct canopus_ui_tree_v1 *tree, canopus_ui_node_id key,
                        const char *text, uint16_t font, uint32_t fg,
                        int16_t x, int16_t y, int16_t box_w)
{
    return put_text_ex(ctx, tree, key, text, font, fg, x, y, box_w, 0u);
}

/*
 * plain=1 时在窄槽后端上不画卡片底（行背景透明），只有文字和颜色。
 * 状态卡顶部那三行就是这样：截图上它们是裸文字，没有色块兜着。
 */
static int32_t put_text_ex(const struct canopus_context_v1 *ctx,
                           struct canopus_ui_tree_v1 *tree, canopus_ui_node_id key,
                           const char *text, uint16_t font, uint32_t fg,
                           int16_t x, int16_t y, int16_t box_w, uint32_t plain)
{
    int32_t rc;
    struct na_look lk;

    /*
     * 没有坐标能力的后端（LVGL v8：Band 9 Pro / Band 10）不能只发 TEXT 节点。
     *
     * 原因：那个后端处理 TEXT/SECTION 时只设 CANOPUS_STYLE_TEXT_COLOR，
     * 完全不读 background —— 换句话说 TEXT 节点给不了底色，永远是裸文字。
     * 能画底色的只有行组件（STATUS/ACTION/SWITCH_ROW），它们走
     * target_apply_row_style，背景色、圆角都在那儿。
     *
     * 所以这种后端上把每段文字做成一个 ACTION_ROW：内容放 label，detail 留空。
     * 视觉上就是「一条带圆角底色的文字」，和卡片行一致。
     */
    if (!NA_HAS(CANOPUS_UI_CAP_VISUAL) && NA_HAS(CANOPUS_UI_CAP_EXTENDED_COMPONENTS)) {
        /*
         * plain（无卡片底）时用 SECTION，而不是 ACTION_ROW。
         *
         * 行高差别很大：ACTION_ROW 是整套卡片行，固定 CANOPUS_UI_CARD_HEIGHT
         * = 84px，三行文字之间就会空出将近 90px；SECTION 只是「一行灰标题」，
         * 高度按 lines * LINE_SMALL(24) 算，紧贴文字本身。状态卡那三行要的是
         * 「相隔 15px 左右的纯文字」，所以走 SECTION。
         *
         * 注意后端对 SECTION 只设 CANOPUS_STYLE_TEXT_COLOR，不读 background，
         * 正好不用额外处理透明底。
         */
        if (plain) {
            struct canopus_ui_section_props_v1 sp = {
                sizeof(sp), text, str_len(text) };
            rc = ctx->ui->section(tree, key, &sp);
            if (rc != CANOPUS_UI_OK) return rc;
            lk.bg = 0u; lk.fg = fg; lk.font = 0u; lk.radius = -1;
            lk.x = 0; lk.y = 0; lk.absolute = 0u;
            lk.clear_bg = 0u; lk.variant = 0xFFu;
            look_apply(ctx, tree, key, &lk);
            /* section 是容器节点（push_container=1），必须成对 end，
               否则树不平衡、整页 commit 失败。 */
            return ctx->ui->end(tree);
        }

        {
            struct canopus_ui_action_row_props_v1 ar;
            ar.struct_size = sizeof(ar);
            ar.label = text;
            ar.label_len = str_len(text);
            ar.detail = "";
            ar.detail_len = 0u;
            ar.event_id = 0u;      /* 纯展示，不可点 */
            /* action_row 的 ABI 校验：enabled && event_id==0 会被判 ARGUMENT。
               纯展示行必须给 enabled=0，否则整个页面直接 -1。 */
            ar.enabled = 0u;
            rc = ctx->ui->action_row(tree, key, &ar);
            if (rc != CANOPUS_UI_OK) return rc;
        }

        lk.bg = NA_C_CARD; lk.fg = fg; lk.font = 0u; lk.radius = (int16_t)12;
        lk.x = 0; lk.y = 0; lk.absolute = 0u;
        lk.clear_bg = 0u; lk.variant = CANOPUS_UI_VARIANT_PLAIN;
        look_apply(ctx, tree, key, &lk);
        return CANOPUS_UI_OK;
    }

    {
        struct canopus_ui_text_props_v1 tp = {
            sizeof(tp), text, str_len(text), CANOPUS_UI_TEXT_BODY };
        rc = ctx->ui->text(tree, key, &tp);
    }
    if (rc != CANOPUS_UI_OK) return rc;

    lk.bg = 0u; lk.fg = fg; lk.font = font; lk.radius = -1;
    lk.x = x; lk.y = y; lk.absolute = 1u; lk.clear_bg = 0u; lk.variant = 0xFFu;
    look_apply(ctx, tree, key, &lk);

    if (NA_HAS(CANOPUS_UI_CAP_LAYOUT)) {
        struct canopus_ui_layout_v1 l = CANOPUS_UI_LAYOUT_DEFAULT;
        int32_t w = (int32_t)box_w - (int32_t)x;
        l.width = (int16_t)(w > 0 ? w : box_w);
        l.height = -1;
        (void)ctx->ui->node_set_layout(tree, key, &l);
    }
    return CANOPUS_UI_OK;
}

/* 仿粗体的第二层文字：key = 原 key + 这个偏移（同一棵树里 key 必须唯一） */
#define NK_DUP_OFF   100u

/*
 * 加粗文字。
 *
 * 界面 ABI 里没有字重：`font_px` 只是字号，后端（canopus_ui_font.inc）把字体
 * 写死成 {"MiSans-Medium", px, style 0}，text_style 也只能在 24/28 两个
 * stock 样式里选，挑不出 Bold 字面。
 *
 * 所以用印刷上的老办法「描边加粗」：同一段文字在 x+1 再画一遍。两层叠起来
 * 笔画右边缘多出 1px（27px 字约等于半个字重），视觉上就是 Medium → Semibold，
 * 而且不影响基线、行高和居中计算。
 */
static int32_t put_text_bold_ex(const struct canopus_context_v1 *ctx,
                                struct canopus_ui_tree_v1 *tree, canopus_ui_node_id key,
                                const char *text, uint16_t font, uint32_t fg,
                                int16_t x, int16_t y, int16_t box_w, uint32_t plain);

/* plain=1：窄槽后端上不画卡片底（状态卡顶部那三行就是这样） */
static int32_t put_text_bold_ex(const struct canopus_context_v1 *ctx,
                                struct canopus_ui_tree_v1 *tree, canopus_ui_node_id key,
                                const char *text, uint16_t font, uint32_t fg,
                                int16_t x, int16_t y, int16_t box_w, uint32_t plain)
{
    int32_t rc = put_text_ex(ctx, tree, key, text, font, fg, x, y, box_w, plain);
    if (rc != CANOPUS_UI_OK) return rc;
    /*
     * 第二层（描边）只在能真正画出来的后端上才加。
     *
     * 描边靠的是 CANOPUS_UI_VISUAL_FLAG_ABSOLUTE，把同一段文字挪到 x+1 再画；
     * 后端不声明 CAP_VISUAL 时，这个偏移根本设不进去，第二层会原样叠在第一层
     * 上面 —— 一点加粗效果都没有，却实实在在多占一个 TEXT 节点。
     *
     * 而 LVGL v8 后端（Band 9 Pro / Band 10）的标签槽只有
     * CANOPUS_TARGET_UI_MAX_LABELS = 6 个，主页 9 个 TEXT 节点一超就整页
     * commit 失败（表现为 rc=-5 BACKEND）。所以这里必须按能力位收手。
     */
    if (!NA_HAS(CANOPUS_UI_CAP_VISUAL) || !NA_HAS(CANOPUS_UI_CAP_LAYOUT)) {
        return CANOPUS_UI_OK;
    }
    return put_text_ex(ctx, tree, key + NK_DUP_OFF, text, font, fg,
                       (int16_t)(x + 1), y, box_w, plain);
}

/* 圆角纯色卡片（无事件）。返回 rc，调用方负责 end()。 */
static int32_t card_begin(const struct canopus_context_v1 *ctx,
                          struct canopus_ui_tree_v1 *tree, canopus_ui_node_id key,
                          int16_t y, int16_t h, uint32_t bg)
{
    struct canopus_ui_section_props_v1 sp = { sizeof(sp), "", 0u };
    struct na_look lk;
    int32_t rc = ctx->ui->section(tree, key, &sp);
    if (rc != CANOPUS_UI_OK) return rc;

    lk.bg = bg; lk.fg = 0u; lk.font = 0u; lk.radius = (int16_t)DS_RADIUS(ctx);
    lk.x = (int16_t)DS_CARD_X(ctx); lk.y = y; lk.absolute = 1u;
    lk.clear_bg = 0u; lk.variant = CANOPUS_UI_VARIANT_PLAIN;
    look_apply(ctx, tree, key, &lk);
    box_apply(ctx, tree, key, (int16_t)DS_CARD_W(ctx), h, 0, 0, 0, CANOPUS_UI_ALIGN_START);
    return CANOPUS_UI_OK;
}

/* ---------- 状态徽标：包内图片资源，读不到则退回字形 ---------- */

/*
 * 位图不用 Supervisor 的「包内资源」通道（ctx->fs 读单段文件名会被重定向到
 * 模块资源目录，而那条重定向只对 ctx->fs 生效，固件里直接 open 的 LVGL 读不到），
 * 也不依赖安装器释放 [resources]；而是把自己编进 ELF 的位图在激活时写到模块
 * 私有目录，再把这个真实绝对路径交给 IMAGE 节点。写完用 stat 复核字节数。
 */
#define NA_ICON_CHUNK  256u

/* 每份位图的状态；失败时记下是在哪一步（诊断页/通知会打出来） */
enum {
    ICON_UNPROBED = 0,
    ICON_OK = 1,
    ICON_NOFS = 2,     /* 没有 FS 服务 */
    ICON_PATH = 3,     /* 数据目录/路径拼不出来 */
    ICON_OPEN = 4,     /* 打开写失败（两种写法都试过，私有目录是存在的） */
    ICON_WRITE = 5,    /* 写入失败 */
    ICON_STAT = 6,     /* 写完复查字节数对不上 */
    ICON_NODIR = 7     /* 都失败，而且私有目录仍然不存在（建目录没成功） */
};

static char s_icon_path[2][CANOPUS_FS_PATH_MAX];
static uint8_t s_icon_state[2];   /* 0 未探测 / 1 可用 / 2 不可用 */
static uint8_t s_icon_buf[NA_ICON_CHUNK];
/* 上一次画徽标用的是图片还是字形（诊断页显示用） */
static uint8_t s_badge_used_image;
/* 上一次 IMAGE 节点创建时后端返回的码：0=成功，100=资源没就绪 */
static int32_t s_badge_rc = 100;
/* 日志页实际渲染的行数：窄槽后端只画 3 行（见 render_log 的说明） */
static uint8_t s_log_rows = 4u;

/* 拼 "<dir>/<name>"，成功返回 1 */
static int path_join(char *out, uint32_t cap, const char *dir, const char *name)
{
    uint32_t n = str_len(dir);
    const char *q;

    if (n == 0u || n + 1u + str_len(name) + 1u > cap) return 0;
    for (q = dir; *q != '\0'; q++) out[q - dir] = *q;
    if (out[n - 1u] != '/') out[n++] = '/';
    for (q = name; *q != '\0'; q++) out[n++] = *q;
    out[n] = '\0';
    return 1;
}

/* 把 ELF 里的位图写成 <data_root>/<name>（真实文件，LVGL 才读得到）。
 * 位图在 ELF 里是按 NA_ICON_KEY 异或过的，这里边还原边写。
 * 返回 ICON_OK 或具体失败步骤。 */
static int32_t icon_write(const struct canopus_context_v1 *ctx, const char *path,
                          const struct na_icon_blob *blob)
{
    int32_t fd = ctx->fs->open(ctx, path, CANOPUS_FS_WRITE);
    uint32_t done = 0u;

    if (fd < 0) return ICON_OPEN;
    while (done < blob->size) {
        uint32_t chunk = blob->size - done;
        uint32_t i;
        int32_t n;
        if (chunk > NA_ICON_CHUNK) chunk = NA_ICON_CHUNK;
        for (i = 0u; i < chunk; i++) s_icon_buf[i] = blob->data[done + i] ^ NA_ICON_KEY;
        n = ctx->fs->write(ctx, fd, s_icon_buf, chunk);
        if (n <= 0) { (void)ctx->fs->close(ctx, fd); return ICON_WRITE; }
        done += (uint32_t)n;
    }
    (void)ctx->fs->close(ctx, fd);
    return ICON_OK;
}

/*
 * Pro：把包内资源里那份 pro-*.bin **真的拷一份**到模块私有目录。
 *
 * 为什么必须拷：ctx->fs 读单段文件名时会被重定向到包内资源
 * （svc_fs_bundled_path），所以 stat 绝对路径能"看见"它；但交给 LVGL 的是
 * 绝对路径，LVGL 自己 open 时不经过那条重定向 —— 私有目录里没有实体文件，
 * 位图就是空的（真机现象：状态卡右侧整块空白，日志却显示「图片 rc=0」）。
 *
 * 手法：同一个文件名开两次——READ 走重定向拿到包内那份，WRITE 落到私有目录。
 * 写用相对名，Supervisor 会顺手把私有目录建出来。
 */
static int32_t pro_icon_copy(const struct canopus_context_v1 *ctx, const char *name,
                             uint32_t bytes)
{
    int32_t in, out;
    uint32_t done = 0u;

    if (ctx->fs->read == 0 || ctx->fs->write == 0) return ICON_NOFS;
    in = ctx->fs->open(ctx, name, CANOPUS_FS_READ);      /* 包内资源 */
    if (in < 0) return ICON_OPEN;
    out = ctx->fs->open(ctx, name, CANOPUS_FS_WRITE);    /* 私有目录 */
    if (out < 0) {
        (void)ctx->fs->close(ctx, in);
        return ICON_OPEN;
    }
    while (done < bytes) {
        uint32_t want = bytes - done;
        int32_t n;
        if (want > NA_ICON_CHUNK) want = NA_ICON_CHUNK;
        n = ctx->fs->read(ctx, in, s_icon_buf, want);
        if (n <= 0) break;
        if (ctx->fs->write(ctx, out, s_icon_buf, (uint32_t)n) != n) { done = 0u; break; }
        done += (uint32_t)n;
    }
    (void)ctx->fs->close(ctx, in);
    (void)ctx->fs->close(ctx, out);
    return (done == bytes) ? ICON_OK : ICON_WRITE;
}

/* 确认 path 是一个大小正好的真实文件 */
static int icon_ready_file(const struct canopus_context_v1 *ctx, const char *path,
                           uint32_t bytes)
{
    struct canopus_fs_stat st;
    if (ctx->fs->stat(ctx, path, &st) != 0) return 0;
    return !st.is_dir && st.size == bytes;
}

/*
 * 把位图落到模块私有目录并返回可交给 LVGL 的路径。
 *
 * 写的时候**先用相对文件名**（"status-ok.bin"），再退回绝对路径。
 *
 * 原因在 Supervisor 的 svc_fs_resolve()：只有**相对名**才会把私有目录
 * （/data/canopus/m.<id>）填进 svc_fs_path.ensure，而 svc_fs_open_flags()
 * 只在 ensure 非空时才 dir_mkdir()。绝对路径的 ensure 是空串 —— 也就是说
 * 「绝对路径写入顺手建目录」这件事根本不会发生，模块从来没写过文件、目录
 * 还不存在时，直接 file_open() 就是 NOTFOUND（1.9.3 实测 rc=100 / state=4）。
 *
 * 相对名写入由 Supervisor 负责建目录，随后交给 LVGL 的仍是绝对路径：
 * 那条「单段文件名重定向到包内资源」的规则只作用于 ctx->fs 的**读**，
 * LVGL 自己 open 真实路径不受影响。
 */
static int icon_path(const struct canopus_context_v1 *ctx, int err_state)
{
    int is_pro = is_pro_target(ctx);
    const struct na_icon_blob *blob = &na_icon_blobs[err_state ? 1 : 0];
    const char *image_name = is_pro ? kProIconName[err_state ? 1 : 0]
                                    : kIconName[err_state ? 1 : 0];
    int slot = err_state ? 1 : 0;
    const char *name = image_name;
    char root[CANOPUS_FS_PATH_MAX];
    char dst[CANOPUS_FS_PATH_MAX];
    const char *tries[2];
    int32_t first = ICON_OK;
    int i;
    const char *q;

    if (s_icon_state[slot] != ICON_UNPROBED) return s_icon_state[slot] == ICON_OK;

    if (ctx == 0 || ctx->fs == 0 || ctx->fs->stat == 0 ||
        ctx->fs->get_data_path == 0 ||
        ctx->fs->open == 0 || ctx->fs->close == 0) {
        s_icon_state[slot] = ICON_NOFS;
        return 0;
    }
    if (canopus_fs_data_path(ctx, root, sizeof(root)) == 0 ||
        !path_join(dst, sizeof(dst), root, name)) {
        s_icon_state[slot] = ICON_PATH;
        return 0;
    }

    /*
     * Band 10 Pro：设计稿给了**独立的两枚徽标**（pro-ok/pro-error，尺寸与
     * Band 11 相同但配色不同），随包发在 [resources.common] 里，安装器会把它
     * 释放到模块资源目录；ctx->fs 读单段文件名会被带过去，所以 stat 绝对路径
     * 就能命中。命中就直接交给 LVGL（是位图原样，不用再拷一份）。
     *
     * 命中不了（安装器没释放资源，Band 11 的 1.9.0 就踩过）不能就停在这——
     * 继续走下面「把内嵌位图写到私有目录」那条路，用 ELF 里那份（Band 11 配色
     * 的同一尺寸素材）顶上。宁可颜色略有差异，也不要让状态卡上只剩一个圆环。
     */
    if (is_pro) {
        struct canopus_fs_stat st;
        uint32_t want = (uint32_t)(12u + (uint32_t)blob->w * (uint32_t)blob->h * 4u);
        /*
         * 包内资源能 stat 到（读重定向），但那不代表私有目录里有文件。
         * 先真的拷一份出来，再把私有目录的绝对路径交给 LVGL。
         */
        if (ctx->fs->stat(ctx, dst, &st) == 0 && !st.is_dir && st.size == want &&
            pro_icon_copy(ctx, name, want) == ICON_OK) {
            goto path_ok;
        }
        /* 拷贝失败：退回下面「把内嵌位图写到私有目录」那条路（换配色也得有图标） */
        if (ctx->fs->write == 0) {
            s_icon_state[slot] = ICON_STAT;
            return 0;
        }
    }

    /* 上一轮已经写好了（模块重启后常见），直接复用 */
    if (icon_ready_file(ctx, dst, blob->size)) goto path_ok;

    tries[0] = name;   /* 相对名：Supervisor 会顺带建私有目录 */
    tries[1] = dst;    /* 绝对路径：目录已存在时的补充尝试 */
    for (i = 0; i < 2; i++) {
        int32_t wrc = icon_write(ctx, tries[i], blob);
        if (wrc == ICON_OK && icon_ready_file(ctx, dst, blob->size)) goto path_ok;
        if (wrc == ICON_OK) wrc = ICON_STAT;   /* 写回来了但尺寸不对 */
        if (first == ICON_OK) first = wrc;
    }

    /* 记下「目录到底存不存在」—— 这决定了下一次该往哪儿查 */
    {
        struct canopus_fs_stat st;
        if (ctx->fs->stat(ctx, root, &st) != 0 || !st.is_dir) {
            s_icon_state[slot] = ICON_NODIR;
            return 0;
        }
    }
    s_icon_state[slot] = (uint8_t)first;
    return 0;

path_ok:
    for (q = dst; *q != '\0'; q++) s_icon_path[slot][q - dst] = *q;
    s_icon_path[slot][q - dst] = '\0';
    s_icon_state[slot] = ICON_OK;
    return 1;
}
/* 激活时预先物化两份图标：界面打开时就不必再做文件 I/O（避免拖慢首帧）。 */
void na_ui_prepare_assets(const struct canopus_context_v1 *ctx)
{
    s_icon_state[0] = 0u;
    s_icon_state[1] = 0u;
    (void)icon_path(ctx, 0);
    (void)icon_path(ctx, 1);
}

/*
 * 画徽标（状态卡右上角）。只有一条路：位图 + IMAGE 节点。
 *
 * 后端不支持 IMAGE（LVGL v8 的 Band 9 Pro / Band 10）或拿不到位图时，
 * 这个函数什么都不建，徽标位留白 —— 没有圆环之类的替代图形。
 * 注意：IMAGE 按位图原尺寸画（NATIVE），不依赖固件的图片缩放能力。
 */
static int32_t render_badge(const struct canopus_context_v1 *ctx,
                            struct canopus_ui_tree_v1 *tree,
                            int err_state, uint32_t disc_bg, uint32_t card_bg)
{
    int32_t rc;
    (void)disc_bg;          /* 圆环兜底已移除，这两个颜色不再用 */
    (void)card_bg;

#if !NA_UI_BADGE_IMAGE
    (void)ctx; (void)tree; (void)err_state;
#endif
    s_badge_rc = 100;        /* 100 = 这次没走到 IMAGE 节点 */

    /*
     * 徽标只能靠位图画（IMAGE 节点）。后端不支持就不画。
     *
     * 原先还有一条「同心圆环」兜底（外圈 disc_bg + 内圈卡片底色）。看着像
     * 状态指示灯，但本质是「缺素材」的遮羞布 —— 用户要的是有图标就画、
     * 没有就干脆留白，不要一个说不清是什么的圆。
     *
     * 必须先用能力位挡住：LVGL v8 后端（Band 9 Pro / Band 10）不声明
     * CAP_IMAGE，component() 直接 -8；它同时不声明 CAP_LAYOUT，
     * box_apply() 整个跳过导致宽高停在 0，apply 阶段 layout->width <= 0
     * 返回 -1，被 tree_commit 包装成 -5 BACKEND —— 整页跟着一起失败。
     */
    if (!NA_UI_BADGE_IMAGE || !NA_HAS(CANOPUS_UI_CAP_IMAGE)) {
        s_badge_rc = 100;
        return CANOPUS_UI_OK;       /* 不建任何节点，徽标位留白 */
    }

    if (icon_path(ctx, err_state)) {
        const char *path = s_icon_path[err_state ? 1 : 0];
        struct canopus_ui_component_props_v1 cp;
        struct na_look lk;

        cp.struct_size = sizeof(cp);
        cp.primary = path;
        cp.primary_len = str_len(path);
        cp.secondary = "";
        cp.secondary_len = 0u;
        cp.event_id = 0u;
        cp.flags = CANOPUS_UI_NODE_FLAG_VISIBLE;
        cp.value = 0; cp.minimum = 0; cp.maximum = 0; cp.step = 0;
        cp.resource_id = 1u;

        s_fail_step = "badge_img";
        rc = ctx->ui->component(tree, NK_BADGE, CANOPUS_UI_NODE_IMAGE, &cp);
        s_badge_rc = rc;                 /* 诊断页会把这个码打出来 */
        if (rc == CANOPUS_UI_OK) {
            const struct na_icon_fit *fit = is_pro_target(ctx)
                ? &kProIconFit[err_state ? 1 : 0]
                : &kB11IconFit[err_state ? 1 : 0];
            int16_t w = fit->w, h = fit->h, x = fit->x, y = fit->y;
            /* 位图按原尺寸画（NATIVE），不依赖固件的图片缩放能力 */
            lk.bg = 0u; lk.fg = 0u; lk.font = 0u; lk.radius = -1;
            lk.x = x; lk.y = y; lk.absolute = 1u;
            lk.clear_bg = 0u; lk.variant = 0xFFu;
            look_apply(ctx, tree, NK_BADGE, &lk);
            box_apply(ctx, tree, NK_BADGE, w, h,
                      0, 0, 0, CANOPUS_UI_ALIGN_START);
            s_badge_used_image = 1u;
            return CANOPUS_UI_OK;      /* IMAGE 不是容器，不用 end() */
        }
    }

    /*
     * 到这儿说明：后端声称支持 IMAGE，但节点没建成或没有可用位图。
     * 同样留白 —— 不再画圆环。返回 OK 而不是 rc，是因为 component 失败时
     * 不会有节点被追加，页面其余部分完全正常，没必要把整页判成失败。
     */
    return CANOPUS_UI_OK;
}

/*
 * 整卡可点的一行（只有文案，没有独立接收层）。
 *
 * 为什么需要：Band 11 上「卡片 + 文字 + 透明接收层」三段式是必须的 ——
 * 那里的原生事件只投给手指落到的节点，卡片里的 TEXT 会吃掉点击且不冒泡。
 * 但 LVGL v8 后端（Band 9 Pro / Band 10）没有绝对定位，三段会按流式排成
 * 三个独立条目：文字一行、可点的空行一行 —— 于是「点文案没反应、要点下面的
 * 空白处」。
 *
 * 这个后端自带的行组件本身就是「整行可点 + 行内文字」，把文案直接塞进
 * label/detail 即可，点哪都在行里。
 */
static int32_t tap_row_text(const struct canopus_context_v1 *ctx,
                            struct canopus_ui_tree_v1 *tree,
                            canopus_ui_node_id key,
                            const char *label, const char *detail,
                            uint32_t event_id, uint32_t bg)
{
    struct canopus_ui_action_row_props_v1 ar;
    struct na_look lk;
    int32_t rc;

    ar.struct_size = sizeof(ar);
    ar.label = label;
    ar.label_len = str_len(label);
    ar.detail = detail ? detail : "";
    ar.detail_len = str_len(ar.detail);
    ar.event_id = event_id;
    ar.enabled = 1u;
    rc = ctx->ui->action_row(tree, key, &ar);
    if (rc != CANOPUS_UI_OK) return rc;

    lk.bg = bg; lk.fg = 0u; lk.font = 0u; lk.radius = (int16_t)12;
    lk.x = 0; lk.y = 0; lk.absolute = 0u;
    lk.clear_bg = 0u; lk.variant = CANOPUS_UI_VARIANT_PLAIN;
    look_apply(ctx, tree, key, &lk);
    return CANOPUS_UI_OK;
}

/*
 * 透明接收层：盖在卡片上面收点击（可指定任意矩形）。
 * Band 11 把原生事件只投给手指落到的节点，卡片里的 TEXT 会吃掉点击且
 * event_id=0 不会冒泡，所以点击目标必须是独立的一层。
 */
static int32_t tap_layer_at(const struct canopus_context_v1 *ctx,
                            struct canopus_ui_tree_v1 *tree, canopus_ui_node_id key,
                            int16_t x, int16_t y, int16_t w, int16_t h,
                            uint32_t event_id, int16_t radius)
{
    struct canopus_ui_action_row_props_v1 ar = {
        sizeof(ar), "", 0u, "", 0u, event_id, 1u };
    struct na_look lk;
    int32_t rc = ctx->ui->action_row(tree, key, &ar);
    if (rc != CANOPUS_UI_OK) return rc;

    lk.bg = 0u; lk.fg = 0u; lk.font = 0u; lk.radius = radius;
    lk.x = x; lk.y = y; lk.absolute = 1u;
    lk.clear_bg = 1u; lk.variant = CANOPUS_UI_VARIANT_PLAIN;
    look_apply(ctx, tree, key, &lk);
    box_apply(ctx, tree, key, w, h, 0, 0, 0, CANOPUS_UI_ALIGN_START);
    return CANOPUS_UI_OK;
}

/* ---------- 页面 0：主页（设计稿 112:285 运行中 / 111:176 错误） ---------- */

static int32_t render_main(const struct canopus_context_v1 *ctx,
                           struct canopus_ui_context_v1 *ui)
{
    struct canopus_ui_tree_v1 *tree = 0;
    char buf[NA_UI_MAX_STR];
    char *p;
    int32_t rc;
    int running;
    uint32_t card_bg, time_ink, state_ink, disc_bg;
    const char *name, *clock_line;
    int pro;

    if (ctx->ui == 0) return CANOPUS_UI_ERR_STATE;
    rc = ctx->ui->tree_begin(ui, &tree);
    if (rc != CANOPUS_UI_OK) return rc;

    pro = is_pro_target(ctx);
    running = is_running();
    name = running ? "运行中" : "错误";
    card_bg = running ? NA_C_OK_BG : NA_C_ERR_BG;
    time_ink = NA_C_TIME;
    /* 手环 10 那类后端没有卡片底，状态靠文字颜色表达（绿字/红字） */
    state_ink = running ? NA_C_CLOCK_OK : NA_C_CLOCK_ERR;
    disc_bg = running ? NA_C_OK_DISC : NA_C_ERR_DISC;
    s_badge_used_image = 0u;

    s_fail_step = "nav";
    {
        struct canopus_ui_navigation_page_props_v1 page = {
            sizeof(page), NA_ENTRY_NAME, str_len(NA_ENTRY_NAME) };
        rc = ctx->ui->navigation_page(tree, NA_ROUTE_MAIN, &page);
    }
    /* 所有内容放进一个 section 容器（组件需在 section 下，直接挂 page 会
       ARGUMENT）。section 标题传空串 —— 设计稿没有分组标题，空标题后端不画。 */
    if (rc == CANOPUS_UI_OK) {
        struct canopus_ui_section_props_v1 sec = { sizeof(sec), "", 0u };
        s_fail_step = "root";
        rc = ctx->ui->section(tree, NK_ROOT, &sec);
        if (rc == CANOPUS_UI_OK) {
            box_apply(ctx, tree, NK_ROOT,
                      pro ? DS_ROOT_W_PRO : DS_ROOT_W_B11,
                      pro ? DS_ROOT_H_PRO : DS_ROOT_H_B11,
                      0, 0, 0, CANOPUS_UI_ALIGN_START);
        }
    }

    /*
     * ---- 状态卡 ----
     *
     * 两套后端两种表达（Band 11 / 10 Pro 保持原样，不动它们）：
     *
     *   Band 11 / 10 Pro（有 CAP_VISUAL）：整块绿底 / 红底，卡内白字。
     *
     *   手环 10 / 9 Pro（无 CAP_VISUAL）：**没有卡片底**，只有一行行纯色文字 ——
     *     状态靠文字颜色表达（绿字=运行中、红字=错误）。和模块详情页顶部
     *     「状态 / 启动时常驻」那种裸文字块一致。
     */
    if (NA_HAS(CANOPUS_UI_CAP_VISUAL)) {
        if (rc == CANOPUS_UI_OK) {
            s_fail_step = "status";
            rc = card_begin(ctx, tree, NK_STATUS,
                            pro ? DS_PRO_STATUS_Y : DS_B11_STATUS_Y,
                            pro ? DS_PRO_STATUS_H : DS_B11_STATUS_H, card_bg);
        }
    }
    if (rc == CANOPUS_UI_OK) {
        s_fail_step = "name";
        /* 有卡片底时白字；无卡片底（手环 10）时用状态色，且自己不画底 */
        rc = put_text_bold_ex(ctx, tree, NK_NAME, name,
                              pro ? DS_PRO_F_NAME : DS_B11_F_NAME,
                              NA_HAS(CANOPUS_UI_CAP_VISUAL) ? NA_C_TEXT : state_ink,
                              pro ? DS_PRO_PAD_X : DS_B11_PAD_X,
                              pro ? DS_PRO_NAME_Y : DS_B11_NAME_Y, (int16_t)DS_CARD_W(ctx),
                              NA_HAS(CANOPUS_UI_CAP_VISUAL) ? 0u : 1u);
    }
    /* 徽标：优先位图，退路是同心圆环（见文件头「设计稿降级 2」） */
    if (rc == CANOPUS_UI_OK) {
        rc = render_badge(ctx, tree, !running, disc_bg, card_bg);
    }
    if (rc == CANOPUS_UI_OK) {
        s_fail_step = "time";
        now_hhmm(buf, sizeof(buf));
        /* Band 11 / 10 Pro 用各自的时间墨色；手环 10 那类用状态色（绿字/红字） */
        rc = put_text_bold_ex(ctx, tree, NK_TIME, buf,
                              pro ? DS_PRO_F_TIME : DS_B11_F_TIME,
                              NA_HAS(CANOPUS_UI_CAP_VISUAL) ? time_ink : state_ink,
                              pro ? DS_PRO_PAD_X : DS_B11_PAD_X,
                              pro ? DS_PRO_TIME_Y : DS_B11_TIME_Y, (int16_t)DS_CARD_W(ctx),
                              NA_HAS(CANOPUS_UI_CAP_VISUAL) ? 0u : 1u);
    }
    if (rc == CANOPUS_UI_OK) {
        /* 设计稿这行是「系统时间校准」；时钟没就绪时改说缺什么 */
        clock_line = (s_ui_clock_valid != 0 && s_ui_clock_valid())
                   ? "系统时间校准" : "缺少时间基准";
        s_fail_step = "clock";
        rc = put_text_bold_ex(ctx, tree, NK_CLOCK, clock_line,
                              pro ? DS_PRO_F_CLOCK : DS_B11_F_CLOCK,
                              NA_HAS(CANOPUS_UI_CAP_VISUAL)
                                  ? (running ? NA_C_CLOCK_OK : NA_C_CLOCK_ERR)
                                  : state_ink,
                              pro ? DS_PRO_PAD_X : DS_B11_PAD_X,
                              pro ? DS_PRO_CLOCK_Y : DS_B11_CLOCK_Y,
                              (int16_t)DS_CARD_W(ctx),
                              NA_HAS(CANOPUS_UI_CAP_VISUAL) ? 0u : 1u);
    }
    if (rc == CANOPUS_UI_OK && NA_HAS(CANOPUS_UI_CAP_VISUAL)) {
        s_fail_step = "status_end"; rc = ctx->ui->end(tree);
    }

    /*
     * ---- 提醒卡 ----
     *
     * 两张设计稿在这一卡上结构不同，不能共用一套排版：
     *   Band 11（112:285）：两行居中 —— 「提醒」在上、「提前N分钟」在下；
     *   Band 10 Pro（3:1/3:20）：**单行** —— 「提醒」靠左 19px、
     *     「提前N分钟」右端距卡片右边 28px（数值位数变化时向右对齐才稳）。
     * 所以 Pro 走 label/value 分栏，Band 11 仍走 center_x 的两行。
     */
    if (rc == CANOPUS_UI_OK && !NA_HAS(CANOPUS_UI_CAP_VISUAL)) {
        /*
         * 窄槽后端（Band 9 Pro / Band 10）：一张行组件就是整张卡，
         * 文案在行内，点文字就等于点卡片。不再单独画 section 和透明层。
         */
        p = buf;
        p = append_str(p, "提前");
        p = append_u32(p, (uint32_t)current_lead());
        p = append_str(p, "分钟");
        *p = '\0';
        s_fail_step = "remind_tap";
        rc = tap_row_text(ctx, tree, NK_REMIND, "提醒", buf, EV_REMIND, NA_C_CARD);
    } else if (rc == CANOPUS_UI_OK) {
        s_fail_step = "remind";
        rc = card_begin(ctx, tree, NK_REMIND,
                        pro ? DS_PRO_REMIND_Y : DS_B11_REMIND_Y,
                        pro ? DS_PRO_REMIND_H : DS_B11_REMIND_H, NA_C_CARD);
    }
    if (rc == CANOPUS_UI_OK && NA_HAS(CANOPUS_UI_CAP_VISUAL)) {
        uint16_t f = pro ? DS_PRO_F_CARD : DS_B11_F_CARD;
        s_fail_step = "remind_l1";
        rc = put_text(ctx, tree, NK_REMIND_L1, "提醒", f, NA_C_TEXT,
                      pro ? DS_PRO_REMIND_LABEL_X : center_x((int16_t)DS_CARD_W(ctx), "提醒", f),
                      pro ? DS_PRO_REMIND_TEXT_Y : 7, (int16_t)DS_CARD_W(ctx));
    }
    if (rc == CANOPUS_UI_OK && NA_HAS(CANOPUS_UI_CAP_VISUAL)) {
        uint16_t f = pro ? DS_PRO_F_CARD : DS_B11_F_CARD;
        int32_t vx;
        p = buf;
        p = append_str(p, "提前");
        p = append_u32(p, (uint32_t)current_lead());
        p = append_str(p, "分钟");
        *p = '\0';
        if (pro) {
            vx = (int32_t)DS_CARD_W(ctx) - DS_PRO_REMIND_PAD_R - text_w(buf, f);
            if (vx < 0) vx = 0;
        } else {
            vx = center_x((int16_t)DS_CARD_W(ctx), buf, f);
        }
        s_fail_step = "remind_l2";
        rc = put_text(ctx, tree, NK_REMIND_L2, buf, f, NA_C_TEXT,
                      (int16_t)vx,
                      pro ? DS_PRO_REMIND_TEXT_Y : DS_B11_SUB_Y,
                      (int16_t)DS_CARD_W(ctx));
    }
    if (rc == CANOPUS_UI_OK && NA_HAS(CANOPUS_UI_CAP_VISUAL)) {
        s_fail_step = "remind_end"; rc = ctx->ui->end(tree);
    }
    if (rc == CANOPUS_UI_OK && NA_HAS(CANOPUS_UI_CAP_VISUAL)) {
        s_fail_step = "remind_tap";
        rc = tap_layer_at(ctx, tree, NK_REMIND_TP,
                          (int16_t)DS_CARD_X(ctx),
                          (int16_t)(pro ? DS_PRO_REMIND_Y : DS_B11_REMIND_Y),
                          (int16_t)DS_CARD_W(ctx),
                          (int16_t)(pro ? DS_PRO_REMIND_H : DS_B11_REMIND_H),
                          EV_REMIND, -1);
    }

    /* ---- 查看运行日志卡 ---- */
    if (rc == CANOPUS_UI_OK && !NA_HAS(CANOPUS_UI_CAP_VISUAL)) {
        s_fail_step = "logcard_tap";
        rc = tap_row_text(ctx, tree, NK_LOG_CARD, "查看运行日志", "", EV_LOG, NA_C_CARD);
    } else if (rc == CANOPUS_UI_OK) {
        s_fail_step = "logcard";
        rc = card_begin(ctx, tree, NK_LOG_CARD,
                        pro ? DS_PRO_LOG_Y : DS_B11_LOG_Y,
                        pro ? DS_PRO_LOG_H : DS_B11_LOG_H, NA_C_CARD);
    }
    if (rc == CANOPUS_UI_OK && NA_HAS(CANOPUS_UI_CAP_VISUAL)) {
        s_fail_step = "logcard_l";
        rc = put_text(ctx, tree, NK_LOG_LABEL, "查看运行日志",
                      pro ? DS_PRO_F_CARD : DS_B11_F_CARD, NA_C_TEXT,
                      center_x((int16_t)DS_CARD_W(ctx), "查看运行日志",
                               pro ? DS_PRO_F_CARD : DS_B11_F_CARD),
                      pro ? DS_PRO_LOG_LABEL_Y : 7, (int16_t)DS_CARD_W(ctx));
    }
    if (rc == CANOPUS_UI_OK && NA_HAS(CANOPUS_UI_CAP_VISUAL)) {
        s_fail_step = "logcard_end"; rc = ctx->ui->end(tree);
    }
    if (rc == CANOPUS_UI_OK && NA_HAS(CANOPUS_UI_CAP_VISUAL)) {
        s_fail_step = "logcard_tap";
        rc = tap_layer_at(ctx, tree, NK_LOG_TP,
                          (int16_t)DS_CARD_X(ctx),
                          (int16_t)(pro ? DS_PRO_LOG_Y : DS_B11_LOG_Y),
                          (int16_t)DS_CARD_W(ctx),
                          (int16_t)(pro ? DS_PRO_LOG_H : DS_B11_LOG_H),
                          EV_LOG, -1);
    }

    if (rc == CANOPUS_UI_OK) { s_fail_step = "end_root"; rc = ctx->ui->end(tree); }
    if (rc == CANOPUS_UI_OK) { s_fail_step = "end_page"; rc = ctx->ui->end(tree); }
    if (rc == CANOPUS_UI_OK) { s_fail_step = "commit"; return ctx->ui->tree_commit(tree); }
    ctx->ui->tree_abort(tree);
    return rc;
}

/* ---------- 页面 1：运行日志（只读诊断卡） ---------- */

/*
 * 诊断页用 15px：173px 宽里一行能放 23 个西文字符，摘要/文件名才排得开。
 * 行高固定 23（= 字号 + 8，与后端 host_label_height 的度量一致），
 * 卡片高度直接算好 —— 实测按文字自适应会叠字。
 */
#define NA_LOG_FONT_B11    15
#define NA_LOG_LINE_H_B11  23
#define NA_LOG_CARD_H_B11  197   /* 20 内边距 + 6*23 + 5*4 间距 */
#define NA_LOG_FONT_PRO    20
#define NA_LOG_LINE_H_PRO  34
#define NA_LOG_CARD_H_PRO  282

static int32_t render_log(const struct canopus_context_v1 *ctx,
                          struct canopus_ui_context_v1 *ui)
{
    /*
     * 运行日志页：**折行显示**。
     *
     * 每个字段排成「标题一行 + 内容（可折 2 行）」，内容节点给了明确宽度，
     * 固件按宽度自动折行；高度也明确给出（2 行），避免实测过的「按文字
     * 自适应会叠字」。
     *
     * 为什么不用原生列表行（上一版）：原生行的内容超宽会横向滚动，
     * 拍照只能拍到半截；这里要的是一屏看全，所以改回自绘 + 折行。
     *
     * 版面（Pro 20px / Band 11 15px）：
     *   标题行 1 行、内容行 2 行，字段间留一个小间距；
     *   Pro：4×(28+56+6) + 24 = 384 ≤ 424（内容区）
     *   B11：4×(23+46+4) + 20 = 312 ≤ 444
     */
    struct canopus_ui_tree_v1 *tree = 0;
    int pro = is_pro_target(ctx);
    int16_t card_w = (int16_t)DS_CARD_W(ctx);
    int16_t pad = (int16_t)(pro ? 12 : 10);
    int16_t f_title = (int16_t)(pro ? 18 : 14);
    int16_t f_value = (int16_t)(pro ? 20 : 15);
    int16_t h_title = (int16_t)(f_title + 8);
    int16_t h_value = (int16_t)((f_value + 8) * 2);   /* 允许折 2 行 */
    int32_t rc;
    int cnt;
    int i;

    if (ctx->ui == 0) return CANOPUS_UI_ERR_STATE;
    rc = ctx->ui->tree_begin(ui, &tree);
    if (rc != CANOPUS_UI_OK) return rc;

    s_fail_step = "lognav";
    {
        struct canopus_ui_navigation_page_props_v1 page = {
            sizeof(page), "运行日志", str_len("运行日志") };
        rc = ctx->ui->navigation_page(tree, NA_ROUTE_LOG, &page);
    }
    if (rc == CANOPUS_UI_OK) {
        struct canopus_ui_section_props_v1 sec = { sizeof(sec), "", 0u };
        s_fail_step = "logroot";
        rc = ctx->ui->section(tree, NK_LOG_ROOT, &sec);
        if (rc == CANOPUS_UI_OK) {
            box_apply(ctx, tree, NK_LOG_ROOT,
                      pro ? DS_ROOT_W_PRO : DS_ROOT_W_B11,
                      pro ? DS_ROOT_H_PRO : DS_ROOT_H_B11,
                      0, 0, 0, CANOPUS_UI_ALIGN_START);
        }
    }

    /* 卡片本体（可点区域不用，纯展示） */
    if (rc == CANOPUS_UI_OK) {
        struct canopus_ui_section_props_v1 sp = { sizeof(sp), "", 0u };
        struct na_look lk;
        s_fail_step = "logbody";
        rc = ctx->ui->section(tree, NK_LOG_BODY, &sp);
        if (rc == CANOPUS_UI_OK) {
            lk.bg = NA_C_CARD; lk.fg = 0u; lk.font = 0u; lk.radius = (int16_t)DS_RADIUS(ctx);
            lk.x = 0; lk.y = 0; lk.absolute = 0u; lk.clear_bg = 0u;
            lk.variant = CANOPUS_UI_VARIANT_PLAIN;
            look_apply(ctx, tree, NK_LOG_BODY, &lk);
            /* 高度按实际要渲染的行数算（窄槽后端只画 3 行，见下面的循环） */
            uint32_t rows_for_h = NA_HAS(CANOPUS_UI_CAP_VISUAL) ? 4u : 3u;
            box_apply(ctx, tree, NK_LOG_BODY, card_w,
                      (int16_t)(rows_for_h * (h_title + h_value + 6) + pad * 2),
                      pad, pad, 6, CANOPUS_UI_ALIGN_START);
        }
    }

    /*
     * 每条日志占 2 个 TEXT 节点（标题 + 内容）。
     * LVGL v8 后端（Band 9 Pro / Band 10）的标签槽只有 6 个，4 条一定超限
     * （超限直接 apply 返回 -1 → 整页 commit 失败 rc=-5）。那种后端上只画
     * 前 3 条，正好用满 6 个槽；原生后端照旧 4 条。
     */
    {
        uint32_t want = 4u;
        if (!NA_HAS(CANOPUS_UI_CAP_VISUAL)) want = 3u;
        s_log_rows = (want < 4u) ? (uint8_t)want : 4u;
    }
    for (i = 0; rc == CANOPUS_UI_OK && i < s_log_rows; i++) {
        struct canopus_ui_text_props_v1 tp;
        struct na_look lk;
        char value[NA_UI_MAX_STR];
        const char *label_text = "?";
        char *p;
        canopus_ui_node_id tkey = NK_LOG_L1 + (canopus_ui_node_id)i;
        canopus_ui_node_id vkey = NK_LOG_V1 + (canopus_ui_node_id)i;

        p = value;
        switch (i) {
        case 0:   /* 摘要 + 提前量 */
            label_text = "摘要";
            cnt = (s_ui_sum_count != 0) ? s_ui_sum_count() : -1;
            if (cnt < 0) {
                p = append_str(p, "无");
                if (s_ui_sum_rc != 0) {
                    int32_t r = s_ui_sum_rc();
                    if (r > 0) {
                        p = append_str(p, "(");
                        p = append_u32(p, (uint32_t)r);
                        p = append_str(p, ")");
                    }
                }
            } else {
                p = append_u32(p, (uint32_t)cnt);
                p = append_str(p, " 节");
            }
            p = append_str(p, " · 提前 ");
            p = append_u32(p, (uint32_t)current_lead());
            p = append_str(p, " 分");
            break;
        case 1:   /* 命中路径 / 未找到时的试开计数 */
        {
            const char *act = (s_ui_path != 0) ? *s_ui_path : 0;
            const char *sp = (act != 0 && act[0] != '\0')
                           ? act
                           : ((s_ui_sum_path != 0) ? s_ui_sum_path() : 0);
            label_text = "源";
            if (sp != 0 && sp[0] != '\0') {
                const char *q;
                const char *base = sp;
                for (q = sp; *q != '\0'; q++) if (*q == '/') base = q + 1;
                p = append_str(p, base);
            } else {
                p = append_str(p, "未找到");
                if (s_ui_scan_tried != 0) {
                    p = append_str(p, " 试");
                    p = append_u32(p, s_ui_scan_tried());
                    p = append_str(p, " 开");
                    p = append_u32(p, (s_ui_scan_opened != 0) ? s_ui_scan_opened() : 0u);
                }
            }
            break;
        }
        case 2:   /* 时钟 + tick/通知计数 */
            label_text = "时钟";
            p = append_str(p, (s_ui_clock_valid != 0 && s_ui_clock_valid())
                             ? "系统时钟" : "未就绪");
            p = append_str(p, " · tick ");
            p = append_u32(p, (s_ui_diag_tick != 0) ? s_ui_diag_tick() : 0u);
            p = append_str(p, " 弹 ");
            p = append_u32(p, (s_ui_diag_post_ok != 0) ? s_ui_diag_post_ok() : 0u);
            p = append_str(p, " 败 ");
            p = append_u32(p, (s_ui_diag_post_fail != 0) ? s_ui_diag_post_fail() : 0u);
            /*
             * 后台 timer 状态：bg1 = 息屏也能提醒；bg0 = 设不起来（TIME 组没有 v2，
             * 或者固件拒绝），此时只有亮屏时才可能弹通知。
             */
            if (s_ui_bg_ok != 0) {
                int bg = s_ui_bg_ok();
                p = append_str(p, " bg");
                if (bg < 0) *p++ = '-';
                else p = append_u32(p, (uint32_t)bg);
            }
            break;
        default:  /* 探针 + 徽标 */
            label_text = "探针";
            /* 点击链路：净 = ACTIVATE 到达次数，用 = 其中带有效 event_id 的 */
            p = append_str(p, "净");
            p = append_u32(p, s_diag_activate);
            p = append_str(p, " 用");
            p = append_u32(p, s_diag_ev_used);
            p = append_str(p, " · a");
            p = append_u32(p, (s_ui_probe_app != 0) ? s_ui_probe_app() : 0u);
            p = append_str(p, " v");
            p = append_u32(p, (s_ui_probe_visits != 0) ? s_ui_probe_visits() : 0u);
            p = append_str(p, " s");
            {
                uint32_t k;
                for (k = 0u; k < 4u; k++) {
                    uint32_t c = (s_ui_probe_code != 0) ? s_ui_probe_code(k) : 0u;
                    char ch = '-';
                    if (c == 1u) ch = '.';
                    else if (c == 2u) ch = 'n';
                    else if (c == 3u) ch = 'A';
                    else if (c == 4u) ch = '?';
                    *p++ = ch;
                }
            }
            p = append_str(p, " 图标 ");
            if (!NA_UI_BADGE_IMAGE) {
                p = append_str(p, "关");
            } else if (s_badge_used_image) {
                p = append_str(p, "图片");
            } else {
                p = append_str(p, "圆环");
            }
            p = append_str(p, " rc=");
            if (s_badge_rc < 0) { p = append_str(p, "-"); p = append_u32(p, (uint32_t)(-s_badge_rc)); }
            else { p = append_u32(p, (uint32_t)s_badge_rc); }
            break;
        }
        *p = '\0';

        /* 标题行（暗色小字，单行） */
        tp.struct_size = sizeof(tp);
        tp.text = label_text;
        tp.text_len = str_len(label_text);
        tp.style = CANOPUS_UI_TEXT_BODY;
        s_fail_step = "log_title";
        rc = ctx->ui->text(tree, tkey, &tp);
        if (rc != CANOPUS_UI_OK) break;
        lk.bg = 0u; lk.fg = NA_C_DIM; lk.font = f_title; lk.radius = -1;
        lk.x = 0; lk.y = 0; lk.absolute = 0u; lk.clear_bg = 0u; lk.variant = 0xFFu;
        look_apply(ctx, tree, tkey, &lk);
        if (NA_HAS(CANOPUS_UI_CAP_LAYOUT)) {
            struct canopus_ui_layout_v1 l = CANOPUS_UI_LAYOUT_DEFAULT;
            l.height = h_title;
            (void)ctx->ui->node_set_layout(tree, tkey, &l);
        }

        /* 内容行（白字，给宽度 → 折行；高度给 2 行，避免自适应叠字） */
        tp.struct_size = sizeof(tp);
        tp.text = value;
        tp.text_len = str_len(value);
        tp.style = CANOPUS_UI_TEXT_BODY;
        s_fail_step = "log_value";
        rc = ctx->ui->text(tree, vkey, &tp);
        if (rc != CANOPUS_UI_OK) break;
        lk.bg = 0u; lk.fg = NA_C_TEXT; lk.font = f_value; lk.radius = -1;
        lk.x = 0; lk.y = 0; lk.absolute = 0u; lk.clear_bg = 0u; lk.variant = 0xFFu;
        look_apply(ctx, tree, vkey, &lk);
        if (NA_HAS(CANOPUS_UI_CAP_LAYOUT)) {
            struct canopus_ui_layout_v1 l = CANOPUS_UI_LAYOUT_DEFAULT;
            l.width = (int16_t)(card_w - pad * 2);
            l.height = h_value;
            (void)ctx->ui->node_set_layout(tree, vkey, &l);
        }
    }

    if (rc == CANOPUS_UI_OK) { s_fail_step = "log_end_card"; rc = ctx->ui->end(tree); }
    if (rc == CANOPUS_UI_OK) { s_fail_step = "log_end_root"; rc = ctx->ui->end(tree); }
    if (rc == CANOPUS_UI_OK) { s_fail_step = "log_end_page"; rc = ctx->ui->end(tree); }
    if (rc == CANOPUS_UI_OK) { s_fail_step = "log_commit"; return ctx->ui->tree_commit(tree); }
    ctx->ui->tree_abort(tree);
    return rc;
}
/* ---------- 页面 2：设置分钟（设计稿 118:494） ---------- */

/*
 * 设计稿实测（212×520 截图逐像素量的）：
 *   5 行，x=7、宽 197、高 53、行距 61（间距 8）、圆角 24
 *   首行屏幕 y=85 → 内容区 y=13
 *   行内文字左内边距 18、字号 25、白字；选中行整行 #3773FF
 * 设计稿没有确认按钮 —— 点一行就是选好并回到主页。
 */
#define DS_B11_ROW_X      7
#define DS_B11_ROW_W      197
#define DS_B11_ROW_H      53
#define DS_B11_ROW_GAP    8
#define DS_B11_ROW_Y0     13                  /* 85 - 72 */
#define DS_B11_ROW_RADIUS 24
#define DS_F_ROW      25

/* 5 个常用提前量（设计稿正好 5 行，不滚动） */
static const int32_t kMinuteOptions[] = { 5, 10, 15, 20, 30 };
#define NA_MIN_OPT_COUNT ((int)(sizeof(kMinuteOptions) / sizeof(kMinuteOptions[0])))

static int32_t render_minutes(const struct canopus_context_v1 *ctx,
                              struct canopus_ui_context_v1 *ui)
{
    int pro = is_pro_target(ctx);
    int16_t row_x = (int16_t)(pro ? DS_PRO_ROW_X : DS_B11_ROW_X);
    int16_t row_w = (int16_t)(pro ? DS_PRO_ROW_W : DS_B11_ROW_W);
    int16_t row_h = (int16_t)(pro ? DS_PRO_ROW_H : DS_B11_ROW_H);
    int16_t row_gap = (int16_t)(pro ? DS_PRO_ROW_GAP : DS_B11_ROW_GAP);
    int16_t row_y0 = (int16_t)(pro ? DS_PRO_ROW_Y0 : DS_B11_ROW_Y0);
    int16_t row_radius = (int16_t)(pro ? DS_PRO_ROW_RADIUS : DS_B11_ROW_RADIUS);
    struct canopus_ui_tree_v1 *tree = 0;
    char buf[NA_UI_MAX_STR];
    char *p;
    int32_t rc;
    int i;

    if (ctx->ui == 0) return CANOPUS_UI_ERR_STATE;
    rc = ctx->ui->tree_begin(ui, &tree);
    if (rc != CANOPUS_UI_OK) return rc;

    {
        struct canopus_ui_navigation_page_props_v1 page = {
            sizeof(page), "设置分钟", str_len("设置分钟") };
        rc = ctx->ui->navigation_page(tree, NA_ROUTE_MIN, &page);
    }
    if (rc == CANOPUS_UI_OK) {
        struct canopus_ui_section_props_v1 sec = { sizeof(sec), "", 0u };
        s_fail_step = "min_root";
        rc = ctx->ui->section(tree, NK_MIN_ROOT, &sec);
        if (rc == CANOPUS_UI_OK) {
            int16_t root_w = (int16_t)(pro ? DS_ROOT_W_PRO : DS_ROOT_W_B11);
            int16_t root_h = (int16_t)(pro ? DS_ROOT_H_PRO : DS_ROOT_H_B11);
            /* 5 行完全放入两个跑道屏的 viewport。 */
            box_apply(ctx, tree, NK_MIN_ROOT, root_w, root_h, 0, 0, 0,
                      CANOPUS_UI_ALIGN_START);
        }
    }

    /*
     * 一行 = 一个**原生列表行**（ACTION_ROW 原件）。
     *
     * 之前是「自绘圆角卡片 + 一层透明接收层」，问题是点击要靠那层透明层，
     * 手指落在行里的文字上就变成死区（文字是独立节点，event_id=0 不冒泡），
     * 所以很难点。
     *
     * 换成原生行之后：整行（含它自己的文字）都是同一个可点对象，命中率高，
     * 而且按下高亮/凹陷是原件自带的，不需要我们再做什么。
     * 外观按设计稿调：整行宽 197、圆角 24、行高 53、选中行蓝底 #3773FF；
     * 变体用 PLAIN —— 不然 stock 行右侧会多一个箭头。
     */
    for (i = 0; rc == CANOPUS_UI_OK && i < NA_MIN_OPT_COUNT; i++) {
        struct canopus_ui_action_row_props_v1 rp;
        struct na_look lk;
        int16_t y = (int16_t)(row_y0 + i * (row_h + row_gap));
        canopus_ui_node_id row = NK_MIN_OPT + (canopus_ui_node_id)i;
        int selected = (kMinuteOptions[i] == s_pick_min);

        p = buf;
        p = append_u32(p, (uint32_t)kMinuteOptions[i]);
        p = append_str(p, "分钟");
        *p = '\0';

        rp.struct_size = sizeof(rp);
        rp.label = buf;
        rp.label_len = str_len(buf);
        rp.detail = "";
        rp.detail_len = 0u;
        rp.event_id = EV_OPT + (uint32_t)i;
        rp.enabled = 1u;

        s_fail_step = "min_row";
        rc = ctx->ui->action_row(tree, row, &rp);
        if (rc != CANOPUS_UI_OK) break;

        lk.bg = selected ? NA_C_SEL : NA_C_CARD;
        lk.fg = 0u; lk.font = 0u; lk.radius = row_radius;
        lk.x = row_x; lk.y = y; lk.absolute = 1u;
        lk.clear_bg = 0u; lk.variant = CANOPUS_UI_VARIANT_PLAIN;
        look_apply(ctx, tree, row, &lk);
        box_apply(ctx, tree, row, row_w, row_h, 0, 0, 0,
                  CANOPUS_UI_ALIGN_START);
    }

    if (rc == CANOPUS_UI_OK) { s_fail_step = "min_end_root"; rc = ctx->ui->end(tree); }
    if (rc == CANOPUS_UI_OK) { s_fail_step = "min_end_page"; rc = ctx->ui->end(tree); }
    if (rc == CANOPUS_UI_OK) { s_fail_step = "min_commit"; return ctx->ui->tree_commit(tree); }
    ctx->ui->tree_abort(tree);
    return rc;
}

/* ---------- 路由分发 ---------- */

/* 内部 route 编号（1/2/3）↔ 后端的 0 基 route 下标 */
static uint32_t route_index(uint32_t route)
{
    if (route == NA_ROUTE_LOG) return 1u;
    if (route == NA_ROUTE_MIN) return 2u;
    return 0u;
}

static uint32_t route_from_index(uint32_t index)
{
    if (index == 1u) return NA_ROUTE_LOG;
    if (index == 2u) return NA_ROUTE_MIN;
    return NA_ROUTE_MAIN;
}

static int32_t render_route(const struct canopus_context_v1 *ctx,
                            struct canopus_ui_context_v1 *ui, uint32_t route)
{
    if (route == NA_ROUTE_LOG) return render_log(ctx, ui);
    if (route == NA_ROUTE_MIN) return render_minutes(ctx, ui);
    return render_main(ctx, ui);
}

/*
 * 换页。
 *
 * 多页模式（page_count>0，后端分配了 3 个原生页描述符）下走 ctx->ui->route：
 * 由固件页栈推/弹，于是每次跳页都是**系统自带的 push/pop 转场动画**。
 * route() 只是「受理」，真正的新树在 on_resume 里画 —— 所以成功之后
 * 不能再碰当前这个 ui。
 *
 * 后端不支持 route（单页模式，或 route 返回 UNSUPPORTED）时退回原地重画：
 * 只依赖 tree_begin/commit，最不容易把界面点死。
 */
static int32_t go_route(const struct canopus_context_v1 *ctx,
                        struct canopus_ui_context_v1 *ui, uint32_t route)
{
    s_route = route;
    if (s_page_mode != 0u && ctx != 0 && ctx->ui != 0 && ctx->ui->route != 0 &&
        ctx->ui->route(ctx, route_index(route)) == CANOPUS_UI_OK) {
        return CANOPUS_UI_OK;          /* 转场由固件播放，新页面在 on_resume 画 */
    }
    return render_route(ctx, ui, route);
}

/* 用通知报渲染失败（限流），排查用。 */
#define NA_OPEN_REPORT_MAX 3u
static uint32_t s_open_reports;
static int32_t s_last_open_rc;
static void report_open(const struct canopus_context_v1 *ctx, int32_t rc)
{
    char body[64];
    /* 直接用缓存的 s_caps：capabilities() 要的是 ui context，而这里手上只有
       ctx->ui（service object），两者类型不同，传错会在 -Werror 下编译失败。 */
    uint32_t caps = s_caps;
    char *q = body;
    if (rc == CANOPUS_UI_OK) return;
    if (ctx == 0 || ctx->notify == 0) return;
    if (rc == s_last_open_rc && s_open_reports != 0u) return;
    if (s_open_reports >= NA_OPEN_REPORT_MAX) return;
    s_open_reports++;
    s_last_open_rc = rc;
    q = append_str(q, "页面 rc=");
    if (rc < 0) { q = append_str(q, "-"); q = append_u32(q, (uint32_t)(-rc)); }
    else { q = append_u32(q, (uint32_t)rc); }
    q = append_str(q, " @");
    q = append_str(q, s_fail_step);
    q = append_str(q, " cap=");
    {
        static const char hex[] = "0123456789ABCDEF";
        int shift;
        for (shift = 28; shift >= 0; shift -= 4) *q++ = hex[(caps >> shift) & 0x0fu];
    }
    *q = '\0';
    (void)ctx->notify->post(ctx, "Nexio 页面", body);
}

/* 徽标没画成图片时，弹一次通知把原因码交出来（小字看日志太费劲）。
 * 只在第一次打开界面时弹，避免每次进页面都打扰。
 *
 * 只在「后端声称支持 IMAGE」时才值得报告：像 LVGL v8 的 Band 9 Pro / Band 10
 * 根本不声明 CAP_IMAGE，徽标本来就不画，rc=100 是预期结果而不是故障，
 * 弹通知只会让用户以为出错了。 */
static uint8_t s_badge_reported;
static void report_badge_once(const struct canopus_context_v1 *ctx)
{
    char body[48];
    char *q = body;

    if (s_badge_reported || !NA_UI_BADGE_IMAGE || s_badge_used_image) return;
    if (ctx == 0 || ctx->notify == 0) return;
    if (!NA_HAS(CANOPUS_UI_CAP_IMAGE)) return;   /* 没这能力，不画是正常的 */
    s_badge_reported = 1u;

    q = append_str(q, "rc=");
    if (s_badge_rc < 0) { q = append_str(q, "-"); q = append_u32(q, (uint32_t)(-s_badge_rc)); }
    else { q = append_u32(q, (uint32_t)s_badge_rc); }
    q = append_str(q, " state=");
    q = append_u32(q, (uint32_t)s_icon_state[0]);
    q = append_u32(q, (uint32_t)s_icon_state[1]);
    q = append_str(q, " caps=");
    {
        int shift;
        for (shift = 28; shift >= 0; shift -= 4) {
            uint32_t nib = (s_caps >> shift) & 0xFu;
            *q++ = (char)(nib < 10u ? '0' + nib : 'a' + (nib - 10u));
        }
    }
    *q = '\0';
    (void)ctx->notify->post(ctx, "Nexio 图标", body);
}

static int32_t on_open(const struct canopus_context_v1 *ctx,
                       struct canopus_ui_context_v1 *ui, void *user)
{
    int32_t rc;
    (void)user;
    s_route = NA_ROUTE_MAIN;
    s_press.active = 0u;              /* 别把上一次的按下状态带进新页面 */
    /* 重新探测徽标资源：已写过就只是几次 stat，不会再拷贝；
       万一激活时资源还没就绪，下次打开页面就能补上。 */
    /* 已经确认可用的徽标不再重新探测/拷贝（每次开页重写 31KB 没有意义） */
    if (s_icon_state[0] != ICON_OK) s_icon_state[0] = 0u;
    if (s_icon_state[1] != ICON_OK) s_icon_state[1] = 0u;
    if (ctx != 0 && ctx->ui != 0) s_caps = ctx->ui->capabilities(ui);
    if (s_ui_clock_try != 0) (void)s_ui_clock_try();
    rc = render_main(ctx, ui);
    report_open(ctx, rc);
    report_badge_once(ctx);
    return rc;
}

/* ---------- 点击判定：按下 → 抬起才算一次点击 ---------- */

/*
 * 为什么模块自己判，而不是直接吃 ACTIVATE：
 * 固件把「手指一碰」也当成一次 CLICKED（接触时间可能只有几十毫秒），于是
 * 手指擦过卡片就跳页了。Band 11 的后端会把原生 PRESSED / PRESSING /
 * RELEASED / PRESS_LOST 转成带 time_ms 与坐标的语义事件发下来
 * （manager/target/canopus_ui_input.inc 的 host_input_native），所以这里自己
 * 维护一个「按下」状态：
 *
 *   - 必须是同一次按下 → 同一次抬起（key 与 event_id 都对得上）；
 *   - 接触时间 ≥ NA_TAP_MIN_MS（更短的算擦过）；
 *   - 抬起位置离按下位置不超过 NA_TAP_SLOP，且中途累计位移不超过两倍
 *     （滑动手势不算点）；
 *   - 两次点击之间至少隔 NA_TAP_DEBOUNCE，防触摸抖动连跳两页。
 *
 * 后端不提供这些事件时（老固件没有 FW_UI_EVENT_* 绑定），s_saw_pointer 一直
 * 是 0，ACTIVATE 仍然直接生效 —— 退化成原来的行为，不会点不动。
 */
#define NA_TAP_MIN_MS   25u    /* 最短接触时间：再短算擦过（快快点大约 40~80ms） */
#define NA_TAP_SLOP     20     /* 抬起位置容差（像素） */
#define NA_TAP_PATH     40     /* 中途累计位移上限（像素） */
#define NA_TAP_DEBOUNCE 200u   /* 两次点击的最小间隔 */

static int32_t abs_i32(int32_t v) { return v < 0 ? -v : v; }

/* 真正执行一次点击（原 on_event 的 switch 逻辑） */
static int32_t na_ui_action(const struct canopus_context_v1 *ctx,
                            struct canopus_ui_context_v1 *ui, uint32_t event_id);

/* ---------- 按下反馈 ---------- */

/*
 * 按下时把卡片整体往下挪，抬起再挪回去 —— 原生列表那种「按一下陷进去」。
 *
 * 关键：这条路径**不提交新树**，走的是 CANOPUS_UI_CONTROL_TRANSLATE
 * （后端 canopus_ui_host.c 的 host_input_translate() 直接把原生对象重新定位）。
 * 提交新树会让 snapshot generation 加一，而 host_input_route() 会用
 * state->press_binding.generation 跟它比，对不上就 return STALE ——
 * 于是 RELEASE 收不到、host 里的 state->pressed 永远清不掉，之后所有按下
 * 都会被 `if (state->pressed) return ERR_STATE` 丢掉，整个界面就点不动了。
 * 所以「按下的视觉」只能用不提交的方式做。
 *
 * 位移分 NA_PRESS_STEPS 帧落下（每帧用 ctx->ui->post 排到下一个 UI 心跳），
 * 一步到底太生硬；分帧之后就是一段短动画，和原生行的手感接近。
 *
 * 能挪的是**卡片本身**（SECTION），不是盖在上面的透明 ACTION_ROW ——
 * 卡片里的文字都是它的子节点，一起挪，看起来才像整块陷下去。
 */
#define NA_PRESS_DY     2
#define NA_PRESS_STEPS  3      /* 2px 分 3 帧落下 */

static canopus_ui_node_id press_target_key(canopus_ui_node_id key)
{
    if (key == NK_REMIND_TP) return NK_REMIND;
    if (key == NK_LOG_TP) return NK_LOG_CARD;
    /* 设置分钟页的行现在是原生 ACTION_ROW，按下时被点到的就是行本身 */
    if (key >= NK_MIN_OPT && key < NK_MIN_OPT + (canopus_ui_node_id)NA_MIN_OPT_COUNT)
        return key;
    return 0u;
}

static void press_shift(const struct canopus_context_v1 *ctx,
                        struct canopus_ui_context_v1 *ui,
                        uint32_t generation, canopus_ui_node_id target, int16_t dy)
{
    if (ctx == 0 || ui == 0 || ctx->ui == 0 || ctx->ui->control == 0) return;
    if (target == 0u || !NA_HAS(CANOPUS_UI_CAP_TRANSLATE)) return;
    (void)ctx->ui->control(ui, generation, target, CANOPUS_UI_CONTROL_TRANSLATE,
                           0, dy, 0);
}

/* 按下动画：分帧把卡片推下去；松手立刻停在原位 */
static struct {
    struct canopus_ui_context_v1 *ui;
    uint32_t generation;
    canopus_ui_node_id target;
    uint8_t step;
    uint8_t active;
} s_anim;

static void press_anim_step(const struct canopus_context_v1 *ctx, void *user);

static void press_anim_start(const struct canopus_context_v1 *ctx,
                             struct canopus_ui_context_v1 *ui,
                             uint32_t generation, canopus_ui_node_id target)
{
    if (ctx == 0 || ui == 0 || ctx->ui == 0) return;
    if (target == 0u || !NA_HAS(CANOPUS_UI_CAP_TRANSLATE)) return;
    if (ctx->ui->post == 0) {
        press_shift(ctx, ui, generation, target, NA_PRESS_DY);   /* 没有心跳就一步到位 */
        return;
    }
    s_anim.ui = ui;
    s_anim.generation = generation;
    s_anim.target = target;
    s_anim.step = 0u;
    s_anim.active = 1u;
    if (ctx->ui->post(ctx, press_anim_step, 0) != CANOPUS_UI_OK) {
        /* 排不上队就一步到位，别让按下没反应 */
        s_anim.active = 0u;
        press_shift(ctx, ui, generation, target, NA_PRESS_DY);
    }
}

static void press_anim_step(const struct canopus_context_v1 *ctx, void *user)
{
    (void)user;
    if (!s_anim.active || ctx == 0) return;
    s_anim.step++;
    press_shift(ctx, s_anim.ui, s_anim.generation, s_anim.target,
                (int16_t)((NA_PRESS_DY * s_anim.step) / NA_PRESS_STEPS));
    if (s_anim.step >= NA_PRESS_STEPS) { s_anim.active = 0u; return; }
    if (ctx->ui == 0 || ctx->ui->post == 0 ||
        ctx->ui->post(ctx, press_anim_step, 0) != CANOPUS_UI_OK) {
        press_shift(ctx, s_anim.ui, s_anim.generation, s_anim.target, NA_PRESS_DY);
        s_anim.active = 0u;
    }
}

/* 立刻停下并复原（松手 / 取消 / 换页时调） */
static void press_anim_stop(const struct canopus_context_v1 *ctx)
{
    s_anim.active = 0u;
    if (s_anim.target != 0u) {
        press_shift(ctx, s_anim.ui, s_anim.generation, s_anim.target, 0);
        s_anim.target = 0u;
    }
}

/* 复原上一次按下时的位移（不管这次按下还算不算数） */
static void press_undo(const struct canopus_context_v1 *ctx,
                       struct canopus_ui_context_v1 *ui, uint32_t generation)
{
    press_anim_stop(ctx);
    if (s_press.target != 0u) {
        press_shift(ctx, ui, generation, s_press.target, 0);
        s_press.target = 0u;
    }
}
static int32_t na_ui_action(const struct canopus_context_v1 *ctx,
                            struct canopus_ui_context_v1 *ui, uint32_t event_id)
{
    switch (event_id) {
    case EV_REMIND: /* 提醒卡：进分钟选择页 */
        s_pick_min = current_lead();
        return go_route(ctx, ui, NA_ROUTE_MIN);
    case EV_LOG:    /* 日志卡：进运行日志页 */
        return go_route(ctx, ui, NA_ROUTE_LOG);
    default:
        break;
    }
    /* 设置分钟页：设计稿没有确认按钮，点一行就选中、写入并回到主页 */
    if (event_id >= EV_OPT && event_id < EV_OPT + (uint32_t)NA_MIN_OPT_COUNT) {
        s_pick_min = kMinuteOptions[event_id - EV_OPT];
        if (s_ui_set_lead != 0) s_ui_set_lead(s_pick_min);
        /* 原生 ACTION_ROW：选中后留在分钟页，更新选中态并保留固件页栈/动画。 */
        return render_route(ctx, ui, NA_ROUTE_MIN);
    }
    return CANOPUS_UI_OK;
}

static int32_t on_press(const struct canopus_context_v1 *ctx,
                        struct canopus_ui_context_v1 *ui,
                        const struct canopus_ui_event_v1 *event)
{
    s_saw_pointer = 1u;
    s_press.active = 0u;
    s_press.target = 0u;
    if (event->event_id == 0u) return CANOPUS_UI_OK;   /* 纯装饰节点 */
    s_press.key = event->key;
    s_press.event_id = event->event_id;
    s_press.time_ms = event->time_ms;
    s_press.generation = event->generation;
    s_press.x = event->x;
    s_press.y = event->y;
    s_press.path = 0;
    s_press.active = 1u;
    /* 先把卡片按下去（分帧动画，不提交新树，见 press_anim_start 的说明） */
    s_press.target = press_target_key(event->key);
    press_anim_start(ctx, ui, event->generation, s_press.target);
    return CANOPUS_UI_OK;
}

static int32_t on_release(const struct canopus_context_v1 *ctx,
                          struct canopus_ui_context_v1 *ui,
                          const struct canopus_ui_event_v1 *event)
{
    uint32_t elapsed;
    int32_t drift;
    int ok;

    s_saw_pointer = 1u;
    if (!s_press.active) {
        press_undo(ctx, ui, event->generation);
        return CANOPUS_UI_OK;
    }
    s_press.active = 0u;
    press_undo(ctx, ui, event->generation);   /* 先复原位移，再决定要不要跳页 */

    if (event->key != s_press.key || event->event_id != s_press.event_id)
        return CANOPUS_UI_OK;

    drift = abs_i32(event->x - s_press.x) + abs_i32(event->y - s_press.y);
    ok = (drift <= NA_TAP_SLOP) && (s_press.path <= NA_TAP_PATH);

    /* time_ms 为 0 表示这一版后端没给时基：跳过时长判定，只要求按下+抬起 */
    if (ok && event->time_ms != 0u && s_press.time_ms != 0u) {
        elapsed = event->time_ms - s_press.time_ms;   /* 无符号，天然处理回绕 */
        if (elapsed < NA_TAP_MIN_MS) ok = 0;
        else if (s_last_tap_ms != 0u &&
                 (event->time_ms - s_last_tap_ms) < NA_TAP_DEBOUNCE) ok = 0;
        if (ok) s_last_tap_ms = event->time_ms;
    }
    if (!ok) return CANOPUS_UI_OK;
    /* 记住这一代已经处理过：紧随其后的 ACTIVATE 属于同一次点击，别再执行一遍 */
    s_pointer_generation = event->generation;
    return na_ui_action(ctx, ui, event->event_id);
}

/*
 * 单页模式（page_count=0）：所有"页面"都渲染到同一个 ui，靠 s_route 区分内容。
 *
 * 为什么不用多页路由（page_count>0 + ctx->ui->route）：多页依赖后端支持
 * route 推/弹栈，若后端 UNSUPPORTED 则整页打不开。单页模式只依赖最核心的
 * tree_begin/commit，最稳。切换"页"就是重画一棵树。
 */
static int32_t on_event(const struct canopus_context_v1 *ctx,
                        struct canopus_ui_context_v1 *ui,
                        const struct canopus_ui_event_v1 *event, void *user)
{
    (void)user;
    if (event == 0) return CANOPUS_UI_ERR_ARGUMENT;

    switch (event->type) {
    case CANOPUS_UI_EVENT_PRESS:
        return on_press(ctx, ui, event);
    case CANOPUS_UI_EVENT_MOVE:
        if (s_press.active)
            s_press.path += abs_i32(event->delta_x) + abs_i32(event->delta_y);
        return CANOPUS_UI_OK;
    case CANOPUS_UI_EVENT_RELEASE:
        return on_release(ctx, ui, event);
    case CANOPUS_UI_EVENT_CANCEL:      /* 手指划出节点 / 被滚动抢走 */
    case CANOPUS_UI_EVENT_SCROLL:
        s_press.active = 0u;
        press_undo(ctx, ui, event->generation);
        return CANOPUS_UI_OK;
    case CANOPUS_UI_EVENT_ACTIVATE:
        /*
         * 一次点击可能同时来 PRESS/RELEASE 和 ACTIVATE。已经靠按下/抬起
         * 处理过的那一次，就不要再吃这个 ACTIVATE，否则一次点击触发两遍。
         *
         * 判据必须是「同一代（generation）里刚处理过」，不能用「曾经见过
         * PRESS」这种永久标志 —— 那会让第一次点击之后的所有 ACTIVATE 都
         * 被丢掉，表现就是页面能打开但再也点不动（LVGL v8 的 Band 9 Pro /
         * Band 10 正是只发 ACTIVATE，一按就锁死）。
         */
        s_diag_activate++;
        if (event->event_id != 0u) s_diag_ev_used++;
        if (s_saw_pointer && event->generation == s_pointer_generation)
            return CANOPUS_UI_OK;
        return na_ui_action(ctx, ui, event->event_id);
    default:
        return CANOPUS_UI_OK;
    }
}

static int32_t on_back(const struct canopus_context_v1 *ctx,
                       struct canopus_ui_context_v1 *ui, void *user)
{
    (void)user;
    if (s_route != NA_ROUTE_MAIN) {
        s_press.active = 0u;
        (void)go_route(ctx, ui, NA_ROUTE_MAIN);
        return 0;   /* 已经处理（弹回主页），别让系统再关一次页面 */
    }
    return 1;  /* 主页返回：交给系统关闭页面 */
}

/* 多页模式：每次 push/pop 之后由固件调进来画目标页（新上下文） */
static int32_t on_resume(const struct canopus_context_v1 *ctx,
                         struct canopus_ui_context_v1 *ui, uint32_t route, void *user)
{
    (void)user;
    s_press.active = 0u;
    s_press.target = 0u;
    s_route = route_from_index(route);
    if (ctx != 0 && ctx->ui != 0) s_caps = ctx->ui->capabilities(ui);
    return render_route(ctx, ui, s_route);
}

/* 多页模式：当前 ui 上下文即将被收回，先清掉手势状态 */
static void on_pause(const struct canopus_context_v1 *ctx, uint32_t route, void *user)
{
    (void)ctx; (void)route; (void)user;
    s_press.active = 0u;
    s_press.target = 0u;
}

/* 单页入口：只依赖 tree_begin/commit，最稳的退路 */
static const struct canopus_ui_entry_v1 s_entry = {
    sizeof(struct canopus_ui_entry_v1),
    NA_ENTRY_NAME,
    on_open,
    on_event,
    on_back,
    0,      /* on_close */
    0,      /* user_data */
    0u,     /* page_count：单页模式，靠 s_route 切换内容 */
    0,      /* on_resume：单页不需要 */
    0,      /* on_pause */
};

/* 多页入口：3 个原生页，跳页由固件页栈推/弹 → 带 push/pop 转场动画 */
static const struct canopus_ui_entry_v1 s_entry_pages = {
    sizeof(struct canopus_ui_entry_v1),
    NA_ENTRY_NAME,
    on_open,
    on_event,
    on_back,
    0,
    0,
    3u,     /* page_count：主页 / 运行日志 / 设置分钟 */
    on_resume,
    on_pause,
};

void na_ui_set_entry(const struct canopus_context_v1 *ctx)
{
    if (ctx == 0 || ctx->ui == 0) return;
    if (s_entry_set) return;
    /* 每次（重新）登记界面时重探一次图标资源：换包重装后不必重启 */
    s_icon_state[0] = 0u;
    s_icon_state[1] = 0u;
    s_press.active = 0u;
    s_press.target = 0u;
    /* 先要转场动画（多页）；后端不认就退回单页 —— 界面一定要能打开。
       但 LVGL v8 后端（Band 9 Pro / Band 10）的 route() 只认管理器自己的
       CANOPUS_MANAGER_ROUTE_*（概览/模块列表/详情/设备信息），模块内部的
       1/2/3 会被当成「模块列表」之类的页面 —— 结果点日志卡不是打开日志页，
       而是把管理器的列表推上来，返回键自然就成了「回上级」。
       所以这类后端一律走单页原地重画：只依赖 tree_begin/commit，
       不会搅乱固件的页栈。判据用 CAP_VISUAL（模块的自由坐标/配色能力），
       缺它就说明是这种语义化后端。 */
    if (NA_HAS(CANOPUS_UI_CAP_VISUAL) &&
        ctx->ui->set_entry(ctx, &s_entry_pages) == CANOPUS_UI_OK) {
        s_page_mode = 1u;
        s_entry_set = 1;
        return;
    }
    if (ctx->ui->set_entry(ctx, &s_entry) == CANOPUS_UI_OK) {
        s_page_mode = 0u;
        s_entry_set = 1;
    }
}

void na_ui_clear_entry(const struct canopus_context_v1 *ctx)
{
    if (ctx == 0 || ctx->ui == 0) return;
    if (!s_entry_set) return;
    (void)ctx->ui->set_entry(ctx, 0);
    s_entry_set = 0;
    s_page_mode = 0u;
}