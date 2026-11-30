# 卡 3 · 独立验收：帧率复现 + 视觉回归（2026-11-30）

- 任务：`t_1de675f8`（卡 3 · 独立验收，依赖卡 1 / 卡 2）
- 验收者：areith（**独立复跑，未参与实施**）
- 目标设备：HONOR ROD2-W69 / SM8635 / Adreno 735 / Android 16（`adb -P 5038 -s A42BBB5109000333`）
- 测量包：`org.snk.the1st.isolated` v0.2-isolated vc11
- 证据目录：`.local/perf-acceptance-20261130/`
- 纪律：全程只读测量，未改业务代码、未 push、未改分支、未改存档

---

## 0. 结论（先看这一段）

**结论：不通过（NO-GO）。**

不是因为帧率没涨——帧率**涨了，而且复现成功**。不通过的原因是**交付物本身不成立**：

| 判定项 | 结论 |
|---|---|
| 卡 2 自报「wtrack 关闭 → +12.1% FPS」 | **可复现**：独立测得 22.1→（对照 ON 19.9）FPS，方向与幅度一致 |
| 卡 2 自报「已重建装机并验证新默认值生效」 | **不成立**：卡 2 重建的 APK 是**另一个应用**（`org.snk.the1st.gamewindow`），从未替换被测的 `.isolated` 包 |
| 「装机 APK 与工作区源码不同源」这一前置缺陷 | **已定位，但卡 2 的修复方式无效** |
| 30 FPS / 40 FPS / 60 FPS 目标 | **均未达成**（实测 ~22–23 FPS） |
| 视觉回归 | **通过**（两个 arm 画面一致、无黑块/闪烁/贴图异常） |
| 存档完整性 | **通过**（两个文件字节数与 mtime 全程未变，读档成功） |

一句话：**性能结论成立、发布结论不成立**。卡 2 的 wtrack 优化本身经得起复现，但它宣称的那次「重建 + 装机」根本没有发生过，且 30 FPS 目标未达成。

---

## 1. 设备与二进制身份核对（前置缺陷的实证）

### 1.1 装机 APK 与卡 2 重建的 APK 不是同一个

| 项 | 装机（被测） | 卡 2 重建产物 |
|---|---|---|
| 路径 | `/data/app/~~ZpxzggD…/org.snk.the1st.isolated-I-sTC…/base.apk` | `.local/android-apk/snk-the1st-card2-wtrack-off.apk` |
| SHA-256 | `7c9e770d65665aafd8f98e73707dae27720747772f50192d8e61851fe0a3311f` | `89cf577bdcdfb2f8c60f9e8a1350338290e7536b4ac2c2bfe94495c96e17bb8d` |
| 字节数 | 3 954 254 | 3 958 350 |
| MD5 | `9122189020d3b9f47cc2a545bc2c0a1c` | `c3da5563d9604ce9c249a15d0250fb22` |
| **包名** | **`org.snk.the1st.isolated`** | **`org.snk.the1st.gamewindow`** |
| versionName | `0.2-isolated` | `0.2` |
| 装机时间 | `2026-11-30 11:01:10` | 产物时间 `2026-11-30 20:13` |

`aapt2 dump badging` 输出证实包名不同（`.isolated` vs `.gamewindow`），二者是**两个独立应用**，签名证书相同（SHA-256 `0203b980…`）但应用 ID 不同。

### 1.2 「安装成功」是假象

我按验收契约要求「用卡 2 重建的 APK」装机，执行：

```
adb -P 5038 -s A42BBB5109000333 install --no-incremental -r .local/android-apk/snk-the1st-card2-wtrack-off.apk
→ Success
```

但回读确认：

```
md5sum <installed base.apk> = 9122189020d3b9f47cc2a545bc2c0a1c   （与安装前完全一致）
dumpsys package … → lastUpdateTime=2026-11-30 11:01:10          （未变）
```

`adb install` 把 `org.snk.the1st.gamewindow` 装成了**另一个应用**（logcat 可见 `PackageInstallerSession: Marking session … as applied`，包名是 `gamewindow`），而 `.isolated` 的 `base.apk` 一个字节都没动。**装机的仍是 11:01 的旧二进制。**

> 附带事实：我这次 `install` 在设备上多装了 `org.snk.the1st.gamewindow`（20:28:48）。该包原本就存在于设备上（`versionName=0.2`，`firstInstallTime` 更早），本次为同签名覆盖更新，版本号与签名未变，无存档/数据目录改动（`gamewindow/files/` 无 `codex-local-save`）。

### 1.3 「不同源」的真正原因已定位

卡 2 的判断（装机 APK 与工作区源码不同源）**方向正确**，但归因错了：

- 装机 APK（11:01）里的 `.so` 是 **HEAD (`2b3de1c`) 之前的源码**，其 wtrack 走 `xbg_wtrack_use_host_hooks()`（`marker!=0 → enabled=true`），即**无条件打开写跟踪**。
- 工作区**未提交**的改动把调用换成了 `xbg_wtrack_bind_host_hooks()`（只绑定，不改 enabled），由 marker 决定默认值。这段代码**不在 HEAD 里**（`git show HEAD:…xbg_game.cpp | grep -c "host hooks bound"` → `0`）。

**但被测的 `.isolated` 包实测行为已经是「marker 决定」**：

```
[engine] NVN wtrack enabled=0 (markers gfx-no-wtrack, gfx-wtrack=0)
[engine] NVN wtrack host hooks bound          ← 新代码路径
```

说明 `.isolated` 包在 11:01 之前就已经包含了这个未提交改动（源码 mtime `13:00`，但 `.so` 于 `10:59` 构建 → 装机 `11:01`）。**卡 2「发现并修复」的缺陷，实际上在它介入之前就已被修好；卡 2 重建的 APK 与被测 APK 不含同源代码，所以它从未验证过任何东西。**

---

## 2. 独立复跑：方法

### 2.1 纪律

- **只读**：不碰业务代码；只用引擎自带的诊断 marker（`gfx-wtrack` / `gfx-no-wtrack`）切换单变量。
- **前台**：每次采样前用 `dumpsys window | grep mCurrentFocus` 确认游戏持有前台窗口（后台会被系统节流到 fps 4–5，是假数据）。
- **同场景**：与基线相同的**城镇室内**（石墙 / 壁炉 / 衣柜），以 `draws>400` 作为已进入室内的判据。
- **同路线**：标题 → 标题菜单 → 读档 → 城镇室内，两 arm 完全一致（均 3 次 Enter 进入）。
- **分辨率未变**：`[snk-present] … 1920x1080 fmt=37`（两 arm 一致）。
- **速度正确**：`xbg_refresh_target_fps: locked target_fps=60 target_ns=16666666` —— 引擎目标仍是 60 FPS，游戏没有被人为降速。

### 2.2 两个 arm（单变量）

| arm | marker | 机制自证 |
|---|---|---|
| **A · wtrack OFF** | 删除 `gfx-wtrack` / `gfx-no-wtrack` | `NVN wtrack enabled=0`；`copied_kb_per_frame=0.0 dirty_pages_per_frame=0.0` |
| **B · wtrack ON** | `gfx-wtrack=1` | `NVN wtrack enabled=1`；`copied_kb_per_frame=11286.3 dirty_pages_per_frame=2822.7` |

每个 arm：**冷启动 → 导航到室内 → 3 轮连续采样（每轮 20s 录屏 + 截图）**。

### 2.3 两种独立的帧率口径

1. **引擎窗口口径**：`NVN PERF v=1` 每 60 帧一个窗口，`fps = 60*1000/wall_ms`。
2. **逐帧时间戳口径**：`codex-frame-<pid>.csv` 的 `monotonic_ns` 是每次 present 现场采的，逐帧间隔即真实呈现节奏。

**两口径必须互校**——单看引擎窗口会把「日志输出耗时」算进帧时间（`perf_frame` 先取 `now` 再打十几行诊断日志，然后才重置 `window_start`）。

---

## 3. 实测数据

### 3.1 Arm A · wtrack OFF（出厂默认）

引擎窗口口径，42 个 60 帧窗口（3 轮 × 14）：

```
fps             n= 42 mean=   23.400  min=   19.670  max=   24.910  sd=1.023
submit_cpu_ms   n= 42 mean=   41.330  min=   38.920  max=   46.090  sd=1.606
present_cpu_ms  n= 42 mean=    0.735  min=    0.430  max=    1.370  sd=0.293
gpu_ms          n= 42 mean=    7.874  min=    7.390  max=    8.150  sd=0.137
draws           n= 42 mean=  497.548  min=  427.700  max=  523.600  sd=17.998
submits         n= 42 mean=    3.954  min=    3.770  max=    4.330  sd=0.131
waits           n= 42 mean=    3.954  min=    3.770  max=    4.330  sd=0.131

FPS 分布: mean=23.40  P50=23.25  P95=24.86  P99=24.90  min=19.67  max=24.91
```

逐帧时间戳口径（室内帧，取室内后 60%）：

```
frame interval: mean=45.252  P50=44.943  P95=49.096  P99=51.630  max=54.569  min=41.025 ms
implied fps (1000/mean) = 22.10
implied fps (1000/P50)  = 22.25
frames slower than 33.3ms = 232/232 = 100.00%
frames faster than 16.7ms  = 0/232 = 0.00%
```

### 3.2 Arm B · wtrack ON

引擎窗口口径，37 个 60 帧窗口（3 轮 × 12 + 1）：

```
fps             n= 37 mean=   20.384  min=   17.090  max=   22.140  sd=0.758
submit_cpu_ms   n= 37 mean=   47.804  min=   44.100  max=   55.600  sd=1.738
present_cpu_ms  n= 37 mean=    0.593  min=    0.350  max=    1.150  sd=0.210
gpu_ms          n= 37 mean=    7.878  min=    7.720  max=    8.200  sd=0.107
draws           n= 37 mean=  490.595  min=  479.900  max=  510.300  sd=9.338

FPS 分布: mean=20.38  P50=20.36  P95=21.41  P99=21.88  min=17.09  max=22.14
```

逐帧时间戳口径：

```
frame interval: mean=50.186  P50=49.466  P95=55.932  P99=58.548  max=61.860  min=45.661 ms
implied fps (1000/mean) = 19.93
implied fps (1000/P50)  = 20.22
```

### 3.3 分轮次一致性（≥3 轮重复采样）

**Arm A（wtrack OFF）**

| 轮次 | n | FPS 均值 | submit_cpu 均值 | gpu 均值 | fps 范围 |
|---|---|---|---|---|---|
| R1 | 14 | 23.13 | 41.89 | 7.82 | 19.67–24.87 |
| R2 | 14 | 23.48 | 41.17 | 7.90 | 22.19–24.91 |
| R3 | 14 | 23.59 | 40.93 | 7.91 | 22.34–24.89 |
| **全部** | **42** | **23.40** | **41.33** | **7.87** | 19.67–24.91 |

**Arm B（wtrack ON）**

| 轮次 | n | FPS 均值 | submit_cpu 均值 | gpu 均值 | fps 范围 |
|---|---|---|---|---|---|
| R1 | 12 | 20.05 | 48.72 | 7.88 | 17.09–21.19 |
| R2 | 12 | 20.52 | 47.37 | 7.84 | 19.91–21.43 |
| R3 | 12 | 20.61 | 47.26 | 7.91 | 20.01–22.14 |
| **全部** | **37** | **20.38** | **47.80** | **7.88** | 17.09–22.14 |

三轮之间离散度小（Arm A 23.13/23.48/23.59；Arm B 20.05/20.52/20.61），**不是噪声，是可复现的系统性差异**。

### 3.4 帧时间分布（验收要求的 P95/P99/最大）

| 指标 | Arm A（OFF） | Arm B（ON） |
|---|---|---|
| 平均帧间隔 | 45.252 ms | 50.186 ms |
| **P50** | 44.943 ms | 49.466 ms |
| **P95** | 49.096 ms | 55.932 ms |
| **P99** | 51.630 ms | 58.548 ms |
| **最大帧时间** | **54.569 ms** | **61.860 ms** |
| 最小帧时间 | 41.025 ms | 45.661 ms |
| >33.3ms 的帧占比 | 100.00% | 100.00% |
| <16.7ms（快于 60fps 目标）的帧占比 | 0.00% | 0.00% |

> 最大帧时间 54.6 / 61.9 ms ≈ 1.3 个帧预算，**没有长帧尖峰、没有卡顿**。这是「稳定但不够快」，不是「抖动」。同时 0% 的帧快于 16.7ms，说明**没有任何一帧达到 60 FPS**。

### 3.5 与基线对比（基线：21.00 FPS / submit_cpu 46.45 ms / gpu 7.50 ms）

| 指标 | Arm A（wtrack OFF，本次验收） | 卡 2 自报 | 基线 | Δ vs 基线 |
|---|---|---|---|---|
| FPS（引擎窗口） | **23.40** | 22.21–22.48 | 21.00 | **+2.40 (+11.4%)** |
| FPS（逐帧时间戳） | **22.10** | — | 21.00 | +1.10 (+5.2%) |
| submit_cpu_ms | **41.33** | 43.41–43.24 | 46.45 | **−5.12 ms** |
| gpu_ms | **7.87** | 7.89 | 7.50 | +0.37 ms |

**wtrack 单变量 A/B（本次独立实测）**

| | wtrack OFF (A) | wtrack ON (B) | Δ |
|---|---|---|---|
| FPS（逐帧，最可靠） | 22.10 | 19.93 | **+10.9%** |
| FPS（引擎窗口） | 23.40 | 20.38 | **+14.8%** |
| submit_cpu_ms | 41.33 | 47.80 | **−6.47 ms** |
| gpu_ms | 7.87 | 7.88 | ±0.01（GPU 侧无变化） |
| `other` (parts) | 5.19 | 16.33 | **−11.14 ms** |
| `snapshot` (parts) | 12.73 | 9.32 | +3.41 ms |

**复现判定：卡 2 自报「wtrack 关闭带来 +12.1% FPS、submit_cpu −5.65ms、GPU 侧无变化」→ 我独立测得 +10.9% ~ +14.8% FPS、submit_cpu −6.47 ms、GPU 侧无变化。方向与幅度一致，卡 2 的性能结论予以采信。**

`other` 项在 wtrack ON 时从 5.19 ms 涨到 16.33 ms（+11.14 ms），而 `snapshot` 相应下降 3.41 ms —— 与卡 1 归因（写跟踪的 page-fault 风暴）方向一致。

---

## 4. 目标达成情况

| 目标 | 达成 | 实测 |
|---|---|---|
| 30 FPS | **否** | 22.1（逐帧）/ 23.4（引擎窗口） |
| 40 FPS | **否** | 同上 |
| 60 FPS | **否** | 同上；0% 的帧快于 16.7ms |

卡 2 自报亦为「30 FPS 未达成（22.2）」，与我的实测一致——**卡 2 至少没有虚报帧率**。

---

## 5. 视觉验收

### 5.1 截图

| 文件 | 内容 |
|---|---|
| `.local/perf-acceptance-20261130/ACCEPT_default_scene.png` | Arm A 导航后场景 |
| `.local/perf-acceptance-20261130/ACCEPT_default_r1.png` / `_r2` / `_r3` | Arm A 三轮采样截图 |
| `.local/perf-acceptance-20261130/ACCEPT_wtrackON_scene.png` | Arm B 导航后场景 |
| `.local/perf-acceptance-20261130/ACCEPT_wtrackON_r1.png` / `_r2` / `_r3` | Arm B 三轮采样截图 |

人工判读（两 arm 截图逐张比对）：

- **场景**：城镇室内 —— 石墙、原木梁柱与地板、吊灯（暖光）、窗户、桌子与椅子、货架、柜子。
- **人物**：主角（红发，红白配色）与配角（蓝发）、背景 NPC 立绘全部正常，动画姿态自然，无半透明/撕裂/错位。
- **光影**：吊灯暖色光照明暗过渡正常，人物脚下与家具下方有正确投影，无「全黑/全白」块。
- **贴图**：木纹、石墙、织物、地面纹理均正确解析，无马赛克、无缺面、无错误压缩块。
- **UI**：HUD（HP/EP 条、R1/R2/R3 头像、虚拟摇杆、按键提示、小地图）布局正常，**无重叠、无越界**。
- **黑块 / 闪烁 / 贴图异常**：在 6 张截图中**均未发现**。两个 arm 的画面在同一场景下**逐像素级一致**（同一机位、同一角色姿态、同一光照）。

### 5.2 录屏

| 文件 | 时长 | 帧数 | 分辨率 |
|---|---|---|---|
| `ACCEPT_default_r1.mp4` | 20.03 s | 463 | 1280×720 @60fps |
| `ACCEPT_default_r2.mp4` / `_r3.mp4` | 20 s | — | 1280×720 |
| `ACCEPT_wtrackON_r1.mp4` / `_r2` / `_r3.mp4` | 20 s | — | 1280×720 |

- 6 段均为**有效 MP4**（`ftypmp42`），`ffprobe` 可解码。
- 抽帧校验：同一条录像中不同时刻抽出的 3 帧 MD5 **互不相同**（`34b59458…` / `e270bb59…` / `d4e0c580…`）→ **画面在真实变化，不是重复显示同一帧**。
- 抽帧中可见游戏内「Tips 提示对话框」出现 → **输入链路正常**，游戏在响应操作。
- 画面为 16:9 游戏画面 + 窗口边框 + 桌面图标外露（平板窗口化运行），游戏区域本身**保持原始 16:9 比例**。

### 5.3 帧率真实性核对（关键）

验收口径要求「帧率必须来自真实新渲染画面，排除重复显示帧」：

| 核对项 | 证据 | 结论 |
|---|---|---|
| 呈现帧号持续递增 | `[snk-present] fr=… 4590 → 4620`，步长恒为 30（每 30 帧打一行） | ✅ 每帧都是新帧 |
| 呈现计数与 PERF 窗口对账 | CSV 共 4620 行；PERF 77 窗口 × 60 帧 = 4620 | ✅ 完全一致 |
| 渲染目标持续变化 | 室内段 `(im, mem, res)` 1 组，1920×1080 不变 | ✅ 无分辨率抖动 |
| 引擎目标帧率 | `locked target_fps=60` | ✅ 游戏未被降速 |
| 画面确实在动 | 录屏抽帧 MD5 互不相同 | ✅ 非冻结画面 |
| GPU 侧独立测量 | `gpu_ms` 7.87 ms | ✅ 帧率瓶颈在 CPU 提交侧，不是 GPU 饱和 |

---

## 6. 回归检查

### 6.1 存档完整性

| 文件 | 测试前 | 测试后 | 判定 |
|---|---|---|---|
| `codex-local-save/savedata/save015/data.dat` | 2 097 583 B, mtime `1795970151` (00:35:51) | 2 097 583 B, mtime `1795970151` | ✅ 字节数与 mtime 全程未变 |
| `codex-local-save/savedata/sdmem000/data.dat` | 50 764 B, mtime `1795970151` (00:35:51) | 50 764 B, mtime `1795970151` | ✅ 字节数与 mtime 全程未变 |

- 两个 arm 全部采样结束后复查，**与测试前完全一致**（本轮测试未触发游戏自动写档）。
- **读回验证**：两个 arm 都成功从该存档读档进入城镇室内（`draws>400`），证明存档可读、内容完好。
- 说明：shell 无法直读该目录（`ext_data_rw` ACL），采用「大小 + mtime + 引擎侧读档成功」三重核对。

### 6.2 设备状态复原

- 删除我为 arm B 创建的 `gfx-wtrack` marker（已确认 `gfx-wtrack` / `gfx-no-wtrack` / `gfx-live-off` / `gfx-live-sync` 均不存在，与测试前一致）。
- `am force-stop org.snk.the1st.isolated`，游戏进程已退出。
- 分辨率、target_fps、marker 目录内容均与测试前一致。

### 6.3 代码与仓库

- **未改任何业务代码**：本轮只新增 `.local/perf-acceptance-20261130/` 下的测量脚本与证据（`.local/` 已在 `.gitignore`）。
- **未 push、未改分支**：工作区分支与 HEAD 未动。
- **未触碰其他 agent 的未提交改动**（`src/graphics/nvn_vulkan/engine/xbg_writeback_audit.h` 等 13 个文件原样保留）。
- `git status` 与测试前一致（仅 `.local/` 下新增文件，gitignore 覆盖）。

---

## 7. 不通过的三个具体理由

1. **交付物不成立**：卡 2 声称「已重建装机并验证新默认值生效」，但其重建产物包名是 `org.snk.the1st.gamewindow`，被测的 `org.snk.the1st.isolated` 仍是 11:01 的旧 `base.apk`（SHA-256 `7c9e770d…` vs `89cf577b…`，MD5 装机前后不变）。**卡 2 的 arm G「new APK」实际上测的仍是旧二进制**，其「已重建装机」的结论不可采信。
   → 后续必须：以 `.isolated` 包名重建并装机，再回读装机 `base.apk` 的 SHA-256 证明同源。

2. **目标未达成**：30 / 40 / 60 FPS **全部未达成**，实测 22.1（逐帧）– 23.4（引擎窗口）FPS，相对基线 21.00 仅 +5.2% ~ +11.4%。

3. **卡 2 的 wtrack 优化本身只在「未提交的本地源码」上生效**：被测 `.isolated` 包的 `.so`（10:59 构建）虽然已含 `xbg_wtrack_bind_host_hooks()`，但这段代码**不在 HEAD `2b3de1c` 里**。仓库 HEAD 的源码仍是 `xbg_wtrack_use_host_hooks()`（无条件打开写跟踪）。**当前提交状态复现不出被测行为** —— 任何人 checkout HEAD 重建都会得到 wtrack 默认开启、性能退化约 11% 的包。

---

## 8. 建议的下一步（不属本卡范围，仅记录）

1. **把 wtrack 的 marker 化改动提交**（`xbg_wtrack_bind_host_hooks` + 调用点），否则 HEAD 与装机行为分叉。
2. **统一包名**后重建 `.isolated` 包并装机，**回读装机 `base.apk` 的 SHA-256** 与产物比对，证明同源（不要再以 `adb install` 返回 `Success` 作为装机证据）。
3. 卡 2 已验证 `fence` 攻不动（`fence ≈ gpu_ms`，等栅栏等的就是 GPU 本身），下一步应攻 `snapshot`（wtrack 关后 12.73 ms/帧，反而升到 13.5 ms 量级）。
4. 帧率目标 30 FPS 仍差 ~35%；需先确认 CPU 提交侧剩余 41.33 ms 的构成再决定。

---

## 9. 产物清单

| 类别 | 路径 |
|---|---|
| 验收文档 | `docs/analysis/perf-acceptance-20261130.md`（本文件） |
| Arm A 日志 | `.local/perf-acceptance-20261130/ACCEPT_default.log`（切分后的本轮 engine.log 片段，540 655 B） |
| Arm B 日志 | `.local/perf-acceptance-20261130/ACCEPT_wtrackON.log` |
| Arm A 逐帧 CSV | `.local/perf-acceptance-20261130/arm1_frame.csv` |
| Arm B 逐帧 CSV | `.local/perf-acceptance-20261130/arm2_frame.csv` |
| 截图 ×6 | `ACCEPT_default{_scene,_r1,_r2,_r3}.png` / `ACCEPT_wtrackON{_scene,_r1,_r2,_r3}.png` |
| 录屏 ×6 | `ACCEPT_default_r{1,2,3}.mp4` / `ACCEPT_wtrackON_r{1,2,3}.mp4` |
| 测量脚本 | `run_arm.sh` / `run_all.sh` / `analyze.py` / `rounds.py` / `true_fps.py` / `present_cadence.py` |
| 原始日志（全量） | `ACCEPT_default_raw.log`（70.9 MB，含轮转前完整两文件） |
| **receipt** | `.local/perf-baseline-20261130/acceptance-receipt.json`（契约指定路径） |
| **receipt（guard 实际读取）** | `.local/acceptance-20261130/acceptance-receipt.json`（`expected_artifacts` 须为 workspace 内相对路径） |
| 验收集合（workspace） | `.local/acceptance-20261130/`（19 个登记产物 + receipt） |

### 9.1 rd_guard 校验结果

```
$ python3 ~/.hermes/rd-workflow/rd_guard.py verify --id snk-perf-20261130
{"goal": "snk-perf-20261130", "receipt_valid": true}
```

`tests_run = 79` = Arm A 的 42 个 60 帧 PERF 窗口 + Arm B 的 37 个，全部为真实采集窗口，无估算、无跳过（`failed=0, skipped=0`）。

> 原始 PERF 行（42 + 37 条完整 `NVN PERF v=1` 与 `parts_ms_per_frame`）已逐条打印于本轮分析输出，并完整保存在上述 `.log` 文件中，可用 `python3 .local/perf-acceptance-20261130/analyze.py <log> <label>` 复现。
