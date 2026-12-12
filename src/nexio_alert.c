/*
 * nexio_alert.c — Nexio 课程表课前提醒（Canopus target 模块，Band 11 .155）。
 *
 * 做的事只有一件：课前 N 分钟弹一条通知。
 *
 * 数据来源：直接读快应用（Nexio 课程表）写在设备上的缓存，不依赖手机、
 * 不需要蓝牙通道、不在手环上放界面。快应用的 @system.storage 落盘位置
 * 属于平台实现细节，仓库与公开资料都没有确切证据，所以这里按「候选路径
 * 依次探测 + 结果缓存」处理，并把选中的路径写进 KV，之后优先用它。
 *
 * 键值：快应用用 storage.set({key:'nexio.schedule.payload.v2', value:<JSON>})，
 * 值是 v4 整表的 JSON 字符串。各家 KV 引擎可能包一层（比如
 * {"key":...,"value":..."} 或纯文本），所以解析前先做一次「剥壳」。
 */
#include "canopus_module_entry.h"

#include "na_clock.h"
#include "na_json.h"
#include "na_remind.h"
#include "na_schedule.h"
#include "na_summary.h"
#include "na_ui.h"

#define NA_MODULE_ID "nexio_alert"
/* 这两个字符串会随 descriptor 报给系统，必须和 Canopus.toml 的 version 一起改。
 * 之前长期停在 1.9.26 没人发现 —— 界面上看不到它（模块页只显示数据状态）。 */
#define NA_MODULE_VERSION "1.0.0"
#define NA_BUILD_ID "nexio-alert-1.0.0"

/* 课表 JSON 上限。整表通常 20~80 KiB，留到 96 KiB 够一个学期。 */
#define NA_JSON_MAX (96u * 1024u)
/* 缓存文件本身的上限（可能带壳，略放宽） */
#define NA_FILE_MAX (NA_JSON_MAX + 4096u)

#define NA_KV_PATH "cache_path"
#define NA_KV_LEAD "lead_min"

static const struct canopus_context_v1 *s_ctx;

/*
 * 用户设置（存 KV，跨启动保留）：
 *   lead_min  提前量覆盖（分钟，0 = 用课表/手机下发的值）
 *
 * 注意：提醒总开关不在这里 —— 开关在快应用（rpk）里，Canopus 模块默认
 * 就是开启提醒的。模块只负责「到点弹」，不做开关。
 */
static int32_t s_lead_override = 0;

int32_t na_setting_lead_min(void) { return s_lead_override; }

static void settings_load(void)
{
    if (s_ctx == 0 || !canopus_services_has(s_ctx, CANOPUS_SVC_KV, 1)) return;
    {
        int32_t v = s_ctx->kv->get_int(s_ctx, NA_KV_LEAD, 0);
        if (v < 0) v = 0;
        if (v > 120) v = 120;
        s_lead_override = v;
    }
}

void na_setting_set_lead_min(int32_t min)
{
    if (min < 0) min = 0;
    if (min > 120) min = 120;
    s_lead_override = min;
    if (s_ctx != 0 && canopus_services_has(s_ctx, CANOPUS_SVC_KV, 1)) {
        (void)s_ctx->kv->set_int(s_ctx, NA_KV_LEAD, s_lead_override);
    }
}

static struct na_schedule s_schedule;
static char *s_json_buf;
/*
 * 只为了读文件开头那几十字节里的 exportedAt（挑最新文件用）。
 * 独立于 s_json_buf：那个缓冲区装着当前已装载的内容，覆盖会破坏状态。
 *
 * 1024 字节够覆盖 {"exportedAt":13位数字,"payload":{... 的开头。
 * 注意：read_file 在 size > cap 时会整体拒绝（不截断），所以这个值
 * 不是「读多少」，而是「文件不超过这么多才读」——
 * 太小会让所有真实课表（900+ 字）全部 peek 失败，
 * 进而每轮都跑一遍目录遍历，把模块拖死。
 */
#define NA_PEEK_MAX 1024u
static char s_peek_buf[NA_PEEK_MAX];

static char s_active_path[CANOPUS_FS_PATH_MAX];
/* 指向 s_active_path 的只读视图，供诊断界面读取（na_ui_bind 要 const char *volatile *） */
static const char *s_active_path_view = s_active_path;
static int s_started;

/* 候选路径：按命中概率排序。快应用包根目录在 Band 11 上是
 * /data/quickapp/app/，Band 10 Pro 上是 /data/app/；storage 的实现
 * （每键一文件 / 单文件 KV / 数据库）在各固件上不同，所以逐个试。 */
static const char *const kCandidates[] = {
    /*
     * 首选：快应用用 @system.file.writeText 主动导出的 JSON。
     *
     * 这条路是实测出来的：@system.storage 的数据在 /data 下没有任何可读文件
     * （stat 全部 ERR_NOTFOUND），所以由快应用把缓存写出来，模块只读文件。
     *
     * 关键发现：快应用写的是 internal://files/nexio_schedule.json，
     * 而固件的 VFS 能直接接受这个 URI —— 早期能读到课表的版本，
     * 界面「文件」行显示的就是 internal://files/... 本身（不是映射后的
     * /data 路径）。所以这两条要排在最前面：它们是唯一被证实能开的路径。
     */
    /*
     * 真机目录事实（2026-12-11，模块通知打出来的）：
     *   /data 顶层就有 files、cache、mass、tmp —— 正是 Vela 的四个分区名。
     * 也就是说快应用的 internal://files/ 物理上就是 /data/files/。
     * 这四条排最前，其余历史候选继续兜底。
     */
    "/data/files/nexio_schedule.json",
    "/data/cache/nexio_schedule.json",
    "/data/mass/nexio_schedule.json",
    "/data/tmp/nexio_schedule.json",
    "/data/files/com.haooz.chedule/nexio_schedule.json",
    "/data/files/com.haooz.chedule/files/nexio_schedule.json",
    "/data/cache/com.haooz.chedule/nexio_schedule.json",
    "internal://files/nexio_schedule.json",
    "internal://cache/nexio_schedule.json",
    "/data/nexio_schedule.json",
    /*
     * Band 10 Pro：快应用的包根是 /data/app/<包名>/（Band 11 是
     * /data/quickapp/app/）。快应用的 internal://files/ 落盘在包根下的
     * files/ 子目录，所以这两族都要列 —— 2026-12-11 真机故障就是
     * 「11 正常、Pro 上源 未找到」，只剩 /data/quickapp 这一族候选。
     */
    "/data/app/com.haooz.chedule/files/nexio_schedule.json",
    "/data/app/com.haooz.chedule/nexio_schedule.json",
    "/data/app/com.haooz.chedule/cache/nexio_schedule.json",
    "/data/app/files/com.haooz.chedule/files/nexio_schedule.json",
    "/data/app/files/com.haooz.chedule/nexio_schedule.json",
    "/data/quickapp/app/com.haooz.chedule/files/nexio_schedule.json",
    "/data/quickapp/app/com.haooz.chedule/cache/nexio_schedule.json",
    "/data/quickapp/app/com.haooz.chedule/internal/files/nexio_schedule.json",
    "/data/quickapp/app/com.haooz.chedule/internal/cache/nexio_schedule.json",
    "/data/quickapp/files/com.haooz.chedule/nexio_schedule.json",
    "/data/quickapp/cache/com.haooz.chedule/nexio_schedule.json",
    /*
     * 退路：直接读 storage 的落盘文件（实测在这些路径上都不存在，
     * 保留是为了万一某个固件版本确实按文件存）。
     * MI Band（212 屏）用 v3 key，MI Band Pro（336 屏）用 v2。
     */
    "/data/quickapp/app/com.haooz.chedule/storage/nexio.schedule.payload.v3",
    "/data/quickapp/app/com.haooz.chedule/data/nexio.schedule.payload.v3",
    "/data/quickapp/app/com.haooz.chedule/nexio.schedule.payload.v3",
    "/data/quickapp/app/com.haooz.chedule/storage/nexio.schedule.payload.v2",
    "/data/quickapp/app/com.haooz.chedule/data/nexio.schedule.payload.v2",
    "/data/quickapp/app/com.haooz.chedule/nexio.schedule.payload.v2",
    "/data/quickapp/app/com.haooz.chedule/storage/storage.db",
    "/data/quickapp/app/com.haooz.chedule/local/nexio.schedule.payload.v3",
    /* 老一代路径 */
    "/data/app/com.haooz.chedule/storage/nexio.schedule.payload.v3",
    "/data/app/com.haooz.chedule/nexio.schedule.payload.v2",
    /* Vela 常见：按包名的 KV 目录 */
    "/data/storage/quickapp/com.haooz.chedule/nexio.schedule.payload.v3",
    "/data/misc/storage/com.haooz.chedule/nexio.schedule.payload.v3",
};

/* 摘要文件路径：快应用「课前提醒开关」打开时写出的「今天剩余的课」。
 * 与整表导出同目录，固定文件名，模块按此读。 */
#define NA_SUMMARY_NAME "nexio_alert_summary.json"
static const char *const kSummaryCandidates[] = {
    /*
     * 首选：整表实测落盘的真实目录（internal://files/ 映射到这里）。
     * 真机确认整表路径是 /data/quickapp/files/com.haooz.chedule/files/nexio_schedule.json，
     * 所以摘要写同目录的 nexio_alert_summary.json 模块就能读到。
     */
    "/data/quickapp/files/com.haooz.chedule/files/nexio_alert_summary.json",
    "/data/quickapp/files/com.haooz.chedule/nexio_alert_summary.json",
    /* Vela 分区直挂 /data 根下（见 kCandidates 的同一段说明） */
    "/data/files/nexio_alert_summary.json",
    "/data/cache/nexio_alert_summary.json",
    "/data/mass/nexio_alert_summary.json",
    "/data/tmp/nexio_alert_summary.json",
    "/data/files/com.haooz.chedule/nexio_alert_summary.json",
    "/data/files/com.haooz.chedule/files/nexio_alert_summary.json",
    "/data/cache/com.haooz.chedule/nexio_alert_summary.json",
    "internal://files/nexio_alert_summary.json",
    "internal://cache/nexio_alert_summary.json",
    "/data/nexio_alert_summary.json",
    "/data/quickapp/app/com.haooz.chedule/files/nexio_alert_summary.json",
    "/data/quickapp/app/com.haooz.chedule/internal/files/nexio_alert_summary.json",
    /* Band 10 Pro 的包根是 /data/app/<包名>/（见 kCandidates 的同一段说明） */
    "/data/app/com.haooz.chedule/files/nexio_alert_summary.json",
    "/data/app/com.haooz.chedule/nexio_alert_summary.json",
    "/data/app/com.haooz.chedule/cache/nexio_alert_summary.json",
    "/data/app/files/com.haooz.chedule/files/nexio_alert_summary.json",
    "/data/app/files/com.haooz.chedule/nexio_alert_summary.json",
};

/* -------------------------------------------------------------------------
 * 回执文件（1.9.27）：告诉快应用「本模块在跑」。
 *
 * 为什么需要：快应用的关于页要区分「已安装 Nexio_Alert」和「没装」
 * （设计稿的两套样式：开关可用 / 灰掉 + 红字请安装），
 * 但 Vela 侧读不到 Canopus 的模块列表 —— 没有任何 API 能问「这个模块装没装」。
 *
 * 反向是通的：模块能写普通文件，快应用能读普通文件。于是模块每次激活时
 * 把自己的身份写进一个约定文件名，快应用用 @system.file.readText 读到
 * 就算已安装，四个候选全读不到就算未安装。
 *
 * 写绝对路径而不是相对名：相对名会落进模块私有目录 /data/canopus/m.<id>，
 * 那是 svc_fs_protected 的保护区，快应用读不到。"/data/files" 是第十二轮
 * 探针实测存在且可读的分区（Vela 的 internal://files 就映射到这里），
 * 所以首选它，其余三个分区做兜底，写成功一个就停。
 * ---------------------------------------------------------------------- */
/* 摘要状态（供诊断页显示：是否摘要模式、几节课） */
static struct na_summary s_summary;
static int s_summary_active;
/* 诊断：摘要读取结果（0=未尝试/失败, 1=成功），以及最后尝试的路径 */
static int s_summary_read_rc;
static char s_summary_tried_path[CANOPUS_FS_PATH_MAX];

const char *na_summary_tried_path(void) { return s_summary_tried_path; }

#define NA_ACK_NAME "nexio_alert_ack.json"
/*
 * 回执的固定落点。必须覆盖快应用关于页会去读的每一个位置，
 * 否则就会出现「模块在跑、导出也成功，关于页却显示未检测到」。
 *
 * 前四条是分区根（快应用 internal://files|cache|mass|tmp 的常见映射），
 * 后几条是 212 这一族实测的真身位置：快应用的数据实际落在
 * /data/quickapp/files/com.haooz.chedule/files/ 下。
 */
static const char *const kAckCandidates[] = {
    "/data/files/nexio_alert_ack.json",
    "/data/cache/nexio_alert_ack.json",
    "/data/mass/nexio_alert_ack.json",
    "/data/tmp/nexio_alert_ack.json",
    "/data/quickapp/files/com.haooz.chedule/files/nexio_alert_ack.json",
    "/data/quickapp/app/com.haooz.chedule/files/nexio_alert_ack.json",
    "/data/files/com.haooz.chedule/files/nexio_alert_ack.json",
    "/data/app/com.haooz.chedule/files/nexio_alert_ack.json",
};

/* 回执写结果：0 = 成功；<0 = 失败码（没有 FS 服务是 -1，全候选失败是第一个 open 的返回码） */
static int32_t s_ack_rc = -9;

/* 32 位无符号 → 十进制。模块是零导入 ELF，不引 libc 的 sprintf */
static uint32_t put_u32(char *out, uint32_t v)
{
    char tmp[10];
    uint32_t n = 0u;
    uint32_t i;

    if (v == 0u) { out[0] = '0'; return 1u; }
    while (v != 0u && n < (uint32_t)sizeof(tmp)) {
        tmp[n++] = (char)('0' + (char)(v % 10u));
        v /= 10u;
    }
    for (i = 0u; i < n; i++) out[i] = tmp[n - 1u - i];
    return n;
}

static uint32_t put_str(char *out, const char *s)
{
    uint32_t n = 0u;
    while (s[n] != '\0') { out[n] = s[n]; n++; }
    return n;
}

/* 拼路径的工具在本文件后面才定义（诊断/扫描那一节），这里先声明 */
static int join_path(char *out, uint32_t cap, const char *dir, const char *name);

/* "a/b/c.txt" -> "a/b"，无 '/' 时给空串 */
static void path_dir_of(char *out, uint32_t cap, const char *path)
{
    uint32_t n = 0u;
    uint32_t cut = 0u;

    if (cap == 0u) return;
    while (path[n] != '\0') {
        if (path[n] == '/') cut = n;
        n++;
    }
    if (cut == 0u) { out[0] = '\0'; return; }
    for (n = 0u; n < cut && n + 1u < cap; n++) out[n] = path[n];
    out[n] = '\0';
}

/* 试写一处，成功返回 0 并记下路径 */
static int32_t ack_try(const char *path)
{
    const char *body = "{\"v\":1,\"module\":\"nexio_alert\"}";
    uint32_t len = 0u;
    int32_t fd;

    while (body[len] != '\0') len++;
    fd = s_ctx->fs->open(s_ctx, path, CANOPUS_FS_WRITE);
    if (fd < 0) return fd;
    if (s_ctx->fs->write(s_ctx, fd, body, len) != (int32_t)len) {
        (void)s_ctx->fs->close(s_ctx, fd);
        return -1;
    }
    (void)s_ctx->fs->close(s_ctx, fd);
    return 0;
}

/*
 * 写回执。
 *
 * 第一优先写「刚读到的那个文件的**同一目录**」。理由：那份课表是快应用自己
 * 写出来的，所以那个目录**一定**是快应用看得见的；而 /data/files 这类分区
 * 根目录只是「存在」，能不能跨 uid 写进去并不确定。
 *
 * 写成功一处就停。四处全失败时发一条通知把错误码带出来 ——
 * 这类问题在真机上只有这条通知一个出口。
 *
 * 只在 activate 里调一次。默认路径（激活时可能还没有数据、回执落到分区根）
 * 曾经让关于页长期显示「请安装」，真正的解法是「数据源找到之后路径就固定了」：
 * 现在 activate 里先 refresh_schedule 再 ack_write，顺序保证了回执落在
 * 「刚读到课表的那个目录」—— 也就是快应用看得见的那一个。
 */
static void ack_write(void)
{
    const char *src = 0;
    char dir[CANOPUS_FS_PATH_MAX];
    char target[CANOPUS_FS_PATH_MAX];
    uint32_t i;
    int32_t wrote = 0;

    if (s_ctx == 0 || !canopus_services_has(s_ctx, CANOPUS_SVC_FS, 1)) {
        s_ack_rc = -1;
        return;
    }
    if (s_ctx->fs->write == 0) { s_ack_rc = -1; return; }

    /*
     * 注意：这里**不再**「写成功一处就 return」。
     *
     * 原实现优先写「课表所在目录」并立即返回，理由是那个目录快应用一定看得见。
     * 实测不成立：模块是靠递归搜索找到课表的，命中的目录层级由固件决定，
     * 快应用并不一定认得它 —— 于是回执写进了模块自己看得见、快应用读不到的地方，
     * 关于页就永远显示「未检测到」。
     *
     * 现在改成「能写的地方都写一遍」：课表同级目录照写（最贴近数据源），
     * 再补齐 kAckCandidates 里快应用明确会读的固定路径。
     * 回执只有 28 字节，多写几处的闪存代价可以忽略，而可靠性是这里唯一的目标。
     */
    src = (s_active_path[0] != '\0') ? s_active_path
                                     : ((s_summary_read_rc == 1) ? s_summary_tried_path : 0);
    if (src != 0) {
        path_dir_of(dir, sizeof(dir), src);
        if (dir[0] != '\0') {
            (void)join_path(target, sizeof(target), dir, NA_ACK_NAME);
            if (ack_try(target) == 0) wrote = 1;
        }
    }

    for (i = 0u; i < (uint32_t)(sizeof(kAckCandidates) / sizeof(kAckCandidates[0])); i++) {
        int32_t rc = ack_try(kAckCandidates[i]);
        if (rc == 0) { wrote = 1; continue; }
        if (i == 0u && wrote == 0) s_ack_rc = rc;   /* 一个都没写成功时才留错误码 */
    }
    if (wrote) { s_ack_rc = 0; return; }
    if (s_ack_rc == -9) s_ack_rc = -2;

    if (canopus_services_has(s_ctx, CANOPUS_SVC_NOTIFY, 1) && s_ctx->notify != 0) {
        char body[64];
        uint32_t n = put_str(body, "回执 rc=");
        int32_t v = s_ack_rc;
        if (v < 0) { body[n++] = '-'; v = -v; }
        n += put_u32(body + n, (uint32_t)v);
        n += put_str(body + n, " /data/files");
        body[n] = '\0';
        (void)s_ctx->notify->post(s_ctx, "Nexio 回执", body);
    }
}


static void na_log(uint32_t level, const char *message){
    if (s_ctx != 0 && canopus_services_has(s_ctx, CANOPUS_SVC_LOG, 1)) {
        s_ctx->services->log_write(s_ctx, level, message);
    }
}

/* ---------- 定向搜索导出的课表文件 ---------- */

/*
 * 快应用把课表写到了 internal://files/nexio_schedule.json，
 * 但 internal:// 由固件映射到真实目录，没人知道映射到哪。
 * 与其继续猜路径，不如让模块自己递归找这个文件名。
 *
 * 只找名字完全等于 target 的文件，找到就记下完整路径并直接加载。
 * 深度限制 4 层，目录访问上限 12，避免慢设备上卡住。
 */
#define NA_EXPORT_NAME "nexio_schedule.json"
/*
 * 扫描预算（目录访问数 / 递归深度）。
 *
 * 原来是 12 / 4，按 Band 11 的目录树调的；换成 Band 10 Pro 后不够用 ——
 * 那边包根是 /data/app/<包名>/，从 /data/app 往下要三四层才到 files/，
 * 而 /data/app 自己还有一堆别的目录，12 次访问在找到文件前就用光了。
 * 现在只有「候选全落空」才会走到这里，放宽到 40 / 5 仍然很便宜
 * （最多 40 次 opendir+readdir），换来的是换设备时不必再猜路径。
 */
#define NA_FIND_MAX 160
#define NA_FIND_DEPTH 6

static char s_found_path[CANOPUS_FS_PATH_MAX];
static int s_find_visits;

/*
 * 诊断计数：本轮找文件试了几个候选、其中几个能打开。
 * 日志页「源 未找到 试N 开M」用的就是这两个数 —— 「试 24 开 0」说明文件
 * 根本没写出来（快应用侧），「试 24 开 1」却仍未装载才是模块自己的问题。
 */
static uint32_t s_diag_tried;
static uint32_t s_diag_opened;
/*
 * 探针：a = /data/app 能看到几项，h = 是否认出包目录（1 = 找到了含 haooz 的目录），
 * v = 本轮递归扫描用掉几个目录访问。
 */
static uint32_t s_diag_app_entries;
static uint32_t s_diag_pkg_found;
static uint32_t s_diag_scan_visits;
uint32_t na_diag_tried_count(void) { return s_diag_tried; }
uint32_t na_diag_opened_count(void) { return s_diag_opened; }
uint32_t na_diag_app_entries(void) { return s_diag_app_entries; }
uint32_t na_diag_pkg_found(void) { return s_diag_pkg_found; }
uint32_t na_diag_scan_visits(void) { return s_diag_scan_visits; }

/* 名字是否等于目标文件名 */
static int name_is_target(const char *name, const char *target)
{
    uint32_t i;
    for (i = 0u; target[i] != '\0'; i++) {
        if (name[i] != target[i]) return 0;
    }
    return name[i] == '\0';
}

/* 拼路径：dir + "/" + name，超长返回 0 */
static int join_path(char *out, uint32_t cap, const char *dir, const char *name)
{
    uint32_t k = 0u, j = 0u;
    while (dir[k] != '\0' && k + 1u < cap - 1u) {
        out[k] = dir[k];
        k++;
    }
    if (k > 0u && out[k - 1u] != '/' && k + 1u < cap) out[k++] = '/';
    while (name[j] != '\0' && k + 1u < cap) {
        out[k] = name[j];
        k++;
        j++;
    }
    out[k] = '\0';
    return (int)k;
}

/*
 * 在 dir_path 下递归找 target。找到返回 1 并写 s_found_path。
 * 为了不把设备拖死：最多看 NA_FIND_MAX 个目录，深度 NA_FIND_DEPTH。
 */
static int find_export_file(const char *dir_path, int depth, const char *target)
{
    void *dir;
    struct canopus_fs_dirent ent;
    int found = 0;

    if (s_found_path[0] != '\0') return 1;
    if (depth > NA_FIND_DEPTH) return 0;
    if (s_find_visits >= NA_FIND_MAX) return 0;
    if (!canopus_services_has(s_ctx, CANOPUS_SVC_FS, 1)) return 0;

    dir = s_ctx->fs->opendir(s_ctx, dir_path);
    if (dir == 0) return 0;
    s_find_visits++;

    while (s_ctx->fs->readdir(s_ctx, dir, &ent) == 0) {
        char sub[CANOPUS_FS_PATH_MAX];

        if (ent.name[0] == '.' &&
            (ent.name[1] == '\0' || (ent.name[1] == '.' && ent.name[2] == '\0'))) {
            continue;
        }
        if (join_path(sub, sizeof(sub), dir_path, ent.name) == 0) continue;

        if (!ent.is_dir && name_is_target(ent.name, target)) {
            uint32_t k;
            for (k = 0u; k + 1u < sizeof(s_found_path) && sub[k] != '\0'; k++) {
                s_found_path[k] = sub[k];
            }
            s_found_path[k] = '\0';
            found = 1;
            break;
        }
        if (ent.is_dir && find_export_file(sub, depth + 1, target)) {
            found = 1;
            break;
        }
    }
    (void)s_ctx->fs->closedir(s_ctx, dir);
    return found;
}

/* 从几个已知根开始找指定文件名 */
static void search_export_root(const char *target)
{
    static const char *const roots[] = {
        /* Band 10 Pro：包根 /data/app/<包名>/（优先，命中就不必再扫别的） */
        "/data/app/com.haooz.chedule/files",
        "/data/app/com.haooz.chedule",
        "/data/app/files/com.haooz.chedule/files",
        "/data/app/files/com.haooz.chedule",
        "/data/quickapp/files/com.haooz.chedule/files",
        "/data/quickapp/files/com.haooz.chedule",
        "/data/quickapp/app/com.haooz.chedule/files",
        "/data/quickapp/app/com.haooz.chedule/internal/files",
        "/data/quickapp/app/com.haooz.chedule",
        "/data/quickapp",
        /* 最后兜到两个包根本身：换设备 / 换固件时不必再改代码 */
        "/data/app",
        "/data",
    };
    uint32_t i;

    s_found_path[0] = '\0';
    s_find_visits = 0;
    for (i = 0u; i < sizeof(roots) / sizeof(roots[0]); i++) {
        if (find_export_file(roots[i], 0, target)) return;
    }
}

/* ---------- 从 /data/app 里现找包目录 ---------- */

/* 装载器（定义在下面「装载」一节）：这里要先用到，先声明 */
static int load_from_path(const char *path, int remember);

/*
 * 为什么需要这一步（2026-12-11 真机）：
 *   探针显示模块**能列出 /data/app（17 项）**，但 12 个硬编码候选一个都不中，
 *   40 次目录访问的递归扫描也撞了上限。也就是说包目录名 / 层级并不是我们猜的
 *   那一个 —— 靠「列候选 + 猜路径」永远在赌。
 *
 * 改成自己找：把 /data/app 列一遍，挑名字里含 "haooz" 的那个目录当包根，
 * 再在该目录下的几个常见落点里直接试文件名。代价只有十几次 stat/open。
 */
#define NA_PKG_HINT "haooz"     /* 包名 com.haooz.chedule 的特征段 */

/* 名字里是否含 hint（只处理 ASCII 的大小写折叠） */
static int name_has(const char *name, const char *hint)
{
    uint32_t i, k;
    for (i = 0u; name[i] != '\0'; i++) {
        for (k = 0u; hint[k] != '\0'; k++) {
            char a = name[i + k];
            char b = hint[k];
            if (a == '\0') return 0;
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            if (a != b) break;
        }
        if (hint[k] == '\0') return 1;
    }
    return 0;
}

/* /data/app 里的项数（≤99）与是否认出包目录：诊断页探针用 */
static uint32_t s_pkg_entries;
static uint32_t s_pkg_found;

/* 探测包目录下各落点是否存在（定义在下面「摘要」一节，先声明） */
static uint32_t dirs_mask_of(const char *root);

/*
 * 候选「包根」：快应用的数据沙箱到底落在哪一棵，各家固件不一样。
 * 2026-12-11 真机证据：
 *   /data/app（Pro 的模块包根）17 项，名字含 haooz 的目录里**一个落点都没有**
 *   /data/quickapp 只有 1 项 —— 快应用自己的数据目录在这儿
 * 所以两棵都当候选根，各自按同一套落点试一遍。
 */
/*
 * 候选包根不止一个：
 *   - /data/app 下**每一个**名字含 haooz 的目录（不是只取第一个 ——
 *     2026-12-11 真机 `/data/app` 有 17 项，可能同时装着新旧两代，
 *     只试第一个的掩码是 d00000100、全是空落点）
 *   - /data/quickapp、/data/quickapp/app 下**每一个**子目录（快应用自己的目录族，
 *     Band 11 的可用路径正是 /data/quickapp/files/<包名>/files/…）
 * 两族各扫一遍，每个候选根都按同一套落点试。
 */
#define NA_ROOTS_MAX 8

/*
 * stat 探针：把 4 个关键路径的 stat 结果各压成一个字符，日志页显示成 `s.nA?`。
 *   0 = 未探 / 1 = 正常 / 2 = NOTFOUND / 3 = ACCESS（权限不允许）/ 4 = 其它错误
 * 顺序：/data/app、/data/app/<含 haooz 的目录>、<该目录>/files、/data/quickapp 的第一个子目录
 *
 * 为什么需要它：掩码全 0 有两种完全不同的原因 —— 目录不存在（继续找）与
 * 目录存在但进不去（权限墙，找路径没意义）。stat 的返回码正是区分点：
 * 服务层会分别给 NOTFOUND(-2) 和 ACCESS(-13)。
 */
#define NA_PROBE_MAX 4
static uint8_t s_diag_probe[NA_PROBE_MAX];

static uint8_t probe_code(int32_t rc)
{
    if (rc == 0) return 1u;
    if (rc == CANOPUS_SVC_ERR_NOTFOUND) return 2u;
    if (rc == CANOPUS_SVC_ERR_ACCESS) return 3u;
    return 4u;
}

static void probe_stat(uint32_t slot, const char *path)
{
    struct canopus_fs_stat st;
    int32_t rc;
    if (slot >= NA_PROBE_MAX) return;
    if (s_ctx == 0 || !canopus_services_has(s_ctx, CANOPUS_SVC_FS, 1)) return;
    rc = s_ctx->fs->stat(s_ctx, path, &st);
    s_diag_probe[slot] = probe_code(rc);
}

uint32_t na_diag_probe_code(uint32_t slot)
{
    return (slot < NA_PROBE_MAX) ? (uint32_t)s_diag_probe[slot] : 0u;
}

static uint32_t s_diag_dirs_mask;    /* app 族（/data/app/…）的落点掩码 */
static uint32_t s_diag_dirs_mask2;   /* quickapp 族（/data/quickapp/…）的掩码 */

/* 把 src 复制到 roots[n]，返回新的 n */
static uint32_t roots_push(char roots[NA_ROOTS_MAX][CANOPUS_FS_PATH_MAX], uint32_t n,
                           const char *src)
{
    uint32_t k;
    if (n >= NA_ROOTS_MAX) return n;
    for (k = 0u; k + 1u < CANOPUS_FS_PATH_MAX && src[k] != '\0'; k++) roots[n][k] = src[k];
    roots[n][k] = '\0';
    return n + 1u;
}

/*
 * 一次性探针（日志页「探针」那四位就是它）：
 *   0 = /data/app 能不能 stat
 *   1 = /data/<含 haooz 的目录> 能不能 stat
 *   2 = 它的 files/ 子目录能不能 stat
 *   3 = /data/quickapp 里的第一项能不能读
 *
 * 注意它**不能**挂在「遍历 /data/files」的循环里：那个目录在某些固件上
 * 根本不存在（Band 11 就是），一旦 opendir 失败，四位探针全是 '-'，
 * 看起来像「什么都不知道」，其实是没跑到。
 */
static void probe_once(void)
{
    void *dir;
    struct canopus_fs_dirent ent;
    int done = 0;

    if (s_ctx == 0 || !canopus_services_has(s_ctx, CANOPUS_SVC_FS, 1)) return;

    probe_stat(0u, "/data/app");
    probe_stat(3u, "/data/quickapp");

    dir = s_ctx->fs->opendir(s_ctx, "/data/app");
    if (dir != 0) {
        while (s_ctx->fs->readdir(s_ctx, dir, &ent) == 0) {
            char probe_path[CANOPUS_FS_PATH_MAX];
            char sub_path[CANOPUS_FS_PATH_MAX];
            if (ent.name[0] == '.') continue;
            if (join_path(probe_path, sizeof(probe_path), "/data/app", ent.name) == 0) continue;
            probe_stat(1u, probe_path);
            if (join_path(sub_path, sizeof(sub_path), probe_path, "files/")) probe_stat(2u, sub_path);
            done = 1;
            break;
        }
        (void)s_ctx->fs->closedir(s_ctx, dir);
    }
    if (done == 0) probe_stat(1u, "/data/app");

    dir = s_ctx->fs->opendir(s_ctx, "/data/quickapp");
    if (dir != 0) {
        while (s_ctx->fs->readdir(s_ctx, dir, &ent) == 0) {
            if (ent.name[0] == '.') continue;
            s_diag_probe[3] = 1u;      /* 能读到这一项 */
            break;
        }
        (void)s_ctx->fs->closedir(s_ctx, dir);
    }
}

/*
 * 收集候选包根。返回个数（≤ NA_ROOTS_MAX）。
 * 顺序：先 /data/app 里名字含 haooz 的，再 /data/quickapp（含其 app 子层）的子目录。
 */
static uint32_t collect_roots(char roots[NA_ROOTS_MAX][CANOPUS_FS_PATH_MAX], uint32_t count_cap)
{
    /*
     * 真机目录事实（2026-12-11，模块经通知打出来的）：
     *   /data 顶层：media_manage_data.bin, training, canopus, user, app, quickapp …
     *   /data/quickapp：com.jelly.AirplaneBattle, com.haooz.chedule …（快应用数据根）
     *   /data/app/com.haooz.chedule：app.js, rpk_info.json, config-watch.json …
     *                                ← 这是**安装**目录，不是数据目录
     * 所以候选根要覆盖：/data/quickapp（快应用数据根）、/data/user（仓沙箱常见层）、
     * 以及 /data/app（安装目录，兜底）。
     */
    static const char *const bases[] = {
        "/data/files",
        "/data/cache",
        "/data/quickapp",
        "/data/user",
        "/data/app",
    };
    /* 每个 base 是否只取名字含 haooz 的目录（0 = 全都取） */
    static const uint8_t only_hint[] = { 1u, 1u, 0u, 1u, 1u };
    uint32_t n = 0u;
    uint32_t b;

    s_pkg_entries = 0u;
    s_pkg_found = 0u;
    if (s_ctx == 0 || !canopus_services_has(s_ctx, CANOPUS_SVC_FS, 1)) return 0u;

    probe_once();

    for (b = 0u; b < sizeof(bases) / sizeof(bases[0]); b++) {
        void *dir = s_ctx->fs->opendir(s_ctx, bases[b]);
        struct canopus_fs_dirent ent;
        if (dir == 0) continue;
        while (s_ctx->fs->readdir(s_ctx, dir, &ent) == 0) {
            int want;
            if (ent.name[0] == '.' &&
                (ent.name[1] == '\0' || (ent.name[1] == '.' && ent.name[2] == '\0'))) {
                continue;
            }
            if (b == 0u && s_pkg_entries < 99u) s_pkg_entries++;
            want = ent.is_dir && (only_hint[b] == 0u || name_has(ent.name, NA_PKG_HINT));
            if (!want) continue;
            if (b == 0u) s_pkg_found = 1u;
            n = roots_push(roots, n, bases[b][0] == '\0' ? "" : bases[b]);
            /* roots_push 只写了目录前缀，补上分隔符与名字 */
            if (n > 0u) {
                uint32_t k = 0u;
                char *slot = roots[n - 1u];
                while (slot[k] != '\0') k++;
                if (k > 0u && slot[k - 1u] != '/') slot[k++] = '/';
                {
                    uint32_t j = 0u;
                    while (ent.name[j] != '\0' && k + 1u < CANOPUS_FS_PATH_MAX) {
                        slot[k++] = ent.name[j++];
                    }
                }
                slot[k] = '\0';
            }
            if (n >= count_cap) break;
        }
        (void)s_ctx->fs->closedir(s_ctx, dir);
        if (n >= count_cap) break;
    }
    return n;
}

/* 装载器选择：摘要走 accept_summary_file，整表走 load_from_path */
static int root_load(const char *path, int for_summary);

/*
 * 在候选包根的常见落点里找 target 并装载。返回 1 = 成功。
 * 落点顺序按「快应用 internal://files 最可能映射到这里」排。
 */
static int search_in_candidate_roots(const char *target, int for_summary)
{
    static const char *const subs[] = {
        "files/", "cache/", "", "internal/files/", "internal/cache/",
        "storage/", "data/", "local/",
    };
    char roots[NA_ROOTS_MAX][CANOPUS_FS_PATH_MAX];
    uint32_t n = collect_roots(roots, NA_ROOTS_MAX);
    uint32_t r, i;

    for (r = 0u; r < n; r++) {
        uint32_t mask = dirs_mask_of(roots[r]);
        if (r == 0u) s_diag_dirs_mask = mask; else s_diag_dirs_mask2 = mask;

        for (i = 0u; i < sizeof(subs) / sizeof(subs[0]); i++) {
            char joined[CANOPUS_FS_PATH_MAX];
            char path[CANOPUS_FS_PATH_MAX];
            uint32_t k, m;

            if (join_path(joined, sizeof(joined), roots[r], subs[i]) == 0) continue;
            m = 0u;
            while (joined[m] != '\0' && m + 1u < sizeof(path)) { path[m] = joined[m]; m++; }
            for (k = 0u; target[k] != '\0' && m + 1u < sizeof(path); k++) path[m++] = target[k];
            path[m] = '\0';
            if (root_load(path, for_summary)) return 1;
        }

        /*
         * 落点都不中：在这棵子树里递归找一遍（树很小，几十次目录访问就够）。
         * internal://files / cache 到底映射到哪一层，各家固件不一定一样。
         */
        s_found_path[0] = '\0';
        s_find_visits = 0;
        if (find_export_file(roots[r], 0, target) && s_found_path[0] != '\0') {
            if (root_load(s_found_path, for_summary)) return 1;
        }
    }
    return 0;
}

/* ---------- 读文件 ---------- */

static int32_t read_file(const char *path, char *buf, uint32_t cap)
{
    int32_t fd, n;
    int64_t size;

    if (s_ctx == 0 || !canopus_services_has(s_ctx, CANOPUS_SVC_FS, 1)) return -1;
    fd = s_ctx->fs->open(s_ctx, path, CANOPUS_FS_READ);
    if (fd < 0) return fd;

    /* size 是 int64；先判负，再用 32 位上限收口，避免 64 位比较/除 */
    size = s_ctx->fs->size(s_ctx, fd);
    if (size <= 0) {
        (void)s_ctx->fs->close(s_ctx, fd);
        return -1;
    }
    if (size > (int64_t)cap) {
        (void)s_ctx->fs->close(s_ctx, fd);
        return -1;  /* 超出缓冲：宁可拒绝，不截断 JSON 造成半截解析 */
    }

    n = s_ctx->fs->read(s_ctx, fd, buf, (uint32_t)size);
    (void)s_ctx->fs->close(s_ctx, fd);
    return n > 0 ? n : -1;
}

/* ---------- 剥壳：从任意 KV 落盘格式里取出 JSON 文本 ---------- */

/* 在 [p, end) 内找未转义的 '"'，返回其位置；找不到返回 0 */
static char *find_quote(char *p, char *end)
{
    while (p < end) {
        if (*p == '\\') { p += 2; continue; }
        if (*p == '"') return p;
        p++;
    }
    return 0;
}

/*
 * 快应用 storage 的值可能被包成：
 *   - 纯 JSON 文本（值本身就是整表）
 *   - {"key":"...","value":"<json 转义后的字符串>"}
 *   - 带二进制/长度头，表现为前面有噪声
 *
 * 做法：找到第一个 '{'；若该对象里有 "value":"..."，取其引号内的原文作正文
 * （并就地反转义），否则把整个对象当正文。
 * 返回正文指针，*out_len 写入长度；失败返回 0。正文若被就地反转义，
 * 长度会变短，仍指向 s_json_buf 内。
 */
static const char *extract_payload(char *raw, uint32_t raw_len, uint32_t *out_len)
{
    char *start = 0;
    uint32_t i;
    char *end = raw + raw_len;

    if (raw == 0 || raw_len == 0u) return 0;

    /* 跳过 BOM / 长度头 / 空白，找第一个 '{'；最多看前 64 字节 */
    for (i = 0u; i < raw_len && i < 64u; i++) {
        if (raw[i] == '{') { start = raw + i; break; }
    }
    if (start == 0) return 0;

    /* 在对象里找 "value" 键 */
    {
        char *p = start + 1;
        while (p < end) {
            char *q;
            while (p < end && *p != '"') p++;
            if (p >= end) break;
            q = find_quote(p + 1, end);
            if (q == 0) break;
            /* p..q 是一个字符串（可能是 key，也可能是值） */
            {
                uint32_t klen = (uint32_t)(q - (p + 1));
                int is_value_key = (klen == 5u);
                uint32_t k;
                for (k = 0u; is_value_key && k < 5u; k++) {
                    if (p[1 + k] != "value"[k]) is_value_key = 0;
                }
                if (is_value_key) {
                    /* 跳过冒号和空白，期望一个引号开头的字符串值 */
                    char *v = q + 1;
                    while (v < end && (*v == ' ' || *v == ':' || *v == '\t' ||
                                       *v == '\n' || *v == '\r' || *v == ',')) {
                        if (*v == ',') break;
                        v++;
                    }
                    if (v < end && *v == '"') {
                        char *vend = find_quote(v + 1, end);
                        if (vend != 0) {
                            /* 就地反转义：只处理 \" \\ \/ \n \r \t，其余原样 */
                            char *r = v + 1, *w = v + 1;
                            while (r < vend) {
                                if (*r == '\\' && r + 1 < vend) {
                                    char c = r[1];
                                    switch (c) {
                                    case 'n': *w++ = '\n'; break;
                                    case 'r': *w++ = '\r'; break;
                                    case 't': *w++ = '\t'; break;
                                    case '"': *w++ = '"'; break;
                                    case '\\': *w++ = '\\'; break;
                                    case '/': *w++ = '/'; break;
                                    default: *w++ = c; break;
                                    }
                                    r += 2;
                                    continue;
                                }
                                *w++ = *r++;
                            }
                            *out_len = (uint32_t)(w - (v + 1));
                            return v + 1;
                        }
                    }
                }
            }
            p = q + 1;
        }
    }

    /* 兜底：整个对象就是正文 */
    *out_len = (uint32_t)(end - start);
    return start;
}

/* ---------- 装载 ---------- */

/* 字符串相等（避免引入 strcmp，目标环境只保证 libc 基础符号） */
static int same_path(const char *a, const char *b)
{
    uint32_t i;
    for (i = 0u; a[i] != '\0' && b[i] != '\0'; i++) {
        if (a[i] != b[i]) return 0;
    }
    return (a[i] == b[i]);   /* 同时结束才算相同 */
}

/*
 * 只读出某个文件里的 exportedAt，不装载课表、不改任何状态。
 *
 * 用途：在多个候选路径都能读到文件时，挑 exportedAt 最新的那一个。
 *
 * 为什么需要它：早期版本的 refresh_schedule() 一旦记住某个路径就无条件
 * 继续用它，只要那个文件还在，就永远不会再看别的候选。实测后果是——
 * 快应用明明把新课表写到了 files/，模块却一直读 cache/ 下几个月前的旧文件，
 * exportedAt 卡在 13:33 不动，提醒全部按错的时间触发。
 *
 * 实现要点：不经过 read_file。read_file 在 size > cap 时整体拒绝
 * （宁可拒绝也不截断半截 JSON），而这里只需要开头几十字节，
 * 课表动辄几 KB，用 read_file 会让每个候选都「失败」。
 * 所以这里自己 open/read 固定长度，读多少算多少。
 *
 * 返回 > 0 表示拿到了 exportedAt；<= 0 表示没读到或文件里没有该字段。
 */
static int64_t peek_exported_at(const char *path)
{
    int32_t fd;
    int32_t n;
    const char *p;
    const char *end;

    if (path == 0 || path[0] == '\0') return 0;
    if (s_ctx == 0 || !canopus_services_has(s_ctx, CANOPUS_SVC_FS, 1)) return 0;

    fd = s_ctx->fs->open(s_ctx, path, CANOPUS_FS_READ);
    if (fd < 0) {
        return 0;
    }

    /* 只读开头一段：exportedAt 是包装对象的第一个字段 */
    n = s_ctx->fs->read(s_ctx, fd, s_peek_buf, NA_PEEK_MAX - 1u);
    (void)s_ctx->fs->close(s_ctx, fd);
    if (n <= 0) return 0;
    s_peek_buf[n] = '\0';

    /*
     * 直接在这个字符串里找 "exportedAt"：格式由我们自己生成
     * （{"exportedAt":<数字>,"payload":...}），无需完整解析。
     * 找不到就返回 0，交给上层用别的方式决定。
     */
    p = s_peek_buf;
    end = s_peek_buf + n;
    while (p + 10 < end) {
        if (p[0] == 'e' && p[1] == 'x' && p[2] == 'p' && p[3] == 'o' &&
            p[4] == 'r' && p[5] == 't' && p[6] == 'e' && p[7] == 'd' &&
            p[8] == 'A' && p[9] == 't') {
            const char *q = p + 10;
            /* 跳过空白与冒号 */
            while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' ||
                               *q == '\n' || *q == ':')) {
                q++;
            }
            {
                /*
                 * 13 位 epoch 毫秒。用两个 32 位量拼接，避免 int64_t 乘法
                 * 引入 __aeabi_lmul（目标零导入）。
                 * 拆成「高位 6 位 * 10000000 + 低位 7 位」：
                 * 6 位数最大 999999，乘 10000000 仍是 32 位量级以内，
                 * 但结果要超 32 位（~1e13），所以用 int64_t 只做加法与
                 * 常数乘 —— 常数乘由编译器展开成移位加法，不调用 helper。
                 */
                int32_t hi = 0;
                int32_t lo = 0;
                int32_t digits = 0;
                while (q < end && *q >= '0' && *q <= '9' && digits < 18) {
                    if (digits < 6) {
                        hi = hi * 10 + (*q - '0');
                    } else {
                        lo = lo * 10 + (*q - '0');
                    }
                    q++;
                    digits++;
                }
                if (digits >= 10) {
                    int64_t v = (int64_t)hi;
                    /* 乘以 10 的 (digits-6) 次幂 */
                    int32_t k;
                    for (k = 0; k < digits - 6; k++) {
                        v = v * 10;
                    }
                    v = v + (int64_t)lo;
                    return v;
                }
            }
            return 0;
        }
        p++;
    }
    return 0;
}

/*
 * 当前装载的那个文件的 mtime（Unix 秒，0 表示文件系统不记时间）。
 *
 * 为什么要单独存并显示出来：如果固件文件系统的 mtime 真的来自
 * CLOCK_REALTIME，那它就是一条**完全用被批准 API** 就能拿到的
 * 系统时间 —— 不需要碰 clock_gettime，也不依赖快应用导出。
 */

static int load_from_path(const char *path, int remember)
{
    int32_t n;
    const char *payload;
    uint32_t plen;

    if (path == 0 || path[0] == '\0') return -1;

    n = read_file(path, s_json_buf, NA_FILE_MAX);
    if (n <= 0) return -1;

    payload = extract_payload(s_json_buf, (uint32_t)n, &plen);
    if (payload == 0 || plen == 0u) {
        na_log(CANOPUS_LOG_WARN, "cache found but payload not recognised");
        return -1;
    }

    if (na_schedule_load(&s_schedule, payload, plen) != 0) {
        na_log(CANOPUS_LOG_WARN, "schedule JSON rejected");
        return -1;
    }
    /*
     * 时间基准：优先用系统时钟，只有在它不可用时才用文件里的 exportedAt/sentAt。
     *
     * 为什么不能无条件调 na_remind_set_clock(sent_at_ms)：
     * 那个函数在参数 <= 0 时会把 s_clock.valid 清 0。而课表文件经常
     * 没有 exportedAt（例如直接读 storage 缓存、或文件还没导出成功），
     * 于是每读一次文件就把「刚由 clock_gettime 设好的真实时间」抹掉 ——
     * 诊断页会同时出现「现在 12/09 11:55」和「基准 无」这种自相矛盾的行。
     *
     * 系统时钟每次轮询都会重新对表，误差为零；exportedAt 的误差等于
     * 「从导出到现在」。所以前者一旦可用，就不该被后者覆盖。
     */
    if (!na_clock_valid()) {
        na_remind_set_clock(s_schedule.sent_at_ms);
    }

    if (remember) {
        uint32_t i;
        for (i = 0u; i + 1u < sizeof(s_active_path) && path[i] != '\0'; i++) {
            s_active_path[i] = path[i];
        }
        s_active_path[i] = '\0';
        if (canopus_services_has(s_ctx, CANOPUS_SVC_KV, 1)) {
            (void)s_ctx->kv->set_string(s_ctx, NA_KV_PATH, path);
        }
    }
    na_remind_reload();
    return 0;
}

/* 数据源变更检测：用 size+mtime 判断文件有没有变过 */
static int32_t s_last_size;
static uint32_t s_last_mtime;
static int s_have_stamp;

/*
 * 兜底重读计数：某些固件 mtime 不更新，按轮询次数强制重读一次 */
static uint32_t s_poll_ticks;
static uint32_t s_scan_ticks;
#define FORCE_RELOAD_TICKS 60u   /* 每分钟一轮 -> 约 1 小时 */
/*
 * 跨路径扫描周期：每 2 分钟扫一遍所有候选，看有没有别处出现更新的课表。
 *
 * 为什么比 FORCE_RELOAD_TICKS 短得多：
 * - 扫描只读每个候选文件头 512 字节，代价远小于完整装载；
 * - 用户导出后希望「下一两分钟就生效」，等一小时不可接受；
 * - 实测的故障就是「新课表写到 files/，模块死读 cache/ 的旧文件」，
 *   这个周期直接决定修复这类问题要多久。
 */
#define RESCAN_TICKS 2u

static int refresh_schedule(void);
/* 目录清单探针：找不到文件时把 /data 的顶层名字用通知打出来（定义在生命周期一节前） */

/*
 * 尝试读「今天剩余的课」摘要文件。
 *
 * 成功（读到且解析出 classes 数组，哪怕 0 节课）返回 1，并把摘要交给
 * na_remind 走摘要模式；失败返回 0，调用方退回整表模式。
 *
 * 注意：摘要 count==0（今天没课了）也算成功 —— 此时模块应保持摘要模式、
 * 不提醒，而不是退回整表去按旧数据乱弹。
 */
/*
 * 试读一份摘要文件：读到并解析成功就装上。
 *
 * 三种结果的诊断码写进 s_summary_read_rc（日志页「摘要」行会带上它）：
 *   1 = 装载成功
 *   2 = 文件读不到（open/read 失败，或长度 0）
 *   3 = 读到了但解析失败（JSON 结构不是约定的 v1 摘要）
 *
 * 只有**读成功**才记 s_summary_tried_path，「源」行显示的文件名才可信；
 * 否则「源 xxx.json」会让人误以为文件就在那儿。
 */
static int accept_summary_file(const char *path)
{
    int32_t n;
    uint32_t k;

    n = read_file(path, s_json_buf, NA_FILE_MAX);
    if (n <= 0) {
        if (s_summary_read_rc != 1) s_summary_read_rc = 2;
        return 0;
    }
    if (na_summary_load(&s_summary, s_json_buf, (uint32_t)n) != 0) {
        if (s_summary_read_rc != 1) s_summary_read_rc = 3;
        /* 读到了但格式不认：路径记下来，便于对照快应用写的内容 */
        for (k = 0u; k + 1u < sizeof(s_summary_tried_path) && path[k] != '\0'; k++) {
            s_summary_tried_path[k] = path[k];
        }
        s_summary_tried_path[k] = '\0';
        return 0;
    }
    for (k = 0u; k + 1u < sizeof(s_summary_tried_path) && path[k] != '\0'; k++) {
        s_summary_tried_path[k] = path[k];
    }
    s_summary_tried_path[k] = '\0';
    na_remind_set_summary(&s_summary);
    s_summary_active = 1;
    s_summary_read_rc = 1;
    return 1;
}

/** 摘要读取结果的诊断码（0=未试 1=成功 2=读不到 3=解析失败） */
int na_summary_diag_rc(void) { return s_summary_read_rc; }

/* 落点掩码的两个访问器；掩码本体在探针一节定义，位含义见 dirs_mask_of 的 subs 表 */
uint32_t na_diag_dirs_mask(void) { return s_diag_dirs_mask; }
uint32_t na_diag_dirs_mask2(void) { return s_diag_dirs_mask2; }

static uint32_t dirs_mask_of(const char *root)
{
    static const char *const subs[] = {
        "files/", "cache/", "", "internal/files/", "internal/cache/",
        "storage/", "data/", "local/",
    };
    uint32_t mask = 0u;
    uint32_t i;

    if (s_ctx == 0 || !canopus_services_has(s_ctx, CANOPUS_SVC_FS, 1)) return 0u;
    for (i = 0u; i < sizeof(subs) / sizeof(subs[0]); i++) {
        char joined[CANOPUS_FS_PATH_MAX];
        struct canopus_fs_stat st;
        if (i == 2u) {                     /* 包根本身一定存在 */
            mask |= (1u << 2);
            continue;
        }
        if (join_path(joined, sizeof(joined), root, subs[i]) == 0) continue;
        if (s_ctx->fs->stat(s_ctx, joined, &st) == 0 && st.is_dir) {
            mask |= (1u << i);
        }
    }
    return mask;
}

/* 装载器选择：摘要走 accept_summary_file，整表走 load_from_path */
static int root_load(const char *path, int for_summary)
{
    if (for_summary) return accept_summary_file(path);
    return load_from_path(path, 1) == 0;
}

static int load_summary(void)
{
    uint32_t i;

    if (s_ctx == 0 || !canopus_services_has(s_ctx, CANOPUS_SVC_FS, 1)) return 0;

    for (i = 0u; i < sizeof(kSummaryCandidates) / sizeof(kSummaryCandidates[0]); i++) {
        if (accept_summary_file(kSummaryCandidates[i])) {
            na_log(CANOPUS_LOG_INFO, "summary loaded");
            return 1;
        }
    }

    /*
     * 固定候选全落空：先在 /data/app 里现找包目录（Pro 的包根），再递归找。
     *
     * 为什么要现找：2026-12-11 真机探针显示模块能列出 /data/app（17 项），
     * 但硬编码的候选一个都不中 —— 包目录名/层级和猜的不一样。
     *
     * 为什么要递归：快应用写的是 internal://files/nexio_alert_summary.json，
     * 而 internal:// 由固件映射到真实目录，没人知道映射到哪。
     */
    if (search_in_candidate_roots(NA_SUMMARY_NAME, 1)) {
        na_log(CANOPUS_LOG_INFO, "summary loaded from candidate roots");
        return 1;
    }
    search_export_root(NA_SUMMARY_NAME);
    if (s_found_path[0] != '\0' && accept_summary_file(s_found_path)) {
        na_log(CANOPUS_LOG_INFO, "summary loaded from discovered file");
        return 1;
    }
    return 0;
}

/*
 * 轮询钩子：每分钟检查一次数据源有没有变过，变了才重读。
 *
 * 这是「免重启更新」的实现点。Canopus 只在 activate 时调一次模块，
 * 快应用之后重新导出课表，模块本来永远看不到 —— 必须重启。
 * 把重读挂到每分钟的轮询上，导出后下一分钟就生效。
 *
 * 不能无条件重读：读文件 + JSON 解析在慢设备上有可感知代价。
 */
static void reload_if_changed(void)
{
    struct canopus_fs_stat st;
    const char *path;

    if (s_ctx == 0 || !canopus_services_has(s_ctx, CANOPUS_SVC_FS, 1)) return;

    path = (s_active_path[0] != '\0') ? s_active_path : 0;
    if (path == 0) {
        /* 还没成功读过任何文件：尝试建立首次读取 */
        (void)refresh_schedule();
        return;
    }
    if (s_ctx->fs->stat(s_ctx, path, &st) != 0) {
        /*
         * 当前路径读不到了（被删 / 目录变了）。这时不能直接返回 ——
         * 必须重新挑一个，否则模块会卡在已失效的路径上永不恢复。
         */
        (void)refresh_schedule();
        return;
    }

    /*
     * 变更检测：size 或 mtime 任一变化就重读。
     *
     * 但有些固件的 mtime 不更新（返回 0 或粒度很粗），那样快应用重新导出后
     * 永远检测不到。所以再加一条兜底：每隔 FORCE_RELOAD_MS 无条件重读一次。
     * 重读的代价是一次文件读取 + JSON 解析，1 小时一次可以接受。
     */
    s_poll_ticks++;
    s_scan_ticks++;
    if (s_have_stamp && st.size == (uint32_t)s_last_size && st.mtime == s_last_mtime) {
        /*
         * 当前文件没变 —— 但这不代表数据没更新：快应用可能把新课表
         * 写到了另一个候选路径上。只看当前路径的 stat 永远发现不了。
         *
         * 所以按 RESCAN_TICKS（2 分钟）做一次全量重挑，
         * 按 FORCE_RELOAD_TICKS（1 小时）无条件重读。
         */
        if (s_scan_ticks < RESCAN_TICKS && s_poll_ticks < FORCE_RELOAD_TICKS) {
            return;  /* 没变，且未到扫描/兜底周期，不重读 */
        }
    }
    if (s_scan_ticks >= RESCAN_TICKS) s_scan_ticks = 0;
    if (s_poll_ticks >= FORCE_RELOAD_TICKS) s_poll_ticks = 0;

    {
        /*
         * 走 refresh_schedule 而不是直接 load 当前路径：
         * 它会扫所有候选挑 exportedAt 最新的，顺带处理
         * 「别的路径上出现了更新的课表」这种情况。
         * 旧实现只重读当前路径，所以换路径后永远追不上。
         */
        int ok = refresh_schedule();
        if (ok == 0) {
            s_last_size = (int32_t)st.size;
            s_last_mtime = st.mtime;
            s_have_stamp = 1;
            /*
             * 课表读到之后补写一次回执。
             *
             * 为什么必须补：ack_write 只在 activate 跑一次，而 activate 时
             * 常常还没读到课表（先装模块、后导出，或快应用还没写过文件），
             * 那时回执只能落到分区根的退路，快应用那边未必看得到 ——
             * 表现就是「导出成功了、模块也在跑，关于页却一直显示未检测到」。
             *
             * 这里只在「路径变了」时补写，而不是每次轮询都写：
             * 闪存磨损优先，路径没变说明上次回执已经落在对的目录了。
             */
            {
                static char ack_path_latch[CANOPUS_FS_PATH_MAX];
                int32_t same = 1;
                uint32_t k = 0u;
                if (s_active_path[0] != '\0') {
                    for (k = 0u; k + 1u < sizeof(ack_path_latch); k++) {
                        if (ack_path_latch[k] != s_active_path[k]) { same = 0; break; }
                        if (s_active_path[k] == '\0') break;
                    }
                    if (k + 1u >= sizeof(ack_path_latch)) same = 0;
                    if (!same) {
                        ack_write();
                        for (k = 0u; k + 1u < sizeof(ack_path_latch) && s_active_path[k] != '\0'; k++) {
                            ack_path_latch[k] = s_active_path[k];
                        }
                        ack_path_latch[k] = '\0';
                    }
                }
            }
        }
    }
}

/*
 * 刷新课表：在所有候选里挑 exportedAt 最新的那个文件装载。
 *
 * 早期实现是「记住上次成功的路径，只要它还能读就永远用它」。
 * 那是错的 —— 实测踩到：快应用把新课表写到 files/，模块却一直读
 * cache/ 下几个月前的旧文件，exportedAt 卡在 13:33 不动，
 * 提醒全部按早就过期的时间触发，而界面上一路显示「导出文件」看不出问题。
 *
 * 现在改成：扫一遍候选，谁的 exportedAt 最大就用谁。
 * 路径记忆只用于「同等新鲜时优先」，不再有一票否决权。
 */
static int refresh_schedule(void)
{
    char stored[CANOPUS_FS_PATH_MAX];
    char best[CANOPUS_FS_PATH_MAX];
    int64_t best_at = 0;
    uint32_t i;

    stored[0] = '\0';
    best[0] = '\0';
    s_diag_tried = 0u;
    s_diag_opened = 0u;
    s_summary_read_rc = 0;      /* 每轮重置，避免上一轮的诊断码残留 */

    /*
     * 优先走摘要模式：快应用开关打开后写的「今天剩余的课」小文件。
     * 读到就用它，完全不碰整表 —— 周次/时区快应用已经算好。
     * 读不到（开关没开 / 文件没写）才退回下面的整表流程。
     */
    if (load_summary()) {
        return 0;
    }
    /* 摘要没了：清掉摘要模式，退回整表 */
    na_remind_set_summary(0);
    s_summary_active = 0;

    if (canopus_services_has(s_ctx, CANOPUS_SVC_KV, 1)) {
        (void)s_ctx->kv->get_string(s_ctx, NA_KV_PATH, stored, sizeof(stored));
    }

    /*
     * 第一轮：只看 exportedAt，不装载。
     *
     * 记住的路径优先参与比较 —— 不是直接采用，而是让它有资格竞争：
     * 若它与候选里最新的那个同样新（用户没导出过新文件），
     * 就用它，避免每次都在等值之间来回切换路径。
     */
    if (stored[0] != '\0') {
        best_at = peek_exported_at(stored);
        if (best_at > 0) {
            uint32_t k;
            for (k = 0u; k + 1u < sizeof(best) && stored[k] != '\0'; k++) {
                best[k] = stored[k];
            }
            best[k] = '\0';
        }
    }

    for (i = 0u; i < sizeof(kCandidates) / sizeof(kCandidates[0]); i++) {
        int64_t at;
        if (best[0] != '\0' && same_path(best, kCandidates[i])) continue;
        s_diag_tried++;
        at = peek_exported_at(kCandidates[i]);
        if (at > 0) s_diag_opened++;
        /*
         * 严格大于才替换：等值时保留先出现的（记住的路径排在前面），
         * 避免两个文件内容相同时反复换路径、反复重载。
         */
        if (at > best_at) {
            uint32_t k;
            best_at = at;
            for (k = 0u; k + 1u < sizeof(best) && kCandidates[i][k] != '\0'; k++) {
                best[k] = kCandidates[i][k];
            }
            best[k] = '\0';
        }
    }

    if (best[0] != '\0' && load_from_path(best, 1) == 0) {
        na_log(CANOPUS_LOG_INFO, "schedule loaded from newest candidate");
        return 0;
    }

    /*
     * 兜底一：peek 没能给出结论时，按原顺序逐个试装。
     *
     * 为什么必须有这一步：1.1.7 把选路改成「先 peek exportedAt，取最新」，
     * 结果一旦 peek 失败（读不满、文件结构与预期不同、某些固件 read
     * 一次读不了那么长），best 就是空的，所有候选全被跳过 ——
     * 表现为「界面能开，但文件永远找不到」，比改之前还糟。
     *
     * peek 只是优化：能比出谁更新就用谁；比不出来时，能不能装
     * 仍以 load_from_path 的成败为准，和 1.1.6 的行为一致。
     */
    if (best[0] == '\0') {
        for (i = 0u; i < sizeof(kCandidates) / sizeof(kCandidates[0]); i++) {
            if (load_from_path(kCandidates[i], 1) == 0) {
                na_log(CANOPUS_LOG_INFO, "schedule loaded from candidate (peek failed)");
                return 0;
            }
        }
    }

    /*
     * 兜底二：候选路径都没中，先自己找包目录（/data/app 下含 haooz 的那个），
     * 再递归扫两棵包根。
     *
     * 为什么要「自己找」：2026-12-11 真机探针 `探 a17 q1 v40` 显示模块能列出
     * /data/app 的 17 项，但硬编码候选一个都不中、递归扫描还撞了上限 ——
     * 说明包目录名/层级和猜的不一样，只能现找。
     */
    s_diag_scan_visits = 0u;
    if (search_in_candidate_roots(NA_EXPORT_NAME, 0)) {
        na_log(CANOPUS_LOG_INFO, "schedule loaded from candidate roots");
        return 0;
    }
    search_export_root(NA_EXPORT_NAME);
    s_diag_scan_visits = (uint32_t)s_find_visits;
    /* 探针：/data/app 的项数与是否认出包目录（discover 里已经顺手统计过） */
    s_diag_app_entries = s_pkg_entries;
    s_diag_pkg_found = s_pkg_found;
    if (s_found_path[0] != '\0' && load_from_path(s_found_path, 1) == 0) {
        na_log(CANOPUS_LOG_INFO, "schedule loaded from discovered export file");
        return 0;
    }

    /*
     * 还是没有：候选路径全落空，记一条警告即可。
     * （旧版这里会递归遍历目录树把结构报给诊断页，但新 UI 不再显示这些，
     *  递归遍历纯属浪费，已删除。）
     */
    na_log(CANOPUS_LOG_WARN, "no Nexio cache in candidate paths");
    return -1;
}

/* ---------- 生命周期 ---------- */

static int32_t na_prepare(const struct canopus_context_v1 *ctx)
{
    /*
     * Supervisor 实际上不调用 prepare（见 canopus_supervisor.c 的
     * sup_activate_module），所有初始化都在 na_activate 里做。
     * 这里保留为空实现，只为描述符布局完整。
     */
    (void)ctx;
    return 0;
}

/*
 * 打开诊断页时调用：只试一次系统时钟，成功就设为时间基准。
 *
 * 为什么单独包一层而不是直接把 na_remind_sync_system_clock 交给 UI：
 * 那个函数每次调用都会真的去读固件时钟。放在 on_open 里会被反复执行
 * （页面重绘、Manager 重试），而这里用静态标志确保只真正调用一次 ——
 * 万一固件地址不对，也只冒一次风险，且用户当场能看见。
 */
static int clock_probe_apply(void)
{
    static int done;
    uint32_t sec;

    if (done) return na_clock_valid() ? 0 : -1;
    done = 1;

    if (na_clock_realtime_sec(&sec) != 0) return -1;
    na_remind_set_clock_sec(sec);
    return 0;
}

static int32_t na_activate(const struct canopus_context_v1 *ctx)
{
    s_ctx = ctx;

    /*
     * 注意：Supervisor 只调用 activate，不调用 descriptor->prepare
     * （见 manager/service/canopus_supervisor.c 的 sup_activate_module）。
     * 所以缓冲、课表、调度状态都必须在这里初始化，不能依赖 prepare；
     * 早期把 na_remind_init 放在 prepare 里，导致 s_rem.ctx 一直为 NULL，
     * na_remind_start() 立刻返回 -1，模块被标成 FAILED 并报 -1。
     */
    if (s_json_buf == 0 && canopus_services_has(ctx, CANOPUS_SVC_MEM, 1)) {
        s_json_buf = (char *)ctx->mem->alloc(ctx, NA_FILE_MAX);
    }

    na_schedule_clear(&s_schedule);
    na_remind_bind_schedule(&s_schedule);
    na_remind_init((void *)ctx);
    /* 读取用户设置（提醒开关 / 提前量覆盖），存 KV */
    settings_load();

    /*
     * 系统时钟：绑定 ctx 并按 target_id 解析 clock_gettime 地址。
     * 这一步失败不影响任何功能 —— 只是时间基准退回 exportedAt 方案。
     */
    na_clock_bind((void *)ctx);
    (void)na_clock_probe();

    /*
     * 先把诊断界面登记上，再去读文件。
     *
     * 顺序很关键：1.1.7 起 refresh_schedule 要扫 20+ 个候选路径挑最新，
     * 比早期「命中一个就返回」慢得多。若把它放在 set_entry 之前，
     * 界面注册会被拖后，实测表现为打开就是黑屏 —— 页面根本没被登记上，
     * 而不是渲染出错。
     *
     * UI 渲染只读 s_schedule / s_active_path 这些静态状态，
     * 读文件之前登记完全安全：此时它们都是空值，页面显示「未找到」，
     * 数据装载完成后自然变成实际内容。
     */
    na_ui_bind(&s_schedule, &s_active_path_view, &s_started);
    na_ui_bind_clock(na_clock_valid, na_clock_addr, na_clock_last_rc);
    na_ui_bind_clock_try(clock_probe_apply);
    na_ui_bind_summary(na_remind_summary_count, na_remind_summary_lead,
                       na_remind_summary_first_in_min);
    na_ui_bind_summary_rc(na_summary_diag_rc);
    na_ui_bind_summary_path(na_summary_tried_path);
    na_ui_bind_diag(na_remind_diag_tick_count, na_remind_diag_post_ok, na_remind_diag_post_fail);
    na_ui_bind_bg(na_remind_bg_ok);
    na_ui_bind_scan(na_diag_tried_count, na_diag_opened_count);
    na_ui_bind_probe(na_diag_app_entries, na_diag_pkg_found, na_diag_scan_visits,
                     na_diag_dirs_mask, na_diag_dirs_mask2, na_diag_probe_code);
    na_ui_bind_settings(na_setting_lead_min, na_setting_set_lead_min);
    na_ui_set_entry(ctx);

    /*
     * 徽标位图：把内嵌的位图写到模块私有目录（见 na_ui.h）。
     * 放在激活期做一次，打开界面时就不用碰文件；失败也只是退回圆环，
     * 不影响模块功能。
     */
    na_ui_prepare_assets(ctx);

    /*
     * 界面已登记，现在同步读一次课表。
     *
     * 为什么不延后到第一次 timer 轮询：1.1.9 就是这么做的，结果
     * 「扫描 试 0 开 0」——refresh_schedule 压根没被执行过。原因是
     * 首次装载挂在 on_timer 的 hook 上，而 timer 至少每分钟才跑一轮；
     * 用户打开页面时可能还没到，timer 启动失败时更是永远不到。
     *
     * 放在 set_entry 之后、且仍在 activate 内的好处：
     * - 界面早就登记完了，装载再慢也不会导致黑屏（那才是 1.1.7 的病根）；
     * - 模块一旦启用数据就绪，不用等、也不用重启。
     *
     * 装载失败不算错误（课表可能稍后才导出），tick 会静静不动。
     */
    (void)refresh_schedule();

    /*
     * 免重启更新：把「检查文件是否变过、变了就重读」挂到每分钟的轮询上。
     * 没有这一步时，快应用重新导出后必须重启才能生效 —— 因为 Canopus
     * 只在 activate 时调一次模块。
     */
    na_remind_set_reload_hook(reload_if_changed);
    /* 用户设置钩子：提前量覆盖（提醒总开关在 rpk，模块默认开启） */
    na_remind_bind_settings(0, na_setting_lead_min);

    if (canopus_services_has(ctx, CANOPUS_SVC_TIME, 1)) {
        if (na_remind_start() == 0) {
            s_started = 1;
            (void)na_remind_tick();
        } else {
            na_log(CANOPUS_LOG_WARN, "timer start failed; reminders idle");
        }
    } else {
        na_log(CANOPUS_LOG_WARN, "TIME service missing; reminders idle");
    }

    /*
     * 注意：这里**不要**发"模块已加载"的通知。
     *
     * 1.3.3 试过，但模块在启用/重启/崩溃恢复时会多次 activate，
     * 每次都弹一条就变成骚扰。确认"模块是否运行"改用诊断页本身：
     * 能打开页面 = 模块在跑，这条信息已经够了。
     */

    /*
     * 回执文件：让快应用的关于页能区分「装没装」（见 ack_write 的说明）。
     * 放在最后写 —— 前面的初始化和首次装载都完成了，写出去的这份回执
     * 才代表「模块真的跑起来了」，而不是「刚被拉起」。
     */
    ack_write();

    return 0;
}

static int32_t na_deactivate(const struct canopus_context_v1 *ctx)
{
    (void)ctx;
    na_remind_stop();
    s_started = 0;
    return 0;
}

static int32_t na_stop(const struct canopus_context_v1 *ctx)
{
    na_ui_clear_entry(ctx);
    na_remind_stop();
    s_started = 0;
    if (s_json_buf != 0 && canopus_services_has(ctx, CANOPUS_SVC_MEM, 1)) {
        ctx->mem->free(ctx, s_json_buf);
        s_json_buf = 0;
    }
    s_ctx = 0;
    return 0;
}

static int32_t na_query(struct canopus_status_writer_v1 *writer)
{
    (void)writer;
    return 0;
}

/*
 * 原生应用发布阶段的处理。
 *
 * 这里**不登记启动器条目**（不调 ctx->launcher->register_app）。
 *
 * 为什么不登记：register_app 的唯一作用就是把模块发布成一个应用 ——
 * 桌面上多一个图标，同时页与页之间才走固件的推/弹转场。两者是同一个开关，
 * 固件没有「只登记不显示图标」的选项。按需求选择「不要桌面图标」，
 * 所以不登记。代价是 na_ui.c 的 go_route() 拿不到 route()，退回原地重画：
 * 页与页之间没有系统转场动画，功能一点不少。
 *
 * 「打开界面」不受影响：Manager 用的是自己的单页 scratch 页，与启动器条目无关。
 * 回调本身保留（descriptor 里 HAS_NATIVE_APP 仍在），只负责把托管入口登记上。
 */
static int32_t na_publish_native_app_stage(const struct canopus_context_v1 *ctx,
                                           uint32_t stage)
{
    if (ctx == 0 || stage != 1u) return 0;   /* 阶段 2 由 Supervisor 自己发布 */
    /* 托管界面的入口描述符（set_entry）仍要登记，这一步幂等 */
    na_ui_set_entry(ctx);
    return 0;
}

static const struct canopus_module_descriptor_v1 s_descriptor = {
    sizeof(struct canopus_module_descriptor_v1),
    CANOPUS_ABI_MAJOR,
    CANOPUS_ABI_MINOR,
    /*
     * 只有 HAS_NATIVE_APP：我们不 register_app（见上面那段说明），
     * 就不向系统承诺 REGISTERS_LAUNCHER_ENTRY，免得 Supervisor 白跑发布流程。
     */
    CANOPUS_FLAG_HAS_NATIVE_APP,
    NA_MODULE_ID,
    NA_MODULE_VERSION,
    NA_BUILD_ID,
    CANOPUS_TARGET_ID,
    na_prepare,
    na_activate,
    na_deactivate,
    na_stop,
    na_query,
    0,
    na_publish_native_app_stage,
};

CANOPUS_MODULE_ENTRY(s_descriptor)
