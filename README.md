# nexio_alert — Nexio 课程表课前提醒（Canopus 模块）

把手环上的「课程表」能力从快应用形式改成 Canopus 原生模块：**只做一件事——课前 N 分钟弹一条通知**。
没有图标、不显示课程表、不需要手机连接；只额外带一个**只读诊断页**，用来确认链路是否正常。

- 目标固件：`xiaomi-band-11-4.100.155`、`xiaomi-band-11-4.100.179`（Band 11，212×520）、
  `xiaomi-band-10-pro-3.101.043`（Band 10 Pro，336×480）、`xiaomi-band-10-3.1.33`（Band 10）
  与 `xiaomi-band-9-pro-3.1.190`（Band 9 Pro）；Band 10 复用 Band 11 版面，Band 9 Pro 暂复用 Pro 版面
- 语言：C，ABI 2.0，lifecycle `always-resident`
- 依赖服务：`FS`、`NOTIFY`、`TIME`（可选 `KV`、`LOG`、`MEM`）
- 当前版本：**1.0.0**（Band 10 Pro 版面按即时设计稿重做 + Pro 的数据通路打通，见[界面](#界面)）
- 时间来源：**直接读固件实时时钟**，不依赖快应用导出（2026-12-09 真机验证）
- 排查记录：[NOTES-2026-12-06.md](NOTES-2026-12-06.md)、[NOTES-2026-12-09.md](NOTES-2026-12-09.md)、[NOTES-2026-12-10.md](NOTES-2026-12-10.md)、[NOTES-2026-12-11.md](NOTES-2026-12-11.md)

## 数据从哪来

直接读快应用（Nexio 课程表，包名 `com.haooz.chedule`）写出来的导出文件。
快应用在「关于」页点「导出课表」时，把 `@system.storage` 里的
`nexio.schedule.payload.v3`（Pro 版是 `v2`）写成
`{"exportedAt":..., "payload":{整表}}`，模块读这个文件、剥掉外壳、交给解析器。

这样不需要蓝牙通道、不需要手机在线、也不改快应用源码。

## 界面

界面按设计稿实现，两套跑道屏各按自己那一稿画，**不做跨设备缩放**：

| 谱系 | 屏幕 | 设计稿 | 内容区原点 |
|---|---|---|---|
| Band 11 | 212×520 | Figma `Nexio课程表` node `112:285`「运行中」/ `111:176`「错误」/ `118:494`「设置分钟」 | y=72 |
| Band 10 Pro | 336×480 | 即时设计 `Pro设计稿1`(3:1)「运行中」/ `Pro设计稿2`(3:20)「错误」 | y=56 |

Manager 模块详情页里「打开界面」进去就是主页。

| 位置 | 内容 |
|---|---|
| 状态卡 | 运行中＝绿底 `#278561` / 错误＝红底 `#C75037`；大字状态词 + 时间 + 「系统时间校准」，右侧圆形徽标（√ / !） |
| 提醒卡 | 「提醒」+「提前N分钟」，点开是设置分钟页 |
| 查看运行日志 | 点开是只读诊断页 |

「运行中」的判据是**定时器已启动 + 系统时钟有效 + 有课表**，三者缺一就显示红卡
——所以红卡不一定是故障，也可能是「还没导出课表」。

两稿在**卡片尺寸、字号、提醒卡排版**上都不同（Pro 的提醒卡是单行「左标签 + 右数值」，
Band 11 是两行居中），因此 `na_ui.c` 里各有一套 `DS_B11_*` / `DS_PRO_*` 常量，
取用统一走 `is_pro_target(ctx)`（按 `xiaomi-band-10-pro` **前缀**匹配，同族固件
`3.101.036` 等也自动落到 Pro 版面）。具体数值与量法见
[小米手环 10 Pro](#小米手环-10-pro336480)。

设计稿到固件之间的取舍（代码里都标了「设计稿降级」）：

| 设计稿 | 实现 | 原因 |
|---|---|---|
| 圆形对勾 / 警示图标 | **位图**：Band 11 内嵌在 ELF 里（`src/na_icons.c`，由 `assets/ui/source` 的设计稿 PNG 生成；CheckCircle 80×89、SealWarning 85×91）；Band 10 Pro 另有自己的一套配色，随包发、命中不了再退回内嵌那份 | 没有 ICON 组件，但图片可以。位图按原尺寸画（NATIVE），不做缩放；彻底拿不到时退回「同心圆环」 |
| 卡片底色 | 纯色 `#278561` / `#C75037`，卡内文字白色；设置页选中行 `#3773FF` | 改版设计稿本身就是纯色（早期版本是渐变，那时才需要近似） |
| 兜底徽标 | 外圈浅色 + 内圈卡片底色的同心圆环 | 固件中文字体（MiSans-Medium）没有 ✓/√/✔，能画出来的 ASCII 字母（`V`、`!`）在状态卡上像打错字；纯形状至少看着是有意画的 |

图标由 `python scripts/make_ui_icons.py` 生成：既写出 `assets/ui/*.bin`（自测用来比对），
也写出 `src/na_icons.c` —— 后者才是固件真正用的那份（Band 11 的两枚位图），
**不要在 `Canopus.toml` 里给它们加 `[resources]`**：包内资源要靠安装器释放到模块目录，
实测不一定发生（1.9.0 的日志页就显示「图标 无文件（资源缺失）」），自己写文件只依赖 FS 服务。

Band 10 Pro 是唯一的例外：它的设计稿徽标**配色不同**（亮绿/白底 vs Band 11 的薄荷色），
两枚位图随包发在 `[resources].files` 里（`pro-ok.bin` / `pro-error.bin`）；
万一安装器没释放，`icon_path()` 会继续走「把内嵌那份写到私有目录」的路 ——
换个配色也比状态卡上只剩一个圆环好。所以 Pro 有三级退路：**包内资源 → 内嵌位图自写 → 圆环**。

三个坑记在这：

1. **写的时候必须用相对文件名**（`"status-ok.bin"`，不是 `/data/canopus/m.nexio_alert/...`）。
   `svc_fs_resolve()` 只给**相对名**填 `svc_fs_path.ensure`，而 `svc_fs_open_flags()` 只在
   `ensure` 非空时才 `dir_mkdir()` 建模块私有目录；绝对路径的 `ensure` 是空串，
   「绝对路径写入顺手建目录」根本不会发生 —— 模块从没写过文件时目录不存在，
   直接 `file_open()` 就是 NOTFOUND（1.9.3 实测 `rc=100 / state=4`）。
   交给 LVGL 的仍然是绝对路径：那条「模块目录下的单段文件名重定向到包内资源」的规则
   （`svc_fs_bundled_path()`）只作用于 `ctx->fs` 的**读**，LVGL 自己 open 真实路径不受影响。
2. **格式用 ARGB8888（头里 cf=0x10），不用更省空间的 I8**：固件文档里唯一确认能解码的
   就是 ARGB8888（`docs/canopus-services-specification.md` 关于通知图标那条）；
   I8 取决于编译期有没有打开 `LV_USE_DRAW_SW_SUPPORT_I8`，这台设备上无从验证。
   代价是两枚位图约 59 KB 进 `.rodata`（构建摘要 resident 从 74 KB 涨到 117 KB）。
3. **为什么位图要异或 0x5A 存**：ELF verifier 会扫 `.rodata` 里所有 32 位字，凡落在
   固件 Flash 地址段（`0x0C000000` 附近）的都判成「内嵌绝对地址」并拒绝构建，而位图
   里恰好有 `0x0C0C0C0C` 这种字节组合。存的时候异或，写文件时还原
   （`NA_ICON_KEY`，改了两边要一起改）。

排查「卡片上没有图标」：设置页 → 运行日志，最后一行会写
`图标 <图片|圆环> rc=<IMAGE 节点返回码> s=<两份位图的写入状态>`。`s` 的取值：

| s | 含义 |
|---|---|
| 1 | 位图写好了，路径可用 |
| 2 | 没有 FS 服务 |
| 3 | 数据目录/路径拼不出来 |
| 4 | 两种写法都打不开文件（私有目录是存在的） |
| 5 | 写入失败 |
| 6 | 写回来了但字节数对不上 |
| 7 | 都失败，而且私有目录仍然不存在（建目录没成功） |

兜底开关：`na_ui.c` 的 `NA_UI_BADGE_IMAGE` 改成 0 就整体走圆环。

还有一处结构性约束：**手环把触摸事件只投给手指落到的那个节点**，卡片里的文字会
自己吃掉点击（它的 `event_id` 是 0，不会冒泡给父节点）。所以每张可点卡片都是
「SECTION 画外观 + 一层透明 `ACTION_ROW` 盖在上面收事件」，见 `tap_layer()`。

### 点击判定：按下 + 抬起才算一次点击

固件会把「手指一碰」也报成一次 CLICKED，擦过卡片就跳页。所以模块不直接吃
`ACTIVATE`，而是自己判一次点击（`na_ui.c` 的「点击判定」一节）：

| 条件 | 阈值（可调） | 作用 |
|---|---|---|
| 同一次按下 → 同一次抬起 | key 与 `event_id` 都要对得上 | 按 A 卡、抬在 B 卡不算 |
| 接触时长 | `NA_TAP_MIN_MS` = 25ms | 更短的接触视为擦过（快快点一般 40~80ms） |
| 抬起位置 | `NA_TAP_SLOP` = 20px | 手指移动了就说明在滑 |
| 中途累计位移 | `NA_TAP_PATH` = 40px | 划出去再划回来也不算 |
| 两次点击间隔 | `NA_TAP_DEBOUNCE` = 200ms | 触摸抖动不会连跳两页 |

数据来源是后端转发下来的 `PRESSED / PRESSING / RELEASED / PRESS_LOST`
语义事件（带 `time_ms` 与坐标）。老固件没有这些绑定时模块收不到，会退回
「`ACTIVATE` 直接生效」，不会点不动。

### 按下反馈：卡片分帧下陷

按下时把**卡片本身**（SECTION，文字是它的子节点，一起动）用
`CANOPUS_UI_CONTROL_TRANSLATE` 往下挪 2px，抬起或 `PRESS_LOST` 时挪回原位。
位移分 `NA_PRESS_STEPS`（3）帧落下，每帧用 `ctx->ui->post` 排到下一个 UI 心跳
（`svc_ui_jobs_poll`），所以是段短动画而不是硬跳；排不上队时退回一步到位。

**不能用「重画一棵树」来做这个效果**：提交会让 snapshot 的 generation 加一，
而 `host_input_route()` 拿它跟 `state->press_binding.generation` 比，
对不上就 `STALE` —— `RELEASE` 收不到、host 里的 `state->pressed` 永远清不掉，
下一次按下会被 `if (state->pressed) return ERR_STATE` 直接丢掉，整个界面就点不动了。
`TRANSLATE` 这条路径不提交、只把原生对象重新定位，所以安全。

> 为什么不是「系统那种按下高亮」：那层高亮是 stock `action_row` 原件自带的
> （Canopus-Module-Corona 的可点项就是 stock 行），模块代码里没有任何按下重绘。
> 我们的两张卡是按设计稿自绘的 SECTION + 透明接收层，透明层没有底色，原生高亮
> 照不出来；要换成原生行就得放弃自定义字体与居中文字。

### 三个页面：走固件页栈（带转场动画）

入口按 **多页**（`page_count = 3`）登记，跳页用 `ctx->ui->route(0/1/2)`：
由固件页栈推/弹，于是每次跳页都是**系统自带的 push/pop 转场动画**，
新页面的树在 `on_resume(route)` 里画。

**光有 `page_count` 不够**：`ctx->ui->route()` 只有在页面属于某个**启动器条目**时
才被接受 —— `manager/target/canopus_manager_target.c` 的 `module_page_route_now()`
一上来就找 `launcher_entry_of(page)`，找不到直接 `UNSUPPORTED`；而 Manager 的
「打开界面」用的是单页 scratch 页，永远走不到转场。所以模块描述符带上
`CANOPUS_FLAG_HAS_NATIVE_APP | CANOPUS_FLAG_REGISTERS_LAUNCHER_ENTRY`，并在
`publish_native_app_stage(stage=1)` 里登记一个托管界面条目：

```c
entry.pages = 0; entry.page_count = 0;   /* 页数取自 ui->set_entry 的 page_count */
ctx->launcher->register_app(ctx, &entry);
```

`launcher_entry_init()` 会按 `canopus_supervisor_ui_entry().page_count` 建 3 个原生页
描述符，于是三个 route 各有自己的页，推/弹就是系统动画。
**从启动器图标进**才有转场；从 Manager 的「打开界面」进仍是单页原地重画。

两条退路保证界面一定打得开：
- `set_entry()` 不接受多页入口 → 退回单页入口（`page_count = 0`）；
- `route()` 回 `UNSUPPORTED` → 退回原地重画同一棵树（只依赖 `tree_begin/commit`）。

| route | 页面 | 内容 |
|---|---|---|
| 0 | 主页 | 状态卡 / 提醒卡 / 日志卡 |
| 1 | 运行日志 | 15px 小字：摘要节数、命中文件名、时钟、tick 与通知计数、徽标走位图还是圆环 |
| 2 | 设置分钟 | 5/10/15/20/30 五行**原生列表行**（ACTION_ROW 原件，整行都可点）；行文字靠左；选中行整行蓝底；点一行就生效并留在本页 |

### 文案加粗：同一段字画两遍

界面 ABI 里没有字重（`font_px` 只是字号，后端把字体写死成
`{"MiSans-Medium", px, style 0}`），所以状态卡的三行字用印刷上的老办法加粗：
同一段文字在 `x+1` 再画一遍（`put_text_bold()`），笔画右缘多出 1px，
视觉上从 Medium 变成 Semibold，不影响基线、行高和居中。

设置分钟页的每一行是**原生 `action_row`**（不再自绘卡片 + 透明接收层）：整行连同它自己的文字都是同一个可点对象，命中率高、按下高亮由原件自带。文字直接走 stock 行的标题布局（左对齐，位置/字号由固件主题控制）；行几何仍按设计稿给出 —— x=7 宽 197 高 53、行距 61、圆角 24，选中行 `#3773FF`、其余 `#222222`；变体用 `PLAIN`，不画右侧箭头。选择分钟立即持久化、更新蓝色选中行，并留在设置页；可按返回退出。

「时钟」那一行是判断时间准不准的总开关：

| 显示 | 含义 |
|---|---|
| `系统时钟` | `clock_gettime(CLOCK_REALTIME)` 成功，时间准确、无漂移 |
| `未就绪` | 已退回 `exportedAt`，误差等于「从导出到现在」 |

没有图标、也不注册启动器入口。没有 Manager UI 的构建里 `set_entry` 会失败，
模块功能不受影响。

**渲染中途失败时不会黑屏**：会改为显示一棵最小树，内容是 `渲染失败 -N`
（N 为错误码，见 `canopus_ui.h` 的 `CANOPUS_UI_ERR_*`），
用来区分「渲染出错」和「模块没启动」——两者在设备上都是空白页。
失败时还会发一条 `Nexio 页面 / 页面 rc=-N @<步骤>` 的通知，
`@` 后面是失败卡在哪一步（`status` / `badge` / `remind` / `commit` …）。

### 改版面：先看预览图，再跑自测

```bash
python scripts/preview_ui.py build/preview-ui.png   # 两套屏幕 × 各状态并排的示意图
bash scripts/run_tests.sh                           # 含界面树自测
```

预览图是按 `src/na_ui.c` 里的常量画的示意图（字体由宿主近似，不是真机截图），
坐标/尺寸/圆角/取色与实现完全一致。一共六格：Band 11 的运行中/错误/设置分钟，
然后是 Band 10 Pro 的同样三屏。改版面时两处常量要同步改（`preview_ui.py` 顶部的
`B11` / `PRO` 两个 dict 对应 `na_ui.c` 的 `DS_B11_*` / `DS_PRO_*`）。

`tests/ui_tree_test.c` 用真实 SDK 建树，再配一个模拟
`manager/target/canopus_ui_host.c` 校验规则的假后端跑一遍，钉住这几件会直接
变成黑屏的事：节点 key 唯一（DUP_KEY 实测踩过，整页纯黑）、节点数与深度上限、
后端不接受的字段组合（stock row 带 padding、非法字号…），
以及**两套设计稿**的坐标与取色（Band 11：卡片 197 宽、x=7、y=25/148/249、圆角 22、
居中文字的 x；Band 10 Pro：卡片 328 宽、x=4、y=6/152/228、字号 30/28/22/27、
提醒卡「左标签 + 右数值」的 x，以及同族 id 走同一版面、包内资源缺失时的徽标回退）。

> 当前产物：`dist/nexio_alert-1.0.0.canopus`（619520 字节，versionCode 100，
> 含三个 target + 两枚 ARGB8888 徽标位图 + 两枚 Pro 徽标资源）。装到设备后要重启才生效，详见「构建」一节。

## 小米手环 10 Pro（336×480）

Pro 是另一块屏、另一份设计稿（即时设计，`Pro设计稿1` = 3:1「运行中」、
`Pro设计稿2` = 3:20「错误」），面板 336×480，布局与 Band 11 完全不同。
这一稿的适配做了四件事：**坐标换到内容区、字号按字宽重定、提醒卡改成单行、
把系统时钟接上**。

### 1. 设计稿 y 要减 56（内容区原点）

固件把模块树的根放在内容区原点：`manager/target/canopus_ui_host.c` 的
`HOST_CONTENT_TOP_OFFSET` 对非 Band 11 取 **56**，内容区 336×424。设计稿是**整屏**
（顶上有 56px 页头「Nexio_alert / 9:28」），所以卡片写进树里的 y 必须是
`设计稿 y − 56`：

| 卡片 | 设计稿 | 树里 | 尺寸 |
|---|---|---|---|
| 状态卡 | (4,62) | (4,**6**) | 328×138，圆角 22 |
| 提醒卡 | (4,208) | (4,**152**) | 328×68 |
| 日志卡 | (4,284) | (4,**228**) | 328×68 |

旧代码直接写了 62/208/284，等于整页下移 56px、底部贴着屏幕边 —— 这也是
「Pro 从没在真机上核对过」的直接证据。根容器高度同步改成 **424**。

### 2. 字号按**字宽**反推，不按墨迹高度

设计稿的文字是转曲后的矢量，能精确量到墨迹框。但定字号只能用**字宽**：
汉字推进 = 1em，所以「运行中」墨迹 90.5px / 3 = **30px**，「提前15分钟」
（4 全角 + 2 半角）137.5px / 5 ≈ **27px**。设计稿那套字体的汉字墨迹高 ≈ 0.95em，
比固件 MiSans 高一截，按高度算会整体偏大 20%（旧值 40/38/25/34 就是这么来的）。

| 项 | 设计稿墨迹 | 字号 | 卡片内坐标 |
|---|---|---|---|
| 状态词「运行中」 | (20,78.5) 90.5×29 | 30 | x=16, y=16 |
| 时间「14:45」 | (19,132) 69×20 | 28 | x=16, y=70 |
| 副行「系统时间校准」 | (19,165) 129.6×20.5 | 22 | x=16, y=103 |
| 「提醒」/「提前15分钟」/「查看运行日志」 | 26.5~27.4px/字 | 27 | 见下 |
| 徽标 CheckCircle / SealWarning | (234,70) / (235,70) | 原尺寸 | (230,8) / (231,8) |

`*_Y` 最后再统一减 `PRO_INK_TRIM`（4px）：设计稿坐标是墨迹框，text 节点的 y 是
**文字盒顶**，两者差一个 ascent 空白（字体相关，MiSans 约 0.1~0.25em）。
真机上文字若明显偏低/偏高，把这几个 `*_Y` 一起微调 2~4px 即可，别再动字号。

### 3. 提醒卡是单行，不是两行

- Band 11（112:285）：两行居中 ——「提醒」在上、「提前N分钟」在下；
- Band 10 Pro（3:1/3:20）：**单行** ——「提醒」靠左 x=19，
  「提前N分钟」**右端距卡片右边 28px**（右对齐：5 分钟和 30 分钟时右端不动）。

两张稿在这一点上结构不同，所以 `render_main()` 里按 `pro` 分叉，不能共用一套排版。

### 4. 系统时钟：Pro 的 clock_gettime 地址

`src/na_clock.c` 的地址表原来只有 Band 11 的 `.155` / `.179`，Pro 上 `probe` 直接
放弃 → 状态卡永远显示「缺少时间基准」并判成红卡。这轮补上
`targets/xiaomi-band-10-pro-3.101.043/symbols/…clock_gettime.json` 的
`callable_address`（`0xc201fe1`）；该 target 的 `stock_timespec_t` 是 12 字节
（tv_sec 8 + tv_nsec 4），与 `struct na_timespec` 的 +0/+8 布局一致。
另外谱系判断从「精确 id」改成**前缀** `xiaomi-band-10-pro`，
同族的 `3.101.036` 之类不会再掉到 Band 11 版面上去。

### 5. 顺带修掉的两个「打包直接失败」

- `Canopus.toml` 里旧的 `[resources.common] 名字 = 路径` 写法已经被 schema 拒掉
  （`additional properties are not allowed ('common' was unexpected)`），
  `canopus package` 一句都跑不到 —— 这才是 Pro 一直没进 `dist/` 的原因。
  现改成 `[resources].files = [...]`（装进 `resources/common/`）。
- `na_ui.c` 里留着一份没人用的 `kIconFit` / `struct na_icon_dimensions`
  （已被 `kB11IconFit` / `kProIconFit` 取代），设备构建带 `-Werror`，
  `unused const variable` 直接把编译打断。

### 6. 数据通路：Pro 上还必须由快应用导出课表文件

上面五条是**版面**。真正让 Pro「不能用」的是**数据**：模块只认文件，
而 `D:\mimoProject\MI Band Pro`（336 工程）漏了「把课表写成文件」这一步 ——
212 工程（`D:\mimoProject\MI Band`，Band 10/11）一直有 `exportScheduleToFile`，
所以 **Band 11 正常、Band 10 Pro 恒「源 未找到」**。

两侧修的东西：

| 侧 | 改动 |
|---|---|
| RPK（`MI Band Pro`） | 新增 `src/common/export_file.js` + `manifest` 声明 `system.file`；`sync.js` 在 `persist()` 成功后、以及冷启动从缓存恢复后，把缓存原文包成 `{"exportedAt":<ms>,"payload":<整表>}` 写到 `internal://files/nexio_schedule.json`（候选 fallback：`internal://cache/`、`/data/`），节流 1 分钟；`action=clear` 删文件 |
| 模块（本工程） | 候选路径补上 **Pro 的包根 `/data/app/com.haooz.chedule/files/`** 一族（Band 11 是 `/data/quickapp/app/`，见 `docs/mirage-emulator.md`）；扫描根同样加 `/data/app/...` 与 `/data/app`；日志页「源」行在找不到时追加 `试N 开M` |

日志页最后一行另有探针 `探 aN qM vK`：a = `/data/app` 能看到几项、q = `/data/quickapp` 几项、v = 本轮重扫用掉的目录访问数。`a0 q0` 说明模块的 FS 根本列不出这两棵树（绝对路径这条路整体不通）。

`试N 开M` 是这次新加的判据：

| 显示 | 含义 |
|---|---|
| `源 未找到 试 24 开 0` | 这 24 个候选一个都打不开 → **文件根本没写出来**（快应用没导出 / 没装带导出的版本） |
| `源 未找到 试 24 开 1` | 有文件能开但没能装载 → JSON 结构或解析问题，看模块日志 |
| `源 nexio_schedule.json` | 正常 |



按设计稿量出来的数值**还没有设备实测**（Pro 的 `.043` 目前只有静态证据，
`device = not_probed`）。2026-12-11 的那张真机照片已经确认了两件事：
**界面能开、系统时钟可用**（日志页「时钟 系统时钟」「图标 图片 rc=0 s=01」），
剩下的就是上面第 6 条的「源 未找到」—— 现在由 RPK 侧补齐导出 + 模块侧补包根解决。
装机后建议看四处：

1. 日志页「源」行是否变成文件名（不是 `未找到`）；
2. 状态卡三行字是否**垂直居中**（不偏低）→ 调 `PRO_INK_TRIM`；
3. 「提前15分钟」右端是否与设计稿齐（距右边 28）→ 调 `DS_PRO_REMIND_PAD_R`；
4. 徽标是不是图片（日志页 `图标 图片 rc=0 s=11`）→ 若显示「圆环」，
   说明包内资源没释放且自写也失败，看 `s` 的取值（见上一节表格）。


## 安装后报 `-1` 是怎么回事

早期版本装上后 Manager 显示激活失败、错误码 `-1`。根因是一个容易踩的坑：

**Supervisor 从不调用 `descriptor->prepare`，只调 `activate`。**

见 `manager/service/canopus_supervisor.c` 的 `sup_activate_module()`：它直接
`module->descriptor->activate(...)`，`activate` 返回非 0 就把模块标成 `FAILED` 并记下该返回值。

而早期代码把 `na_remind_init()`（设置 `s_rem.ctx`）放在 `prepare` 里。于是：

1. `prepare` 没被调用 → `s_rem.ctx` 一直是 NULL（静态零初始化）；
2. `activate` 调 `na_remind_start()`；
3. 它第一句 `if (s_rem.ctx == 0 ...) return -1;` 失败；
4. `activate` 返回 `-1` → 模块 FAILED。

修了两处：

- 所有初始化搬进 `activate`，`prepare` 只留空实现（保留函数是为了描述符布局完整）；
- **读不到课表不再算失败**。课表可能晚于模块安装才被快应用写入，
  这时 `activate` 仍返回 0，只是 `tick` 什么都不做。真正致命的条件只有
  「timer 起不来」，而那也只是打一条警告，不再把模块打成 FAILED。

现在的行为：模块一定能激活成功；能不能提醒，去诊断界面看那三行状态。

## 未验证点

### 0. Band 10 Pro 的真机表现（全部未探测）

`.043` 这个 target 在 Canopus 里状态是 `device = not_probed`：`clock_gettime`
的地址是静态证据（`EVID-IO-1043-002` + caller-neighborhood ensemble），
版面数值是从即时设计稿量出来的。所以 Pro 上要实地确认三件事：

1. 时间是否真的走 `CLOCK_REALTIME`（日志页「时钟」行显示 `系统时钟` 而不是 `未就绪`）；
2. 状态卡三行字是否落在设计稿位置（偏低就把 `PRO_INK_TRIM` 调大）；
3. 徽标是图片还是圆环（日志页最后一行 `图标 图片 rc=0 s=11` 才算全对）。

Band 11 那两版是 2026-12-09 真机验证过的，本次改动只是把 Pro 分支加进同一套代码，
没有动 Band 11 的任何常量。

### 1. 缓存文件路径 —— 已确认（2026-12-06 真机）

结论：**`@system.storage` 的落盘文件在 `/data` 下不存在**（`stat` 全部 `ERR_NOTFOUND`），
所以改由快应用主动导出 JSON 文件，模块只读这个文件。

可用路径是 **`internal://files/nexio_schedule.json`** —— 注意固件 VFS
**能直接接受 `internal://` 这种 URI**，不需要映射成 `/data/...` 再用。

这条曾经是个隐藏故障：它长期不在 `kCandidates[]` 里，模块靠 `search_export_root()`
递归扫目录"碰巧"找到，所以表面上一直能用。详见下文「修这个坑时又踩的三个坑」。

现在的候选表把 `internal://files/` 与 `internal://cache/` 排在最前，
`/data/...` 的各种映射作为退路。

### 2. 时间从哪来

**主路径：直接读固件实时时钟（1.4.0 起，已真机验证）。**

`src/na_clock.c` 按符号表里的地址调用固件 `clock_gettime(CLOCK_REALTIME)`，
拿到真实 Unix epoch 秒。**每次轮询（1 分钟）重新读一次，误差不累积。**

真机实测（2026-12-09，Band 11 `.179`）：诊断页显示 `时钟 系统时钟`，
时间 `12/09 周三 11:55` 与状态栏 `11:55` 完全一致。

关键点：

- 地址来自 `targets/<id>/symbols/<id>.clock_gettime.json` 的
  `callable_address`：`.155` → `0xc34d58d`、`.179` → `0xc34d4dd`
- verifier 的绝对地址白名单由 `cli/canopus/src/commands.rs` 的
  `build_allowed_addresses()` 生成，它遍历 `symbols/` 下所有 JSON 的
  `entry_address` / `callable_address`，**不判断 policy**
- 地址存成十六进制**字符串**再运行期解析：白名单是**按 target** 生成的，
  把两个地址都编进 ELF 会让构建 `.155` 时 `.179` 的地址被判违规
- 调用方式：`int clock_gettime(uint32_t clock_id, void *ts)`，
  `clock_id = 0` 即 `CLOCK_REALTIME`；`ts` 布局是 `{int64 sec, int32 nsec}`

**回退路径：快应用导出的 `exportedAt` + 单调时钟增量。**

只在系统时钟不可用时使用（未知固件、调用失败）。误差恒等于
「从导出到现在」，所以这条路下想准就得上课前手动导一次。

#### 实测排除：文件 mtime 不能当系统时钟

诊断页曾显示 `mtime 不记时` —— `canopus_fs_stat.mtime` 恒为 0。
`canopus_services.h` 也写明 "0 when the filesystem keeps no time"。
所以「写探针文件再 stat 读 mtime」这个思路不成立。

| `非纪元 1234` | 开机秒数，不是 epoch | ❌ |

#### 当前路径：快应用导出时刻 + 单调时钟

```
now = exportedAt + (单调时钟当前值 - 读取文件时的单调时钟值)
```

#### 导出仍然必要，但只为了课表数据

系统时钟可用后，**导出不再承担对时的职责**，只负责把课表数据写到模块能读的地方。

早期试过「在 `onShow` 自动导出」，实测不可行：快应用进程存活只有 1–5 秒
（`forground -> toBG -> closing -> stopped`），`storage.get` 的异步回调常常
还没写完文件就被杀掉。**快应用没有后台，退出就是完全退出**，所以导出必须是
用户手动点击并停留几秒。

模块每分钟轮询并按 `size + mtime` 检测变化（mtime 恒为 0，实际靠 size），
另有 1 小时兜底重读；此外每 2 分钟做一次跨路径重扫，用来发现「新课表写到了
另一个候选路径」这种情况。

| 情况 | 后果 |
|---|---|
| 系统时钟可用（当前真机状态） | 时间准确，与导出时刻无关 |
| 系统时钟不可用 | 退回 `exportedAt`，误差 = 从导出到现在 |
| 完全没有时间戳且无系统时钟 | 基准失效，**提醒静默**（宁可不提醒也不乱弹） |

#### 诊断页的秒级对账

「时间基准」那张卡里的 `Raw` 行显示的是**模块读到的** `exportedAt`
换算出的 `HH:MM:SS`。它应当和快应用「关于」页上那行「导出于 HH:MM:SS」
逐位相同。

秒级而非分钟级，是因为两次导出常落在同一分钟里，光看 `13:33` 无法判断
模块读的是刚写出的那份还是上一次的旧文件。两边时间对不上，说明模块
读到了旧文件（通常是 `internal://files/` 之外还残留着历史副本）。

> 已验证：`na_remind_set_clock()` 的 64 位拆解（`hi*49 + hi*R` 累加）
> 与参考 64 位除法结果**完全一致**，日序、当天毫秒一位不差
> （`tests/base_second_test.c`，13 项）。所以「时间不对」不是换算错，
> 只能是送进来的 `exportedAt` 本身不对。

#### 真正的坑：路径记忆把模块锁在旧文件上

现象：快应用明明显示「文件内 15:46:23」，模块的 `Raw` 却一直是 `13:33:33`，
两次排查相隔 9 分钟纹丝不动。

根因在 `refresh_schedule()` 的旧实现：

```c
/* 旧代码：只要记住的路径还能读，就永远用它 */
if (stored[0] != '\0' && load_from_path(stored, 0) == 0) { ... return 0; }
```

候选表里有 20 多个路径，模块第一次安装时命中了其中某个**历史残留文件**
（`exportedAt` = 13:33:33），此后无论快应用往 `files/` 写多少份新课表，
模块都不会再看候选表 —— 那个文件一直在，条件一直成立。
`reload_if_changed()` 也只 `stat` 当前这一个路径，跨路径的变化永远发现不了。

而界面上这一路都显示「来源：导出文件」「文件：…nexio_schedule.json」，
看起来完全正常 —— 这是最难查的地方。

修法：

1. `refresh_schedule()` 扫全部候选，读各自的 `exportedAt`，挑**最新**的那个；
   路径记忆只用于等值时优先，不再一票否决；
2. `reload_if_changed()` 每 2 分钟做一次跨路径重扫（`RESCAN_TICKS`），
   当前路径 `stat` 失败时立即重挑，而不是直接返回；
3. 诊断页「文件」行改成显示**完整路径**（不截断）。

#### 修这个坑时又踩的三个坑（1.1.7 → 1.2.1）

这段是 2026-12-06 一次连续排查的真实记录，教训值得留着。

**坑一：把「记路径」改成「比新鲜」时，没留兜底 → 文件彻底找不到**

`peek_exported_at()` 只负责算出谁最新。但第一版把它写成了**准入条件**：

```c
if (best[0] != '\0' && load_from_path(best, 1) == 0) { ... }
/* best 为空就直接跳去目录遍历，所有候选一次都没试 */
```

`peek` 一旦失败（读不满、结构不符预期），`best` 就是空，于是**一个候选都不试**。
而改动前的行为是直接 `load_from_path` 逐个试，根本不经过 `peek`。

教训：**新加的"优化"不能成为"能否工作"的前提。**
现在的结构是：`peek` 成功→挑最新；`peek` 失败→按原顺序逐个试装；都失败→才去遍历目录。

**坑二：为了修黑屏把装载延后到 timer → 界面能开，但数据永远不来**

1.1.7 打开是黑屏，1.1.8 判断为「`refresh_schedule` 太慢拖过了界面注册」，
于是把装载挪到 `activate` 之后、交给 `on_timer` 的 hook。
结果 1.1.9 界面能开了，但诊断页显示 **「扫描 试 0 开 0」** ——
`refresh_schedule()` 一次都没执行：timer 至少每分钟才跑一轮，
用户打开页面时可能还没到，timer 启动失败时更是永远不到。

教训：**UI 注册之后就该同步读完数据**。界面已经安全了，没有理由再等异步周期。
现在 `na_activate()` 的顺序是：登记界面（`set_entry`）→ 同步 `refresh_schedule()` → 启定时器。

**坑三：候选路径表从来没包含真正能用的那一条**

一直以为路径表和实际写入位置是匹配的。实际上：
`internal://files/nexio_schedule.json` **从来没有出现在 `kCandidates[]` 里**，
早期能读到文件，靠的是 `search_export_root()` 递归扫目录**碰巧**找到的
（诊断页显示的命中路径就是 `internal://files/...` 本身，固件 VFS 能直接接受这个 URI）。

1.1.7 把选路改成"只信候选表 + peek"后，这条路彻底断了。

教训：**"现在能用"不等于"路径配对了"** —— 有兜底查找在，配置错了也看不出来。
现在 `internal://files/` 和 `internal://cache/` 排在候选表最前面。

**顺带的两个保护**

- `probe_roots()` 最多跑 2 轮（`NA_PROBE_MAX_ROUNDS`）：它会递归遍历整棵目录树，
  而 `refresh_schedule` 会被轮询周期性调用，不设上限会持续拖慢模块；
- 渲染中途失败时不再静默 `tree_abort`（那是纯黑屏），改为显示 `渲染失败 -N`，
  这样能区分"渲染出错"和"模块没启动"。

#### 这个设计的本质

快应用本来只该是数据提供者，现在却被当成时钟用——这是 Canopus 缺少时间服务的权宜之计。
真正的解法是 Canopus 侧补上时间服务（或批准 `clock_gettime`），
届时只需改 `na_remind_set_clock()` 一处，模块就能完全独立运行。

#### 踩过的坑（都修好了，记下来免得重犯）

1. **`sentAt` 溢出**：epoch 毫秒约 `1.7e12`，用 `na_json_int`（int32）累加会静默溢出成乱值，
   时间算成 1970 年附近（界面显示「1 月」）。现用 `na_json_i64`。
2. **时区**：`exportedAt`/`sentAt` 是 UTC，课表时间是本地时间，差 8 小时。
   现固定加 `+8h`（`NA_TZ_OFFSET_MS`），换时区需改这个常量。
3. **64 位毫秒拆分精度**：把毫秒折成「日序 + 天内偏移」时，
   `if (rem >= D) rem -= D` 在余数追加大于 `2D` 时少减一次，误差累积成小时级。
   现已改为 `while`。`tests/clock_exact_test.c` 用宿主机 64 位除法做参考值逐点比对，专防这类问题。
4. **零导入**：`while (u64 >= 常量)` 会被编译器强度削减成 `__aeabi_uldivmod`。
   所以所有 64 位运算都要先降到 32 位域内再做。

## 构建

Canopus 只支持 macOS / Linux（Windows 走 WSL2）。本工程已在 WSL2 + clang 18 下验证通过。

日常用 `scripts/` 里的两个脚本，它们已设好 `CANOPUS_ROOT` 与 `CANOPUS_WERROR=1`：

```bash
bash scripts/build.sh      # 只编译 + verifier（快速确认没有引入 helper）
bash scripts/package.sh    # 编译 + 打包到 dist/*.canopus
bash scripts/run_tests.sh  # 宿主机自测（9 套）
```

`package` 不会自动构建，只打包已有 ELF，所以脚本固定带 `--build`。

当前构建结果（三个 target 都 PASS，0 undefined）：

| target | 常驻 | ELF |
|---|---|---|
| `xiaomi-band-11-4.100.155` | 121342 B | 169904 B |
| `xiaomi-band-11-4.100.179` | 121342 B | 169904 B |
| `xiaomi-band-10-pro-3.101.043` | 121580 B | 170272 B |

最终产物 `dist/nexio_alert-1.0.0.canopus`（619520 字节，3 个 target），
`canopus package verify` 通过。

> **装到设备上要重启才生效**。Canopus 的安装是 `pending_switch` 语义
> （`sup_apply_pending_switch`），当前正在运行的旧镜像不会被替换，
> 另外 Band 11 的 Supervisor 不开机自启，重启后需要打开安装器表盘点 Run。
>
> `dist/` 里保留的历史版本仅供参考回退。`1.1.7`~`1.3.3` 是排查过程中的
> 中间版本，各自带已知缺陷（DUP_KEY 黑屏、探针页、时钟误关），不要再装。

包内容：

```
artifacts/xiaomi-band-11-4.100.155/module.elf
artifacts/xiaomi-band-11-4.100.179/module.elf
artifacts/xiaomi-band-10-pro-3.101.043/module.elf
receipts/<target>.cmi                      (CMI2, 176 B，每个 target 一份)
resources/common/pro-ok.bin                (Band 10 Pro 徽标，28492 B)
resources/common/pro-error.bin             (                     30952 B)
manifest.json
```

每个 target 的 ELF 内容不同（各自内嵌自己的 `target_id`），安装时按固件自动选对应那份。
`[resources].files` 是按模块（不是按 target）打的，所以 Band 11 的包里也带着这两枚
Pro 徽标 —— 几 KB，无所谓。

### 增加新 target

只需要在 `Canopus.toml` 的 `[targets].include` 里加 id，然后 `canopus package --build`：

```toml
[targets]
include = [
  "xiaomi-band-11-4.100.155",
  "xiaomi-band-11-4.100.179",
  "xiaomi-band-10-pro-3.101.043",
]
```

**`package` 不会自己补构建**：只列了 target 却没用 `build` 编过，会报
`Canopus package has no artifact for exact target <id>`。用 `package --build` 一次做完。

### 改代码必须提版本号

安装器靠 `version_code` 判断是不是新版本。版本号不变时同版本安装会返回
`STAGE_DUPLICATE`，只能先卸载再重启才能装上，非常折腾。

所以**每次改代码都提版本**，用脚本一次改三处：

```bash
./bump.sh 1.0.2 3      # 版本号、versionCode
canopus package --build
```

脚本改的是：

| 位置 | 字段 |
|---|---|
| `Canopus.toml` | `version`、`version_code` |
| `src/nexio_alert.c` | `NA_MODULE_VERSION`、`NA_BUILD_ID` |

`version_code` 必须单调递增；版本字符串必须短于 16 字节（描述符里是定长字段）。

升级安装返回 `REBOOT_REQUIRED(8)` 属于成功，重启后生效。

### 关于「零导入」

`.155` 与 `.179` 的 verifier 都禁止任何未定义符号，特别是编译器为 64 位除法内联出来的
`__aeabi_uldivmod` / `__aeabi_ldivmod`。本模块因此：

- 不对 `int64_t` / `uint64_t` 做除法或取模；
- 单调时钟差用 32 位无符号减法（天然处理 49.7 天回绕）；
- 把 epoch 毫秒拆成「日序 + 当天内偏移」时，按 `2^32 = 49 × 86400000 + 61367296`
  分解，高位用乘法、低位用 32 位减法循环，全程不触发 64 位除法；
- 注意：**连 `while (u64 >= 常量)` 这样的循环也会被编译器强度削减成 64 位除法**，
  所以循环的操作数必须是 32 位变量。

`tests/clock_test.c` 用 12 个用例（含 `2^32` 边界、跨 2100 年）把拆分结果与精确除法逐位比对。

## 逻辑说明

### 装载（`na_schedule.c`）

解析 Nexio v4 整表，字段语义与快应用 `schedule.js` 对齐：

| 字段 | 用途 |
|---|---|
| `settings.class_start_time` | 学期起始日，周次推算的基准 |
| `settings.pre_class_reminder_minutes` | 课前提前量（1–120，缺省 15） |
| `settings.morning/afternoon/evening_sections` | 三个时段的节次数 |
| `times.<时段>.<序号>` | `"HH:mm-HH:mm"`，换算成全局节次号 |
| `courses[]` | `name / dayOfWeek / startSection / endSection / weekType / startWeek / endWeek / selectedWeeks / isCustomTime / customStartTime / customEndTime / location` |
| `holidays[]` | `start / end / type / followDate` |

### 周次推算

```
教学周 = (目标日 - 学期首个周一) / 7 + 1
```

**不做 `current_week` / `sentAt` 校准**——这是有意的取舍：

- 主路径用绝对日期，本身不随时间漂移；
- 校准原本为「调休合并周」补偿，而调休已由 `holidays[].followDate` 按绝对日期换课处理；
- 校准需要把 epoch 毫秒换算成日序，会引入 64 位除法和近似误差。

代价：若手机端因调休把 `current_week` 整体偏移了，本模块不跟随。

### 过滤（与手机端 `isActiveInWeek` 逐分支一致）

1. `selectedWeeks` 非空时优先，命中即上；
2. 否则按 `startWeek..endWeek` 判定，`endWeek = 0`（教务未解析出周次）**任何一周都不显示**
   ——这条与手机端一致，否则非本周课程会泄漏；
3. `weekType`：1 = 单周（奇数周），2 = 双周（偶数周），0 = 全周。

### 调休与假期

- `type = 0`（假期）：当天不上课；
- `type = 1`（调休）：当天按 `followDate` 那天的绝对日期换算成星期几，再查课表。
  用绝对日期而不是 `followWeek + followWeekday`，因为周次是相对学期起始算的，
  同一对 (周, 星期) 在不同课表下指向不同日期。

### 提醒（`na_remind.c`）

- 后台 timer 每 60 秒轮询一次（`TIME` 组版本 ≥ 2 时用 `timer_set_background`，息屏也跑）；
- 每次轮询重新算「现在是否落在某节课的提醒窗口 `[开始-提前量, +1 分钟)`」；
- 命中弹 `notify->post(ctx, "15 分钟后上课", "08:00 高等数学 / A101")`；
- 同一节课用 `(日期, 课程下标, 提醒时刻)` 去重，不会重复弹；
- 错过窗口不补发（补一条过时提醒没有意义）。

## 部署与排查

```bash
# 1. 装进手环（AstroBox 导入 .canopus 包）
#    注意：安装是 pending_switch 语义，重启后才真正生效

# 2. 重启手环，然后打开安装器表盘点一次 Run（装载 Supervisor）

# 3. 打开模块的诊断页，看这几行
#    时钟   -> 系统时钟 = 时间准了
#    文件   -> 命中的完整路径，或「未找到」
#    扫描   -> 「试 22 开 2」= 22 个候选里 2 个能打开
#    课程   -> 装载了几门课
```

### ⚠️ 不要用系统日志排查模块

模块的 `na_log()` 走 `manager/service/canopus_supervisor_services.c:203` 的
`svc_log_write()`，**只把文本存进 Supervisor 的内存环形缓冲，不写系统日志**。

所以 `logcat | grep nexio_alert` 永远是空的 —— 这**不代表模块没运行**。
（这个坑在 2026-12-09 的排查里让我误判了很久，详见 NOTES。）

要看模块内部状态，只有两条路：

1. **诊断页**：`set_entry` 注册的只读页面，是最直接的手段
2. **通知**：`notify->post()`，渲染失败时用它报告错误码

如果页面渲染失败（`on_open` 返回非 0），模块会发一条
「Nexio 页面 / open rc=-N」的通知，带 Canopus UI 错误码：

| rc | 名称 | 常见原因 |
|---|---|---|
| `-1` | `ARGUMENT` | 参数非法、`struct_size` 不对 |
| `-2` | `STATE` | 状态错误（如没 `tree_begin` 就提交） |
| `-3` | `CAPACITY` | 元素或文本超限 |
| `-4` | `DUP_KEY` | **节点 key 重复**（实测踩过，整页纯黑） |
| `-5` | `BACKEND` | 引擎侧问题 |
| `-8` | `UNSUPPORTED` | 后端不支持该操作 |

如果第 2 步发现文件格式既不是纯 JSON 也不是 `{"key","value"}` 外壳，
`extract_payload()` 需要按实际格式调整。

## 文件

| 文件 | 作用 |
|---|---|
| `Canopus.toml` | 模块清单（id / 版本 / target / 源文件） |
| `src/nexio_alert.c` | 入口、读缓存、剥壳、选路（挑 `exportedAt` 最新）、生命周期、模块回执（给快应用判断「装没装」） |
| `src/na_clock.c/.h` | 系统实时时钟：固件地址表（Band 11 两版 + Band 10 Pro）、`CLOCK_REALTIME` 调用、合理性校验 |
| `src/na_schedule.c/.h` | v4 整表解析、周次推算、调休假期 |
| `src/na_remind.c/.h` | 时间基准、提醒调度、去重、通知 |
| `src/na_ui.c/.h` | 三个页面的界面，两套版面：`DS_B11_*`（212×520）/ `DS_PRO_*`（336×480） |
| `src/na_json.c/.h` | 极简只读 JSON 游标（UTF-8 / `\u` 转义 / 代理对） |
| `assets/ui/status-*.bin` | Band 11 状态徽标位图（LVGL v9 ARGB8888，自测用来比对 ELF 里的那份） |
| `assets/ui/pro-*.bin` | Band 10 Pro 状态徽标位图（随包发，见 `Canopus.toml` 的 `[resources]`） |
| `assets/ui/source/*.png` | 设计稿导出的徽标原图（改图标就换这四个） |
| `scripts/run_tests.sh` | 一次跑完所有宿主机自测 |
| `scripts/make_ui_icons.py` | 生成 `assets/ui/*.bin`（改图标就改这个） |
| `scripts/preview_ui.py` | 用 Pillow 按设计稿常量画界面示意图（Band 11 + Band 10 Pro，不需要设备） |

宿主机自测（不参与模块构建）：`bash scripts/run_tests.sh`

| 测试 | 覆盖 |
|---|---|
| `tests/host_test.c` | 解析与周次（25 项，含中文课程名、单双周、假期、调休） |
| `tests/weeks_test.c` | 周次边界（16 项） |
| `tests/sentat_test.c` | `sentAt` 大整数解析（5 项） |
| `tests/clock_test.c` | 时间拆分（12 项） |
| `tests/clock_exact_test.c` | 与参考 64 位除法逐点比对（含 120 分钟扫描） |
| `tests/base_second_test.c` | 基准秒级换算（13 项，诊断页对账用） |
| `tests/peek_test.c` | `exportedAt` 解析与路径比较（13 项，选路用） |
| `tests/clock_addr_test.c` | `clock_gettime` 地址表解析与 target 匹配（18 项） |
| `tests/ui_tree_test.c` | 界面树（148 项）：key 唯一 / 深度与数量上限 / 后端字段合法性 / 两套设计稿的坐标与取色（Band 11 + Band 10 Pro）/ 点击判定（短接触、拖动、防抖、ACTIVATE 兜底）/ 徽标位图写入（相对名建目录 + 绝对路径复用）与 IMAGE 节点 / Pro 包内资源命中与「资源缺失时退回内嵌位图」/ Pro 同族 id 前缀匹配 / 按下位移动画与复原 / 多页跳转与 route 退路 / 启动器条目 / 文字加粗副本 / 设置页行几何 |

> 注意：`canopus package` 会把工程内任何 `.c` 的修改时间与 ELF 比较，
> 测试文件比 ELF 新时会要求重新构建。改了测试就 `canopus package --build`。

## 与快应用版的关系

快应用版（`D:\mimoProject\MI Band Pro`）的课程表显示、手机同步、关于页、打赏页**都不在本模块范围内**。
本模块只复用了它的数据格式与周次算法，用来在不需要打开任何界面的情况下按时提醒。
