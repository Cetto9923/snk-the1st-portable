# 2026-12-04 · 60 FPS 复盘与公开经验核对（范围限定：底座菜单类场景）

荣耀平板 ROD2-W69（SM8635 / Adreno 735 / Android 16），游戏 1.07，APK 0.12.2（versionCode 19）。
**本文结论仅覆盖本轮实际测到的菜单类场景，不构成主街/战斗的归因，也不宣称任何 60 FPS 达成。**

## 一、结论摘要（已限定范围）

1. **这台设备跑这套移植，60 FPS 不是系统天花板。** 系统设置菜单**本轮采样的连续 9 个 60 帧块**：**57.87–59.72 FPS**（下限取自 57.87 那块，它与 `submit_cpu_ms = 6.56` 属同一条记录；早前误写为 59.10 已更正；该区间只代表这 9 块，全日志 `passes=10.0` 的菜单块共 571 条、跨多个历史会话，最低 55.43，不得合并引用），
   `submit_cpu_ms = 6.56–8.28`、`gpu_ms = 7.85–8.13`、`passes = 10`、`draws = 35`、`snap_mb ≈ 8.4 MB/帧`。
2. **场景一变重就顶到预算线。** 带 3D 背景的标题画面（`passes ≈ 62–66`、`draws ≈ 406–563`）：
   CPU 提交 15.71–21.07 ms，GPU 13.25–15.27 ms。**CPU 侧几乎没有余量**
   （最好的一块 15.71 只剩 0.96 ms，最差的 21.07 已超预算 4.4 ms）；
   **GPU 侧余量 1.40–3.42 ms**。
3. **"单点微调必然无收益"只在原场景（主街）成立**，本文不据此重新给主街定性。主街 41 FPS 的重量级来源
   仍需按第五节重新采集后才能下结论。

## 二、底座模式与口径（已逐项确认）

| 项 | 值 | 证据 |
|---|---|---|
| 运行模式 | **底座（Docked）** | `guest_boot.log`：`GetOperationMode: mode=1`、`operation_mode=1 source=all-device-docked` |
| 交换链 | 1920×1080 | `engine.log` 中 `[snk-present] ... 1920x1080` 共 1116 次 |
| 场景 A（轻） | 系统设置菜单 | 截图 `.local/gpubusy/state1.png`，实时叠加 `FPS 58.0` |
| 场景 B（重） | 标题画面（3D 背景） | 截图 `.local/gpubusy/launched.png`，含 Continue / New Game / Load Game / System |
| 主街 / 战斗 | **未测** | 本轮没有可复核的走位与场景匹配，不填数字 |

**场景 B 原始块（7 块，全部列出，不挑不并）**

| fps | submit_cpu_ms | gpu_ms | passes | draws | snap_mb/帧 |
|---:|---:|---:|---:|---:|---:|
| 43.63 | 21.07 | 15.27 | 63.2 | 414.4 | 43.9 |
| 51.00 | 17.44 | 14.62 | 64.2 | 439.5 | 46.5 |
| 56.51 | 15.71 | 13.75 | 62.6 | 405.8 | 40.8 |
| 55.25 | 16.27 | 13.94 | 63.4 | 453.9 | 43.8 |
| 56.62 | 16.10 | 13.25 | 62.7 | 424.7 | 44.9 |
| 54.54 | 16.90 | 13.77 | 61.5 | 408.2 | 44.0 |
| 57.74 | 8.61 | 6.97 | 31.3 | 207.8 | 20.0 |

**注意最后一行**：`passes = 31.3`、`draws = 207.8`，负载约为其余六块的一半（当时应处于场景切换/轻负载），
它的 8.61 / 6.97 **不得**与上面六块混算成同一区间。六块的统计区间是
`submit_cpu_ms = 15.71–21.07`、`gpu_ms = 13.25–15.27`、`fps = 43.63–56.62`；57.74 单列。

**读数口径纠正（教训，写入经验库）**：`/sys/class/kgsl/kgsl-3d0/gpubusy` 每样本输出的是
**上一窗口的 (busy, total)**，不是进程启动以来的累计值。按累计差分相减会得到负值
（本轮首次即得 `busy_us=-3198`，负值本身就是口径错误的证据）。必须按**每样本 busy/total 求均值**。
该节点是**全系统 GPU** 口径，不是本应用独占。

| 场景 | GPU 忙碌率（每样本比值均值） | 样本数 |
|---|---:|---:|
| 标题画面（3D 背景） | 65.88%（中位 65.63%，64.59–68.34%） | 18 |
| 系统设置菜单 | ≈49%（37%–59%） | 8 |

## 三、对既有 15 轮的复盘（只做失效模式归类）

依据 `coordination/reports/T97`、`T128`、`T143`、`T145`、`T147`、`T167`、`T169`、`T171`、`T173`、`T175`、`T183`、`T185`、`T190`。

| 类别 | 代表实验 | 已记录结果 |
|---|---|---|
| 复制路径微优化 | 11 MiB 复用、跨槽 fence 跳过、非临时存储、双线程复制 | 40.99 / 41.16 / 40.85 FPS（波动内） |
| 存储快照 / 描述符缓存 | 存储缓存、动态偏移、小范围缓存、几何缓存索引 | 41.0 / 41.2 / 41.1 FPS |
| 提交与同步时序 | 事件处提交、提前 6 ms 提交、延迟事件模式 | 旧版本口径 26.26 → 27.56 FPS |
| 画质 / 分辨率 | 固定 900p、动态分辨率、上传内存偏好 | 固定 900p 反而 18.72 FPS |
| 着色器预热 | 三条预热配方 | 首用帧 101–105 ms → 34–41 ms |
| 性能提示 / 调度 | ADPF 性能提示开关 | 41.01 / 41.12 / 41.19 FPS |

失效模式（三条，均与场景强相关，须在主街复核后才可套用）：
(a) 单变量、改幅度小，落在噪声底噪内；
(b) 未先把"CPU 提交与 GPU 时间各自离 16.67 ms 多远"量出来，就选了改动对象；
(c) 副本字节数下降 ≠ 帧时间下降（带宽受限，且可与 GPU 重叠）。

## 四、公开经验核对（区分"已取到正文"与"仅摘要"）

**已取到正文，可引用：**

- **yuzu Vulkan 发布说明**（`https://quirky-hamilton-e12ea0.netlify.app/entry/yuzu-vulkan/`，本轮抓取正文）：
  原文 "A buffer cache stores & caches most guest GPU memory objects … into host GPU memory objects,
  **thus avoiding having to continuously upload/download data in between Host & Guest GPUs**"。
  → "避免 host/guest 之间反复上传下载"这句出自**这一篇**，不是 Buffer Cache Rewrite 那篇。
- **yuzu Buffer Cache Rewrite**（`https://yuzu-mirror.github.io/entry/yuzu-bcr/`，本轮抓取正文）：
  原文说 buffer cache 是**与 stream buffer 并行工作**（"implemented our existing buffer cache to
  **work alongside** the stream buffer"），并明确"stream buffers are in fact one of the fastest ways
  to upload data to the GPU"。→ 它**没有**说用缓存取代 stream buffer 的 modify/use 循环，
  引用时不得写成"取代"。该文的主要收益叙述落在缓存管理与上传拷贝的剖析上。
- **移植项目公开调研（MacNativeGames / Odyssey，`GITHUB_SURVEY.md` raw，本轮抓取正文）**：
  把 GPU 回读等待拆成 **fence ≈35% / 全局上传轮询 ≈36% / CPU 拷贝 ≈29%**（其 H1 = 73–87 ms 回读排空）；
  主张按 **4 KB 子页记脏**、每个渲染目标独立 fence、**等待前先做新鲜度检查**。
  注意：该文档同时记录"其 H3（每 draw 提交 CPU）在实测后**不是**瓶颈，八项缓存为计时中立"——
  这条反向证据与本项目"缓存类改动无收益"一致，引用时不得只取有利的一半。
- **Qualcomm 开发者博客**（`VK_QCOM_tile_memory_heap` / Adreno HPM，本轮抓取正文）：
  HPM 是 GPU 上的高速内存，把高频访问资源绑定到 tile memory 可**降低带宽与功耗**。
  属于"减少带宽"方向，但**不是**"减少 render target store/load"的论据，两者不要混引。

**仅搜索摘要、未取到正文，本文不作依据（列明以免误引）：**

- "降低 render target 带宽（更少 pass / 更小格式 / 更少 resolve-store）+ 降驱动开销 = Adreno 最快收益"、
  "capability-first 调优"：出自 `positioniseverything.net` 的 Adreno 系列文章，**非 Qualcomm 官方**，
  且本轮只看到搜索摘要 ⇒ 不作依据。
- Android `developer.android.com` 的 frame-pacing 与 gameperformance 两篇：仅项目既有记录引用过，
  本轮未重新抓取正文 ⇒ 引用时应标注"经既有记录转引"。

## 五、下一轮（先测量，后可证伪）

前提：主街必须重新建立**可复核**基线——沿用 `.local/worktrees/T118-local-memo-reuse/.local/t190/run.py`
的输入段，但两处必须改：
1. 包名由已卸载的 `org.snk.the1st.t118memo` 改为 `org.snk.the1st`；
2. 启动方式由 `monkey -p ... 1` 改为确定性启动（`am start -n org.snk.the1st/org.snk.the1st.GameActivity`）。
   **本轮实测：`monkey` 发送的是随机事件**——第一次停在标题画面（`launched.png`），第二次才把游戏带进系统设置菜单（`state1.png`），当时"音效"一行处于高亮态。
   随机事件既不可复现，也可能改动游戏内设置，不得用于需要场景匹配的测量。
场景匹配失败即判 NOT_RUN，不得用其它场景冒充。

1. **P0（必须先做）**：在主街同时采 `NVN PERF v=1`、`gpubusy` 与 SurfaceFlinger 帧时间，
   给出 `submit_cpu_ms`、`gpu_ms`、`snap_mb`、GPU 忙碌率四项，作为后续所有改动的唯一基线。
2. **P1**：按 `snapshot` 的 (address, bytes) 统计 miss 的复用距离，判断 57–59% 命中率是
   直接映射 8192 项冲突逐出，还是范围本就一次性。判据：`snap_mb` 降到 10 MB/帧以下且 `submit_cpu_ms` 降 ≥2 ms。
3. **P2**：统计每帧 pass 的 store/load 与 resolve 次数，找可用 `VK_QCOM_render_pass_store_ops` 省掉 store 的 pass。
   判据：`gpu_ms` 降 ≥1.5 ms 且逐像素比对无差异。
4. **合成判据**：主街 `submit_cpu_ms ≤ 14` 且 `gpu_ms ≤ 14` 才进战斗与长时验收；否则不出包。

**本轮未新增运行时代码，上述 P0–P2 均未执行，因此不产生新 APK。**

### 未验证项：被随机事件触碰过的游戏内设置

本轮用 `monkey` 随机事件进过一次系统设置菜单，因此**不能声称设置未被改动**：

- `/sdcard/Android/data/org.snk.the1st/files/codex-local-save` 目录不可读（`drwx--S---`）；
  `run-as org.snk.the1st` 用绝对路径同样返回 `Permission denied` ⇒ **无法枚举内部文件、无法核对 mtime**。
- 父目录 `files/` 的 mtime 只反映条目增删，**目录内文件被改写不会改变父目录 mtime**，
  所以早前据 mtime 得出"没有写盘"的推断不成立，已撤回。
- 当时设置菜单显示：难易度 `Normal`，背景音楽 / 音効 / 語音 / 環境語音 四条音量条均在约 65% 且刻度一致。
  是否被改动，需人眼复核该画面，或由可读环境重新导出该测试存档确认。
- 影响范围限于临时测试存档 `codex-local-save`，不涉及外部存档导出目录。

**教训**：需要场景匹配的测量一律用 `am start -n <pkg>/<activity>` 确定性启动，禁止再用 `monkey` 随机事件导航。

## 六、可复算命令

```sh
adb -P 5039 -s A42BBB5109000333 shell 'grep -a "GetOperationMode: mode=" /sdcard/Android/data/org.snk.the1st/files/guest_boot.log | tail -3'
adb -P 5039 -s A42BBB5109000333 shell 'grep -a "NVN PERF v=1" /sdcard/Android/data/org.snk.the1st/files/engine.log | tail -6'
adb -P 5039 -s A42BBB5109000333 shell 'for i in 1 2 3 4 5; do cat /sys/class/kgsl/kgsl-3d0/gpubusy; sleep 1; done'   # 按每样本求比值
```

原始数据与脚本：`.local/gpubusy/`（`probe2.py`、`gpubusy2.csv`、`launched.png`、`state1.png`、`after2.png`），不入库。

## 七、测量陷阱：静置态 "views=0" 假象（本轮实测，必须避免）

本轮尝试建立 P0 主街基线时，连续踩到四个坑，全部记录以免下一轮重犯：

1. **静置不等于在渲染。** 游戏停在屋外草地、无任何输入时，连续 **20 个** 60 帧块完全相同：
   `views=0`、`draws=10.0`、`passes=11.0`、`gpu_ms=5.31`、`snap_mb=0.2`，其中 `gpu_ms` 逐块一字不差。
   屏幕上的 3D 草地是**残留帧**，引擎并未真正重绘。
   ⇒ 任何基线**必须在持续输入下采集**，否则量到的是空转。
2. **同一窗口才能真正配对。** 该空转窗口内 `gpubusy` 均值 34.84%（19 样本，中位 34.98%），
   而早前另一个时点的块是 `views=2671 / gpu_ms=12.47 / fps=58.13`。两者**不是同一负载**，
   不能并排成一行引用。有效做法：先记块序号，再在同一时间窗内采 `gpubusy`，事后只取窗内的 `views>0` 块。
3. **叠加的 `FPS 60.0` 是瞬时值**，同期的块内是 58.13–59.50。不得用叠加值当帧率证据。
4. **本机拿不到独立呈现帧。** `dumpsys SurfaceFlinger --latency` 对该 `SurfaceView[...](BLAST)#NNN` 层，
   三种写法都只返回一行刷新周期、解析结果为 **0 帧**；逐帧 CSV 依赖 `gfx-codex-frame-metrics`，
   而该标记本轮为 `0`，故 `codex-frame-<pid>.csv` 不存在。
   ⇒ 独立呈现帧率需要先置该标记并重启应用后再取。

**场景归属**：本轮进入的屋外草地（`views>0` 时为 `passes=13`、`draws=18.7`）是**轻场景**，
按 T171/T190 的记录，主街单个主几何通道就有 171–362 次绘制。因此**它不能充当 P0 主街基线**，
P0 仍须按第五节用 t190 路线另采。

**结论**：本轮**没有**建立可用的主街基线，也没有新增任何性能数字可用于对比；上述四条只解决"怎么量"的问题。


## 八、两次基线尝试都未成立（本节推翻自己的上一版结论）

上一版本节写的是"静立游戏场景 59.56 FPS 基线"，**已作废**。复核截图后确认那一轮测的是**标题画面**。
以下是完整经过与证据，供下一轮避免同样错误。

### 8.1 尝试 A（`.local/p0run/`）

- 确实载入了游戏：`.local/gpubusy/p0-scene2.png` 拍到屋外草地 + 角色 + 虚拟手柄，FPS 叠加 60.0。
- 窗口内 18 个块：`draws=27.0`、`views≈2680`、`gpu_ms=10.90–10.93`、`submit_cpu_ms=4.96–6.92`；
  `gpubusy` 同窗口 14 样本均值 67.79%。
- 逐帧 CSV 取"末 16.00 s / 957 帧"，得 59.75 FPS。
- **为什么不算**：(a) 取"末 16 秒"而非夹取，UP 后还跑了 grep/ls/pull，窗口整体后移；
  (b) 没有位移证据；(c) 没有"是否真的进了场景"的门禁。

### 8.2 尝试 B（`.local/p0run2/`）—— 本节的作废来源

- 方法改进了：置 `gfx-codex-frame-metrics=1` → 重启 → `am start` → 点 Continue →
  DOWN 前截图并记 CSV 行数 → 按住摇杆 16 s（每秒续发 MOVE、采 `gpubusy`）→ UP 后截图并再记行数。
  **窗口用 CSV 行区间 2581–3721 夹取**，不依赖任何时钟换算。
- 数字本身很整齐：1139 帧 / 19.11 s → **59.56 FPS**；帧间隔中位 **16.67 ms**、P95 18.12、最长 25.74，
  **>33.4 ms 为 0**；20 个块 `fps 57.07–60.04`、`gpu_ms 10.90–11.03`、`submit_cpu_ms 4.02–6.94`、
  `passes=13`、`draws=27.0`、`views≈2680`；`gpubusy` 14 样本均值 **67.61%**。
- **但 `before.png` 与 `after.png` 打开看，两张都是标题画面**（Continue / New Game / Load Game / System + 空之軌跡 1st logo）。
  ⇒ 这一次的 Continue 点击**没有载入存档**，游戏一直停在标题画面。
  ⇒ 上面那组数字属于**静态 2D 标题画面**（`draws=27`、`passes=13` 正符合"一张立绘 + 2D logo"），
  **不是游戏场景，不能当任何 gameplay 基线**。

### 8.3 phaseCorrelate 阳性对照：方法有效，但用错了对象

对游戏视口 ROI（2100×1152）做已知位移注入，验证检测能力：

| 注入位移 | 检出位移 |
|---|---|
| dx=0 | −0.00 |
| dx=4 | 4.00 |
| dx=12 | 12.00 |
| dx=24 | 24.00 |
| dy=10 | 10.00 |

⇒ 该方法**能**精确测出背景位移，之前"检出 0"不是算法失灵。
但它在**静态 2D 标题画面**上必然为 0，所以这次 0 px **不能**用来推断"角色没动"。
另外 `>40` 灰阶的变化集中在 820×222 一块（该块内均值仅 5.4、峰值 187），裁剪图显示是 logo 与云/鸟的细微动画。

### 8.4 因此撤回的结论

1. ~~"静立游戏场景 59.56 FPS 基线"~~ → **撤回**，那是标题画面。
2. ~~"摇杆注入不可用 / 角色根本没动 / 会影响 T189-T190 的行走结论"~~ → **全部撤回**。
   位移测量发生在标题画面，对"注入能否驱动角色"**没有任何信息量**。
   既有 T189/T190 的行走记录不因本次测量而被推翻。

### 8.5 下一轮必须加的"场景门禁"

两次失败都源于**没有验证当前画面到底是不是目标场景**。下一轮采集必须按此顺序，任一步不满足即 NOT_RUN：

1. 启动后先 `screencap`，与**标题画面模板**比对；必须确认已离开标题，再开始任何计时。
2. 点 Continue 载入后再次 `screencap`，与标题模板比对**差异必须显著**，否则判"未载入"。
3. DOWN 前 / UP 后各 `screencap` + `phaseCorrelate` **阳性对照同期跑一次**（注入 12 px 自检），
   确认检测链有效，再判位移是否 > 阈值。
4. 只在以上全部成立后，才用 CSV 行区间夹取窗口并配对 `gpubusy`。

原始数据：`.local/p0run/`、`.local/p0run2/`（含 `before.png`、`after.png`、`crop_*.png`、`frames.csv`、`blocks.txt`、`gpu.csv`、`meta.txt`），不入库。

