# 空之轨迹 the 1st · wtrack 单变量 A/B（2026-11-30）

> 目的：验证卡 1 归因中的主因「写跟踪（wtrack）开销」在**真实游戏场景**下的量级，
> 并定位此前 A/B 数据不可信的原因。

## 1. 结论

**在同一个室内场景（draws≈490 / ops≈670）下，wtrack 关闭带来 +11.5% FPS、submit_cpu −5.3ms。**

| 指标 | wtrack ON | wtrack OFF | 差异 |
|---|---|---|---|
| fps | 20.79 | **23.18** | **+11.5%** |
| submit_cpu_ms | 47.10 | **41.76** | **−11.3%（−5.34ms）** |
| present_cpu_ms | 0.43 | 0.75 | +76%（绝对值 +0.32ms，可接受） |
| gpu_ms | 7.75 | 7.88 | +1.7%（噪声量级） |
| draws / dispatches / ops / passes | 488.7 / 31.6 / 668.8 / 12.0 | 492.2 / 31.5 / 672.1 / 12.0 | ±0.7%（同一场景） |
| submits / waits | 4.02 | 3.93 | −2.2% |
| snap_hit / snap_miss | 201430 / 103565 | 207572 / 104124 | +3.0% / +0.5% |

**wtrack 计数器的直接证据**：ON 时 `copied_kb_per_frame=11286.3`、`dirty_pages_per_frame=2822.7`；
OFF 时两者均为 0。机制确实被关掉了，不是两组同组。

**GPU 侧没有变化**（gpu_ms 7.75 → 7.88），说明省下来的是 host 侧 CPU（page-fault 风暴），
与卡 1 的归因方向一致。

## 2. 之前 A/B 不可信的原因（已定位并修复）

此前卡 2 的 A/B 两组都是 wtrack OFF，等于没做对照。原因有三层：

1. **`gfx-live-off` 文件在设备上跨会话残留**：卡 1 留下 `files/gfx-live-off`（内容 `wtrack`），
   卡 2 写同样内容时，`off()` 回调要求 `flag` **当前为真**才生效，所以第二次写**没有任何效果**。
   两组都是 OFF。
2. **标记目录搞错**：引擎的标记目录是 `shader_directory` 的**父目录**。
   本机 `shader_directory = <files>/shaders`（由 `guest_boot_jni.cpp:302` 从 `log_path` 推导），
   所以标记目录是 `<files>/`，**不是** `<files>/fc-test-data/`（`fc-test-data` 只是游戏数据目录）。
   在 `fc-test-data/` 下写 `gfx-wtrack` 引擎读不到。
3. **装机二进制与工作区源码不同源**：装机 APK（11:01 产物）里 `libffrs_game_window.so` 的
   wtrack 段落与当前源码不一致（源码已把 `xbg_wtrack_use_host_hooks()` 拆成
   `xbg_wtrack_bind_host_hooks()` + marker 策略）。装机 .so 里两个字符串都在
   （`NVN wtrack through host hooks enabled=%d` 与 `NVN wtrack host hooks bound`），
   说明它是改动前后的混合体。

**修复做法**：直接改 `files/gfx-wtrack` 的**启动期**内容（0 或 1），改完 `force-stop` + 重启，
让引擎在初始化时读取。`gfx-live-off` 只在运行期生效、且要求当前为真才翻转，不适合做跨会话对照。

## 3. 复现命令

```bash
A="adb -P 5038 -s A42BBB5109000333"
F=/sdcard/Android/data/org.snk.the1st.isolated/files

# 1) 设标记（0=关 / 1=开），删掉运行期残留开关
$A shell "printf '0' > $F/gfx-wtrack; rm -f $F/gfx-live-off"

# 2) 必须重启，让引擎在初始化时读标记
$A shell "am force-stop org.snk.the1st.isolated"
$A shell "am start -n org.snk.the1st.isolated/org.snk.the1st.GameActivity --es game_dir $F/fc-test-data"

# 3) 确认状态与计数器
$A shell "grep 'wtrack enabled=' $F/engine.log | tail -1"
$A shell "grep 'PERF wtrack copied_kb' $F/engine.log | tail -1"

# 4) 进入同一场景（Continue → 过场 → 室内），再取 PERF 窗口
$A shell "grep 'NVN PERF v=1' $F/engine.log | tail -20"
```

场景一致性判据（用来过滤掉标题画面/过场）：室内场景 `draws≈490, ops≈670, passes=12, pipelines=215, images=439`。
标题画面 draws≈27、ops≈91；这两者**不可比**——标题画面本来就能跑满 60 FPS。

## 4. 数据文件

- 设备日志：`/sdcard/Android/data/org.snk.the1st.isolated/files/engine.log`（本次全部数据在此文件内）
- 现场截图：`off_scene.mp4`（OFF 臂，室内场景 45s 录屏）、`armON2.png` / `armOFF2.png`（两臂室内场景截图）
- 目录：`.hermes/profiles/areith/cache/scratch/perf/`

## 5. 还没做到的

- **60 FPS 未达成**。室内场景 OFF 臂 23.18 FPS，离 30 还差一截。
- 卡 1 的第二、第三主因（`fence 7.87ms` 结构性串行、`descriptor 6.12ms`）**尚未攻**，
  本次只验证了 wtrack 这一项。
- 装机 APK 仍是 11:01 产物；本次两臂都用**同一个装机二进制**，只改启动期标记，
  所以 A/B 内部可比，但与「当前工作区源码」不可比。要把 wtrack OFF 固化进代码，
  必须先重建装机、重采基线。
- 场景是**室内**（draws 490）。野外/战斗场景 draw 数不同，需单独取基线。
