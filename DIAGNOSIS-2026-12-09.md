# 全链路诊断报告：rpk 课表 → 课前通知

> 目标：让 rpk（快应用 Nexio 课程表）里的课表数据能传到 Canopus 模块，
> 并在上课前（例如 10 分钟）弹出「N 分钟后上课」通知。
>
> 结论先行：**代码层面整条链路已经打通，模块侧轮询/通知逻辑完整且正确，
> 时钟已真机验证。真正的卡点不在代码，而在「导出是手动的」和「通知尚未真机实测」。**

---

## 一、整条链路（数据流）

```
手机 Nexio App
   │  推送 v4 整表（含 settings.pre_class_reminder_minutes）
   ▼
快应用 storage  key = nexio.schedule.payload.v3
   │  用户在「关于/诊断页」点「导出课表」
   │  sync.exportScheduleToFile()：storage.get → 包一层 {"exportedAt":<ms>,"payload":<整表>}
   │  @system.file.writeText 依次试 3 个候选路径
   ▼
设备文件  internal://files/nexio_schedule.json   （首选，实测可写可读）
   │
   ▼
Canopus 模块 nexio_alert（always-resident）
   │  activate：登记诊断页 → 同步 refresh_schedule() → 起 60s timer
   │  timer 每 60s：reload_if_changed() → sync_system_clock() → na_remind_tick()
   │  refresh_schedule：扫 22 个候选，挑 exportedAt 最新的装载
   ▼
na_remind_tick：算「现在」，命中 [开始-提前量, +1min) 窗口 → notify->post
   ▼
手环通知：「N 分钟后上课 / 08:00 高等数学 / A101」
```

---

## 二、逐段核对结果

| 环节 | 位置 | 状态 | 说明 |
|---|---|---|---|
| 手机→快应用 storage | `sync.js` `persist()` | ✅ 已有 | key=`nexio.schedule.payload.v3`，含 `settings` |
| 快应用→导出文件 | `sync.js` `exportScheduleToFile()` | ✅ 已有（**手动**） | 包 `exportedAt`，试 3 路径 |
| 导出路径正确性 | `EXPORT_PATH_CANDIDATES` | ✅ | `internal://files/` 排第一，实测可写 |
| 模块读文件 | `nexio_alert.c` `refresh_schedule()` | ✅ 完整 | 22 候选 + peek 挑最新 + 目录兜底 |
| 剥壳 | `extract_payload()` | ✅ | 处理 `{"exportedAt","payload"}` 外壳 |
| 课表解析 | `na_schedule.c` | ✅ | v4 整表、周次、调休、假期 |
| **提前量读取** | `na_schedule.c:313` | ✅ | 读 `settings.pre_class_reminder_minutes`（1–120），缺省 15 |
| 时间基准 | `na_clock.c` + `na_remind.c` | ✅ 真机验证 | `clock_gettime(CLOCK_REALTIME)`，误差不累积 |
| 提醒判定 | `na_remind.c` `na_remind_tick()` | ✅ 逻辑完整 | 窗口 `[start-lead, +1min)`，去重，不补发 |
| 通知投递 | `notify->post()` | ⚠️ **未真机实测** | 逻辑在，但「真的弹」没验证过 |

**结论：没有发现代码缺陷。** 链路每一段都有实现，且模块侧逻辑自洽。

---

## 三、真正的卡点（不是代码 bug）

### 卡点 1：导出只能手动，且必须停留几秒（最主要）

快应用（Vela）**没有后台**：退出即进程结束，异步 `storage.get` 回调会被打断。
所以 `onShow` 自动导出被移除（见 `index.ux:559` 注释），只剩诊断页手动点击：

```
点「导出课表」→ 等显示「已导出 N 字 / 导出于 HH:MM:SS」→ 再退出
```

**影响**：课表数据只在用户主动导出那一刻更新。若用户不导出，模块读到的
是旧文件（或根本没有）。**但时间不受影响**——时钟已走系统时钟，不依赖导出。

### 卡点 2：通知「真的会弹」从未实测

`NOTES-2026-12-09` 明确写：「确认提醒真的会弹：时间已经准了，现在只差实际验证通知」。

- 逻辑上：`na_remind_tick` 命中窗口就 `notify->post`，返回 0 才 mark_fired。
- 但设备上 `notify->post` 是否真弹、息屏时是否弹（`timer_set_background` 依赖
  TIME 组版本 ≥ 2），**都没有真机证据**。

### 卡点 3：提前量默认 15 分钟，不是 10 分钟

- 模块：`sch->pre_class_lead` 缺省 15（`na_schedule.c:179`）。
- 快应用：`DEFAULT_PRE_CLASS_LEAD` 缺省也是 15。
- 手机下发 `pre_class_reminder_minutes` 后跟随手机值。
- **想固定 10 分钟**，要么手机端设 10，要么改模块/快应用缺省值。

---

## 四、验证步骤（建议按顺序做）

### 步骤 A：确认导出链路（不用连电脑）

1. 手环上打开 Nexio 快应用 → 诊断/关于页 → 点「导出课表」
2. 等出现「已导出 N 字」「导出于 HH:MM:SS」「文件内 HH:MM:SS」
3. 打开 Canopus 模块诊断页，逐行核对：

| 诊断页行 | 期望 | 不符时的含义 |
|---|---|---|
| 时钟 | `系统时钟` | `失败 rc=N` / `无地址` → 时钟不可用，退回 exportedAt |
| 文件 | `internal://files/nexio_schedule.json` | `未找到` → 导出没落盘或路径不对 |
| 扫描 | `试 22 开 2` | `试 0 开 0` → refresh 没执行；`开 0` → 路径全错 |
| 课程 | `N 门课`（≥1） | `0 门课` → 解析失败或文件空 |
| 时间基准 | `12/09 周三 HH:MM` 与状态栏一致 | 不一致 → 时钟/时区问题 |
| ↳ Raw | 与快应用「文件内 HH:MM:SS」**逐位相同** | 不同 → 模块读的是另一份旧文件 |

**关键判据**：诊断页「Raw」秒数与快应用「文件内」秒数逐位一致 = 模块读的就是刚导出的那份。

### 步骤 B：确认提前量

诊断页「课程」分区会显示「课前提前量 N 分钟」。
- 若显示 15 而你想要 10：见第五节改法。
- 若显示的不是手机设的值：检查手机端 `pre_class_reminder_minutes` 是否下发。

### 步骤 C：真机验证通知（最关键、尚未做过）

1. 找一节**今天/明天确实有课**的课（诊断页「课程」≥1 且今天有课）。
2. 在「上课时间 − 提前量」那一分钟守着（例如提前量 10 分钟、8:00 的课，7:50 守着）。
3. 观察手环是否弹「10 分钟后上课 / 08:00 课程名 / 地点」。
4. 若没弹，按下面排查：

| 现象 | 可能原因 | 查法 |
|---|---|---|
| 完全没弹 | timer 没起 / TIME 服务缺失 | 诊断页「运行」行看定时器状态 |
| 时间点不对（早/晚很多） | 时钟基准错 | 诊断页「时钟」「时间基准」行 |
| 该弹没弹 | 窗口错过（轮询 60s，窗口 1min） | 属正常边界，错过不补发 |
| 息屏不弹 | `timer_set_background` 未生效 | 需 TIME 组版本 ≥ 2；看 `canopus_services_has` |

> ⚠️ 提醒窗口只有 1 分钟宽（轮询周期）。若设备 timer 抖动，可能刚好错过那一分钟。
> 这是设计取舍（宁可不弹也不乱弹），不是 bug。

---

## 五、若要「固定 10 分钟」怎么做（按需，尚未改）

三处任选其一，**建议改手机端**（最省事、不重打包）：

| 方案 | 位置 | 改动 | 代价 |
|---|---|---|---|
| ① 手机端设 10 | Nexio App 设置 | 把课前提醒设为 10 分钟 | 无，重新推一次课表即可 |
| ② 改模块缺省 | `na_schedule.c:179` `sch->pre_class_lead = 15` → `10` | 仅当手机没下发时生效 | 需重编 + 提版本 + 重装 + 重启 |
| ③ 改快应用缺省 | `schedule.js` `DEFAULT_PRE_CLASS_LEAD` | 同上 | 需重打包 rpk |

> 注意：模块优先用手机下发的值。若手机已下发 15，改模块缺省不生效。
> 想强制 10 分钟，得改手机端，或在模块里改成「忽略手机值、固定 10」。

---

## 六、代码事实清单（供核对）

- 模块版本：**1.4.2 / versionCode 27**，产物 `dist/nexio_alert-1.4.2.canopus`（152576 B，2 target）
- 轮询周期：`NA_POLL_MS` = 60s（`na_remind.c`）
- 提醒窗口：`[start_min - lead, start_min - lead + 1)` 分钟
- 去重键：`(日期, 课程下标, 提醒时刻)`
- 时间：系统时钟优先，`exportedAt` 兜底，都没有则静默
- 时区：写死东八区 `NA_TZ_OFFSET_MS`（换时区要改）
- 快应用导出路径：`internal://files/nexio_schedule.json`（首选）
- 快应用 storage key：`nexio.schedule.payload.v3`
- 提前量来源：`settings.pre_class_reminder_minutes`（1–120，缺省 15）

---

## 七、一句话总结

**链路代码已通，缺的是「手动导出」这一环的可靠性和「通知真机实测」这一环的证据。**
下一步最有价值的事：**按步骤 C 找一节课守着，确认通知真的弹**——这是唯一还没被验证的核心机制。
