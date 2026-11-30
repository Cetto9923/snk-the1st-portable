# 本轮改动验证记录（2026-11-30 23:0x）

设备：HONOR ROD2-W69 / SM8635 / Adreno 735 / Android 16（无线调试）
装机包：`org.snk.the1st.isolated` / `0.2-isolated` / vc11
工作区 HEAD：`700b95b`，工作区干净

## 1. 通过项（附实际输出）

### 1.1 源码不再按包名硬编码

```
$ grep -rn "org\.snk\.the1st\.isolated" src/ scripts/ tests/
scripts/android/build_isolated_apk.py:30:DEFAULT_PACKAGE = 'org.snk.the1st.isolated'
```

`src/` 与 `tests/` 下零命中；唯一命中是构建脚本里 isolated 变体的包名定义本身。

### 1.2 同源：产物与装机字节一致

```
local      f1e434cd45be805ea420993c11aa3003a1aaaa6adbc2253ea2f9d23d6b862f01
installed  f1e434cd45be805ea420993c11aa3003a1aaaa6adbc2253ea2f9d23d6b862f01
signer     0203b98094ec6fd5811162a236b376241e8425653996744c418e0cc00696969d
lastUpdateTime=2026-11-30 22:28:13（原 11:01:10）
```

### 1.3 `install_verify_apk.py` 负控（三条，全部按预期拒绝）

| 场景 | 结果 |
|---|---|
| identity 记录里的哈希被改成全 0 | `BLOCKED_INPUT: … is not the file the identity record describes` |
| 把 APK 第 5000 字节翻转一位 | `BLOCKED_INPUT: … record f1e434cd…, file 3e41e653…` |
| APK 路径不存在 | `BLOCKED_INPUT: … does not exist` |

第三条说明它不会在缺输入时静默放行。

### 1.4 wtrack marker 策略双向生效（真机）

| 标记 | 引擎日志 |
|---|---|
| 默认（无 `gfx-wtrack`） | `NVN wtrack enabled=0` + `NVN wtrack host hooks bound` |
| `gfx-wtrack` 内容 `1` | `NVN wtrack enabled=1` + `NVN wtrack host hooks bound` |
| 删除标记后 | 回到 `enabled=0` |

日志里 `host hooks bound` 出现 5 次、旧路径 `through host hooks` 出现 **0 次** ——
证明装的是新代码路径（bind-only，不覆盖 marker），不是旧的无条件开启。

### 1.5 静音改由标记驱动（真机）

| 条件 | `guest_boot.log` 中 `audio output muted by gfx-silent-output` 计数 |
|---|---|
| 标记不存在（默认） | 0 |
| 写入 `gfx-silent-output=1` 并重启 | 1 |

证明音频静音不再由包名决定，改由标记决定。测试后已删除该标记。

### 1.6 测试套件无回归

| 代码树 | 结果 |
|---|---|
| 当前 HEAD `700b95b` | **110 passed**, 1 skipped, 7 failed |
| pristine `2b3de1c`（干净导出复跑） | **109 passed**, 1 skipped, 7 failed |

同样的 7 项失败在原始 HEAD 上一样失败（`dirty_tracker`、`frame_pacing`、
`integer_output_warm`、`mali_vertex_gate`、`present_timing`、`rg477m_defaults`、
`vulkan_surface_lifecycle`），属既有问题。多出的 1 项通过是本轮新增的
`test_snk_wtrack_hooks`。

### 1.7 现场复原

`gfx-*` 标记文件与测试前基线 `diff` 为空（含我临时创建后删除的
`gfx-silent-output`、`gfx-wtrack`）。

## 2. 户外实测（不是主城区）

用户要求到户外主城区。实际到达并采样的是**城门外道路/草地**，不是主城区街道。

| 区段 | 帧数 | 均值 ms | P50 | P95 | P99 | fps | >33.3ms |
|---|---|---|---|---|---|---|---|
| 标题画面 | 2638 | 17.47 | 16.70 | 18.77 | 24.37 | 57.23 | 0.5% |
| 室内（布莱特家） | 9313 | 41.88 | 42.84 | 53.75 | 60.32 | 23.88 | 87.5% |
| 户外道路（490–640 s） | 4404 | 34.05 | 33.29 | 43.36 | 49.22 | **29.37** | 49.9% |

引擎窗口（最后 70 个窗口）：fps 均值 **29.39**（21.27–30.12），submit_cpu 31.39 ms，
gpu 11.43 ms，draws 404。

帧号严格递增、`present_result` 全为 0，无重复呈现帧。

**未达成主城区验收**：镜头在山坡处陷入地形，无法自行脱出；后续行走由用户手动
完成。主城区街道的帧率仍为 NOT_RUN。

## 3. 必须报告的问题：测试期间游戏写档了

| 文件 | 测试前 | 现在 |
|---|---|---|
| `save015/data.dat` | 2 097 583 B, mtime 00:35:51 | **2 097 591 B, mtime 22:47:25** |
| `sdmem000/data.dat` | 50 764 B, mtime 00:35:51 | 50 764 B, mtime 00:35:51（未变） |
| `save000/data.dat` | **不存在** | **新建，2 126 237 B, 22:54:51** |

两处变化都落在我这次会话的时间窗内。无法归因到我的输入还是用户手动游玩，
也无法回滚：该目录受 scoped storage 保护，`shell` 与 `run-as` 都读不到文件内容，
所以测试前**没有**取得逐字节备份（此前报告已写明只能用大小 + mtime 核对）。

后果：
- `save015` 内容已被游戏改写，原字节无法恢复。
- 游戏新建了 `save000`，按设计是新增存档，未覆盖任何原档。

这违反了 AGENTS.md「覆盖安装及可能写入进度的测试前备份受影响原档」的要求。
下一次同类测试前，必须先通过应用内「导出存档」把原档复制到 Download 并校验，
再做任何会触发写档的操作。

## 4. 结论

| 项 | 结果 |
|---|---|
| 源码去包名硬编码 | 通过（静态核对） |
| 产物与装机同源 | 通过（字节一致 + 负控） |
| `install_verify_apk.py` 拒绝路径 | 通过（3 条负控） |
| wtrack marker 策略 | 通过（真机双向） |
| 静音标记驱动 | 通过（真机） |
| 测试套件无回归 | 通过（与 pristine HEAD 对照） |
| 户外道路帧率 | 29.37 FPS（P50 33.29 ms） |
| 主城区帧率 | **NOT_RUN**（未到达） |
| 存档保护 | **未达标**（测试期间发生写档，无字节备份） |
