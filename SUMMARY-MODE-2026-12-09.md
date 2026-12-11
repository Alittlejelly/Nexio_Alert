# 摘要模式实现说明（2026-12-09）

> 目标：让 rpk（快应用）里的课表能触发课前通知，但**不再把整张表交给 Canopus 模块**。
> 方案：快应用只写「今天剩余的课」这一小段摘要，模块读它、到点弹通知。

---

## 一、为什么这么做

原来的链路是「快应用导出整表 → 模块解析整表 → 模块自己算周次/单双周/调休/时区 → 提醒」。

问题：
- 整表几 KB，模块要完整解析 + 自己实现一套周次算法；
- 数据大、逻辑重，模块侧出错面大。

摘要模式把「算哪天有课」留在快应用（它本来就有完整且正确的逻辑），
只把「哪一刻提醒、提醒什么」这一小段交给模块：

```
快应用 schedule.getTodayCourses()  →  今天剩余的课（已算好周次/调休/时区）
   ↓ 写成小 JSON（几十~几百字节）
{"v":1,"exportedAt":<ms>,"lead":10,"classes":[
   {"at":<上课时刻 epoch_ms>,"name":"高等数学","loc":"A101"}, ...]}
   ↓
Canopus 模块读它 → 到点弹通知（只比时间，不解析整表、不算周次）
```

**关键点**：`at` 是快应用算好的**绝对时刻（epoch 毫秒）**，模块直接和系统时钟比即可。

---

## 二、快应用侧改动（D:\mimoProject\MI Band）

| 文件 | 改动 |
|---|---|
| `src/common/sync.js` | 新增 `buildSummaryJson()` / `exportSummaryToFile()` / `readBackSummary()`；导出到 `export default` |
| `src/pages/index/index.ux` | 新增「课前提醒」开关卡片（`<switch>`）；`onToggleRemind` / `writeRemindSummary` / `loadRemindSwitch`；onShow 时若开关打开自动写摘要；import `@system.storage` |

### 开关语义

- **开关 = 自动导出**：打开后，每次快应用回到前台（onShow）就自动写一次摘要，不用再手动点导出。
- 开关状态存 `storage` key = `nexio_alert_remind_on`（`'1'`/`'0'`），跨启动保留。
- 摘要文件路径：`internal://files/nexio_alert_summary.json`（与整表导出同目录）。

### 为什么开关能自动写、而旧的整表导出不能

旧整表导出要 `storage.get`（异步），快应用前台只活 1~5 秒，回调常来不及。
摘要用 `schedule.getTodayCourses()` 读**内存里已恢复的课表**（同步），
只有最后 `file.writeText` 异步，但摘要只有几十~几百字节，前台几秒足够写完。

### 仍有的限制

**快应用没有后台**，所以开关做不到「后台到点发信号」。到点弹通知仍由常驻的
Canopus 模块负责。开关省掉的是「每次手动点导出」。

---

## 三、模块侧改动（D:\mimoProject\canopus version）

| 文件 | 改动 |
|---|---|
| `src/na_summary.c/.h` | **新增**。解析摘要 JSON（`na_json` 游标），得 `classes[]` + `lead` |
| `src/na_remind.c/.h` | 新增摘要模式：`na_remind_set_summary()`、`summary_tick()`、`now_epoch_ms()`；`na_remind_tick` 摘要有效时优先走摘要 |
| `src/nexio_alert.c` | 新增 `load_summary()`；`refresh_schedule()` 优先读摘要，读不到才退回整表 |
| `Canopus.toml` | sources 加 `src/na_summary.c` |
| `tests/summary_test.c` | **新增** 15 项：解析、字段顺序、缺 loc、空 classes、非法 at、lead 越界、坏 JSON |
| `scripts/run_tests.sh` | 两个链接 na_remind.c 的测试加 `na_summary.c`；新增 summary_test |

### 摘要 vs 整表：二选一

- 摘要文件存在且解析成功 → **摘要模式**（不碰整表）。
- 摘要读不到（开关没开 / 文件没写）→ 清摘要、**退回整表模式**（原逻辑不变）。
- 摘要 `classes` 为空数组（今天没课了）→ 仍算摘要有效，模块保持摘要模式、不提醒
  （不会退回整表按旧数据乱弹）。

### 时间对齐

`now_epoch_ms()` 由 `s_clock`（日序 + 当天内毫秒，含 +8h 本地偏移）叠加单调增量，
再减回 `NA_TZ_OFFSET_MS` 得到 UTC epoch 毫秒，与快应用 `Date.getTime()` 对齐。

---

## 四、构建与验证结果

```
模块 build : PASS ×2 target，0 undefined，52658 字节常驻
模块 tests : 全部通过（含新增 summary_test 15/15）
模块 package: dist/nexio_alert-1.5.0.canopus  163840 B  versionCode 28
rpk build  : PASS，dist/com.haooz.chedule.release.2.0.6-release.rpk  148565 B
```

---

## 五、部署与真机验证步骤

### 部署

1. 装模块：AstroBox 导入 `dist/nexio_alert-1.5.0.canopus`（pending_switch，重启生效）。
2. 装快应用：导入 `dist/com.haooz.chedule.release.2.0.6-release.rpk`。
3. 重启手环 → 打开安装器表盘点 Run（装载 Supervisor）。

### 验证

1. 打开 Nexio 快应用 → 诊断/关于页 → 把「课前提醒」开关**打开**。
   - 应显示「已更新 N 节课」。
2. 打开 Canopus 模块诊断页，确认进入摘要模式（看「时钟」行 `系统时钟`）。
3. 在「上课时间 − 提前量」那一分钟守着，确认弹「N 分钟后上课 / 课程名 / 地点」。

### 排查

| 现象 | 可能原因 |
|---|---|
| 开关打开显示「已更新 0 节课」 | 今天没课了，或课表没同步到快应用 |
| 模块诊断页仍显示整表信息 | 摘要文件没写到 `internal://files/nexio_alert_summary.json` |
| 到点不弹 | 时钟不可用（诊断页「时钟」行非 `系统时钟`）/ timer 没起 |

---

## 六、回退

摘要模式是**叠加**的：摘要读不到就自动退回整表。想完全回到旧行为，
不打开快应用开关即可（模块会走整表流程）。旧整表导出按钮仍保留。
