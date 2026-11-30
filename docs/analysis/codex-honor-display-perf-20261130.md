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

### 站立时的画面波动

用户报告角色站立时仍感到画面闪动。独立包同一布莱特家户外存档和机位，进入后角色与镜头均无输入。用 `14be2ac7…` 的同一 APK，关闭显存回读，动态→固定 720p→动态三轮分别保存约 16 秒录屏、七张设备直读截图及真实呈现记录。录屏与截图期间采集的游戏帧率仅用于三轮同条件对照。

| 档位 | 站立视口采样 | 采集窗口游戏帧率 | P95 帧间隔 | 远景 / 右墙相邻录屏帧平均亮度绝对变化 P95 |
|---|---|---:|---:|---:|
| 原生动态 | 864×486–1056×594 | 29.57 FPS | 40.96 ms | 1.400 / 1.231 |
| 固定 720p | 1280×720 | 25.65 FPS | 51.53 ms | 0.133 / 0.000 |
| 切回原生动态 | 896×504–1024×576 | 29.64 FPS | 40.45 ms | 1.350 / 1.184 |

录屏解码分别得到 482、416、481 帧。远景和右墙的波动随动态档开关可重复，设备直读截图中这两块的变化方向相同。固定档会令边缘细节更稳定，当前有约 4 FPS 的代价。该机位、该采样时长内未捕获整屏黑白闪，尚未确认用户遇到的全部闪动均由动态渲染引起。原始输出为 `flicker-native-{dynamic,fixed720,dynamic-rerun}*`。复算命令使用证据目录内的 `analyze-static-flicker.py`，脚本选固定背景小块避开人物待机动画。

另在原隔离包 `0f268578…` 用同档、同触控脚本各跑约 12 秒，异步提交开启为 29.02 FPS / P95 40.55 ms，关闭为 26.59 FPS / P95 44.66 ms，均无排队失败和重复工作帧。异步提交继续开启。原始证据为 `submit-async-{on,off}.*`。既有记录和真机分项显示快照复制约 10–11 ms、GPU fence 约 6–10 ms，后续在正常提交路径下分别衡量，不能把关闭异步当提速手段。

菜单原来的「900p (原生画质)」把既有 `render_height=900` 传为动态。荣耀隔离包的初始选中项确实为该值，证据是 `clarity-menu-settings.xml`。现在标明「原生动态（最高 900p）」和三个固定档，旧设置值的含义保持。由真机菜单选择「固定 720p」、确认退出重开并从 Continue 进入户外之后，运行时记录 `operation_mode=1`、`height=720 selector=3` 与 60 FPS 上限，未使用分辨率标记。随后通过同一路径恢复原来的动态档和 60 FPS 上限。截图与原始记录为 `clarity-menu-settings.png`、`clarity-menu-fixed720-outdoor.png`、`clarity-menu-fixed720-runtime.log` 和 `clarity-menu-restored.xml`。

菜单包基于 `4d5120a` 加 `clarity-menu-label.patch`，补丁 SHA-256 `67f7bf98217e627d1bd2f85b0dabe6962369df3a53e963e5567563bbac9cd49c`。APK 与装机字节 SHA-256 `3c82af5afd8077cee5a88fa2b23a3bfcd990b8a963a8fcba86521fc76e082921`，构建与装机核验退出 0。设备配置与底座两组主机用例对干净基线和变更后均为 4 通过、3 个同名失败。三项失败分别为旧内联设备约束和两项旧夹具缺少当前函数，原始日志 `clarity-menu-profile-{pristine,current}.log`。设备保留此菜单包的动态档，原应用与原存档复核见 `clarity-menu-restored-state.txt`。

### 上传缓冲区分配与复用

保持荣耀底座模式、1080p 输出和 60 FPS 上限，沿用同一户外存档与约 12 秒移动、转镜头脚本。两次分配实验均未出现重复工作帧或排队失败。计数按已落在输入窗口内的完整 60 帧段取中位数。

| 单独改变的条件 | 每 60 帧上传缓冲区分配 | 提交 CPU 中位值 | 实际帧率 | P95 |
|---|---:|---:|---:|---:|
| 同包保留 3 个普通块 | 533 | 31.86 ms | 28.95 FPS | 41.04 ms |
| 同包保留 8 个普通块 | 532 | 31.80 ms | 28.99 FPS | 41.33 ms |
| 同包关闭大块池 | 533 | 31.70 ms | 28.82 FPS | 41.37 ms |
| 同包开启大块池 | 443 | 31.19 ms | 29.73 FPS | 40.27 ms |

普通块上限 3→8 时，已分配 arena 字节中位值增加约 328 MiB，申请频率几乎不变。大块池只缓存已退休上传槽中的等尺寸块，空闲池上限 64 MiB，单块最多 32 MiB。当前样本每 60 帧约 90 次池命中，大于 4 MiB 的新分配由 88 次降至零。源补丁和对应 APK、装机证据分别为 `stream-arena-retention*`、`stream-oversized-pool*`。原始数据为 `stream-keep{3,8}.*`、`stream-large-pool-{off,on}.*`，复算脚本 `compare-arena-churn.py`。

分大小统计后，默认路径每 60 帧约 533 次新分配中只有约 89 次超过 4 MiB。原因之一是大申请推进上传 arena 的共用分配游标，使之后的小申请跳过原有普通块的空位。把大申请分开后，同包对照的总新分配从 536 降至 360，P95 从 41.50 降到 39.57 ms。等尺寸池再接收退休槽中超出保留数的普通块，块重新租给下一槽时更新代际，整个空闲池仍有 64 MiB 上限。内存压力清理路径同时释放池里的空闲块。

| 同包户外移动，动态分辨率 | 每 60 帧新分配 | 实际帧率 | P95 | 轻量视口采样 |
|---|---:|---:|---:|---:|
| 关闭拆分和复用 | 533 | 29.10 FPS | 41.17 ms | 800×450–992×558 |
| 开启拆分和完整复用 | 0 | 29.82 FPS | 39.28 ms | 1440×810–1600×900 |
| 完整复用，关闭内存计数再测 | 未开计数 | 29.69 FPS | 39.58 ms | 1440×810–1568×882 |

开关对照均按相同输入脚本，窗口内无重复工作帧和排队失败。复用打开后完整 60 帧段每段约有 360 次命中，GPU 测时也从 9.62 ms 增到 17.69 ms。实测收益主要体现在同等帧率下动态分辨率上升，移动终点镜头仍有少量差异。原件为 `stream-split-{off,on,and-pool}.*`、`stream-full-{control,enabled,production-like}.*`，视口均为关闭显存回读的实际裁剪。

开启组合后，另跑一轮同档站立，录屏解码 474 帧。实际视口仍在 1152×648 至 1600×900 间变化。按上一轮同样的区域与算法，远景和右墙帧间亮度绝对变化 P95 为 0.903 / 0.834，早前两个动态档窗口为 1.400 / 1.231 和 1.350 / 1.184。站立实测 29.40 FPS、P95 帧间隔 46.09 ms，清晰度与背景细节稳定性有所改善，仍有分辨率变化和较长帧。原件 `stream-full-stationary*`。这段尚未覆盖口琴过场、主城区及战斗。

最终隔离包基于 `5be365d` 加 `stream-full-pool.patch`，产品源补丁 SHA-256 `8d95305b5d1a48f3733ea412609d6f3e53046181c752fc341256f6fe9d0deaf7`，同源构建与装机回读 SHA-256 `d5da3973ddc0bfbdba5c3fc52bdbe1f5ebd2b06fd4ba5d98e831878273062906`。上传槽、退休顺序、读回保护、间接参数和池回归 7 项通过。运行日志为底座模式，合成图为 1920×1080，内置屏物理活动模式 1 为 60 Hz，SurfaceFlinger 刷新周期 16,666,666 ns。

设备保留组合开启的隔离包，标记 `gfx-stream-chunk-split=1`、`gfx-stream-chunk-pool=2`。计数和视口标记已移除，重新拉起隔离包。原包哈希、原存档与隔离 QA 存档大小和 mtime 复核一致。精确恢复路径为移除上述两个组合标记，或按此前 `clarity-menu-label-install.log` 的包与身份文件回装。验收与设备证据为 `stream-full-pool-{build,install,tests}.log`、`stream-full-final-device.txt`、`stream-full-display.txt`、`stream-full-surface-period.txt`。

### 60 FPS 目标复盘与公开实现对照

截至 `9482a4c`，荣耀隔离包装机回读 SHA-256 为 `d5da3973ddc0bfbdba5c3fc52bdbe1f5ebd2b06fd4ba5d98e831878273062906`。游戏 1.0.7、底座模式、1920×1080 输出和物理 60 Hz 已核对。户外移动最佳同包记录为 29.82 FPS，关闭额外内存计数后为 29.69 FPS。固定 720p 降低背景波动，但该路段掉到约 25.65 FPS。放大普通上传块池上限无可测帧率收益，拆分和复用主要让相近帧率下的有效渲染高度提高。草地逐实例计数仍需保留，组内原子计数合并在荣耀上让重调度变慢，现有指令优化只将同工作量的重调度中位数缩短约 15 ms。任何一项均未达到每帧 16.67 ms 的预算。

- Khronos 的 Vulkan 样例要求按真实依赖选取同步阶段，并展示过宽的屏障如何让渲染队列损失重叠。Adreno 也是分块渲染架构，可以据此检查多余的 render pass 分割和附件读写。实例大小、节省比例需在荣耀上重测。[Vulkan 屏障样例](https://docs.vulkan.org/samples/latest/samples/performance/pipeline_barriers/README.html) · [Mesa Adreno 架构说明](https://docs.mesa3d.org/drivers/freedreno.html)
- DXVK 的 D3D11 立即上下文以资源和访问方向决定 CPU 映射需要等待的 GPU 工作。这个实现支撑先量出哪个 NVN 事件、报告或回写真的被后续操作读取，再尝试缩小等待范围。直接推迟所有事件会改变访问可见时机，本仓已经有天空闪烁等回归记录。[DXVK 即时上下文](https://github.com/doitsujin/dxvk/blob/master/src/d3d11/d3d11_context_imm.cpp)
- nxnative 对同类 NVN 事件的公开调查显示，合并每次信号造成的 Metal 分段对不同游戏的效果不同。其维护者记录了保留每个事件的等待关系，复用当前命令段的改动。GPU 已满载的案例没有测到帧率收益。本项目户外采样每帧约一次事件触发的提交，阻塞按连续 60 帧段平均为 9.26–16.60 ms，包含 GPU 本身正在执行的工作。该区间不能直接当成可省的时间。[nxnative 讨论与实现](https://github.com/seedds/nxnative/issues/2112)

这次口琴回放出现两次误入标题页或吸引演示的采样，分别为 `grass-after-stream-pass-profile.*` 和 `grass-stream-live-scene.*`。两段没有目标 118/76 组草地调度，也没有四行实例数据，退出码 0 仅代表采集脚本完成。此前 8–9 FPS 的现场证据仍有效，缓冲优化后同镜头性能待补测。后续先核对截图与目标调度再读取 FPS。

下一轮按两处瓶颈处理。站立闪动采样固定机位，保留原生动态档、原始的事件时序及草地计数，逐项核对背景亮度、有效视口和工作帧。GPU 优先判断当前更细的附件依赖处理是否稳定，再考虑缩小事件等待或报告回写范围。口琴过场继续按相同四条实例参数匹配采样，把昂贵的草地调度与紧随其后的绘制开销分开。

### 荣耀站立复测与深度采样默认值

Android 首次启动和数据安装都写入 `gfx-depth-aspect=auto`。NVN 兼容层之前把首字符非 0 一律识别为开启，覆盖了荣耀 Adreno 735 上用于规避月晕闪烁的设备默认值。本轮只让显式 `0` 和 `1` 覆盖设备默认值，现有 `auto` 及缺省文件沿用设备策略。

三轮使用同一隔离存档、相同站位和原生动态档。记录按各自录屏取帧，视口按同一采样窗口内帧号取值。背景变化为两个固定区域相邻帧的平均绝对亮度差 P95，灰度范围 0–255。

| 版本与标记 | 真机解析复用 | 工作帧率 | 帧间隔 P95 | 有效渲染区域高度 | 远景 / 右墙背景变化 |
|---|---:|---:|---:|---:|---:|
| 原 QA 包，`auto` | 开 | 29.58 FPS | 45.76 ms | 630–900p | 0.924 / 0.878 |
| 原 QA 包，显式 `0` | 关 | 29.53 FPS | 45.24 ms | 648–900p | 0.927 / 0.818 |
| 修复 QA 包，`auto` | 关 | 30.18 FPS | 43.26 ms | 666–900p | 0.753 / 0.675 |

同包对照中，关闭复用后远景变化仍然存在，现有证据不足以把白天站立细节闪动都归于深度采样。修复包这一轮采集的背景波动较小，仍有动态视口变化。三轮一共解码 1,442 个录屏帧，均无排队失败和重复工作帧，无整屏黑白闪证据。录屏和直读截图只能核对应用合成结果，面板自身亮度波动及夜间月晕仍待验证。

修复包基于 `9482a4c` 加 `still-flash-auto.patch`，源码补丁 SHA-256 为 `e51d75b6bd6dbdf452f2928a14f172a681cf45330ec66ce41785222f62f0aa8e`。荣耀隔离包的构建与装机回读 SHA-256 同为 `7b7e7287a1d63ea0d538a3ffd082a8973b03c09bfc0844c017b83ecdb81e5f88`，对应构建和装机检查退出码 0。运行时记录底座模式、1920×1080 swapchain 和 16,666,666 ns 刷新周期。退役顺序、异步提交和限定采样退出共 6 项现有回归通过。证据保存在 `still-flash-{current,explicit-zero,patched-auto}*`、`still-flash-auto-{build,install,tests,additional-tests}.log`、`still-flash-comparison.txt`。设备临时 `0` 已恢复成原字节 `auto\n`，视口只读采样标记已移除。

原包和隔离包的存档均按原路径比较大小及 mtime，原包 APK SHA-256、原包及隔离包的三个文件与采样前一致。详见 `still-flash-package-and-saves.txt`。

### 修正包口琴过场复测

从已截图核对的 New Game 开始，Normal 难度，序章经过片头和艾丝蒂尔起床画面。用原生暂停菜单的 X 跳到下一场景，先捕到阳台远景，再在约书亚口琴过肩画面发起 144 帧定向采样，结束截图为艾丝蒂尔在同一阳台上对话。原始证据为 `grass-patched-route-next.png`、`grass-patched-harmonica-{start,end}.png`、对应 CSV、引擎与启动日志，以及 `grass-patched-harmonica-comparison.txt`。采集退出码 0。

修正包启用上传缓冲拆分及复用，关闭额外的草地 SPIR-V 指令优化。该窗口 118 组草地调度 P95 为 156.58 ms，144 次中 58 次超过 100 ms，涉及 8,871–9,540 个实例。76 组调度 P95 为 10.01 ms。定向采样窗口成功呈现约 6.32 FPS，P95 帧间隔 406.36 ms。先前同类采样约 8.14 FPS，118 组调度 P95 为 156.48 ms，两次起点不同，只有两组四行实例数完全一致，不能据此推断修正包的过场性能下降。两轮均证明草地重调度远超每帧 16.67 ms。包和存档信息在采样前后逐行一致，草地采样标记已由引擎消费。正式目标仍需验证更重镜头与无探针的实际游戏帧率。
