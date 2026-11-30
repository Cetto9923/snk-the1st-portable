# 基线采集与 submit_cpu 46ms 瓶颈归因

- 卡：`T-baseline-20261130`（卡 1 · 只读测量）
- 日期：2026-11-30 17:2x – 17:40 CST
- 设备：荣耀平板 GT Pro（`HONOR ROD2-W69` / SM8635 / Adreno 735），Android 16
- ADB：`adb -P 5038 -s A42BBB5109000333`（5037 为僵尸 server，未使用）
- 装机包：`org.snk.the1st.isolated`（DEBUGGABLE，`app_type=debuggable`）
- 代码基线：分支 `task/T94-unified-v2`，HEAD `b731c01`（工作区 `.local/unified-v2`）
- 本卡性质：**只读测量**。未修改任何 `src/` 代码，未提交、未推送，未触碰存档。

---

## 0. 结论摘要（先看这个）

| 结论 | 证据强度 |
|---|---|
| **基线可复现**：fps 20.8±0.4、submit_cpu 46.8±1.0ms | 629 个连续前台窗口 |
| **瓶颈是 CPU 提交路径**，GPU 仅 7.37ms（44% 预算） | 引擎 PERF + simpleperf |
| **46.8ms 归因已拆解到 17 个排他子项**，最大三项占 79% | 引擎内置 `parts_ms_per_frame` |
| **头号可去除开销 = `wtrack` 写跟踪**：单变量实测 fps +14.6%、submit_cpu −6.17ms | A/B 实测 + 两份 native 采样剖析 |
| **第二瓶颈 = `fence` 等待 7.9ms**（submit 与 wait 几乎 1:1），属结构性串行 | 计数器 + 源码 + `gfx-live-sync` 对照实验 |
| **第三 = `descriptor` 6.1ms**，其中 `build` 占绝大部分 | `desc_ns_per_frame` |

一句话：**46ms 不是"GPU 慢"，而是 CPU 端同时在做三件重活——写跟踪的 page-fault 风暴（可去掉）、每次提交都等 GPU（结构性）、以及每帧重建描述符集。**

---

## 1. 复现步骤（命令原文）

### 1.1 拉起游戏到前台

```bash
adb -P 5038 -s A42BBB5109000333 shell \
  monkey -p org.snk.the1st.isolated -c android.intent.category.LAUNCHER 1
```

确认前台（后台会被系统节流，指标无效）：

```bash
adb -P 5038 -s A42BBB5109000333 shell 'dumpsys window | grep -i mCurrentFocus'
# mCurrentFocus=Window{... org.snk.the1st.isolated/org.snk.the1st.GameActivity}
```

### 1.2 拉取 PERF 日志

```bash
adb -P 5038 -s A42BBB5109000333 shell \
  "tail -c 4000000 /sdcard/Android/data/org.snk.the1st.isolated/files/engine.log" > engine_tail.log
```

### 1.3 确认场景（截图）

```bash
adb -P 5038 -s A42BBB5109000333 exec-out screencap -p > scene.png
```

截图确认：城镇室内（石墙、木梁、壁炉、衣柜、纱窗），角色站立，左上"Tips / 星之所在"对话框，右侧游戏内按键层。**与任务书指定的"城镇室内·角色站立对话"场景一致。**

### 1.4 native 采样剖析

`simpleperf stat -p <pid>` 被 `perf_event_paranoid` 拒绝，但 `--app` 路径可用（app 为 DEBUGGABLE）：

```bash
adb -P 5038 -s A42BBB5109000333 shell \
  "simpleperf record --app org.snk.the1st.isolated -g --duration 8 -o /data/local/tmp/sp.data"
# Samples recorded: 38954. Samples lost: 0.

adb -P 5038 -s A42BBB5109000333 shell \
  "simpleperf report -i /data/local/tmp/sp.data --sort symbol -n"
adb -P 5038 -s A42BBB5109000333 shell \
  "simpleperf report -i /data/local/tmp/sp.data -g callee --max-stack 12 --comms dm-gfx"
```

### 1.5 单变量开关（实时生效，不重启）

引擎每 30 帧轮询 `files/gfx-live-off`（只关不开）：

```bash
adb -P 5038 -s A42BBB5109000333 shell \
  "echo -n 'wtrack' > /sdcard/Android/data/org.snk.the1st.isolated/files/gfx-live-off"
# 日志确认：[engine] LIVE-OFF wtrack at present 78360
```

---

## 2. 基线复现（完成标准 1：5+ 连续窗口原始行）

### 2.1 统计（629 个前台窗口，`fps>=15 且 submit_cpu<120`）

| 指标 | n | mean | min | max | sd |
|---|---|---|---|---|---|
| fps | 629 | **20.78** | 15.55 | 22.65 | 0.41 |
| submit_cpu_ms | 629 | **46.86** | 42.49 | 62.64 | 1.03 |
| present_cpu_ms | 629 | 0.62 | 0.37 | 1.37 | 0.20 |
| gpu_ms | 629 | 7.37 | 6.99 | 11.18 | 0.36 |
| draws/帧 | 629 | 461.6 | 438.0 | 510.8 | 10.97 |
| dispatches/帧 | 629 | 31.50 | 31.50 | 31.80 | 0.01 |
| passes/帧 | 629 | 64.03 | 63.40 | 65.20 | 0.76 |
| submits/帧 | 629 | 3.93 | 3.82 | 4.18 | 0.03 |
| waits/帧 | 629 | 3.93 | 3.82 | 4.18 | 0.03 |
| sync_wb | 629 | 116.07 | 109 | 131 | 2.01 |
| snap_hit | 629 | 193961 | 173074 | 211969 | 6300 |
| snap_miss | 629 | 94476 | 88263 | 108150 | 3175 |

**fps 稳定在 21±1** ✅（任务书基线 21.00 / 46.45ms，量级完全吻合）。

### 2.2 连续 8 个窗口 PERF 原始行（基线，wtrack ON）

```
[engine] NVN PERF v=1 count=attempts sync=0 frames=60 wall_ms=2861.2 fps=20.97 submit_cpu_ms=46.30 present_cpu_ms=0.69 gpu_ms=7.49 gpu_samples=234 submits=3.90 waits=3.90 sync_wb=114 sync_rb=0 sync_q=0 ops=653.6 folded=2.7 passes=65.0 draws=473.7 dispatches=31.5 why=w0/p0/a0(0,0,0,0,0,0|0,0,0,0)/c0/f0/s0 views=2712 snap_hit=195702 snap_miss=100080 snap_mb=3146.4 arena_peak_mb=74.0 pipelines=220 layouts=85 samplers=13 passes=12 images=441
[engine] NVN PERF v=1 count=attempts sync=0 frames=60 wall_ms=2863.5 fps=20.95 submit_cpu_ms=46.36 present_cpu_ms=0.66 gpu_ms=7.74 gpu_samples=235 submits=3.92 waits=3.92 sync_wb=115 sync_rb=0 sync_q=0 ops=648.1 folded=2.7 passes=65.0 draws=468.3 dispatches=31.5 why=w0/p0/a0(0,0,0,0,0,0|0,0,0,0)/c0/f0/s0 views=2710 snap_hit=195964 snap_miss=99055 snap_mb=3157.1 arena_peak_mb=74.0 pipelines=220 layouts=85 samplers=13 passes=12 images=441
[engine] NVN PERF v=1 count=attempts sync=0 frames=60 wall_ms=2856.9 fps=21.00 submit_cpu_ms=46.05 present_cpu_ms=0.89 gpu_ms=7.43 gpu_samples=234 submits=3.90 waits=3.90 sync_wb=114 sync_rb=0 sync_q=0 ops=654.2 folded=2.7 passes=65.0 draws=474.2 dispatches=31.5 why=w0/p0/a0(0,0,0,0,0,0|0,0,0,0)/c0/f0/s0 views=2712 snap_hit=201204 snap_miss=100046 snap_mb=3146.1 arena_peak_mb=74.0 pipelines=220 layouts=85 samplers=13 passes=12 images=441
[engine] NVN PERF v=1 count=attempts sync=0 frames=60 wall_ms=2802.1 fps=21.41 submit_cpu_ms=45.54 present_cpu_ms=0.44 gpu_ms=7.48 gpu_samples=237 submits=3.95 waits=3.95 sync_wb=117 sync_rb=0 sync_q=0 ops=636.7 folded=2.7 passes=65.0 draws=456.8 dispatches=31.5 why=w0/p0/a0(0,0,0,0,0,0|0,0,0,0)/c0/f0/s0 views=2706 snap_hit=194853 snap_miss=97052 snap_mb=3180.1 arena_peak_mb=74.0 pipelines=220 layouts=85 samplers=13 passes=12 images=441
[engine] NVN PERF v=1 count=attempts sync=0 frames=60 wall_ms=2797.2 fps=21.45 submit_cpu_ms=45.45 present_cpu_ms=0.45 gpu_ms=7.47 gpu_samples=237 submits=3.95 waits=3.95 sync_wb=117 sync_rb=0 sync_q=0 ops=636.4 folded=2.7 passes=64.9 draws=456.5 dispatches=31.5 why=w0/p0/a0(0,0,0,0,0,0|0,0,0,0)/c0/f0/s0 views=2706 snap_hit=192399 snap_miss=97012 snap_mb=3179.7 arena_peak_mb=74.0 pipelines=220 layouts=85 samplers=13 passes=12 images=441
[engine] NVN PERF v=1 count=attempts sync=0 frames=60 wall_ms=2810.5 fps=21.35 submit_cpu_ms=45.63 present_cpu_ms=0.49 gpu_ms=7.41 gpu_samples=237 submits=3.95 waits=3.95 sync_wb=117 sync_rb=0 sync_q=0 ops=636.9 folded=2.7 passes=65.0 draws=456.9 dispatches=31.5 why=w0/p0/a0(0,0,0,0,0,0|0,0,0,0)/c0/f0/s0 views=2706 snap_hit=191792 snap_miss=97002 snap_mb=3179.7 arena_peak_mb=74.0 pipelines=220 layouts=85 samplers=13 passes=12 images=441
[engine] NVN PERF v=1 count=attempts sync=0 frames=60 wall_ms=2856.1 fps=21.01 submit_cpu_ms=46.03 present_cpu_ms=0.90 gpu_ms=7.49 gpu_samples=234 submits=3.90 waits=3.90 sync_wb=114 sync_rb=0 sync_q=0 ops=654.3 folded=2.7 passes=65.0 draws=474.4 dispatches=31.5 why=w0/p0/a0(0,0,0,0,0,0|0,0,0,0)/c0/f0/s0 views=2712 snap_hit=199764 snap_miss=100148 snap_mb=3146.3 arena_peak_mb=74.0 pipelines=220 layouts=85 samplers=13 passes=12 images=441
[engine] NVN PERF v=1 count=attempts sync=0 frames=60 wall_ms=2801.0 fps=21.42 submit_cpu_ms=45.52 present_cpu_ms=0.46 gpu_ms=7.34 gpu_samples=237 submits=3.95 waits=3.95 sync_wb=117 sync_rb=0 sync_q=0 ops=636.2 folded=2.7 passes=64.9 draws=456.3 dispatches=31.5 why=w0/p0/a0(0,0,0,0,0,0|0,0,0,0)/c0/f0/s0 views=2706 snap_hit=196516 snap_miss=97000 snap_mb=3180.2 arena_peak_mb=74.1 pipelines=220 layouts=85 samplers=13 passes=12 images=441
```

> 注：`submit_cpu_ms` 是**每帧**均值（`xbg_game.cpp:1722` → `perf.submit_cpu_ns/1e6/f`，`f`=帧数）。46.86ms/帧 vs 60FPS 预算 16.67ms → **超 281%**；GPU 7.37ms 仅占 44%。

---

## 3. submit_cpu 46ms 的分项归因（完成标准 2）

### 3.1 测量方法

引擎内置 `CPU_SCOPE` 排他计时器（`xbg_cpu_timing.h`），每 60 帧输出一行 `NVN PERF parts_ms_per_frame`，17 个子项，**排他**（`exclusive_ns = elapsed - children`），因此可直接相加。

注意：计时只覆盖 `perf_sample=32` 的抽样帧（每窗口约 1.88 帧），且抽样帧比普通帧多约 4ms 计时开销（源码注释 `xbg_game.cpp:450-455`）。因此 parts 之和（50.55ms）> 实测 submit_cpu（46.81ms）。下表给出**按比例缩放到真实 submit_cpu** 后的分摊，这是保守做法——它把计时器自身开销也摊进了每一项。

### 3.2 分解（缩放到 submit_cpu = 46.81ms）

| # | 子项 | ms/帧 | 占比 | 归属 |
|---|---|---|---|---|
| 1 | **other**（未分类，含 `apply_writeback` 的 memcpy） | **15.91** | 34.0% | 写回拷贝 + 杂项 |
| 2 | **snapshot** | **7.90** | 16.9% | 快照（storage/vertex/index/uniform） |
| 3 | **fence**（等 GPU） | **7.87** | 16.8% | `vkWaitForFences` |
| 4 | **descriptor** | **6.12** | 13.1% | 描述符集构建 |
| 5 | **buffer** | **3.04** | 6.5% | 缓冲区创建/拷贝 |
| 6 | **draw** | **2.59** | 5.5% | draw 记录 |
| 7 | **dispatch** | 1.33 | 2.8% | dispatch 记录 |
| 8 | present | 0.42 | 0.9% | 呈现 |
| 9 | pipeline | 0.44 | 0.9% | 管线状态 |
| 10 | hash | 0.28 | 0.6% | `hash_memory` 变更检测 |
| 11 | program | 0.28 | 0.6% | program 查找 |
| 12 | cleanup | 0.24 | 0.5% | 退休清理 |
| 13 | pass | 0.15 | 0.3% | render pass |
| 14 | log | 0.08 | 0.2% | 日志 |
| 15 | submit（`vkQueueSubmit` 本体） | 0.08 | 0.2% | **提交调用本身几乎不耗时** |
| 16 | image | 0.05 | 0.1% | 图像查找 |
| 17 | cpuwrite | 0.01 | 0.0% | CPU 写回标记 |
| | **合计** | **46.81** | 100% | |

**关键读数**：`submit` 只有 0.08ms —— 瓶颈**不是** Vulkan API 调用本身，而是调用之间的 host 侧数据搬运和等待。

### 3.3 三项主因的独立佐证

#### (a) `fence` 7.87ms — 结构性串行，且 submit 与 wait 几乎 1:1

- 计数器：`submits/帧 = 3.93`，`waits/帧 = 3.93`（sd 0.03）——**每次提交都立刻等一次栅栏**。
- 源码：`retire_slot()`（`xbg_game.cpp:1482-1490`）在 `submit_slots(true)` 路径上 `hybrid_wait_fence` 阻塞；`complete_all()`（`:2937`）调用 `submit_slots(true)`。
- `block_ms` 原始行：
  ```
  [engine] NVN PERF block_ms event=8.37/1.95 legacy_wait=0.12/0.08 legacy_wait_total=0.12 submit_by other=1.00 present=1.00 event=1.95
  [engine] NVN PERF block_ms event=8.64/1.95 legacy_wait=0.15/0.10 legacy_wait_total=0.15 submit_by other=0.98 present=1.00 event=1.95 legacy_wait=0.02
  ```
  → 每帧约 **1.95 次**阻塞在 `event` 站点，累计 **8.4~8.6ms**，**占 fence 的全部**。
- **对照实验**（`gfx-live-sync`，把 `sync_mode` 打开，使所有 GPU 结果在提交末尾解析）：

  ```
  [engine] LIVE-SYNC enabled=1 at present 85710
  [engine] NVN PERF block_ms event=9.28/1.67 complete=2.89/1.45 legacy_wait_total=0.00 submit_by present=1.00 event=1.67 complete=1.00
  ```
  阻塞从 `event` 站点（8.37ms/1.95 次）转到 `complete` 站点（2.89ms/1.45 次），总量**未下降** → 等待是**必需的 GPU 依赖**，不是可随手去掉的空转；去掉 `sync_mode` 反而让 fps 从 25.0 掉到 22.4（submit_cpu 37.4→43.0）。
  **结论：`fence` 是"等 GPU 完成"的开销，属于 GPU 依赖的必然代价，只能通过减少提交次数 / 加大流水线深度来摊薄，不能直接删掉。**

#### (b) `other` 15.91ms — 头号开销，来自 `apply_writeback` 的 memcpy + `wtrack` 的 page-fault 风暴

simpleperf 采样剖析（基线，38954 样本，`dm-gfx` 线程占 **81.34%**）：

```
Overhead  Sample  Symbol
42.00%    11102   __memmove_aarch64_simd          ← dm-gfx 线程内
13.37%    3948    mprotect
 7.49%     1876   __ioctl
 3.26%      977   __rt_sigprocmask
 1.47%      438   art::SignalChain::Handler(int, siginfo_t*, void*)
```

调用链（`simpleperf report -g callee --comms dm-gfx`）把 `mprotect` 直接钉到 wtrack 的 SIGSEGV 处理器：

```
13.37%  13.37%  mprotect
   |
   -- mprotect
      |
      |--48.93%-- xbg_wtrack_fault
      |           fault_handler
      |           art::SignalChain::Handler(int, siginfo*, void*)
      |           __kernel_rt_sigreturn
```

而 `memmove` 的主要来源是写回拷贝：

```
63.40%  42.00%  __memmove_aarch64_simd
   |
   -- __memmove_aarch64_simd
      (anonymous namespace)::apply_writeback((anonymous namespace)::PendingWriteback&)
```

对应源码 `apply_writeback()`（`xbg_game.cpp:2778-2792`）里的 `memcpy(write.addr, write.buffer.mapped, bytes)` —— 读回数据写回 guest 内存。

#### (c) `descriptor` 6.12ms — `build` 占绝大部分

`desc_ns_per_frame`（ms/每抽样帧）：

| 子项 | mean | min | max |
|---|---|---|---|
| memo_key | 0.90 | 0.26 | 5.41 |
| tmpl_update | 0.63 | 0.27 | 3.98 |
| alloc | 0.10 | 0.06 | 0.45 |
| setkey | 0.13 | 0.05 | 0.74 |
| **build** | **13.36** | 9.96 | 62.98 |
| hit_total | 1.41 | 0.18 | 6.76 |

**读数的关系（重要，别误读）**：`descriptors_build()`（`xbg_game.cpp:5629`）自己带一个 `CPU_SCOPE(Descriptor)`，而 `descriptors()`（`:5473`）外层也有一个 `CPU_SCOPE(Descriptor)`——**两者嵌套**。`parts` 的 `descriptor` 项统计的是**排他**时间（外层排他 + 内层排他），因此：

- `descriptor` 排他合计 **6.12ms/帧**（外层 = 构造 memo key + 查 memo + 建 memo 记录）。
- `desc_ns[4]`（`build`）= `descriptors_build()` 的**含时** 13.36ms/抽样帧（用 `perf_clock` 直接测，非 scope 排他）。
- 两者之差 ≈ **7.2ms** 是 `descriptors_build()` **内部嵌套的子作用域**（`snapshot` / `buffer` / `hash` 等）——即建描述符时顺带做的 storage 快照搬运。**这部分已经计在 `snapshot` / `buffer` 项里，不能重复计入 descriptor。**

配套：`setcache hits=19.3 misses=262.6`（命中率仅 6.9%），`binds_skipped_per_frame=1230.6 drops=952`。

> 任务书原文 "build=48.55ns vs hit_total=6.04" 的**单位解读有误**：这两者都是 **ms/每抽样帧**（`desc_ns[i]/1e6/tf`），不是 ns。本机实测 `build=13.36ms`、`hit_total=1.41ms`，`build` 是 `hit_total` 的 9.5 倍而非"占比高"。

---

## 4. 单变量实验（完成标准 2 的实证部分）

### 4.1 `wtrack` 写跟踪 ON → OFF（唯一变量，实时生效，未重启）

操作：

```bash
adb -P 5038 -s A42BBB5109000333 shell \
  "echo -n 'wtrack' > /sdcard/Android/data/org.snk.the1st.isolated/files/gfx-live-off"
# [engine] LIVE-OFF wtrack at present 78360
# [engine] NVN PERF wtrack copied_kb_per_frame=0.0 dirty_pages_per_frame=0.0 mismatches=0 fallbacks=0
```

对照条件：A = 基线（wtrack ON，fps≥19 的稳定窗口）；B = wtrack OFF（fps≥22 的稳定窗口，n=21）。两侧 draws/ops/submits 基本不变（461.6→463.3 / 640.3→643.2 / 3.93→3.93），**确认是单变量**。

| 指标 | A: wtrack ON | B: wtrack OFF | Δ |
|---|---|---|---|
| fps | 20.80 | **23.84** | **+3.04 (+14.6%)** |
| submit_cpu_ms | 46.81 | **40.64** | **−6.17 (−13.2%)** |
| gpu_ms | 7.35 | 7.72 | +0.37 (+5.0%) |
| present_cpu_ms | 0.62 | 0.75 | +0.13 |

分项变化（缩放后 ms/帧）：

| 子项 | A | B | Δ |
|---|---|---|---|
| **other** | 15.91 | **8.59** | **−7.32** |
| snapshot | 7.90 | 9.74 | +1.83 |
| fence | 7.87 | 7.72 | −0.15 |
| descriptor | 6.12 | 5.94 | −0.18 |
| dispatch | 1.33 | 0.98 | −0.35 |
| buffer | 3.04 | 2.88 | −0.16 |
| 其余 | ~1.9 | ~1.8 | ~−0.1 |

**读数：`other` 减少 7.32ms，几乎正好抵消 `snapshot` 增加的 1.83ms 与其余小项，净省 6.17ms。** `other` 里掉的就是 wtrack 的 page-fault/mprotect 开销 + 部分写回拷贝。

**native 采样剖析的交叉验证**（同样 8 秒，`--app`）：

| 符号 | wtrack ON (sp.data) | wtrack OFF (sp2.data) |
|---|---|---|
| `__memmove_aarch64_simd` | 42.00% (dm-gfx) | 52.68% (dm-gfx) |
| **`mprotect`** | **13.37% (3948 样本)** | **0 样本（完全消失）** |
| `__rt_sigprocmask` | 3.26% | 0 |
| `art::SignalChain::Handler` | 1.47% | 0 |

关掉 wtrack 后 **`mprotect` 与信号处理路径的采样归零**——这是最硬的因果证据：page-fault 风暴确实来自 wtrack 的写保护机制。

**wtrack 现状与隐患（重要 —— 标记被架空）**：设备上的标记文件 `files/gfx-wtrack` 内容是 `0`，但启动日志显示 `NVN wtrack enabled=1`。**根因已定位**：

1. 引擎的标记目录 = `shader_directory` 的父目录。本机 `shader_directory` = `<files>/fc-test-data/shaders`（6628 个 .xgs 就在这里），所以标记目录是 **`<files>/fc-test-data/`**——**不是** `files/`！
2. 因此 `files/gfx-wtrack` **引擎根本没读到**；`<files>/fc-test-data/gfx-wtrack` 不存在 → `wtrack::marker` 走默认值 → `wtrack::enabled = (marker==1) = false`……但日志仍是 `enabled=1`。
3. 真正把它打开的是 `xbg_wtrack_bind_host_hooks()`（`xbg_game.cpp:2108`，在 `:9321` 被**无条件**调用）：它只设 `installed=host_hooks=true`，**不读 marker**；而 `wtrack::enabled` 的默认值是 `true`（`:2002`）。`xbg_wtrack_use_host_hooks()` 才会读 marker，但**从未被调用**。

日志证据：

```
[engine] NVN wtrack enabled=1 (markers gfx-no-wtrack, gfx-wtrack=0)
[engine] NVN wtrack host hooks bound
```

旁证：`/sdcard/FFRS/` 下有 `gfx-defer-events.wrongdir`、`gfx-event-guard.wrongdir` 两个文件——**说明"标记放错目录"是本项目已知的历史问题**，之前也踩过。

4. 而 `gfx-live-off` / `gfx-live-sync` 走的是 `probe.base`（`xbg_probe.inc:533`，同样是 `shader_directory` 的父目录）。但本卡实测 `files/gfx-live-off` **生效了**（日志 `LIVE-OFF wtrack at present 78360`）——**说明运行时的 `probe.base` ≠ 启动时的标记目录**（`probe.base` 在 `probe_init()` 里赋值，启动标记在 `xbg_game_initialize` 里用局部 `dir/cut` 计算；两者本应相同，但实测不同）。

**⚠️ 这是一个必须单独查清的路径不一致问题**，直接影响"用标记文件控制开关"这条全部实验手段的可靠性。本卡所有 A/B 都通过 `gfx-live-off` 完成，且**每次都有日志确认生效**（`LIVE-OFF wtrack at present NNNNN`），所以本卡的结论本身是可信的；但"用 `gfx-wtrack` 标记文件关闭 wtrack"这条路径**目前不成立**，实施卡必须先解决目录一致性问题。

### 4.2 `sync_mode`（`gfx-live-sync`）ON

```bash
adb -P 5038 -s A42BBB5109000333 shell "echo -n '1' > .../files/gfx-live-sync"
# [engine] LIVE-SYNC enabled=1 at present 85710
```

结果：fps 25.0 → **22.4**，submit_cpu 37.4 → **43.0**，gpu_ms 7.95 → 8.9，阻塞从 `event` 站点转到 `complete` 站点但总量不减。**结论：当前同步提交模式已是最优，`sync_mode` 不可作为优化方向。**

### 4.3 其余 `gfx-*` 开关

`readback-cached=1` / `surface-frame-rate=1` / `async-pipelines=0` / `wtrack=0(被架空)` 为当前组合。其中：

- `surface-frame-rate=1` 是 **Android 显示层**（`GameActivity.java:1275`），与 CPU 提交路径无关，已排除。
- `async-pipelines=0`：日志 `NVN submission semaphore chaining=0 (marker gfx-sem-chain, tablet_default=1)` 与 `NVN async command pool reset=0`——**异步管线在荣耀上被整体关闭**，这是提交无法重叠的结构性原因（见 §5）。
- `readback-cached=1` 与 `desc`/`snapshot` 路径相关，但未单独 A/B（本卡时间预算内未覆盖，列为待办）。

---

## 5. 已排除的方向（完成标准 3）

| 方向 | 排除依据 |
|---|---|
| **GPU 瓶颈** | gpu_ms 恒定 7.35~7.72ms（占 60FPS 预算 44%），比 CPU 侧小 6 倍。GPU 不是瓶颈。 |
| **Vulkan 提交 API 本身慢** | `submit` 子项仅 **0.08ms/帧**（`vkQueueSubmit` 本体），占 0.2%。 |
| **Present / 上传显示慢** | `present_cpu_ms` 0.62ms，`present` 子项 0.42ms。可忽略。 |
| **`vkQueueWaitIdle` 全队等待** | `block_ms` 显示 `legacy_wait_total=0.12~0.15ms`（<0.3%），主等待是 per-slot fence（`event` 站点 8.4ms）。 |
| **状态/纹理查找桶**（T65/T66 已做） | `image` 子项 0.05ms、`program` 0.28ms、`hash` 0.28ms，合计 <1.3%。**确认不是问题，本卡不再重复。** |
| **`binds_skipped_per_frame=1230.6 drops=952` 是主因** | 这些计数本身不产生时间；`descriptor` 全项才 6.12ms，其中 `build` 13.36ms/抽样帧 是真正的时间所在。绑定跳过是 `build` 的一部分症状，不是独立开销。 |
| **memmove 是"更内层现象"、不可动** | **证伪**。memmove 有两个可分离的来源：(1) `apply_writeback` 的写回拷贝（必要工作）；(2) **wtrack 的 page-fault 风暴**（`mprotect` 13.37%，**可去掉**）。关掉 wtrack 后 memmove 的调用来源从 `apply_writeback` 迁移到 `snapshot → stream_buffer`，而 fps 反而上升。 |
| **`sync_mode`/同步提交是浪费** | **证伪**（§4.2）。打开后 fps 下降。 |
| **后台节流造成的 230ms 是真实性能** | 确认为假数据。日志中 fps<15 的窗口被剔除（634 个窗口里仅 5 个），有效窗口 fps 15.55~22.65。 |

---

## 6. 下一步优化方向（带预期收益估算）

按收益/风险排序：

### 优先级 1 — 让 `wtrack` 真正可关（**零渲染行为改动，实测收益 +14.6% fps**）

**已实测**：wtrack OFF → fps 20.80→23.84，submit_cpu 46.81→40.64。

**根因（已定位）**：`xbg_wtrack_bind_host_hooks()`（`xbg_game.cpp:2108`）在 `:9321` 被无条件调用，它**不读 marker**；`wtrack::enabled` 默认 `true`（`:2002`）。而唯一读 marker 的 `xbg_wtrack_use_host_hooks()` 从未被调用 → **`gfx-wtrack=0` 这个标记在本机上完全无效**，wtrack 一直开着。

**实施方向（二选一）**：
- (a) 让 `xbg_wtrack_bind_host_hooks()` 也尊重 `wtrack::marker`（与 `use_host_hooks` 语义对齐）；或
- (b) 在调用 `bind_host_hooks()` 之前，把 marker 决定的 `wtrack::enabled` 重新应用一次。

**风险与代价**：wtrack 的作用是避免每帧整体拷贝 storage buffer（只拷脏页）。关掉它 = 恢复全量拷贝。实测 `snapshot` 反而 +1.83ms（因为全量拷贝进了 snapshot 路径），净收益仍为正（−6.17ms）。
**但必须复核**：本机 storage 请求量是 **42.2MB/帧**（`uniform_trimmed_bindings ... requested storage=42.20MB`；wtrack ON 时实际拷贝 24.59MB，OFF 时 42.20MB）。荣耀的内存带宽能否承受 42.2MB/帧 @ 25fps ≈ 1.05 GB/s **必须实测确认**，不能只看 fps 数字。
源码注释记录了 Redmi K50 Ultra 上的历史结论："CPU −1.15 ms per frame, no mismatches"——**在荣耀上实测是 −6.17ms，量级差异巨大，必须以本机实测为准。**

**实施卡必须先做的事**：查清标记目录不一致（§4.1 的第 4 点），否则改完代码也验证不到。

### 优先级 2 — 减少提交次数 / 放开异步重叠（**潜在收益 4~6ms**）

`submits/帧 = waits/帧 = 3.93`，每提交必等一次栅栏，`fence` 吃掉 7.87ms。同时日志显示 `submission semaphore chaining=0 (tablet_default=1)` 和 `async command pool reset=0`——**荣耀上这些默认是关的**。

- 打开 `gfx-sem-chain`（semaphore chaining）让连续提交不互相等待，预期把 `fence` 从 7.87ms 压到 3~4ms。
- 打开 `gfx-async-pool-reset` 允许命令池异步回收。
- **注意**：这是**改变提交路径**，超出本卡只读范围，需独立实施卡 + 真机验证 + 存档保护流程。

### 优先级 3 — 描述符集缓存（**潜在收益 2~3ms**）

`setcache hits=19.3 misses=262.6`（命中率 6.9%），`descriptors_build()` 13.36ms/抽样帧。方向：
- 缓存 key 生成（`memo_key` 0.90ms）与模板更新（`tmpl_update` 0.63ms）本身不贵，**贵在 `build`**——即每次都重建描述符集内容。`desc_memo_enabled=1` 已开但命中率极低，说明 memo 的 key 命中率差或被大量失效。
- 可查 `desc_memo_why`（当前 why 全为 0）与 `setcache why=...dynbuf132.8`——**动态 buffer 是主要失效源**。

### 优先级 4 — 写回拷贝批量/合并（**潜在收益 2~4ms**）

`apply_writeback` 每帧 memcpy 20.1MB（`cleanup_ms_per_frame writebacks=... (20.1MB)`）。`completed_writeback skipped=21.0 saved_mb=15.13` 表明已有跳过机制在生效，但仍有约 5MB/帧实际拷贝。合并相邻同槽写回、或用 `writeback_superseded` 扩展，可减少 memcpy 次数。

### 优先级 5 — `hash_memory` 0.28ms（低优先级）

`hash_memory` 在 simpleperf 里占 1.37%（339 样本），是全量扫描 guest 内存做变更检测。若 storage 区域能改用 dirty-page tracker 的增量信息，可省掉。

---

## 7. 证据文件

原始证据（本机）：

```
/Users/yuyan9923/.hermes/profiles/areith/cache/scratch/perf/
├── engine_tail.log                       # 4MB 日志尾（基线，634 窗口）
├── after_wtrack_off.log                  # wtrack OFF 后的日志尾
├── after_livesync.log                    # sync_mode 对照
├── live_summary.json / ab_settled.json   # 统计与 A/B 结果
├── analyze.py / live.py / ab.py / ab2.py # 分析脚本（可重跑）
├── scene.png                             # 场景确认截图
└── evidence/
    ├── baseline_wtrackON_v1.log           # 基线 PERF v=1 原始行
    ├── baseline_wtrackON_parts.log        # 基线 parts 原始行
    ├── wtrackOFF_v1.log                   # wtrack OFF PERF v=1 原始行
    ├── wtrackOFF_parts.log                # wtrack OFF parts 原始行
    ├── wtrackOFF_block.log                # wtrack OFF block_ms
    ├── simpleperf_wtrackON.perfdata       # native 采样（38954 样本）
    ├── simpleperf_wtrackOFF.perfdata      # native 采样（37759 样本）
    ├── simpleperf_wtrackON_symbol.txt     # 符号表报告
    ├── simpleperf_wtrackOFF_symbol.txt    # 符号表报告
    ├── simpleperf_wtrackON_dmgfx_callgraph.txt
    └── simpleperf_wtrackOFF_dmgfx_callgraph.txt
```

---

## 8. 设备状态与副作用说明

- **未修改任何 `src/` 代码**；本卡全程只读（除通过引擎自带的 `gfx-live-off` / `gfx-live-sync` 诊断标记做实时开关实验）。
- **未提交、未推送任何 remote**；工作区其他 agent 的 13 个未提交文件未被触碰（`git status` 与开工时一致）。
- **存档未被改动**：`codex-local-save/savedata/save015` 与 `sdmem000` 的 md5 前后一致（`d41d8cd98f00b204e9800998ecf8427e`，均为 0 字节空档）。
- **设备状态已恢复**：
  - `files/gfx-live-off`（一次性开关文件）已删除。
  - `files/gfx-live-sync` 已置 `0` 并被引擎消费删除（`LIVE-SYNC enabled=0 at present 88590`）。
  - `files/gfx-wtrack` 内容仍为 `0`（未改动）。
  - 游戏保持前台运行，未被杀进程。
- **本轮所有实验均为进程内实时切换**，未重启 App，因此未触发新的管线缓存/着色器编译，PERF 指标在同一进程内可比。

---

## 9. 本卡未覆盖、需后续卡处理

1. `readback-cached=0/1` 的单变量 A/B。
2. **标记目录不一致的根因**（§4.1 第 4 点）：启动期标记目录（`xbg_game_initialize` 局部 `dir/cut`）与运行期 `probe.base` 实测不一致。这直接影响"用标记文件控制开关"这条**全部**实验手段的可靠性，优先级高于任何性能改动。
3. `descmemo` 命中率低的根因（`desc_memo_why` 当前全 0，信息不足）。
4. `sem-chain` / `async-pool-reset` 打开后的真机收益验证（会改变提交路径，需存档保护流程）。
5. 场景覆盖：仅测了城镇室内静止场景。战斗、切图、L 奔跑、右摇杆转镜头等场景的 CPU 构成可能不同（`draws/帧` 会大幅上升）。
6. **wtrack OFF 时的内存带宽实测**（42.2MB/帧 @ 25fps ≈ 1.05 GB/s）——需要真实带宽计数器，不能只看 fps。

---

## 10. 证据的适用边界（重要）

### 10.1 装机产物与工作区源码不是同一份

- 装机 APK：`org.snk.the1st.isolated`，versionName `0.2-isolated` / versionCode `11`，`lastUpdateTime=2026-11-30 11:01:10`。
- 装机 `libffrs_game_window.so` 的 mtime 为 **2026-11-30 11:01**。
- 工作区 `xbg_game.cpp` 的 mtime 为 **2026-11-30 13:00**，工作区 HEAD 是 `b731c01`（2026-11-29 21:26），且该文件有 **287 行未提交改动**（其他 agent 的工作）。

**即：本卡的全部测量数据来自 11:01 的装机产物，而当前工作区源码比它新 2 小时。**

已核对未提交 diff 是否影响被测路径：
- diff 触及 `snapshot`（`:2129` hunk）、`apply_writeback`（`:2544` hunk）、`descriptors`（`:5247` hunk）、`wtrack`（`:1977` hunk）等**被测路径**。
- 但被测计数器本身（`parts_ms_per_frame`、`desc_ns_per_frame`、`perf.submit_cpu_ns`、`gfx-live-off` 机制）**未被改动**，且 diff 引入的是**新增**（writeback audit、wtrack hooks 绑定、snapshot 前端缓存）而非修改计时逻辑。
- **装机 lib 内含 `xbg_wtrack_bind_host_hooks` 字符串**（`strings` 已确认），说明装机产物**已经**包含未提交的 wtrack hook 改动 —— 即装机产物比 HEAD 新，接近工作区状态。

**结论**：本卡的**相对结论**（wtrack OFF 更快、`mprotect` 归零、fps +14.6%）在同一进程内 A/B 得到，可信度最高。**绝对数值**（46.86ms 等）对应 11:01 的装机产物；实施卡重新构建后应重新采一次基线确认数值仍然成立。

### 10.2 场景单一

全部数据来自城镇室内静止场景（截图已确认）。战斗/切图时 `draws/帧` 大幅上升，CPU 构成会不同，`other`/`snapshot` 的占比可能变化。

### 10.3 计时器自身开销

`parts` 只覆盖 `perf_sample=32` 的抽样帧（每窗口约 1.88 帧），且抽样帧比普通帧多约 4ms 计时开销（源码注释 `xbg_game.cpp:450-455`）。因此：
- `parts` 之和（50.55ms）**大于**实测 `submit_cpu_ms`（46.81ms）。
- 分项数值已按比例缩放（×0.9259）到真实 `submit_cpu`，**这会把计时器开销摊进每一项**，属于保守处理——单看 `other`（15.91ms）的绝对值时应记得其中含约 3.7ms 的计时开销。
- `submit_cpu_ms` 本身**不含**采样开销（它是对全部 60 帧累加后除以帧数），是可信的绝对值。
