# 荣耀平板真机验收（2026-11-30 22:2x–22:3x）

- 设备：HONOR ROD2-W69 / SM8635 / Adreno 735 / Android 16（`adb -s A42BBB5109000333`，无线调试）
- 被测包：`org.snk.the1st.isolated` / `0.2-isolated` / vc11
- 源码：`task/T94-unified-v2` HEAD `95c7812`
- 性质：**真实游戏场景**（读档进入布莱特家室内），非菜单、非空场景

## 0. 同源核对（本轮核心）

| 项 | 值 |
|---|---|
| 构建产物 SHA-256 | `f1e434cd45be805ea420993c11aa3003a1aaaa6adbc2253ea2f9d23d6b862f01` |
| 装机后回读 `base.apk` SHA-256 | `f1e434cd45be805ea420993c11aa3003a1aaaa6adbc2253ea2f9d23d6b862f01` |
| 结论 | **一致** |
| `lastUpdateTime` | 11:01:10 → **22:28:13**（确实被替换） |
| 装机路径 | `/data/app/~~Hw7z7hVEr4VGc-fyTcjWGA==/org.snk.the1st.isolated-EcvV5EVcI-whSK9-Opp4jw==/base.apk` |

安装前已备份旧装机包 `7c9e770d…`（`.local/honor-test-20261130/backup/installed-before.apk`），
可精确回退。

## 1. 引擎状态自证

```
[engine] NVN wtrack enabled=0 (markers gfx-no-wtrack, gfx-wtrack=0)
[engine] NVN wtrack host hooks bound            ← 新代码路径（bind-only）
[engine] xbg_refresh_target_fps: locked target_fps=60 target_ns=16666666
[engine] NVN PERF wtrack copied_kb_per_frame=0.0 dirty_pages_per_frame=0.0
```

`enabled=0` + `copied_kb_per_frame=0.0` 说明写跟踪确实关闭，与提交 `ee4f610` 的
marker 策略一致；游戏未被降速（target 仍 60）。

## 2. 帧率（真实场景，3 轮各 20 s，含移动与转镜头）

### 2.1 引擎窗口口径（`NVN PERF v=1`，每 60 帧一个窗口）

室内窗口（draws>300）共 54 个：

| 指标 | 均值 | 最小 | 最大 | sd |
|---|---|---|---|---|
| fps | **22.04** | 17.85 | 27.08 | 2.49 |
| submit_cpu_ms | 44.27 | 35.87 | 53.56 | 4.82 |
| present_cpu_ms | 0.99 | 0.37 | 2.03 | 0.49 |
| gpu_ms | 8.94 | 6.85 | 16.03 | 2.30 |
| draws | 453.5 | 361.4 | 547.2 | 56.8 |

fps P50 = 22.14，P95 = 25.99，P99 = 26.24。

### 2.2 逐帧时间戳口径（`codex-frame-17369.csv`）

| 区段 | n | 均值 ms | P50 | P95 | P99 | max | fps(均值) |
|---|---|---|---|---|---|---|---|
| 标题画面 2–70 s | 3955 | 17.06 | 16.69 | 18.93 | 22.84 | 238.9 | **58.60** |
| 室内 全部 | 3335 | 45.52 | 45.72 | 59.19 | 65.08 | 209.8 | **21.97** |
| 室内 75–100 s | 554 | 45.06 | 46.19 | 51.47 | 54.71 | 111.3 | 22.19 |
| 室内 100–125 s | 558 | 44.69 | 46.34 | 51.66 | 54.20 | 60.9 | 22.38 |
| 室内 125–150 s | 513 | 48.67 | 48.88 | 61.57 | 65.87 | 74.7 | 20.55 |
| 室内 150–175 s | 576 | 43.33 | 43.18 | 57.57 | 62.43 | 209.8 | 23.08 |
| 室内 175–200 s | 480 | 51.92 | 51.16 | 63.08 | 66.36 | 70.5 | 19.26 |
| 室内 200–230 s | 649 | 41.36 | 41.95 | 55.94 | 64.72 | 68.8 | 24.18 |

室内 0% 的帧快于 16.7 ms，92.6% 慢于 33.3 ms。

**结论：30 / 40 / 60 FPS 均未达成，实测约 22 FPS。** 标题画面可达 58.6 FPS，
说明瓶颈在 3D 场景负载而非呈现链路。

## 3. 画质

- 截图（`.local/honor-test-20261130/rounds/r{1,2,3}.png` 与 `ghost/`）：
  布莱特家室内，石墙、木梁、地板、壁灯、家具、纱窗；主角与配角立绘、
  HP/EP 条、头像、虚拟摇杆、小地图均正常，无黑块、无缺面、无贴图错位。
- 游戏画面保持 16:9（1920×1080 渲染，平板窗口化呈现）。
- **录屏伪影已排除**：`screenrecord` 抽帧在快速转镜头时出现角色重影与红色
  棋盘纹；同一时刻用 `screencap` 直读（`ghost/s*.png`、`ghost/g*.png`）画面
  干净，无重影、无棋盘纹。因此该现象属录屏合成伪影，**不判为渲染缺陷**。

## 4. 存档完整性

| 文件 | 测试前 | 测试后 |
|---|---|---|
| `save015/data.dat` | 2 097 583 B, mtime 1795970151 | 2 097 583 B, mtime 1795970151 |
| `sdmem000/data.dat` | 50 764 B, mtime 1795970151 | 50 764 B, mtime 1795970151 |

两个文件大小与 mtime 全程未变；读档成功进入室内，证明存档可读。
说明：该目录受 scoped storage 保护，shell 与 run-as 均无法读取内容，
因此采用「大小 + mtime + 引擎侧读档成功」三重核对，未做逐字节哈希。

## 5. 设备状态复原

- `gfx-*` 标记文件测试前后完全一致（`diff` 为空）。
- 游戏进程已 `force-stop`，无残留。
- 未改动任何系统设置、音量或存档。

## 6. 性能构成（本轮新计数器的首个真机数据）

`parts_ms_per_frame`（室内典型窗口）：

```
snapshot 11.00 | fence 9.81 | descriptor 3.78 | buffer 2.34 | other 2.43
draw 1.71 | dispatch 0.93 | submit 0.09 | present 0.28 | 其余 <0.3
```

新计数器（提交 `31935c6`、`bca12fe`）在真机生效：

- `snap_range storage_miss=42.33`，其中 **none=42.33（100%）**，
  ok/align/partial 全为 0 → 存储快照每次都走完整 stream_buffer 路径。
- `snap_wb_overlap none=42.33`，`full_after_pvfail=0` → 待写回并未覆盖这些范围。
- `storage_miss_hist`：b64k 16.4、b4m 6.5、b4mplus 2.5、b4k 7.0、b1m 7.0、
  b256k 3.0（每帧次数）。
- `storage_page_union_corrected = 38.3 MB/帧`。
- `wb_audit`：每帧 18.5 次写回，resolve 路径 18.4 次、20.12 MB；
  reason 中 `nocov 19.97 MB / 15.5 次` 占绝大多数，`superseded=0` →
  跳过规则与审计扫描一致，没有"本应跳过却复制"的情况。
- `pvfail`：每帧 1434 次调用，其中 1389 次（96.9%）是 none，仅 45 次命中。

这组数据把 `snapshot` 的 11 ms 指向"42 次/帧、每次 1 MB 量级的整段复制"，
而不是"待写回覆盖导致的重拷"。

## 7. 判定

| 项 | 结果 |
|---|---|
| 源码 / 构建 / 装机包同源 | **通过**（SHA-256 逐字节一致 + lastUpdateTime 变化） |
| 真实场景可运行 | **通过**（读档进入室内，操作与画面响应正常） |
| 画质 | **通过**（无黑块/缺面/错位；录屏伪影已单独排除） |
| 存档完整 | **通过**（大小与 mtime 未变，读档成功） |
| 帧率目标 30 / 40 / 60 | **未达成**（约 22 FPS） |

本报告只覆盖"布莱特家室内"这一流程，不声称完整兼容。
