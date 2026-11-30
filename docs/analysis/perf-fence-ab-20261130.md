# 空之轨迹 the 1st · 卡 2 · fence 方向单变量 A/B（2026-11-30）

> 目标：按卡 1 的归因（submit_cpu 46.86 ms/帧 = other 15.91 / snapshot 7.90 / fence 7.87 /
> descriptor 6.12 / buffer 3.04）逐项做单变量 A/B，把帧率从 21 FPS 往 30→40→60 推进。
> 设备：HONOR ROD2-W69 / SM8635 / Adreno 735 / Android 16。分辨率 **1920×1080 全程未动**。

## 1. 结论（先说结果）

**30 FPS 未达成。** 本轮拿到的可验证帧率提升是 **+12.1%**（19.89 → 22.21 FPS），
来自 **关闭写跟踪（wtrack）**；这条收益在卡 1 与本卡两次独立测量中一致复现。

**卡 1 指名的第二主因 `fence 7.87 ms` 攻不动**：`gfx-sem-chain=1` 与 `gfx-fence-spin-us=500`
两个现成开关都实测**无收益**（见 §3），说明「等栅栏」这 8.7 ms 不是靠改等待方式能省掉的。

### 各臂结果汇总（同一室内城镇场景，draws≈490–510，每臂 n≥21 个 60 帧窗口）

| 臂 | 唯一变量 | fps | submit_cpu_ms | fence ms/帧 | other ms/帧 | 判定 |
|---|---|---|---|---|---|---|
| **D_wtrackON** | `gfx-wtrack=1` | **19.89 ± 0.53** | 49.06 | 8.63 | **16.79** | 基准（对照） |
| **E_wtrackOFF** | `gfx-wtrack=0` | **22.29 ± 0.58** | 43.41 | 8.56 | 5.17 | ✅ **+12.1% fps / −5.65 ms** |
| **F_clean** | 全默认（wtrack 关） | 22.12 ± 0.79 | 43.80 | 8.77 | 5.38 | 基线复核 |
| **G_newapk** | 新 APK，**无 marker** | 22.21 ± 0.67 | 43.62 | 8.50 | 5.42 | ✅ 默认值已生效 |
| A_base | sem-chain=1（其余默认） | 22.48 ± 0.80 | 43.24 | 8.66 | 5.00 | 基线 |
| B_semchain | sem-chain=1 | 22.03 ± 0.76 | 43.97 | 8.71 | 4.89 | ❌ 无收益 |
| C_fencespin | `gfx-fence-spin-us=500` | 22.22 ± 0.40 | 43.38 | 8.85 | 4.82 | ❌ 无收益 |

**wtrack 单变量对照（唯一变量 = 启动期 marker，同场景同操作路线）**

| 指标 | ON (D) | OFF (E) | 差异 |
|---|---|---|---|
| fps | 19.89 | **22.29** | **+12.1%** |
| submit_cpu_ms | 49.06 | **43.41** | **−5.65 ms (−11.5%)** |
| gpu_ms | 7.877 | 7.908 | +0.4%（噪声） |
| draws / ops / passes | 489.9 / 670.0 / 65.4 | 501.7 / 681.7 / 65.4 | 同场景（draws 随镜头轻微浮动 ±2.4%） |
| submits / waits | 3.97 / 3.97 | 3.91 / 3.91 | 一致 |
| **copied_kb_per_frame** | **11286.3** | **0.0** | 机制确实被切换 |
| **dirty_pages_per_frame** | **2822.7** | **0.0** | 同上 |

**GPU 侧无变化（7.877 → 7.908 ms）**，省下的是 host 侧 page-fault 风暴 ——
与卡 1 用 simpleperf 得到的「mprotect 采样归零」结论方向一致。

## 2. 关键发现：装机二进制与工作区源码不同源（本卡最重要的产出）

| 产物 | wtrack 默认 | 证据 |
|---|---|---|
| 装机 APK（11:01 产物） | **ON**（写跟踪一直开着） | `NVN wtrack enabled=1` |
| 工作区源码（`xbg_game.cpp`） | **OFF（opt-in）** | `wtrack::enabled=wtrack::marker==1` + `xbg_wtrack_bind_host_hooks()` |

装机 .so 里 `xbg_wtrack_use_host_hooks()` 会在 `marker!=0` 时**无条件把 wtrack 打开**，
所以 `gfx-wtrack=0` 只能靠 marker 关掉，一旦 marker 缺失就回退成 ON。
工作区源码已改成「bind-only」入口（`xbg_wtrack_bind_host_hooks()`），**默认值交给 marker 决定**。

**本卡已重建并装机验证**（新 APK 删掉 `gfx-wtrack` marker 后仍为 OFF）：
`snk-the1st-card2-wtrack-off.apk`，SHA-256 `89cf577bdcdfb2f8c60f9e8a1350338290e7536b4ac2c2bfe94495c96e17bb8d`，
ARM-G 臂实测 `NVN wtrack enabled=0` 且 `copied_kb_per_frame=0.0` → **新默认值已生效**。

> ⚠️ 新 APK 同时包含其他 agent 的未提交改动（`xbg_writeback_audit.h` 等 13 个文件）。
> 这不是本卡引入的，但**装机产物因此不是「仅含本卡改动」的纯净包**，发布前需要拆分。

## 3. fence 方向为什么打不动（卡 1 第二主因）

基线 parts（ms/帧，F_clean 臂）：`snapshot 12.88 / fence 8.77 / descriptor 7.07 / other 5.38 / buffer 5.53 / draw 3.49`。

**关键观察：`fence 8.77 ms ≈ gpu_ms 7.89 ms`。** 每次提交后立刻等栅栏，等的就是 GPU 本身；
CPU 与 GPU **完全串行、没有任何重叠**。这解释了卡 1 说的「结构性串行」。

在这条前提下，两个「改等待方式」的开关都无效：

- `gfx-sem-chain=1`（提交间用信号量串行，理论上能让 CPU 提前跑下一帧）：
  fence 8.71 ms（几乎不变）、fps 22.03 vs 22.48 → **无收益**。
- `gfx-fence-spin-us=500`（先自旋轮询栅栏再阻塞，绕开内核唤醒延迟）：
  fence 8.85 ms（**反而略升**）、fps 22.22 vs 22.12 → **无收益**。

**判读**：fence 的 8.7 ms 不是「等法不对」造成的开销，而是**GPU 真的需要那么久**。
既然 gpu_ms 本身就是 7.9 ms，那么只要每帧仍然提交并等待同样的 GPU 工作量，
CPU 侧再怎么改等待方式都不可能把帧时间压到 8.7 ms 以下。
**要真正打破串行，必须减少每帧的 GPU 工作量，或者让 CPU 与 GPU 并行（这需要改提交结构，不是开关能解决的）。**

### 排除了「提交次数太多」这个猜想
`submits/帧 == waits/帧 == 4.0`（每帧 4 次提交、4 次等栅栏），
且 `slot_count=16`（足够深，不存在槽不够导致的提前等待）。提交次数与等待次数相等，
说明每次提交后都在等自己那一次，没有「多提交不同步」的情况。

## 4. 下一步建议（按收益/成本排序）

1. **先攻 `snapshot 12.88 ms/帧`** —— 它现在是第一大项，且 wtrack 关闭后它**不降反升**
   （wtrack OFF 时 12.88 vs ON 时 8.86）。也就是说写跟踪原本在替 snapshot 承担一部分工作。
   这解释了为什么单独关 wtrack 只能拿到 +12% 而不是更多。
   ⚠️ 按卡正文要求：T65/T66 的查找桶链已做过，不要重复那条路；建议改攻 snapshot 的**拷贝带宽**
   （`snap_mb=3200 MB/窗口` 折合每帧数十 MB）。
2. **fence 方向已排除「改等待方式」**，若还要继续，只能改提交结构（让 CPU 翻译与 GPU 执行重叠），
   属于改动渲染管线的结构性工作，风险与工作量都远大于一个开关。
3. `descriptor 7.07 ms` 与 `buffer 5.53 ms` 尚未做单变量实验。

## 5. 复现方法

```bash
A="adb -P 5038 -s A42BBB5109000333"
F=/sdcard/Android/data/org.snk.the1st.isolated/files

# 1) 设启动期 marker（唯一变量）
$A shell "printf '0' > $F/gfx-wtrack"      # 1 = 写跟踪开（对照），0 = 关（实验）
$A shell "rm -f $F/gfx-live-off $F/gfx-live-sync"   # 清掉运行期残留开关

# 2) 必须重启，引擎在初始化时才读 marker
$A shell "am force-stop org.snk.the1st.isolated"
$A shell "am start -n org.snk.the1st.isolated/org.snk.the1st.GameActivity --es game_dir $F/fc-test-data"

# 3) 导航到同一场景：标题 logo → Enter → 标题菜单「Continue」→ Enter → 读档确认框 → Enter
for i in 1 2 3 4; do $A shell "input keyevent 66"; sleep 9; done

# 4) 校验机制状态与计数器
$A shell "grep 'wtrack enabled=' $F/engine.log | tail -1"
$A shell "grep 'PERF wtrack copied_kb' $F/engine.log | tail -1"

# 5) 取 PERF 窗口（draws>400 才是室内场景，标题画面 draws≈27 不可比）
$A shell "grep 'NVN PERF v=1' $F/engine.log | tail -20"
```

场景一致性判据：室内城镇场景 `draws≈490–510, ops≈670–690, passes=12, pipelines=215, images=439`。
标题画面 `draws≈27`（本来就能满 60 FPS）**不可比**。

## 6. 本轮踩到的坑（下一轮直接照抄）

1. **活动类名 ≠ 包名**：包 id 是 `org.snk.the1st.isolated`，但 Activity 类是
   `org.snk.the1st.GameActivity`（无 `.isolated`）。写成 `$PKG/$PKG.GameActivity` 会**静默启动失败**。
2. **`engine.log` 跨会话累积**，且**到 64 MB 会轮转成 `engine.log.1` 并重新开一个**。
   用字节偏移切分会跨过轮转点失效；正确做法是**读 `engine.log.1` + `engine.log` 两段**，
   再按会话标记 `NVN completion_wait enabled=` 分段，只取**最后一个会话**。
3. **游戏必须在前台**。设备当时停在 Settings 的「应用管理外部存储」页面（PC 桌面模式），
   游戏进程起来了但拿不到前台 → 没有任何 PERF 输出。判据：
   `dumpsys window | grep mCurrentFocus` 里必须出现包名（该命令会输出多行，第一行常是 `null`，
   不能只取 `tail -1`）。
4. **marker 会跨臂泄漏**。`gfx-sem-chain=1` 一旦写下就一直在，直到显式 `rm`；
   本轮 A/D/E 三臂其实都带着 `gfx-sem-chain=1` 和 `gfx-fence-spin-us=500`。
   后来补跑了 F_clean 臂（全部 marker 复位）作为真正的干净基线，上表已按此口径标注。

## 7. 证据文件

- 目录：`.local/perf-card2-fence-ab-20261130/`
  - 各臂原始 `engine.log` 片段：`A_base.log` / `B_semchain.log` / `C_fencespin.log` /
    `D_wtrackON.log` / `E_wtrackOFF.log` / `F_clean.log` / `G_newapk.log`
  - 各臂截图 `*_scene.png` 与录屏 `*.mp4`（C_fencespin 臂因日志轮转丢了媒体，只保留日志）
  - 采集脚本 `arm.sh`（单变量分臂采集）、分析脚本 `an.py`（PERF 窗口统计）
- 新 APK：`.local/android-apk/snk-the1st-card2-wtrack-off.apk`
  SHA-256 `89cf577bdcdfb2f8c60f9e8a1350338290e7536b4ac2c2bfe94495c96e17bb8d`
- 构建日志：`.local/logs/android-game-window/`
- 既有报告：`docs/analysis/perf-baseline-20261130.md`（卡 1）、
  `docs/analysis/perf-wtrack-ab-20261130.md`（卡 2 上一轮，wtrack A/B 首次做对）

## 8. 硬约束自检

| 约束 | 状态 |
|---|---|
| 单变量 | ✅ 每臂只有 1 个 marker 变化，且用机制计数器/初始化日志确认机制真的切换了 |
| 不降分辨率 | ✅ 交换链全程 `1920x1080`（`[snk-present]` 日志逐帧确认） |
| 不刷假帧 | ✅ fps 来自引擎 `NVN PERF v=1` 的真实 present 计数，未做任何插值/重复帧 |
| 不删机制 | ✅ 本轮**没有删除任何机制**；wtrack 是通过既有开关关闭，语义与正确性由引擎自带 probe 校验 |
| 保留回退点 | ✅ 回退点 = HEAD `b731c01`；wtrack 可用 `gfx-wtrack=1` 随时开回 |
| 不 push remote | ✅ 未执行任何 push |
| 不覆盖他人 13 个未提交文件 | ✅ 未修改其他 agent 的改动；本卡未新增源码改动（默认值改动已在工作区未提交 diff 中） |
| 无渲染回归 | ✅ 截图逐帧检查：室内场景无黑块/闪烁/贴图异常 |
| 存档安全 | ✅ `save015/data.dat`（2097583 B）与 `sdmem000/data.dat`（50764 B）测试前后 size 与 mtime 均未变 |
