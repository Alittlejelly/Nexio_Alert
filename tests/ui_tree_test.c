/*
 * ui_tree_test.c — 模块界面的宿主机自测（不参与模块构建）。
 *
 * 直接 include ../src/na_ui.c，用真实的 SDK（runtime/ui/canopus_ui.c）
 * 建树，再用一个「会挑刺」的假后端模拟 manager/target/canopus_ui_host.c
 * 的 host_validate() 规则。覆盖的是在设备上会直接变成黑屏的那几类问题：
 *
 *   - 节点 key 重复（DUP_KEY，实测踩过，整页纯黑）
 *   - 节点数 / 深度 / 字符串容量超限
 *   - 后端不支持的节点类型（ICON 之类）或非法字段组合
 *     （stock row 带 padding、grow/shrink、字号不在 0/24/28 且不是 label）
 *   - 树不平衡（少 end／多 end）
 *
 * 另外把设计稿（112:285 / 111:176）的关键坐标钉成断言：
 * 卡片 197 宽、x=7、y=25/148/249，圆角 22，状态色，居中文字的 x。
 */
#include <stdio.h>
#include <string.h>

#include "canopus_ui.h"
#include "canopus_services.h"
#include "na_ui.h"

#include "../src/na_ui.c"   /* 测试与实现同源：直接用 NK_* / on_open / on_event */

static int g_fails;

static void ck(int cond, const char *msg)
{
    if (cond) printf("ok  : %s\n", msg);
    else { printf("FAIL: %s\n", msg); g_fails++; }
}

/* ------------------------------------------------------- 假后端 / 校验 --- */

static int is_row_type(uint16_t t)
{
    return t == CANOPUS_UI_NODE_STATUS_ROW || t == CANOPUS_UI_NODE_BUTTON ||
           t == CANOPUS_UI_NODE_ACTION_ROW || t == CANOPUS_UI_NODE_SWITCH_ROW ||
           t == CANOPUS_UI_NODE_CHECKBOX || t == CANOPUS_UI_NODE_RADIO_ROW;
}
static int is_label_type(uint16_t t)
{
    return t == CANOPUS_UI_NODE_TEXT || t == CANOPUS_UI_NODE_RICH_TEXT;
}
/* 与 host_validate() 的 host_is_* 一致：host 只认这几类节点 */
static int type_supported(uint16_t t)
{
    switch (t) {
    case CANOPUS_UI_NODE_NAVIGATION_PAGE:
    case CANOPUS_UI_NODE_NAVIGATION_HEADER:
    case CANOPUS_UI_NODE_SECTION:
    case CANOPUS_UI_NODE_TEXT:
    case CANOPUS_UI_NODE_RICH_TEXT:
    case CANOPUS_UI_NODE_STATUS_ROW:
    case CANOPUS_UI_NODE_BUTTON:
    case CANOPUS_UI_NODE_ACTION_ROW:
    case CANOPUS_UI_NODE_SWITCH_ROW:
    case CANOPUS_UI_NODE_CHECKBOX:
    case CANOPUS_UI_NODE_RADIO_ROW:
    case CANOPUS_UI_NODE_LIST:
    case CANOPUS_UI_NODE_SCROLL:
    case CANOPUS_UI_NODE_DIALOG:
    case CANOPUS_UI_NODE_DIVIDER:
    case CANOPUS_UI_NODE_SPACER:
    case CANOPUS_UI_NODE_IMAGE:
    case CANOPUS_UI_NODE_PROGRESS:
        return 1;
    default:
        return 0;
    }
}

static int g_applies;

static int32_t apply_check(void *cookie, const struct canopus_ui_snapshot_v1 *s)
{
    uint16_t i, j;
    (void)cookie;

    if (s->node_count == 0u || s->node_count > CANOPUS_UI_MAX_NODES) return -3;
    if (s->nodes[0].type != CANOPUS_UI_NODE_NAVIGATION_PAGE ||
        s->nodes[0].parent != CANOPUS_UI_NO_NODE) return -1;

    for (i = 0; i < s->node_count; i++) {
        const struct canopus_ui_node_v1 *n = &s->nodes[i];
        const struct canopus_ui_layout_v1 *l = &s->layouts[i];
        const struct canopus_ui_visual_v1 *v = &s->visuals[i];

        if (!type_supported(n->type)) return -8;
        /* host_validate：IMAGE 必须有正的宽高 */
        if (n->type == CANOPUS_UI_NODE_IMAGE &&
            (l->width <= 0 || l->height <= 0)) return -1;
        /* key 唯一（DUP_KEY 会让整页黑屏） */
        for (j = 0; j < i; j++) if (s->nodes[j].key == n->key) return -4;
        if (n->key == 0u) return -1;

        /* 深度上限 */
        {
            unsigned depth = 0u;
            uint16_t p = n->parent;
            while (p != CANOPUS_UI_NO_NODE && depth <= CANOPUS_UI_MAX_DEPTH) {
                depth++;
                p = s->nodes[p].parent;
            }
            if (depth > CANOPUS_UI_MAX_DEPTH) return -3;
        }
        /* 字号：只有 label / 带标题的 section 才允许任意字号 */
        if (v->font_px != 0u && v->font_px != 24u && v->font_px != 28u) {
            if (!is_label_type(n->type) &&
                !(n->type == CANOPUS_UI_NODE_SECTION && n->primary_len != 0u))
                return -8;
        }
        /* stock row 不收 padding，且必须是 grow=0 / shrink=1 */
        if (is_row_type(n->type) &&
            (l->padding_left != 0 || l->padding_right != 0 ||
             l->padding_top != 0 || l->padding_bottom != 0)) return -8;
        if (l->grow != 0u || l->shrink != 1u) return -8;
        if (v->scroll_y != 0) return -8;
    }
    g_applies++;
    return 0;
}

static uint32_t g_caps = CANOPUS_UI_CAP_EXTENDED_COMPONENTS | CANOPUS_UI_CAP_STYLE |
                         CANOPUS_UI_CAP_LAYOUT | CANOPUS_UI_CAP_VISUAL |
                         CANOPUS_UI_CAP_FONT | CANOPUS_UI_CAP_IMAGE |
                         CANOPUS_UI_CAP_VALUES | CANOPUS_UI_CAP_NAVIGATION_HEADER;

static uint32_t caps_get(const struct canopus_ui_context_v1 *c)
{
    (void)c;
    return g_caps;
}

/* 后端描述符必须活得比 context 长：canopus_ui_context_init 只存指针。
 * 注意 control：ui_backend_ok() 要求「声明了 SCROLL/TRANSLATE/CAPTURE 就必须
 * 带 control」，否则整个 context 都初始化不了（tree_begin 直接 STATE）。 */
static int32_t ui_control_stub(void *ui, uint32_t gen, uint32_t key, uint32_t op,
                               int32_t a, int32_t b, void *out);

static struct canopus_ui_backend_v1 g_backend = {
    sizeof(struct canopus_ui_backend_v1),
    CANOPUS_UI_ABI_MAJOR, CANOPUS_UI_ABI_MINOR,
    0u,                     /* capabilities：setup() 里写入 */
    apply_check,
    ui_control_stub
};

/* 记录模块请求的 route（多页模式）与 translate（按下反馈） */
static uint32_t g_route_req = 99u;
static int g_route_ok;
static canopus_ui_node_id g_tr_key;
static int32_t g_tr_x, g_tr_y;
static uint32_t g_tr_calls;

static int32_t ui_route_stub(const struct canopus_context_v1 *c, uint32_t route)
{
    (void)c;
    g_route_req = route;
    return g_route_ok ? CANOPUS_UI_OK : CANOPUS_UI_ERR_UNSUPPORTED;
}

static int32_t ui_control_stub(void *ui, uint32_t gen, uint32_t key, uint32_t op,
                               int32_t a, int32_t b, void *out)
{
    (void)ui; (void)gen; (void)out;
    if (op == CANOPUS_UI_CONTROL_TRANSLATE) {
        g_tr_key = key; g_tr_x = a; g_tr_y = b; g_tr_calls++;
        return CANOPUS_UI_OK;
    }
    return CANOPUS_UI_ERR_UNSUPPORTED;
}

/* 模拟 UI 心跳：立刻执行排队的任务（按下动画靠它分帧） */
static int32_t ui_post_stub(const struct canopus_context_v1 *c,
                            canopus_ui_task_fn cb, void *ud)
{
    cb(c, ud);
    return CANOPUS_UI_OK;
}

static int32_t ui_control_iface(struct canopus_ui_context_v1 *ui, uint32_t gen,
                                uint32_t key, uint32_t op, int32_t a, int32_t b,
                                void *out)
{
    return ui_control_stub(ui, gen, key, op, a, b, out);
}

static const struct canopus_ui_obj g_ui_iface = {
    .capabilities = caps_get,
    .tree_begin = canopus_ui_tree_begin,
    .tree_commit = canopus_ui_tree_commit,
    .tree_abort = canopus_ui_tree_abort,
    .end = canopus_ui_end,
    .navigation_page = canopus_ui_navigation_page,
    .section = canopus_ui_section,
    .text = canopus_ui_text,
    .status_row = canopus_ui_status_row,
    .button = canopus_ui_button,
    .action_row = canopus_ui_action_row,
    .switch_row = canopus_ui_switch_row,
    .navigation_header = canopus_ui_navigation_header,
    .component = canopus_ui_component,
    .node_set_style = canopus_ui_node_set_style,
    .node_set_layout = canopus_ui_node_set_layout,
    .node_set_visual = canopus_ui_node_set_visual,
    .set_entry = 0,
    .close_page = 0,
    .route = ui_route_stub,
    .control = ui_control_iface,
    .post = ui_post_stub,
};

/* --------------------------------------------------- 注入状态（纯函数） --- */

static int g_started = 1;
static int g_clock_ok = 1;
static int g_sum_count = 2;
static int g_lead = 15;
static const char *g_path = "internal://files/nexio_schedule.json";

static int fn_clock_valid(void) { return g_clock_ok; }
static uint32_t fn_clock_addr(void) { return 0x0C3872B5u; }
static int32_t fn_clock_rc(void) { return 0; }
static int fn_clock_try(void) { return g_clock_ok; }
static int fn_sum_count(void) { return g_sum_count; }
static int fn_sum_lead(void) { return g_lead; }
static int32_t fn_sum_first(void) { return 42; }
static const char *fn_sum_path(void) { return g_path; }
static uint32_t fn_tick(void) { return 7u; }
static uint32_t fn_ok(void) { return 3u; }
static uint32_t fn_fail(void) { return 1u; }
static int32_t fn_get_lead(void) { return 0; }
static void fn_set_lead(int32_t v) { g_lead = v; }

int na_remind_now(int32_t *days, int16_t *minute_of_day)
{
    if (days != 0) *days = 20000;
    if (minute_of_day != 0) *minute_of_day = (int16_t)(14 * 60 + 45);
    return g_clock_ok ? 0 : -1;
}

/* ------------------------------------------------------------- 辅助 --- */

static struct canopus_ui_context_v1 g_uictx;
static struct canopus_context_v1 g_ctx;
static int g_test_pro;
static const char *sys_target_id(const struct canopus_context_v1 *c);
static const struct canopus_system_obj g_sys_iface = { .target_id = sys_target_id };
/*
 * Pro 的假 FS：模拟「包内资源 + 私有目录」两件事
 *   - READ 单段/绝对名 → 包内资源（这里按目标尺寸吐 0x11）
 *   - WRITE             → 私有目录（记到 g_pro_written）
 *   - stat              → 读路径被重定向到包内资源，所以**总是报包内尺寸**
 *     （这正是真机的坑：stat 说存在，LVGL 自己 open 私有目录却是空的）
 */
static uint8_t g_pro_written[2][32768];
static uint32_t g_pro_written_len[2];
static uint32_t g_pro_expect[2];
static int32_t g_pro_read_pos;
static int32_t g_pro_slot_of(const char *path)
{
    if (strstr(path, "pro-ok.bin") != NULL) return 0;
    if (strstr(path, "pro-error.bin") != NULL) return 1;
    return -1;
}
static int32_t fs_pro_stat(const struct canopus_context_v1 *c, const char *path,
                           struct canopus_fs_stat *st)
{
    int32_t slot;
    (void)c;
    memset(st, 0, sizeof(*st));
    slot = g_pro_slot_of(path);
    if (slot < 0) return CANOPUS_SVC_ERR_NOTFOUND;
    st->size = g_pro_expect[slot];     /* 重定向：永远报包内那份的尺寸 */
    return 0;
}
static int32_t fs_pro_open(const struct canopus_context_v1 *c, const char *path, uint32_t flags)
{
    int32_t slot;
    (void)c;
    slot = g_pro_slot_of(path);
    if (slot < 0) return -1;
    if (flags == CANOPUS_FS_READ) { g_pro_read_pos = 0; return slot == 0 ? 5 : 6; }
    if (flags == CANOPUS_FS_WRITE) { g_pro_written_len[slot] = 0u; return slot == 0 ? 7 : 8; }
    return -1;
}
static int32_t fs_pro_read(const struct canopus_context_v1 *c, int32_t fd, void *buf, uint32_t size)
{
    int32_t slot = (fd == 6);
    uint32_t left, n;
    (void)c;
    if (fd != 5 && fd != 6) return -1;
    left = g_pro_expect[slot] - (uint32_t)g_pro_read_pos;
    n = size < left ? size : left;
    memset(buf, 0x11, n);
    g_pro_read_pos += (int32_t)n;
    return (int32_t)n;
}
static int32_t fs_pro_write(const struct canopus_context_v1 *c, int32_t fd, const void *buf, uint32_t size)
{
    int32_t slot = (fd == 8);
    (void)c;
    if (fd != 7 && fd != 8) return -1;
    if (g_pro_written_len[slot] + size > sizeof(g_pro_written[slot])) return -1;
    memcpy(g_pro_written[slot] + g_pro_written_len[slot], buf, size);
    g_pro_written_len[slot] += size;
    return (int32_t)size;
}
static int32_t fs_pro_close(const struct canopus_context_v1 *c, int32_t fd) { (void)c; (void)fd; return 0; }
static int32_t fs_pro_data_path(const struct canopus_context_v1 *c, char *buf, uint32_t cap)
{ const char *root="/data/canopus/m.nexio_alert"; size_t n=strlen(root); (void)c; if(n+1u>cap)return -1; memcpy(buf,root,n+1u); return (int32_t)n; }
static const struct canopus_fs_obj g_pro_fs = { .open = fs_pro_open, .read = fs_pro_read,
    .write = fs_pro_write, .close = fs_pro_close, .stat = fs_pro_stat,
    .get_data_path = fs_pro_data_path };
static const struct canopus_system_obj g_pro_system = {
    .target_id = sys_target_id,
};
static void fill_test_target(struct canopus_context_v1 *c)
{
    c->target_id = g_test_pro ? "xiaomi-band-10-pro-3.101.043" : "xiaomi-band-11-4.100.155";
    if (g_test_pro) { c->system = &g_pro_system; c->fs = &g_pro_fs; }
}

static void setup(void)
{
    g_backend.capabilities = g_caps;
    (void)canopus_ui_context_init(&g_uictx, &g_backend, 0, 0, 0);
    memset(&g_ctx, 0, sizeof(g_ctx));
    g_ctx.struct_size = sizeof(g_ctx);
    g_ctx.ui = &g_ui_iface;
    g_ctx.target_id = g_test_pro ? "xiaomi-band-10-pro-3.101.043" : "xiaomi-band-11-4.100.155";
    g_ctx.system = g_test_pro ? &g_pro_system : &g_sys_iface;
    g_ctx.fs = g_test_pro ? &g_pro_fs : 0;

    na_ui_bind(0, 0, &g_started);
    na_ui_bind_clock(fn_clock_valid, fn_clock_addr, fn_clock_rc);
    na_ui_bind_clock_try(fn_clock_try);
    na_ui_bind_summary(fn_sum_count, fn_sum_lead, fn_sum_first);
    na_ui_bind_summary_path(fn_sum_path);
    na_ui_bind_diag(fn_tick, fn_ok, fn_fail);
    na_ui_bind_settings(fn_get_lead, fn_set_lead);
}

static const struct canopus_ui_snapshot_v1 *snap(void)
{
    return canopus_ui_current(&g_uictx);
}

static uint16_t find_key(const struct canopus_ui_snapshot_v1 *s, uint32_t key)
{
    uint16_t i;
    for (i = 0; i < s->node_count; i++) if (s->nodes[i].key == key) return i;
    return CANOPUS_UI_NO_NODE;
}

static int has_key(uint32_t key)
{
    return find_key(snap(), key) != CANOPUS_UI_NO_NODE;
}

static void text_of(uint32_t key, char *out, uint32_t cap)
{
    const struct canopus_ui_snapshot_v1 *s = snap();
    uint16_t i = find_key(s, key);
    uint32_t n = 0;
    out[0] = '\0';
    if (i == CANOPUS_UI_NO_NODE) return;
    while (n + 1u < cap && n < s->nodes[i].primary_len) {
        out[n] = s->strings[s->nodes[i].primary_off + n];
        n++;
    }
    out[n] = '\0';
}

/* --------------------------------------------------- 事件注入（点击用） --- */

static int32_t ev_send(uint32_t type, uint32_t key, uint32_t event_id,
                       uint32_t t, int32_t x, int32_t y, int32_t dx, int32_t dy)
{
    struct canopus_ui_event_v1 ev;
    memset(&ev, 0, sizeof(ev));
    ev.struct_size = sizeof(ev);
    ev.type = type;
    ev.key = key;
    ev.event_id = event_id;
    ev.time_ms = t;
    ev.x = x;
    ev.y = y;
    ev.delta_x = dx;
    ev.delta_y = dy;
    return on_event(&g_ctx, &g_uictx, &ev, 0);
}

static int32_t press(uint32_t key, uint32_t event_id, uint32_t t)
{
    return ev_send(CANOPUS_UI_EVENT_PRESS, key, event_id, t, 40, 200, 0, 0);
}

static int32_t move_by(int32_t dx, int32_t dy)
{
    return ev_send(CANOPUS_UI_EVENT_MOVE, 0u, 0u, 0u,
                   40 + dx, 200 + dy, dx, dy);
}

static int32_t release(uint32_t key, uint32_t event_id, uint32_t t,
                       int32_t dx, int32_t dy)
{
    return ev_send(CANOPUS_UI_EVENT_RELEASE, key, event_id, t,
                   40 + dx, 200 + dy, dx, dy);
}

static int32_t fire_activate(uint32_t event_id)
{
    return ev_send(CANOPUS_UI_EVENT_ACTIVATE, 0u, event_id, 0u, 0, 0, 0, 0);
}

/* 一次完整的「按下 → 抬起」：默认按住 150ms，位移 dx */
static int32_t tap(uint32_t key, uint32_t event_id, uint32_t dx, uint32_t t)
{
    int32_t rc = press(key, event_id, t);
    if (rc != CANOPUS_UI_OK) return rc;
    return release(key, event_id, t + 150u, (int32_t)dx, 0);
}

/* ------------------------------------------------- 假 FS（图标物化用） --- */

/*
 * 模拟 Supervisor 的 FS 行为：读「模块目录 + 单段文件名」时会重定向到打包资源
 * （svc_fs_bundled_path），写则落在模块目录的真实路径上。这里把「重定向后的
 * 资源」当成一份内存里的 blob：只有 <root>/status-*.bin 可读，
 * <root>/assets/status-*.bin 可写，其余一律 NOTFOUND。
 */
#define FAKE_ROOT "/data/canopus/m.nexio_alert"

#define T_ICON_MAX 32768u   /* 两枚位图里较大的那份（ARGB8888 85×91 = 30952） */
static const char *sys_target_id(const struct canopus_context_v1 *c) { (void)c; return g_test_pro ? "xiaomi-band-10-pro-3.101.043" : "xiaomi-band-11-4.100.155"; }
static uint8_t g_res[2][T_ICON_MAX];       /* 磁盘上的 .bin，用来和 ELF 里的比对 */
static uint8_t g_written[2][T_ICON_MAX];
static uint32_t g_written_len[2];
static uint32_t g_pos;                     /* 读位置 */
static int g_mkdir_calls;

static int32_t fs_get_data_path(const struct canopus_context_v1 *c, char *buf, uint32_t cap)
{
    uint32_t n = (uint32_t)strlen(FAKE_ROOT);
    (void)c;
    if (n + 1u > cap) return -1;
    memcpy(buf, FAKE_ROOT, n + 1u);
    return (int32_t)n;
}

/* 模拟 Supervisor 的 svc_fs_resolve()：相对名挂到模块私有目录下，而且
 * **只有相对名写入**才顺手建目录（svc_fs_ensure 只看相对名填的 ensure）。 */
static int fs_resolve(const char *path, char *out, size_t cap, int for_write)
{
    uint32_t rl = (uint32_t)strlen(FAKE_ROOT);
    if (path[0] == '/') {
        if (strncmp(path, FAKE_ROOT, rl) != 0) return 0;
        if (strlen(path) + 1u > cap) return 0;
        strcpy(out, path);
        return 1;
    }
    if (rl + 1u + strlen(path) + 1u > cap) return 0;
    strcpy(out, FAKE_ROOT);
    out[rl] = '/';
    strcpy(out + rl + 1u, path);
    if (for_write) g_mkdir_calls++;   /* 建私有目录这一步 */
    return 1;
}

/* 位图槽位：Band 11 用 status-*，Band 10 Pro 用 pro-*（同一份写入缓冲） */
static int icon_slot_of(const char *path)
{
    static const char *const names[2][2] = {
        { "/status-ok.bin", "/pro-ok.bin" },
        { "/status-err.bin", "/pro-error.bin" },
    };
    int i, s;
    for (i = 0; i < 2; i++) {
        for (s = 0; s < 2; s++) {
            if (strcmp(path, names[i][s]) == 0) return i;
        }
    }
    return -1;
}

static int32_t fs_stat(const struct canopus_context_v1 *c, const char *path,
                       struct canopus_fs_stat *st)
{
    uint32_t rl = (uint32_t)strlen(FAKE_ROOT);
    char full[256];
    int slot;
    (void)c;
    if (!fs_resolve(path, full, sizeof(full), 0)) return -2;
    slot = icon_slot_of(full + rl);
    if (slot < 0) return -2;
    if (g_written_len[slot] == 0u) return -2;      /* 还没写 */
    memset(st, 0, sizeof(*st));
    st->size = g_written_len[slot];
    return 0;
}

static int32_t fs_open(const struct canopus_context_v1 *c, const char *path, uint32_t flags)
{
    uint32_t rl = (uint32_t)strlen(FAKE_ROOT);
    char full[256];
    int slot;
    (void)c;
    if (!fs_resolve(path, full, sizeof(full), flags == CANOPUS_FS_WRITE)) return -1;
    slot = icon_slot_of(full + rl);
    if (flags == CANOPUS_FS_READ) {
        g_pos = 0;
        return slot < 0 ? -1 : (slot == 0 ? 1 : 2);
    }
    if (flags == CANOPUS_FS_WRITE) {
        if (slot < 0) return -1;
        g_written_len[slot] = 0u;
        return slot == 0 ? 3 : 4;
    }
    return -1;
}

/* 故意只给一部分，逼调用方处理短读/短写 */
static int32_t fs_read(const struct canopus_context_v1 *c, int32_t fd, void *buf, uint32_t size)
{
    const uint8_t *src;
    uint32_t left, n;
    int i;
    (void)c;
    if (fd != 1 && fd != 2) return -1;
    i = (fd == 2);
    src = g_res[i];
    left = (uint32_t)na_icon_blobs[i].size - g_pos;
    n = size < left ? size : left;
    if (n > 61u) n = 61u;
    memcpy(buf, src + g_pos, n);
    g_pos += n;
    return (int32_t)n;
}

static int32_t fs_write(const struct canopus_context_v1 *c, int32_t fd, const void *buf, uint32_t size)
{
    uint32_t n;
    int i;
    (void)c;
    if (fd != 3 && fd != 4) return -1;
    i = (fd == 4);
    n = size;
    if (n > 53u) n = 53u;
    if (g_written_len[i] + n > (uint32_t)na_icon_blobs[i].size) return -1;
    memcpy(g_written[i] + g_written_len[i], buf, n);
    g_written_len[i] += n;
    return (int32_t)n;
}

static int32_t fs_close(const struct canopus_context_v1 *c, int32_t fd) { (void)c; (void)fd; return 0; }

static int32_t fs_mkdir(const struct canopus_context_v1 *c, const char *path)
{
    uint32_t rl = (uint32_t)strlen(FAKE_ROOT);
    (void)c;
    if (strncmp(path, FAKE_ROOT, rl) == 0 && path[rl] == '\0') return 0;
    return -1;
}

static const struct canopus_fs_obj g_fake_fs = {
    .open = fs_open,
    .read = fs_read,
    .write = fs_write,
    .close = fs_close,
    .stat = fs_stat,
    .mkdir = fs_mkdir,
    .get_data_path = fs_get_data_path,
};

/* 把真实的包内图标读进假 FS（测试与产物用同一份二进制） */
static int load_resources(void)
{
    FILE *f;
    int i;
    for (i = 0; i < 2; i++) {
        const char *path = i ? "assets/ui/status-err.bin" : "assets/ui/status-ok.bin";
        size_t n;
        f = fopen(path, "rb");
        if (f == 0) { printf("FAIL: 打不开 %s（请在工程根目录运行）\n", path); g_fails++; return 0; }
        n = fread(g_res[i], 1, sizeof(g_res[i]), f);
        fclose(f);
        if (n != (size_t)na_icon_blobs[i].size) {
            printf("FAIL: %s 大小 %u != %u\n", path, (unsigned)n,
                   (unsigned)na_icon_blobs[i].size);
            g_fails++;
            return 0;
        }
    }
    return 1;
}

/* --------------------------------------------------------------- 用例 --- */

int main(void)
{
    char buf[128];
    int32_t rc;

    /* ---- 1. 主页「运行中」：按设计稿 112:285 ---- */
    setup();
    rc = on_open(&g_ctx, &g_uictx, 0);
    ck(rc == CANOPUS_UI_OK, "主页（运行中）提交成功");
    ck(snap() != 0 && snap()->node_count <= CANOPUS_UI_MAX_NODES, "节点数在 32 以内");

    text_of(NK_NAME, buf, sizeof(buf));
    ck(strcmp(buf, "运行中") == 0, "状态字＝运行中");
    text_of(NK_TIME, buf, sizeof(buf));
    ck(strcmp(buf, "14:45") == 0, "时间＝14:45（HH:MM）");
    text_of(NK_CLOCK, buf, sizeof(buf));
    ck(strcmp(buf, "系统时间校准") == 0, "副标题＝系统时间校准");
    text_of(NK_REMIND_L1, buf, sizeof(buf));
    ck(strcmp(buf, "提醒") == 0, "提醒卡第一行＝提醒");
    text_of(NK_REMIND_L2, buf, sizeof(buf));
    ck(strcmp(buf, "提前15分钟") == 0, "提醒卡第二行＝提前15分钟");
    text_of(NK_LOG_LABEL, buf, sizeof(buf));
    ck(strcmp(buf, "查看运行日志") == 0, "日志卡＝查看运行日志");

    {   /* 卡片几何 = 设计稿（212 宽画布，内容区 y 偏移 72） */
        const struct canopus_ui_snapshot_v1 *s = snap();
        uint16_t i;
        i = find_key(s, NK_STATUS);
        ck(i != CANOPUS_UI_NO_NODE && s->visuals[i].flags & CANOPUS_UI_VISUAL_FLAG_ABSOLUTE,
           "状态卡绝对定位");
        ck(s->visuals[i].x == 7 && s->visuals[i].y == 25, "状态卡 x=7 y=97-72=25");
        ck(s->layouts[i].width == 197 && s->layouts[i].height == 112, "状态卡 197×112（比设计稿矮 10）");
        ck(s->styles[i].corner_radius == 22, "状态卡圆角 22");
        ck(s->visuals[i].background_rgb == NA_C_OK_BG, "状态卡＝运行中绿");

        i = find_key(s, NK_REMIND);
        ck(s->visuals[i].y == 148 && s->layouts[i].height == 90, "提醒卡 y=220-72 高 90");
        i = find_key(s, NK_LOG_CARD);
        ck(s->visuals[i].y == 249 && s->layouts[i].height == 48, "日志卡 y=321-72 高 48");

        /* 没有位图时徽标整个不画（圆环兜底已按需求移除）：
           不再创建 NK_BADGE / NK_GLYPH 任何节点，位置留白。 */
        ck(find_key(s, NK_BADGE) == CANOPUS_UI_NO_NODE, "没有位图时不画徽标");
        ck(find_key(s, NK_GLYPH) == CANOPUS_UI_NO_NODE, "不再有圆环兜底节点");

        i = find_key(s, NK_NAME);
        ck(s->visuals[i].font_px == 27, "状态字 27px");
        i = find_key(s, NK_TIME);
        ck(s->visuals[i].font_px == 23, "时间 23px");
        i = find_key(s, NK_CLOCK);
        ck(s->visuals[i].font_px == 17, "副标题 17px");
        i = find_key(s, NK_CLOCK);
        ck(s->visuals[i].foreground_rgb == NA_C_CLOCK_OK, "副标题＝75% 白压平（绿底）");

        /* 加粗：同一段字在 x+1 再画一层（界面 ABI 没有字重，见 put_text_bold） */
        {
            static const canopus_ui_node_id base[3] = { NK_NAME, NK_TIME, NK_CLOCK };
            int k;
            for (k = 0; k < 3; k++) {
                uint16_t a = find_key(s, base[k]);
                uint16_t b = find_key(s, base[k] + NK_DUP_OFF);
                ck(a != CANOPUS_UI_NO_NODE && b != CANOPUS_UI_NO_NODE &&
                   s->nodes[b].type == CANOPUS_UI_NODE_TEXT &&
                   s->visuals[b].x == s->visuals[a].x + 1 &&
                   s->visuals[b].y == s->visuals[a].y &&
                   s->visuals[b].foreground_rgb == s->visuals[a].foreground_rgb,
                   "状态卡文字都有 +1px 的加粗副本");
            }
        }

        /* 居中：设计稿 提醒 x=73.5 / 提前15分钟 x=35 / 查看运行日志 x=23.5 */
        i = find_key(s, NK_REMIND_L1);
        ck(s->visuals[i].x == 73, "「提醒」居中 x≈73.5");
        i = find_key(s, NK_REMIND_L2);
        ck(s->visuals[i].x == 36, "「提前15分钟」居中 x≈35");
        i = find_key(s, NK_LOG_LABEL);
        ck(s->visuals[i].x == 23, "「查看运行日志」居中 x≈23.5");

        /* 接收层：透明、可点、与卡片同尺寸 */
        i = find_key(s, NK_REMIND_TP);
        ck(i != CANOPUS_UI_NO_NODE && s->styles[i].background == CANOPUS_UI_COLOR_TRANSPARENT,
           "提醒卡接收层透明");
        ck(s->nodes[i].event_id == EV_REMIND && s->styles[i].variant == CANOPUS_UI_VARIANT_PLAIN,
           "提醒卡接收层事件 21、无箭头");
        i = find_key(s, NK_LOG_TP);
        ck(s->nodes[i].event_id == EV_LOG, "日志卡接收层事件 30");
    }

    /* ---- 2. 主页「错误」：按设计稿 111:176 ---- */
    g_clock_ok = 0;
    g_started = 0;
    rc = on_open(&g_ctx, &g_uictx, 0);
    ck(rc == CANOPUS_UI_OK, "主页（错误）提交成功");
    text_of(NK_NAME, buf, sizeof(buf));
    ck(strcmp(buf, "错误") == 0, "状态字＝错误");
    {
        const struct canopus_ui_snapshot_v1 *s = snap();
        /* 错误态同样不画徽标（圆环兜底已移除，位图不可用就留白） */
        ck(find_key(s, NK_BADGE) == CANOPUS_UI_NO_NODE &&
           find_key(s, NK_GLYPH) == CANOPUS_UI_NO_NODE,
           "错误态也不画徽标");
    }
    text_of(NK_CLOCK, buf, sizeof(buf));
    ck(strcmp(buf, "缺少时间基准") == 0, "无时钟时副标题改说缺少时间基准");
    text_of(NK_TIME, buf, sizeof(buf));
    ck(strcmp(buf, "无基准") == 0, "无时钟时时间显示无基准");
    {
        const struct canopus_ui_snapshot_v1 *s = snap();
        uint16_t i = find_key(s, NK_STATUS);
        ck(s->visuals[i].background_rgb == NA_C_ERR_BG, "状态卡＝错误红");
        i = find_key(s, NK_TIME);
        ck(s->visuals[i].foreground_rgb == NA_C_TIME,
           "错误态时间色 NA_C_TIME（Band 11 保持原配色）");
    }

    /* ---- 2b. 错误态但时钟正常（设计稿 111:176 就是这个组合） ---- */
    g_clock_ok = 1;
    g_started = 1;
    g_sum_count = -1;          /* 没有课表 → 运行中判据不成立 */
    rc = on_open(&g_ctx, &g_uictx, 0);
    ck(rc == CANOPUS_UI_OK, "主页（错误 / 时钟正常）提交成功");
    text_of(NK_TIME, buf, sizeof(buf));
    ck(strcmp(buf, "14:45") == 0, "错误态仍显示真实时间");
    text_of(NK_CLOCK, buf, sizeof(buf));
    ck(strcmp(buf, "系统时间校准") == 0, "错误态副标题仍是系统时间校准");
    g_sum_count = 2;

    /* ---- 3. 运行日志页（用「按下→抬起」走一次点击） ---- */
    g_clock_ok = 1;
    g_started = 1;
    rc = on_open(&g_ctx, &g_uictx, 0);
    {
        rc = tap(NK_LOG_TP, EV_LOG, 0u, 500u);
        ck(rc == CANOPUS_UI_OK, "日志页提交成功");
        ck(has_key(NK_LOG_ROOT) && has_key(NK_LOG_L4), "日志页四个分区都在");
        {
            const struct canopus_ui_snapshot_v1 *s = snap();
            uint16_t i;
            /*
             * 折行布局：每个字段 = 标题 TEXT + 内容 TEXT（给宽度所以会折行），
             * 内容行高固定为两行，避免自适应叠字。
             */
            for (i = 0; i < 4; i++) {
                uint16_t kt = find_key(s, NK_LOG_L1 + i);
                uint16_t kv = find_key(s, NK_LOG_V1 + i);
                ck(kt != CANOPUS_UI_NO_NODE && kv != CANOPUS_UI_NO_NODE &&
                   s->nodes[kt].type == CANOPUS_UI_NODE_TEXT &&
                   s->nodes[kv].type == CANOPUS_UI_NODE_TEXT,
                   "日志页第 1-4 项都是「标题 + 内容」两个 TEXT");
                ck(s->layouts[kv].width == 197 - 2 * 10 &&
                   s->layouts[kv].height == (NA_LOG_FONT_B11 + 8) * 2,
                   "内容行给了宽度（197-20）与两行高度 → 长内容折行显示");
            }
            i = find_key(s, NK_LOG_L1);
            text_of(NK_LOG_L1, buf, sizeof(buf));
            ck(strcmp(buf, "摘要") == 0, "第一行标题＝摘要");
            text_of(NK_LOG_V1, buf, sizeof(buf));
            ck(strstr(buf, "提前") != 0 && (strstr(buf, " 节") != 0 || strstr(buf, "无") != 0),
               "第一行内容＝节数 + 提前量");
            text_of(NK_LOG_L2, buf, sizeof(buf));
            ck(strcmp(buf, "源") == 0, "第二行标题＝源");
            text_of(NK_LOG_V2, buf, sizeof(buf));
            ck(strncmp(buf, "nexio_schedule.json", 19) == 0 || strncmp(buf, "未找到", 9) == 0,
               "第二行只显示文件名，不把整条路径铺满");
            text_of(NK_LOG_L3, buf, sizeof(buf));
            ck(strcmp(buf, "时钟") == 0, "第三行标题＝时钟");
            text_of(NK_LOG_V3, buf, sizeof(buf));
            ck(strstr(buf, " · tick ") != 0, "第三行内容＝时钟 + tick 计数");
            text_of(NK_LOG_L4, buf, sizeof(buf));
            ck(strcmp(buf, "探针") == 0, "第四行标题＝探针");
            text_of(NK_LOG_V4, buf, sizeof(buf));
            ck(strstr(buf, "净") == buf && strstr(buf, " 图标 ") != 0,
               "第四行内容＝点击计数 + 探针 + 徽标");
        }
        /* 返回主页 */
        rc = on_back(&g_ctx, &g_uictx, 0);
        ck(rc == CANOPUS_UI_OK && has_key(NK_STATUS), "返回键回到主页");
    }

    /* ---- 3b. 误触防护：短促接触 / 拖动都不算点击 ---- */
    {
        int32_t r1, r2;

        s_last_tap_ms = 0u;              /* 清掉防抖基准，免得干扰这一组 */
        r1 = press(NK_REMIND_TP, EV_REMIND, 1000u);       /* 只碰了 20ms */
        (void)r1;
        (void)release(NK_REMIND_TP, EV_REMIND, 1020u, 0, 0);
        ck(has_key(NK_STATUS), "接触 20ms（擦过）不跳页");

        r2 = press(NK_REMIND_TP, EV_REMIND, 2000u);       /* 按住 200ms 但拖动 */
        (void)r2;
        ck(move_by(60, 0) == CANOPUS_UI_OK, "PRESSING 事件被接受");
        (void)release(NK_REMIND_TP, EV_REMIND, 2200u, 60, 0);
        ck(has_key(NK_STATUS), "按下后拖走 60px 不算点击");

        r2 = press(NK_REMIND_TP, EV_REMIND, 3000u);       /* 正常点击 */
        (void)r2;
        (void)release(NK_REMIND_TP, EV_REMIND, 3150u, 0, 0);
        ck(has_key(NK_MIN_ROOT), "按下 150ms 后抬起＝一次点击");

        /* 已经能看到按下/抬起后，单独来一个 ACTIVATE 不能再触发一次 */
        (void)on_back(&g_ctx, &g_uictx, 0);
        (void)fire_activate(EV_LOG);
        ck(has_key(NK_STATUS), "有按下/抬起时忽略 ACTIVATE（不重复触发）");
    }

    /* ---- 4. 设置分钟页（设计稿 118:494：5 行、点一行即生效） ---- */
    {
        int i;
        int32_t before = current_lead();
        rc = tap(NK_REMIND_TP, EV_REMIND, 0u, 4000u);
        ck(rc == CANOPUS_UI_OK, "设置分钟页提交成功（无 DUP_KEY）");
        for (i = 0; i < NA_MIN_OPT_COUNT; i++) {
            if (!has_key(NK_MIN_OPT + (uint32_t)i)) break;
        }
        ck(i == NA_MIN_OPT_COUNT && NA_MIN_OPT_COUNT == 5, "5 行原生列表行都在");
        {   /* 每行都是原生 ACTION_ROW：整行可点，不再有独立接收层 */
            const struct canopus_ui_snapshot_v1 *s = snap();
            uint16_t k;
            int all_rows = 1;
            for (k = 0; k < (uint16_t)NA_MIN_OPT_COUNT; k++) {
                uint16_t i2 = find_key(s, NK_MIN_OPT + k);
                if (s->nodes[i2].type != CANOPUS_UI_NODE_ACTION_ROW ||
                    s->nodes[i2].event_id != EV_OPT + k) all_rows = 0;
            }
            ck(all_rows, "5 行都是 ACTION_ROW（原生行，整行即命中区）");
            ck(!has_key(NK_MIN_TAP), "不再有透明接收层");
        }
        ck(!has_key(70u + 100u), "设计稿没有确认按钮（旧版的确认 key 已不存在）");

        {   /* 行几何：x=7 宽 197 高 53、行距 61、圆角 24、首行内容 y=13 */
            const struct canopus_ui_snapshot_v1 *s = snap();
            uint16_t r0 = find_key(s, NK_MIN_OPT);
            uint16_t r1 = find_key(s, NK_MIN_OPT + 1u);
            ck(s->visuals[r0].x == 7 && s->visuals[r0].y == 13, "首行 x=7 y=85-72=13");
            ck(s->layouts[r0].width == 197 && s->layouts[r0].height == 53, "行 197×53");
            ck(s->visuals[r1].y == 13 + 61, "行距 61（高 53 + 间距 8）");
            ck(s->styles[r0].corner_radius == 24, "行圆角 24");
            /* 文字由原件自己画（stock 24/28），我们自己只给几何与底色 */
            {
                uint16_t l0 = find_key(s, NK_MIN_OPT);
                char txt[64];
                uint16_t n2 = 0;
                while (n2 + 1u < sizeof(txt) && n2 < s->nodes[l0].primary_len) {
                    txt[n2] = s->strings[s->nodes[l0].primary_off + n2];
                    n2++;
                }
                txt[n2] = '\0';
                ck(strcmp(txt, "5分钟") == 0, "第一行写「5分钟」（设计稿不带空格）");
            }
            /* 当前值那一行是蓝底，其余 #222 */
            {
                uint16_t cur = (uint16_t)NK_MIN_OPT, k;
                for (k = 0; k < (uint16_t)NA_MIN_OPT_COUNT; k++) {
                    if (kMinuteOptions[k] == before) cur = (uint16_t)(NK_MIN_OPT + k);
                }
                ck(s->visuals[find_key(s, cur)].background_rgb == NA_C_SEL,
                   "当前提前量那一行＝选中的蓝底 #3773FF");
            }
        }

        /* 点第 5 行（30 分钟）：直接生效并停留在分钟页 */
        g_lead = 0;
        rc = tap(NK_MIN_OPT + 4u, EV_OPT + 4u, 0, 5000u);
        ck(rc == CANOPUS_UI_OK && g_lead == 30, "点一行就把提前量写成 30 并持久化");
        ck(has_key(NK_MIN_ROOT) && !has_key(NK_STATUS), "点完仍停留在设置分钟页");
        ck(snap()->visuals[find_key(snap(), NK_MIN_OPT + 4u)].background_rgb == NA_C_SEL,
           "点完立即把 30 分钟行标成蓝色");

        /* 再次选择不同分钟：仍停留在本页、选中态切换 */
        rc = tap(NK_MIN_OPT + 2u, EV_OPT + 2u, 0u, 7000u);
        ck(rc == CANOPUS_UI_OK && g_lead == 15 && has_key(NK_MIN_ROOT),
           "改选 15 分钟后仍停留在设置页");
        ck(snap()->visuals[find_key(snap(), NK_MIN_OPT + 2u)].background_rgb == NA_C_SEL &&
           snap()->visuals[find_key(snap(), NK_MIN_OPT + 4u)].background_rgb != NA_C_SEL,
           "新选项变蓝，旧选项取消蓝色");
        (void)on_back(&g_ctx, &g_uictx, 0);
    }

    /* ---- 4b. 老固件/无指针事件时，ACTIVATE 仍要能用（不能点不动） ---- */
    {
        s_saw_pointer = 0u;      /* 模拟后端从不发 PRESS/RELEASE */
        rc = fire_activate(EV_LOG);
        ck(rc == CANOPUS_UI_OK && has_key(NK_LOG_ROOT),
           "没有按下/抬起事件时退回 ACTIVATE 直接生效");
        (void)on_back(&g_ctx, &g_uictx, 0);
    }

    /* ---- 5. 后端能力不足时不能报错（降级而不是黑屏） ---- */
    /* 用 LVGL v8 后端（Band 9 Pro / Band 10）的真实能力位 0x13：
       EXTENDED_COMPONENTS | STYLE | NAVIGATION_HEADER。
       没有 VISUAL/LAYOUT/FONT/IMAGE —— 正是它逼出「文字改行组件」和
       「不画圆环」这两条降级路径。少给 NAVIGATION_HEADER 会让
       navigation_page 直接失败，测不到真正想覆盖的行为。 */
    g_caps = CANOPUS_UI_CAP_EXTENDED_COMPONENTS | CANOPUS_UI_CAP_STYLE |
             CANOPUS_UI_CAP_NAVIGATION_HEADER;
    setup();
    rc = on_open(&g_ctx, &g_uictx, 0);
    ck(rc == CANOPUS_UI_OK, "LVGL v8 能力位（无 VISUAL/LAYOUT）下仍能提交");
    {
        /*
         * LVGL v8 后端（Band 9 Pro / Band 10）的标签槽只有 6 个
         * （CANOPUS_TARGET_UI_MAX_LABELS），超了 apply 直接返回 -1，
         * 表现出来就是整页 rc=-5 BACKEND。这里用「只有扩展组件」的能力位
         * 模拟那类后端，锁住「TEXT 节点不超过 6」这条约束。
         */
        const struct canopus_ui_snapshot_v1 *s = snap();
        uint16_t k;
        uint32_t texts = 0;
        uint32_t rows = 0;
        /* 这个能力位下页面可能直接提交失败（缺 NAVIGATION_HEADER 等），
           snap() 会是 NULL —— 先挡一下，别把测试打成段错误。 */
        if (s == NULL) {
            ck(0, "窄槽后端快照为空（页面未提交）");
        } else {
            for (k = 0; k < s->node_count; k++) {
                if (s->nodes[k].type == CANOPUS_UI_NODE_TEXT) texts++;
                if (s->nodes[k].type == CANOPUS_UI_NODE_ACTION_ROW ||
                    s->nodes[k].type == CANOPUS_UI_NODE_STATUS_ROW ||
                    s->nodes[k].type == CANOPUS_UI_NODE_SWITCH_ROW) rows++;
            }
            /* 文字改由行组件承载（TEXT 节点画不出底色），所以 TEXT 应为 0，
               行数不超过后端 25 行槽位 */
            ck(texts == 0u, "窄槽后端不用裸 TEXT 节点（改行组件承载文字）");
            ck(rows <= 25u, "行组件数量不超过后端行槽上限");
            ck(find_key(s, NK_GLYPH) == CANOPUS_UI_NO_NODE, "窄槽后端不画圆环兜底");
        }
    }
    {
        const struct canopus_ui_snapshot_v1 *s = snap();
        uint16_t i = (s != 0) ? find_key(s, NK_NAME) : CANOPUS_UI_NO_NODE;
        /* 状态卡顶部这几行是没有卡片底的纯文字，用 SECTION 承载
           （行高按文字算，比 84px 的卡片行紧凑）；带底色的文字才用 ACTION_ROW。 */
        ck(s != 0 && i != CANOPUS_UI_NO_NODE &&
           s->nodes[i].type == CANOPUS_UI_NODE_SECTION,
           "窄槽后端状态字由 SECTION 承载（无卡片底）");
    }
    g_caps = CANOPUS_UI_CAP_EXTENDED_COMPONENTS | CANOPUS_UI_CAP_STYLE |
             CANOPUS_UI_CAP_LAYOUT | CANOPUS_UI_CAP_VISUAL | CANOPUS_UI_CAP_FONT |
             CANOPUS_UI_CAP_IMAGE | CANOPUS_UI_CAP_VALUES | CANOPUS_UI_CAP_NAVIGATION_HEADER |
             CANOPUS_UI_CAP_TRANSLATE | CANOPUS_UI_CAP_POINTER_EVENTS;

    /* ---- 6. 徽标位图：资源物化 + IMAGE 节点（「卡片没图标」就卡在这一步） ---- */
    if (load_resources()) {
        setup();
        g_ctx.fs = &g_fake_fs;
        s_icon_state[0] = s_icon_state[1] = 0u;
        na_ui_prepare_assets(&g_ctx);
        ck(s_icon_state[0] == 1u && s_icon_state[1] == 1u, "两份徽标都写成功");
        {   /* ELF 里的位图是异或过的，还原后与磁盘上的 .bin 比对 */
            static uint8_t dec[2][T_ICON_MAX];
            uint32_t i;
            int slot;
            for (slot = 0; slot < 2; slot++) {
                for (i = 0; i < na_icon_blobs[slot].size; i++)
                    dec[slot][i] = na_icon_blobs[slot].data[i] ^ NA_ICON_KEY;
            }
            ck(g_written_len[0] == na_icon_blobs[0].size &&
               memcmp(g_written[0], dec[0], na_icon_blobs[0].size) == 0,
               "写出的 ok 图标与 ELF 里的位图逐字节相同");
            ck(g_written_len[1] == na_icon_blobs[1].size &&
               memcmp(g_written[1], dec[1], na_icon_blobs[1].size) == 0,
               "写出的 err 图标与 ELF 里的位图逐字节相同");
            ck(memcmp(dec[0], g_res[0], na_icon_blobs[0].size) == 0 &&
               memcmp(dec[1], g_res[1], na_icon_blobs[1].size) == 0,
               "ELF 里的位图与 assets/ui/*.bin 一致（生成脚本没跑偏）");
        }
        ck(g_mkdir_calls == 2, "写入用相对名，Supervisor 才建私有目录（两份各一次）");
        ck(strstr(s_icon_path[0], "/status-ok.bin") != 0,
           "交给 LVGL 的是数据目录下的真实文件路径");
        ck(strstr(s_icon_path[0], FAKE_ROOT) == s_icon_path[0],
           "路径是模块目录下的绝对路径");

        rc = on_open(&g_ctx, &g_uictx, 0);
        ck(rc == CANOPUS_UI_OK, "有图标资源时主页仍然提交成功");
        {
            const struct canopus_ui_snapshot_v1 *s = snap();
            uint16_t i = find_key(s, NK_BADGE);
            char path[256];
            ck(i != CANOPUS_UI_NO_NODE && s->nodes[i].type == CANOPUS_UI_NODE_IMAGE,
               "徽标节点是 IMAGE（真的画位图）");
            ck(i != CANOPUS_UI_NO_NODE && s->layouts[i].width == kB11IconFit[0].w &&
               s->layouts[i].height == kB11IconFit[0].h,
               "IMAGE 用位图原尺寸（80×89，不做缩放）");
            ck(i != CANOPUS_UI_NO_NODE &&
               s->visuals[i].flags & CANOPUS_UI_VISUAL_FLAG_ABSOLUTE &&
               s->visuals[i].x == kB11IconFit[0].x && s->visuals[i].y == kB11IconFit[0].y,
               "IMAGE 位于设计稿的 (110,7)");
            ck(find_key(s, NK_GLYPH) == CANOPUS_UI_NO_NODE,
               "用图片时不再画兜底圆环");
            if (i != CANOPUS_UI_NO_NODE) {
                uint32_t n = 0;
                while (n + 1u < sizeof(path) && n < s->nodes[i].primary_len) {
                    path[n] = s->strings[s->nodes[i].primary_off + n];
                    n++;
                }
                path[n] = '\0';
                ck(strcmp(path, s_icon_path[0]) == 0, "IMAGE 的 source 就是物化路径");
            }
        }

        /* 资源没了（老固件无 FS）：徽标不画，页面仍要正常提交 */
        g_ctx.fs = 0;
        s_icon_state[0] = s_icon_state[1] = 0u;
        rc = on_open(&g_ctx, &g_uictx, 0);
        ck(rc == CANOPUS_UI_OK, "没有 FS/资源时主页仍能提交");
        ck(find_key(snap(), NK_BADGE) == CANOPUS_UI_NO_NODE &&
           find_key(snap(), NK_GLYPH) == CANOPUS_UI_NO_NODE,
           "没有 FS/资源时不画徽标（也没有圆环兜底）");
    }

    /* ---- 7. Band 10 Pro 即时设计稿布局 + bundled icon path ---- */
    {
        const struct canopus_ui_snapshot_v1 *s;
        uint16_t i0, i1, i2;
        g_test_pro = 1;
        s_caps = g_caps;
        setup();
        fill_test_target(&g_ctx);
        s_icon_state[0] = s_icon_state[1] = ICON_UNPROBED;
        /* 目标尺寸先告诉假 FS（stat 会一直报这个值，模拟读重定向） */
        g_pro_expect[0] = 12u + 80u * 89u * 4u;
        g_pro_expect[1] = 12u + 85u * 91u * 4u;
        g_pro_written_len[0] = g_pro_written_len[1] = 0u;
        na_ui_prepare_assets(&g_ctx);
        ck(s_icon_state[0] == ICON_OK && s_icon_state[1] == ICON_OK,
           "Pro 徽标：包内资源拷到私有目录后可用");
        ck(g_pro_written_len[0] == g_pro_expect[0] &&
           g_pro_written_len[1] == g_pro_expect[1],
           "Pro 徽标真的落盘（各写成包内那份的字节数，不是只 stat 就交差）");
        ck(strstr(s_icon_path[0], "/data/canopus/m.nexio_alert/pro-ok.bin") != 0,
           "Pro image uses absolute module resource path");
        rc = on_open(&g_ctx, &g_uictx, 0);
        ck(rc == CANOPUS_UI_OK, "Pro 运行中主页提交成功");
        s = snap();
        i0 = find_key(s, NK_STATUS); i1 = find_key(s, NK_REMIND); i2 = find_key(s, NK_LOG_CARD);
        /* 设计稿整屏坐标 62/208/284 → 减内容原点 56 = 6/152/228 */
        ck(s->layouts[i0].width == 328 && s->layouts[i0].height == 138 &&
           s->visuals[i0].x == 4 && s->visuals[i0].y == 6,
           "Pro 状态卡 4,6（设计稿 62 − 内容原点 56）/328×138");
        ck(s->layouts[i1].width == 328 && s->layouts[i1].height == 68 &&
           s->visuals[i1].y == 152, "Pro 提醒卡 4,152/328×68");
        ck(s->layouts[i2].width == 328 && s->layouts[i2].height == 68 &&
           s->visuals[i2].y == 228, "Pro 日志卡 4,228/328×68");
        i0 = find_key(s, NK_ROOT);
        ck(s->layouts[i0].width == 336 && s->layouts[i0].height == 424,
           "Pro 根容器 336×424（480 − 56 页头）");
        i0 = find_key(s, NK_BADGE);
        ck(i0 != CANOPUS_UI_NO_NODE && s->nodes[i0].type == CANOPUS_UI_NODE_IMAGE &&
           s->layouts[i0].width == 80 && s->layouts[i0].height == 89 &&
           s->visuals[i0].x == 230 && s->visuals[i0].y == 8,
           "Pro CheckCircle 图片放在 (230,8) 原尺寸");
        i0 = find_key(s, NK_NAME); i1 = find_key(s, NK_TIME); i2 = find_key(s, NK_CLOCK);
        /* 字号按设计稿字宽反推（汉字推进 = 1em）：30 / 28 / 22；y 再减 4px 墨迹补偿 */
        ck(s->visuals[i0].font_px == 30 && s->visuals[i0].x == 16 && s->visuals[i0].y == 12,
           "Pro 状态标题 30px、x=16 y=12");
        ck(s->visuals[i1].font_px == 28 && s->visuals[i1].y == 66,
           "Pro 时间 28px y=66");
        ck(s->visuals[i2].font_px == 22 && s->visuals[i2].y == 99,
           "Pro 时钟文案 22px y=99");
        /* 提醒卡在设计稿里是单行：左「提醒」、右「提前N分钟」右对齐 */
        {
            uint16_t l1 = find_key(s, NK_REMIND_L1);
            uint16_t l2 = find_key(s, NK_REMIND_L2);
            uint16_t lg = find_key(s, NK_LOG_LABEL);
            ck(s->visuals[l1].x == 19 && s->visuals[l1].y == 16 &&
               s->visuals[l1].font_px == 27,
               "Pro 「提醒」单行靠左 x=19 y=16 27px");
            /* 27px：「提前15分钟」= 4 全角 + 2 半角 = 134 → 328-28-134 = 166 */
            ck(s->visuals[l2].x == 166 && s->visuals[l2].y == 16 &&
               s->visuals[l2].font_px == 27,
               "Pro 「提前15分钟」右对齐 x=166 y=16（右端距边 28）");
            ck(s->visuals[lg].font_px == 27 && s->visuals[lg].y == 17 &&
               s->visuals[lg].x == 83,
               "Pro 「查看运行日志」居中 x=83 y=17");
        }

        /* Error artwork is addressed through the Pro bundled resource path too. */
        g_started = 0; g_sum_count = -1;
        rc = on_open(&g_ctx, &g_uictx, 0);
        ck(rc == CANOPUS_UI_OK, "Pro 错误态主页提交成功");
        i0 = find_key(snap(), NK_BADGE);
        ck(i0 != CANOPUS_UI_NO_NODE && snap()->nodes[i0].type == CANOPUS_UI_NODE_IMAGE &&
           snap()->layouts[i0].width == 85 && snap()->layouts[i0].height == 91 &&
           snap()->visuals[i0].x == 231 && snap()->visuals[i0].y == 8,
           "Pro SealWarning 图片放在 (231,8) 原尺寸");

        /* Pro uses its own native screen geometry for options and keeps the page on selection. */
        g_started = 1; g_sum_count = 2; g_lead = 15;
        (void)on_open(&g_ctx, &g_uictx, 0);
        rc = tap(NK_REMIND_TP, EV_REMIND, 0u, 40000u);
        ck(rc == CANOPUS_UI_OK && has_key(NK_MIN_ROOT), "Pro 进入分钟设置页");
        s = snap();
        i0 = find_key(s, NK_MIN_OPT); i1 = find_key(s, NK_MIN_OPT + 1u);
        ck(s->visuals[i0].x == 4 && s->visuals[i0].y == 12 &&
           s->layouts[i0].width == 328 && s->layouts[i0].height == 68,
           "Pro 分钟行 4,68 /328×68");
        ck(s->visuals[i1].y == 12 + 76, "Pro 分钟行 pitch=76");
        g_lead = 0;
        rc = tap(NK_MIN_OPT + 4u, EV_OPT + 4u, 0u, 42000u);
        ck(rc == CANOPUS_UI_OK && g_lead == 30 && has_key(NK_MIN_ROOT),
           "Pro 选分钟后留在设置页");
        g_test_pro = 0;
    }

    /* ---- 7b. 同族但不同固件 id 的 Pro 也必须走 Pro 版面（前缀匹配） ---- */
    {
        const struct canopus_ui_snapshot_v1 *s;
        uint16_t i0;
        /* 设成 3.101.036：老代码写死 3.101.043，这里会掉到 Band 11 的 197 宽卡片 */
        g_ctx.target_id = "xiaomi-band-10-pro-3.101.036";
        s_icon_state[0] = s_icon_state[1] = ICON_OK;   /* 不关心图标，别让 stat 失败 */
        g_started = 1; g_sum_count = 2; g_clock_ok = 1;
        rc = on_open(&g_ctx, &g_uictx, 0);
        ck(rc == CANOPUS_UI_OK, "同族 Pro id（3.101.036）主页提交成功");
        s = snap();
        i0 = find_key(s, NK_STATUS);
        ck(s->layouts[i0].width == 328 && s->visuals[i0].y == 6,
           "同族 Pro id 也用 328 宽卡片（前缀匹配 xiaomi-band-10-pro）");
        i0 = find_key(s, NK_LOG_CARD);
        ck(s->layouts[i0].height == 68 && s->visuals[i0].y == 228,
           "同族 Pro id 日志卡 y=228");
        /* Band 10 uses the Band 11 narrow-screen layout; Band 9 Pro shares 10 Pro geometry. */
        g_ctx.target_id = "xiaomi-band-10-3.1.33";
        rc = on_open(&g_ctx, &g_uictx, 0);
        ck(rc == CANOPUS_UI_OK, "Band 10 Canopus target 主页提交成功");
        s = snap();
        i0 = find_key(s, NK_STATUS);
        /* Band 11 版面里状态卡 y=25（DS_B11_STATUS_Y，内容原点 68 下的相对值）；
           6 是 Pro 的值（DS_PRO_STATUS_Y = 62-56），不能拿来断言 Band 10。 */
        ck(s->layouts[i0].width == 197 && s->visuals[i0].y == 25,
           "Band 10 target 复用 Band 11 的 197 宽版面");
        g_ctx.target_id = "xiaomi-band-9-pro-3.1.190";
        rc = on_open(&g_ctx, &g_uictx, 0);
        ck(rc == CANOPUS_UI_OK, "Band 9 Pro Canopus target 主页提交成功");
        s = snap();
        i0 = find_key(s, NK_STATUS);
        ck(s->layouts[i0].width == 328 && s->visuals[i0].y == 6,
           "Band 9 Pro target 复用 Pro 的 328 宽版面");
        /* 复位：后续用例按 Band 11 跑 */
        setup();
        s_icon_state[0] = s_icon_state[1] = 0u;
    }

    /* ---- 7c. Pro 包内资源缺失时退回「自己写内嵌位图」 ---- */
    {
        const struct canopus_ui_snapshot_v1 *s;
        uint16_t i0;
        /* 换成假 FS：只有 status- / pro- 的写入缓冲，没有安装器释放的打包资源 */
        g_test_pro = 1;
        setup();
        g_ctx.fs = &g_fake_fs;
        memset(g_written_len, 0, sizeof(g_written_len));
        g_mkdir_calls = 0;
        s_icon_state[0] = s_icon_state[1] = ICON_UNPROBED;
        na_ui_prepare_assets(&g_ctx);
        ck(s_icon_state[0] == ICON_OK && s_icon_state[1] == ICON_OK,
           "Pro 打包资源缺失时改走自己写内嵌位图（不再只剩圆环）");
        ck(strstr(s_icon_path[0], "/pro-ok.bin") != 0 &&
           strstr(s_icon_path[1], "/pro-error.bin") != 0,
           "Pro 回退路径落在模块目录的 pro-*.bin");
        ck(g_mkdir_calls >= 2, "回退写入用相对名，让 Supervisor 顺手建私有目录");
        ck(g_written_len[0] == na_icon_blobs[0].size &&
           g_written_len[1] == na_icon_blobs[1].size,
           "回退写出的字节数与 ELF 里的位图一致");
        g_started = 1; g_sum_count = 2; g_clock_ok = 1;
        rc = on_open(&g_ctx, &g_uictx, 0);
        ck(rc == CANOPUS_UI_OK, "Pro 回退徽标主页仍能提交");
        s = snap();
        i0 = find_key(s, NK_BADGE);
        ck(i0 != CANOPUS_UI_NO_NODE && s->nodes[i0].type == CANOPUS_UI_NODE_IMAGE,
           "Pro 回退时徽标仍是 IMAGE（没掉到圆环兜底）");
        g_test_pro = 0;
        setup();
        s_icon_state[0] = s_icon_state[1] = 0u;
    }

    /* ---- 8. 按下反馈：把卡片往下挪 2px，抬起/取消复原（不提交新树） ---- */
    {
        setup();
        g_ctx.fs = 0;
        s_icon_state[0] = s_icon_state[1] = 0u;
        rc = on_open(&g_ctx, &g_uictx, 0);
        ck(rc == CANOPUS_UI_OK, "主页重新打开（按下反馈）");

        g_tr_calls = 0; g_tr_key = 0; g_tr_y = 0;
        (void)press(NK_REMIND_TP, EV_REMIND, 9000u);
        ck(g_tr_key == NK_REMIND && g_tr_y == NA_PRESS_DY,
           "按下提醒卡：卡片整体下移 2px");
        ck(g_tr_calls >= NA_PRESS_STEPS, "位移是分帧落下的（不止一次 translate）");
        (void)release(NK_REMIND_TP, EV_REMIND, 9150u, 0, 0);
        ck(g_tr_key == NK_REMIND && g_tr_y == 0, "抬起复原位移");

        (void)on_back(&g_ctx, &g_uictx, 0);   /* 从分钟页回主页（单页原地重画） */
        rc = on_open(&g_ctx, &g_uictx, 0);
        ck(rc == CANOPUS_UI_OK, "回到主页");
        g_tr_key = 0; g_tr_y = 0;
        (void)press(NK_LOG_TP, EV_LOG, 9500u);
        ck(g_tr_key == NK_LOG_CARD && g_tr_y == NA_PRESS_DY, "按下日志卡也有位移");
        (void)ev_send(CANOPUS_UI_EVENT_CANCEL, NK_LOG_TP, EV_LOG, 9600u, 40, 200, 0, 0);
        ck(g_tr_key == NK_LOG_CARD && g_tr_y == 0, "取消（手指划出）也复原");
    }

    /* ---- 8. 多页模式：跳页交给固件页栈（转场动画），新树在 on_resume 画 ---- */
    {
        setup();
        g_ctx.fs = 0;
        s_icon_state[0] = s_icon_state[1] = 0u;
        s_page_mode = 1u;
        g_route_ok = 1;
        g_route_req = 99u;
        rc = on_open(&g_ctx, &g_uictx, 0);
        ck(rc == CANOPUS_UI_OK && has_key(NK_STATUS), "多页模式：主页正常");

        rc = tap(NK_LOG_TP, EV_LOG, 0u, 20000u);
        ck(rc == CANOPUS_UI_OK && g_route_req == 1u,
           "点日志卡 → 只请求 route 1（由固件推页带动画）");
        ck(has_key(NK_STATUS) && !has_key(NK_LOG_ROOT),
           "route 之后本页不再原地重画");

        rc = on_resume(&g_ctx, &g_uictx, 1u, 0);
        ck(rc == CANOPUS_UI_OK && has_key(NK_LOG_ROOT), "on_resume(1) 画出运行日志页");

        g_route_req = 99u;
        rc = on_back(&g_ctx, &g_uictx, 0);
        ck(rc == 0 && g_route_req == 0u, "日志页返回 → 请求 route 0（弹页）");
        rc = on_resume(&g_ctx, &g_uictx, 0u, 0);
        ck(rc == CANOPUS_UI_OK && has_key(NK_STATUS), "弹回主页");

        /* 后端不支持 route 时必须退回原地重画，不能点不动 */
        g_route_ok = 0;
        g_route_req = 99u;
        rc = tap(NK_REMIND_TP, EV_REMIND, 0u, 30000u);
        ck(rc == CANOPUS_UI_OK && has_key(NK_MIN_ROOT),
           "route 返回 UNSUPPORTED 时原地重画设置分钟页");
        s_page_mode = 0u;
        g_route_ok = 0;
    }

    printf("\n%s（%d 项失败）\n", g_fails == 0 ? "全部通过" : "有失败", g_fails);
    return g_fails == 0 ? 0 : 1;
}