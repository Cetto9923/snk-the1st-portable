# 荣耀平板显示与序章性能复测

## 装机与存档

- 荣耀 ROD2-W69、SM8635/Adreno 735、Android 16。退出 PC 模式后在平板全屏复测。
- 隔离包 `org.snk.the1st.perfqa`，`0.2-perfqa` / 11。源码 `task/T94-unified-v2@e94e37a`，构建时干净。APK 与装机回读 SHA-256 均为 `0f2685782e91e0e85f0a134448066f62182f851a0162a22620b89aa88b8d626c`，签名证书 SHA-256 为 `0203b98094ec6fd5811162a236b376241e8425653996744c418e0cc00696969d`，安装核验退出 0。
- 独立包读取 `/sdcard/SNK` 的既有游戏资源，测试进度在独立包自己的目录。1.0.7 主模块运行时 Build ID 为 `4f4fd1aed39eb96a649aba489ad3767d`。
- 原 `isolated` 包的装机哈希复核仍为 `f1e434cd…`。原包未启动，`save000`、`save015`、`sdmem000` 的大小与修改时间与交接现场一致。前一轮已写入的字节继续保留。本轮新建的是独立包的序章户外试验档。

## 显示与操作

- 小菜单移到右上角。荣耀真机截图显示 36×22 dp 的可见按钮在上方黑边内。触摸目标为 48×48 dp。触摸进入“画质与帧率”后应用 40 FPS，随后恢复 60 FPS。偏好与原生引擎日志均记录两次实际生效。
- Android Surface 与 Vulkan swapchain 均读到 1920×1080，窗口内容按 16:9 居中等比显示。系统 `dumpsys display` 确认前台使用 mode 1，实际 60.000004 Hz。物理面板为 3000×1920。
- 在实际阳台对话中试过 180° 往返旋转和 HOME 后返回。同一进程恢复渲染，Surface 重建后仍为 1920×1080；截图和生命周期日志为 `honor-reverse-landscape.png`、`honor-resumed.png`、`honor-orientation-resume.log`。
- 游戏输出合成图送入 1920×1080 swapchain 的常态日志为 `scale=1.0000`。GPU 抓帧仍记录游戏的原始 1600×900 主场景 pass，面板随后显示到 3000×1687 的等比区域。画面清晰度改善未验收。

## 帧时间

逐帧统计按游戏成功排队的不同渲染帧计算。测量脚本使用和引擎相同的设备单调时钟标注采样边界。

| 版本与场景 | 样本时长 | 帧率 | P95 | 最长间隔 | 超过 100 ms |
|---|---:|---:|---:|---:|---:|
| 基线 `6175831`，口琴后的阳台连续过场 | 13.77 s | 6.39 FPS | 328.89 ms | 338.58 ms | 44 |
| `e94e37a`，布莱特家外景过渡至卧室的序章过场 | 17.95 s | 15.38 FPS | 114.16 ms | 134.51 ms | 19 |
| `e94e37a`，布莱特家户外，三段前后移动和来回转镜头 | 11.97 s | 27.98 FPS | 42.94 ms | 49.69 ms | 0 |
| `e94e37a`，口琴后的阳台连续过场 | 14.82 s | 7.49 FPS | 248.28 ms | 265.34 ms | 55 |

四个样本均无记录的排队失败或重复渲染帧。两次阳台过场处于相同对话段，起始镜头时间不同，数据能证明长帧复现。旧包实际帧间隔在约 36 ms 与 245–339 ms 之间交替。候选包仍有约 33–38 ms 与 184–265 ms 的交替帧。候选对应引擎窗口的 GPU 为 71.56–151.80 ms，呈现调用为 2.24–3.96 ms。第一轮 8 帧 GPU 抓取开始时已进入相邻的轻负载镜头。

第二次把抓取提前到阳台远景，捕获了 144 帧，覆盖口琴过肩镜头。草地实例计数着色器 `3c2b8a10818baf41` 在 `118×1×1` 调度中有 56 次超过 100 ms，这些慢调度为 141.62–163.41 ms。同着色器的 `76×1×1` 调度最高为 10.02 ms。实际装机模块的输入 SHA-256 为 `48500c84f8debc68e68ea00ba758446f3ddbd13af2b4a4ccebffb831588c1810`，运行日志有草地逐实例计数改写。历史真机记录已证明关掉它会掉草或闪烁，当前保留正确路径。抓取原件为 `balcony-early-profile.{log,csv,phase}`，画面证据为同名前缀的起止截图。最重调度已定位，兼顾计数正确性的替代优化未验收。主城区、战斗及完整流程尚未验收。

布莱特家户外的第二组对照使用同一独立测试档、同一组触控输入，两个版本的系统实际刷新率均为 60 Hz：

| 版本 | 时长 | 帧率 | P95 | 最长间隔 |
|---|---:|---:|---:|---:|
| `6175831` | 12.01 s | 28.90 FPS | 41.20 ms | 44.39 ms |
| `e94e37a` | 12.00 s | 29.26 FPS | 40.25 ms | 45.88 ms |

两边均无失败和重复呈现。每个版本各一轮，且输出配置有差异，因此只记录这次测量差值。全尺寸静态截图中，同位置的灯柱、岩壁和树叶局部清晰度相近。对照证据为 `same-save-{baseline,candidate}.*`、两份对应静态截图以及 `same-save-detail-comparison.png`。

## 源码和主机证据

- `e9f9697` 使用区间并集替代对每页插入哈希集合。重放旧包日志中 40 个范围，两种实现每窗均计 2373 页，主机微基准为 60.25 → 0.14 µs/窗，仅代表这项统计的耗时。
- `ec20b45` 复用待写回区间的判定，保留了部分覆盖、对齐不符和非法范围的原同步/校验路径。合计 5 项定向测试通过。
- 完整 graphics 回归结果为 111 通过、1 跳过、7 项既有失败，失败名称与交接记录相同。荣耀新配置和 Surface 变换的两项定向主机用例通过。额外运行的既有 profile harness 缺 `guest_process_set_target_fps` 桩，编译失败。
- 原始证据目录为 `.local/codex-perf-takeover-20261130/`。构建身份、装机回读、显示模式、原始截图和样本的主要入口分别为 `candidate-honor/`、`install-candidate-honor.log`、`honor-display-runtime.log`、`honor-dumpsys-display.txt`、`edge-menu-frame-rate-dialog.png`、`qa-open-area.png`、`joshua-baseline.*`、`final-3d.*`、`qa-outdoor-motion.*` 和 `balcony-candidate.*`。

## 2026-12-01 底座模式调度对照

- 隔离包运行日志为 `operation_mode=1 source=all-device-docked`。游戏保留 1600×900 主场景，输出保留 1920×1080 / 60 Hz。
- 实验在干净 `745cedd` 上应用 `grass-reservation-experiment.patch`（SHA-256 `ff2db7302e709ed0a99596507dd9da3f72058424270bb3222a064a594a495fd6`）。当 64 个执行线程都活跃且写入同一计数器时，用一次原子操作分配连续实例索引。其他情形沿用逐实例计数。实际 SPIR-V 的校验、带地址及未定义行为检查的主机夹具、6 项定向测试均退出 0。
- 设备安装核验退出 0。候选 APK SHA-256 和装机回读均为 `de0330096d2d9f769020cfcc1b3d104c259b3c258af6eb58ca8d78c63b45ea16`。荣耀 Vulkan 日志确认重汇合扩展已启用、草地着色器加载时确实用了实验路径。设备独立探针返回可选子组范围 64–128、`require_compute32_supported=0`，32 线程计算子组不可强制使用。

| 阳台口琴段同一草地着色器 | 基线 P95 | 候选 P95 | 基线最大值 | 候选最大值 | 超过 100 ms |
|---|---:|---:|---:|---:|---:|
| `118×1×1`，每包 144 次 | 156.58 ms | 187.20 ms | 163.41 ms | 198.08 ms | 56 → 61 |
| `76×1×1`，每包 144 次 | 8.51 ms | 10.04 ms | 10.02 ms | 12.13 ms | 0 → 0 |

两次抓取都从同一段阳台远景采到过肩镜头，开始的动画时刻略有偏差。GPU 时间戳抓取窗口内，游戏排队帧率为 6.78 → 6.29 FPS。这两个数值仅用于相同抓取条件下的对照。候选撤回，隔离包恢复为 `0f268578…`。证据为 `balcony-early-profile.*`、`reservation-pass-profile.*`、`grass-reservation-comparison.txt`、`grass-reservation-tests.log`、`grass-reservation-install.log`、`grass-reservation-restored-install.log` 和 `adreno-subgroup-capability.log`。

复算以上 GPU 对照可从工作树执行以下命令。

```sh
evidence=.local/codex-perf-takeover-20261130
python3 "$evidence/compare-grass-profile.py" \
  "$evidence/balcony-early-profile.log" "$evidence/reservation-pass-profile.log"
```

### 独立缓存开关与现场恢复

在恢复的 `e94e37a` APK 上，保持原生底座、60 FPS 上限和 1080p 输出，仅分开切换既有缓存开关。使用独立户外存档和相同的三段移动、转视角输入。单轮样本如下。

| 开关 | 时长 | 游戏帧率 | P95 | 最长间隔 |
|---|---:|---:|---:|---:|
| 基线 | 12.00 s | 29.26 FPS | 40.25 ms | 45.88 ms |
| 顶点与索引缓存 | 12.03 s | 29.85 FPS | 39.59 ms | 53.36 ms |
| 存储缓存 | 11.99 s | 29.77 FPS | 39.84 ms | 44.41 ms |

三组均无失败或重复呈现。顶点缓存有每帧约 17.4–17.6 MiB 的命中，终点截图中游戏浮层已打开，单轮差值不作为优化验收。存储缓存第一轮仍在标题画面，已剔除。复跑由 Continue 载入真实户外，起止画面证实角色与镜头变化，稳定窗口每帧命中约 8.85 MiB。两项均未达到可交付的性能改善。原始证据为 `vcache-outdoor.*`、`vcache-outdoor-{before,after}.png`、`storage-cache-retry-outdoor.*`、`storage-cache-retry-scene.png` 和 `storage-cache-retry-outdoor-after.png`。

结束后清理本轮新增的三个实验标记并停止独立包。两套装机 APK 哈希回读通过，独立包回到 `0f268578…`，原应用保持 `f1e434cd…`。原三个存档文件大小与 mtime 复核一致，见 `restored-device-state-20261201.txt`。

下一轮先缩小 GPU 计时的干扰范围。目前全帧 GPU 抓取会关闭间接调度参数的 GPU 保留路径，见 `dispatch()` 内的 `can_pin`。对同一草地着色器记录少量 GPU 时间戳和实例计数，保持平时的间接调度路径，逐帧核对 118 组长短调度对应的实例数与前序工作。画面清晰度仍需对同机位的游戏 900p 主场景、游戏合成输出及最终面板画面作逐层对照。

### 草地调度逐帧计时与实例计数

新增 `gfx-pass-live` 的可选 `grass` 参数。该模式只记录草地着色器的时间戳，通过正常退休的 GPU 缓冲读取已有间接绘制参数，保留正常的间接调度和绘制路径。标记读取后删除，到期自动结束采集。未启用标记时保持既有运行路径。有限采样和间接输入的 9 项定向测试退出 0。

测试 APK 基于 `43136ac` 加 `grass-targeted-timing.patch`，补丁 SHA-256 为 `72cdd3b301cf4672367f94f699ce58ed426eaa2e7619d73bbc59aac8d8b37dd1`。APK 与装机回读均为 `55491f156dc06ea8a95efe6557917d8e4fdd9b46e69689342131ced034cfe60f`。真机记录证实处于底座模式、草地定向采样生效、窗口完成。试验资源仍为游戏 1.0.7。

阳台远景到近景的 144 帧内，同一着色器的 118 组调度仍有 48 帧超过 100 ms，P95 为 156.48 ms，最长 163.28 ms。用调度帧号对齐 GPU 退休后读回的四条间接绘制参数，这 48 帧的实例总数为 9,283–9,490，中位 9,382.5。剩余 96 帧均小于 1 ms，实例数为 1,209–1,452，中位 1,416。实例数量与慢帧同向变化，仍需区分逐实例着色器路径的工作量和原子计数争用。采集全窗口的游戏排队帧率为 8.14 FPS，P95 帧间隔为 411.71 ms。

原始证据为 `grass-targeted-pass-profile.*`、`grass-targeted-guest-boot.log`、`grass-targeted-args-comparison.txt`、`grass-targeted-timing-{build,install,tests}.log`、`grass-targeted-restored-{install.log,state.txt}`。按上一节同样方式进入阳台，在独立包的 `gfx-pass-live` 写入 `144 grass` 即可定向复采。复算实例数和帧时间的命令如下。

```sh
evidence=.local/codex-perf-takeover-20261130
python3 "$evidence/summarize-targeted-grass.py" "$evidence/grass-targeted-pass-profile.log"
python3 "$evidence/compare-grass-profile.py" \
  "$evidence/balcony-early-profile.log" "$evidence/grass-targeted-pass-profile.log"
```

### 保留实例计数的着色器指令优化

在 `8e02fda` 上应用 `grass-spirv-opt-experiment.patch`，补丁 SHA-256 为 `f0049fde5f912481cdaae233b97f88e2c238e1fab3fe1575f9cdd471286a66d1`。用于独立包的测试 APK SHA-256 与装机回读均为 `c80093c754ade3842e31969adf6fc5a329506d5d1384c818307f2defeba1eb6b`。运行时只对 Adreno 上已审计的草地计算着色器及现有逐实例计数路径做指令优化。保留接口并验证优化后的 SPIR-V，失败时沿用原字节。实际着色器 38,341 → 10,799 字，运行日志记录 `result=1`。9 项定向测试通过。

保持定向采样，每轮 144 帧。从三轮同时存在的 21 种四行实例数向量逐项匹配，按相同 `118×1×1` 调度和相同四行实例数比较。

| 测试 | 21 组同工作量调度耗时中位数 | 采集窗口游戏帧率 | 重调度帧数 |
|---|---:|---:|---:|
| 定向采样基线，优化关 | 141.98 ms | 8.14 FPS | 48 |
| 指令优化开 | 127.01 ms | 7.99 FPS | 57 |
| 同一个实验 APK 再测，优化关 | 142.04 ms | 9.12 FPS | 38 |

相同实例数的重调度约省 15 ms（10.5%）。各轮起点不同，重镜头占比不同，整窗数据仅记录实际体验，仍有 100 ms 以上的调度。两帧截图可见角色、屋顶与草地，连续草地稳定、主城区、战斗与画质未完成回归。代码保留为默认关闭的实验选项 `gfx-grass-spirv-opt`，正常播放用此前独立包。

对应构建和装机为 `grass-spirv-opt-{build,install,tests}.log`，原始真机采样为 `grass-spirv-opt-pass-profile.*` 和 `grass-spirv-control-rerun-pass-profile.*`。复算如下。

```sh
evidence=.local/codex-perf-takeover-20261130
python3 "$evidence/compare-grass-matched-counts.py" \
  "$evidence/grass-targeted-pass-profile.log" \
  "$evidence/grass-spirv-opt-pass-profile.log" \
  "$evidence/grass-spirv-control-rerun-pass-profile.log"
```

### 画面偏软与动态渲染区域

此前记录的 1600×900 是游戏主场景渲染目标的大小。荣耀户外读档后，游戏会在目标的一角实际渲染，再把这一块放大到完整输出。独立包第 1901 帧的两个 1600×900 场景缓冲实读字节显示，非零像素的边界为 (x=0…863, y=0…485)，合计 419,904 个像素，与 864×486 的有效画面匹配。原始图为 `clarity-static-scene-{rt,bt}.bin`，同站位的设备截图为 `clarity-static-honor.png`。缓冲回读会等待设备，采样帧率不作为性能对照。

随后完全关闭缓冲回读，使用 `gfx-scene-viewport` 每 60 个呈现帧记录游戏已提交的视口及裁剪。实际户外移动窗口内视口与裁剪同步在 864×486 至 1120×630 之间变化，每行都记录 `readback=0`。1920×1080 的应用输出和 60 Hz 的面板刷新仍由此前装机检查确认。这解释了 1080p 输出下户外细节仍偏软。轻量采样构建为 `3460bbc` 加 `scene-viewport.patch`，装机 SHA-256 `2c32617ce9c044c665d1154e0df7866aa86d100344e1684749ffb6e79ce19261`，原始证据为 `scene-viewport-readback-off.log` 和 `scene-viewport-{before,after}.png`。

读取同一 Build ID 的既有游戏文件中的原生选择表，确认索引 5 对应 1600×900，原表见 `native-render-selector-table.txt`。试验沿用游戏已有的固定分辨率配置入口，仅在 Adreno 上显式写入独立包的 `gfx-native-render-height=900` 时使用该档。没有设置标记时继续由游戏选择动态分辨率。游戏文件未写入。

| 布莱特家户外同存档，约 12 秒移动与转镜头 | 窗口内实际视口 | 游戏帧率 | P95 | 最大帧间隔 |
|---|---|---:|---:|---:|
| 动态渲染 | 800×450、896×504、928×522 | 29.03 FPS | 41.35 ms | 46.66 ms |
| 原生固定 900p | 1600×900 | 22.73 FPS | 51.44 ms | 57.45 ms |

两组没有排队失败及重复帧，起始截图为同站位，固定档的人物轮廓和栏杆边缘细节更清楚。触控脚本与时长相同，帧率差异导致终点镜头略有不同。本轮只验收这一段的固定档位和画质趋势。固定档帧率下降约 22%，保持默认动态渲染。

固定档基于 `a959550` 加 `native-docked-900.patch`，补丁 SHA-256 `2d9f65b7eaf39ee280c61baf8279a4b256d6cc31de103d5780f1698490b07628`。包与装机回读 SHA-256 `14be2ac76d85f1dbdd13edeb5a8cecbf5bc2fae33c33789f391ca57d0b1f502b`。设备日志确认底座模式、`height=900 selector=5`、实际 1600×900 裁剪以及 `readback=0`。3 项定向主机用例通过。原始测量和截图为 `clarity-native-{dynamic,fixed900}.*` 及对应 `-before.png` 与 `-after.png`。已清理本轮标记，独立包恢复 `0f268578…`，原包及三个原存档的大小、mtime 核对通过，详见 `native-docked-900-restored-state.txt`。
