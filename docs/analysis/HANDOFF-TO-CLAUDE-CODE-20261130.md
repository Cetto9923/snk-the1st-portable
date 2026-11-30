# 交接回执 · 《空之轨迹 the 1st》性能优化 → Claude Code

- **交接时间**：2026-11-30 21:05 (Asia/Shanghai)
- **交出方**：Areith（Hermes）
- **接收方**：Claude Code
- **项目**：`snk-the1st-portable`（空之轨迹 the 1st 安卓原生移植）
- **交接原因**：用户终止 Areith 的调度，改由 Claude Code 接力

---

## 1. 接力点 · 分支与 HEAD

| 项 | 值 |
|---|---|
| 工作树 | `/Users/yuyan9923/GitHub/snk-the1st-portable/.local/unified-v2` |
| 分支 | `task/T94-unified-v2` |
| HEAD | `2b3de1c7728acf283370e17c4497ab94a7e78957` |
| HEAD 标题 | `docs(perf): 卡2 fence 方向单变量 A/B（2026-11-30）` |
| 上一提交 | `b731c01` `release(v0.2): bump versionName to 0.2 (versionCode 11)` |
| remote | `https://github.com/Cetto9923/snk-the1st-portable.git` |
| 是否 push | **未 push**（`origin/HEAD..HEAD` 有 1 个提交待推） |

**注意**：`~/GitHub/snk-the1st-portable`（主仓，分支 `work/snk-the1st-honor-gtpro`，停在 11-06）**不是**当前工作现场。真正的工作树是上面的 `.local/unified-v2`。

---

## 2. 未提交改动（13 个文件，406 增 / 101 删）

### 已修改（10）
```
M src/android/app/java/org/snk/the1st/GameActivity.java
M src/android/app/java/org/snk/the1st/SaveExporter.java
M src/android/native/guest_boot_jni.cpp
M src/graphics/nvn_vulkan/engine/xbg_game.cpp        ← 含 wtrack marker 化改动(关键)
M src/graphics/nvn_vulkan/engine/xbg_game.h
M src/runtime/hle/audio_bridge.c
M src/runtime/nso/nso_loader.c
M tests/graphics/test_snk_indirect_templates.py
M tests/graphics/test_snk_writeback_cache_range.py
M tests/graphics/test_snk_writeback_coalescing.py
```

### 未跟踪（4）
```
?? docs/analysis/perf-acceptance-20261130.md         ← 卡3 验收文档(20KB,权威取证)
?? src/android/app/java/org/snk/the1st/VerifiedSaveRecovery.java
?? src/graphics/nvn_vulkan/engine/xbg_writeback_audit.h
?? tests/graphics/test_snk_wtrack_hooks.py
```

> ⚠️ 这 13 个改动**不是 Areith 做的**，是此前 Codex / Antigravity / 其他 agent 留下的。Areith 本轮只新增了 4 份 `docs/analysis/perf-*.md` 文档，未改任何 `src/` 代码。

---

## 3. 候选包（APK）及路径

| 包 | 路径 | SHA-256 | 字节数 | 时间 | 包名 |
|---|---|---|---|---|---|
| **卡 2 产物（包名错）** | `.local/unified-v2/.local/android-apk/snk-the1st-card2-wtrack-off.apk` | `89cf577bdcdfb2f8c60f9e8a1350338290e7536b4ac2c2bfe94495c96e17bb8d` | 3 958 350 | 11-30 20:13 | ❌ `org.snk.the1st.gamewindow` |
| 上一版 debug | `.local/unified-v2/.local/android-apk/snk-the1st-game-window-debug.apk` | `16616528b64488778df84546dbf56ffe82175fbe4e8a534fc4db7eabc1c12c83` | 3 941 966 | 11-29 21:25 | `org.snk.the1st.gamewindow` |
| v0.2 发布包 | `.local/unified-v2/.local/release-0.2/snk-the1st-0.2-arm64.apk` | — | — | — | — |

**装机中的包（被测）**：
- 包名 `org.snk.the1st.isolated`
- versionName `0.2-isolated` / versionCode 11
- 路径 `/data/app/~~ZpxzggDZZ9clObrIJQNCXw==/org.snk.the1st.isolated-I-sTCmlNkxEBw_sU24a8qQ==/base.apk`
- **SHA-256 `7c9e770d65665aafd8f98e73707dae27720747772f50192d8e61851fe0a3311f`**
- 字节数 3 954 254
- `lastUpdateTime` **2026-11-30 11:01:10**

---

## 4. 卡 `t_e53202ae` 的核心问题：APK 与源码不同源

**状态：blocked（按用户要求保持阻塞，不要自动重试）**

### 4.1 三个独立缺陷

**缺陷 A · 包名不匹配（卡 2 的装机是假象）**
- 卡 2 重建的 APK 包名是 `org.snk.the1st.gamewindow`，而被测包是 `org.snk.the1st.isolated` —— **两个独立应用**
- `adb install` 返回 `Success`，但装的是 `gamewindow`；`.isolated` 的 base.apk **MD5 前后完全不变**（`9122189020d3b9f47cc2a545bc2c0a1c`），`lastUpdateTime` 仍是 11:01:10
- → 卡 2 的 arm G「new APK」实际测的**仍是 11:01 的旧二进制**

**缺陷 B · wtrack marker 化改动不在 HEAD 里**
- 装机 APK（11:01）的 `.so` 走 `xbg_wtrack_use_host_hooks()`（`marker!=0 → enabled=true`，**无条件开写跟踪**）
- 工作区**未提交**改动换成了 `xbg_wtrack_bind_host_hooks()`（只绑定，不改 enabled，由 marker 决定）
- `git show HEAD:src/graphics/nvn_vulkan/engine/xbg_game.cpp | grep -c "host hooks bound"` → **0**
- → **谁 checkout HEAD 重建，都会得到 wtrack 默认开启、性能退化约 11% 的包**

**缺陷 C · 重建产物混入其他 agent 的未提交改动**
- 卡 2 产物里含 `xbg_writeback_audit.h` 等来源不明的改动，发布前需干净拆分

### 4.2 卡 `t_e53202ae` 的完成标准（已在卡内写明）
1. 把 wtrack marker 化改动**提交进分支** → `grep -c "host hooks bound"` > 0
2. 包名统一为 `org.snk.the1st.isolated`，versionName `0.2-isolated`，vc 11
3. **装机后回读 base.apk 的 SHA-256 并与产物比对**（不要以 `adb install` 返回 `Success` 作为证据）
4. 装机后 `lastUpdateTime` 必须变
5. 新包上复跑：`NVN wtrack enabled=0` 且 `copied_kb_per_frame=0.0`
6. 存档两个文件字节数 + mtime 未变

---

## 5. 已验证的性能结论（可直接复用，勿重复劳动）

### 5.1 基线（荣耀平板 GT Pro / SM8635 / Adreno 735 / Android 16 / 120Hz 屏）

| 状态 | fps | submit_cpu_ms | gpu_ms |
|---|---|---|---|
| **wtrack ON（基线）** | **20.78 ± 0.41** | **46.86 ± 1.03** | 7.37 |
| **wtrack OFF** | **22.3 ~ 24.99** | **38.56 ~ 41.2** | 7.9 |
| 差值 | **+12% ~ +20%** | **−6 ~ −8.3ms** | 无变化 |

### 5.2 `submit_cpu_ms` 的 17 项排他分解（引擎 `parts_ms_per_frame`）
```
other 15.91 | snapshot 7.90 | fence 7.87 | descriptor 6.12 | buffer 3.04
draw 2.59 | dispatch 1.33 | present 0.42 | pipeline 0.44 | 其余 <0.4
submit(vkQueueSubmit 本体) 0.08   ← 提交调用本身几乎不耗时
```

**关键判定**：`submit_cpu_ms` 是**每帧**均值（源码 `xbg_game.cpp:1722` → `perf.submit_cpu_ns/1e6/f`）。46.86ms vs 60FPS 预算 16.67ms → **超 279%**。GPU 只 7.5ms → **瓶颈是 CPU 提交路径，不是 GPU**。

### 5.3 已证伪 / 已排除的方向（**不要再试**）
| 方向 | 结论 |
|---|---|
| **fence 等待 7.87ms** | ❌ **攻不动**。`sem-chain=1` 与 `fence-spin-us=500` 两个开关均无收益；`fence 8.77ms ≈ gpu_ms 7.89ms` → **等栅栏等的就是 GPU 本身** |
| T65/T66 状态与纹理查找桶链 | 已做，收益不明确 |
| T67 Swappy | 实验后已完整移除 |
| T59 poll_retire 轮询缓存 | 已被 T68 归因推翻 |
| 大块几何写跟踪 / 同提交前缀复用 / 批量刷新 | 已撤回，无可确认收益 |
| 缓存模式 2（defer2） | 下降约 11.6%，已撤回 |
| "sync_mode 可省" | 已证伪 |

### 5.4 下一步建议方向（卡 3 给出）
- **攻 `snapshot` 12.88ms/帧**（wtrack 关后不降反升，升到 13.5ms 量级）
- 需先确认 CPU 提交侧剩余 41.33ms 的构成再决定
- 30 FPS 仍差约 35%

### 5.5 目标现状
- 30 / 40 / 60 FPS **全部未达成**，实测 22.1（逐帧）– 23.4（引擎窗口）
- 相对基线 21.00 仅 +5.2% ~ +11.4%
- **最终目标 60 FPS 未改**

---

## 6. 保留资产（全部保留，未删未动）

### 6.1 设备侧（荣耀平板，`adb -t 176`）
| 项 | 状态 |
|---|---|
| `org.snk.the1st.isolated` | 装机中，SHA-256 `7c9e770d…`，11:01:10 |
| `org.snk.the1st.gamewindow` | 也在，v0.2 |
| `org.snk.savepilot` | 在 |
| **存档 `save015/data.dat`** | **2 097 583 B，mtime 11-30 00:35** ✅ 完好 |
| **存档 `sdmem000/data.dat`** | **50 764 B，mtime 11-30 00:35** ✅ 完好 |
| `engine.log` | 4 403 433 B，20:41 |
| `engine.log.1` | 67 112 273 B，20:06（64MB 轮转） |
| `guest_boot.log` | 2 589 300 B，20:41 |
| 游戏进程 | **已退出**（只剩 savepilot） |

### 6.2 工作树内
- `.local/android-apk/` — 2 个候选 APK + sha256 + idsig
- `.local/perf-baseline-20261130/` — 基线证据（scene.png、2 份 simpleperf perfdata、ab_settled.json）
- `.local/perf-card2-fence-ab-20261130/` — fence A/B 的 3 份日志
- `docs/analysis/perf-baseline-20261130.md`（30 808 B）
- `docs/analysis/perf-wtrack-ab-20261130.md`（4 665 B）
- `docs/analysis/perf-fence-ab-20261130.md`（10 606 B）
- `docs/analysis/perf-acceptance-20261130.md`（20 032 B，含完整取证）

### 6.3 看板
- 板：`snk-perf-20261130`（`~/.hermes/kanban/boards/snk-perf-20261130/kanban.db`）
- `t_b9aa4be7` 基线归因 — **done**
- `t_8e566934` 实施优化 — **done**
- `t_1de675f8` 独立验收 — **done（判定不通过）**
- `t_e53202ae` 修 APK 同源 — **blocked（保持）**

---

## 7. 设备连接方式（关键，之前踩过坑）

```bash
# 正确：transport_id 或 mDNS 全名
adb devices -l
# → adb-A42BBB5109000333-WDqIG6 (2)._adb-tls-connect._tcp   device
adb -t 176 shell getprop ro.product.model     # → ROD2-W69
```

**坑点（已踩）**：
- ❌ `adb -P 5037` → 上面是**僵尸 emulator**，看不到平板
- ❌ `adb -P 5038` → 之前可用，现在空了
- ❌ `adb -s "adb-A42BBB5109000333-WDqIG6 (2)...."` → 名字带空格括号，shell 解析失败
- ✅ **`adb -t <transport_id>`** 最稳
- ✅ 拉起游戏：`adb -t 176 shell monkey -p org.snk.the1st.isolated -c android.intent.category.LAUNCHER 1`
  - **Activity 类名没有 `.isolated` 后缀**，写错会静默失败

---

## 8. 方法学陷阱（踩过的，务必避免）

1. **`adb install` 返回 `Success` ≠ 装上了** —— 必须回读 `base.apk` 的 SHA-256 + `lastUpdateTime`。卡 2 就栽在这。
2. **游戏必须在独占前台窗口** —— 后台时系统节流，fps 掉到 4-5、`submit_cpu` 涨到 230ms，全是假数据。
3. **`engine.log` 会累积并在 64MB 轮转** —— 采数据要读 `engine.log` + `engine.log.1` 两个文件，按 session 标记切分。
4. **`gfx-*` 标记会跨 arm 泄漏** —— 每个 arm 前必须显式清除。
5. **标记目录可能不一致** —— 启动期标记目录与运行期 `probe.base` 实测不同（`/sdcard/FFRS/` 下有 `gfx-*.wrongdir` 旁证）。用标记文件控开关前先验证引擎真读到了。

---

## 9. 下一条可执行命令

**推荐第一步（验证接力点）**：
```bash
cd /Users/yuyan9923/GitHub/snk-the1st-portable/.local/unified-v2
git status --short && git log --oneline -1
adb devices -l && adb -t 176 shell getprop ro.product.model
```

**第二步（修复卡 t_e53202ae 的缺陷 B，让 HEAD 行为与被测一致）**：
```bash
cd /Users/yuyan9923/GitHub/snk-the1st-portable/.local/unified-v2
# 确认当前 HEAD 缺 wtrack marker 化
git show HEAD:src/graphics/nvn_vulkan/engine/xbg_game.cpp | grep -c "host hooks bound"   # 期望 0
# 把工作区未提交的 xbg_game.cpp/.h 的 wtrack marker 化改动单独提出来提交
git add -p src/graphics/nvn_vulkan/engine/xbg_game.cpp src/graphics/nvn_vulkan/engine/xbg_game.h
git commit -m "fix(graphics): wtrack 写跟踪改为 marker 决定，默认关闭"
# 验证
git show HEAD:src/graphics/nvn_vulkan/engine/xbg_game.cpp | grep -c "host hooks bound"   # 期望 >0
```

**第三步（统一包名重建 + 装机回读）**：
```bash
cd /Users/yuyan9923/GitHub/snk-the1st-portable/.local/unified-v2
# 改包名为 org.snk.the1st.isolated, versionName 0.2-isolated, vc 11
# 重建后:
shasum -a 256 .local/android-apk/<new>.apk
adb -t 176 install --no-incremental -r .local/android-apk/<new>.apk
# ⚠️ 关键:回读装机字节,不要信 install 返回值
APK=$(adb -t 176 shell pm path org.snk.the1st.isolated | sed 's/package://')
adb -t 176 shell sha256sum $APK
adb -t 176 shell dumpsys package org.snk.the1st.isolated | grep lastUpdateTime
```

**第四步（新包上复测）**：
```bash
adb -t 176 shell am force-stop org.snk.the1st.isolated
adb -t 176 shell monkey -p org.snk.the1st.isolated -c android.intent.category.LAUNCHER 1
# 等游戏进城镇室内,确认前台,再读 PERF
adb -t 176 shell "grep 'NVN PERF v=1' /sdcard/Android/data/org.snk.the1st.isolated/files/engine.log | tail -5"
# 期望: wtrack enabled=0, fps ≥22
```

---

## 10. Areith 侧已确认事项

- ✅ **无本项目的写入进程**：`snk_flow.sh` / `snk_watch.sh` / `adb_forward.py` 全部已停；`src/` 无进程占用；5 分钟内无文件写入
- ✅ **无自动派工**：`hermes kanban daemon` 未运行；无 pidfile；看板无自动重试
- ✅ **卡 `t_e53202ae` 保持 blocked**（不重试、不派发）
- ✅ **未 push 任何 remote**
- ✅ **未改任何 `src/` 代码**（本轮只新增 4 份 docs）
- ✅ **存档完好**：两个文件字节数与 mtime 全程未变
- ✅ **设备游戏进程已退出**（只剩 savepilot）
- ✅ 其他项目（工作台 / 红果 / FFRS 等）未受影响

---

**接力点已保存，Claude Code 可以接管。**
