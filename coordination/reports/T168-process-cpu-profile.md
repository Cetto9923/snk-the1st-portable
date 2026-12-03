# T168：荣耀主街全进程用户态 CPU 采样

基于 `d4aa272` 的既有荣耀候选隔离 APK `org.snk.the1st.t118memo`，`0.12-t157-honor` / 64，SHA-256 `40bace689ebe6e686d2415f7e7337297f843e1c70d564feec305cdc47da9f56c`；游戏 1.07、荣耀 ROD2-W69、底座、3 ms、T137 种子和相同主街档。第三次场景匹配 0.997，约 21 秒往返；采样和视口/呈现查询均带额外开销，本轮不是帧率验收。温控 0→0。`simpleperf record -e task-clock:u -f 500 -p <pid> -g --duration 30 --app org.snk.the1st.t118memo` 成功记录 26697 个样本、丢失 0，选择运行中的全部线程；记录的是运行在 CPU 的用户态时间，不包含阻塞、内核态、GPU 或完整帧时间。

设备测得 uptime/monotonic 偏移 3498.833561935 秒，输入窗 uptime 47552.95–47574.03 秒，筛得 18437 个样本。按线程名汇总：`dm-gfx` 9176（49.77%）、`ffrs-guest` 5833（31.64%）、`ParallelUpdate` 3004（16.29%）；多个 guest 和 ParallelUpdate TID 分别合计，不能当作单个线程的 CPU 利用率。最高单个 guest TID 26813 为 3923（21.28%），最高 ParallelUpdate TID 26837 为 1370（7.43%）。图形线程自身 `memcpy` 2830/9176，和 T143 同场景量级一致；采样比例不能直接换算 FPS。

在 `ffrs-guest` 的 5833 个样本中，叶函数包含 pthread mutex、AArch64 CAS 或 futex 的样本 1110；向上寻找最近非锁函数，337 个归到 `record_open_owned`，97 个到 `snk_recursive_mutex_lock`，77 个到 `bind_handles`。该分类依赖可展开调用栈；叶部 mutex unlock/CAS 也可能只是非竞争的正常调用，不证明阻塞或等待时间。`record_open_owned` 在全进程样本中的这类锁叶仅占 1.83%，不能用它宣称足以实现 60 FPS。源码在每条命令记录时使用全局互斥锁，保护 buffer 查找、分配及命令写入；下一步应测真实竞争和可安全合并的同线程记录，保留 buffer 生命周期、并发记录、内存回调和失败语义，不能直接删除锁。

`ParallelUpdate` 叶样本中 `snk_audio_mixer_update` 410、`opus_fft_impl` 107 等，线程名称不等于其唯一职责；不得通过跳过混音或降低声音质量换取帧率。样本中部分 guest NSO 地址未符号化，且本轮没有调度时间线或 CPU/GPU 同步关键路径，暂不能判断某个线程是否限制整帧。

原始 `.local/t168/profile.data` SHA-256 `02e235e207fe3f9d50523066d30cbf06f944862d0fe7087b3d299050d0f64cba`，`simpleperf report-sample --show-callchain` 展开文件 SHA-256 `e5344f990f9da1b0fd289d65e7d9c527a0f4670e0374b96871a4915d0e419d8c`；复算 `python3 scripts/analysis/t168_process_samples.py` 与 `python3 scripts/analysis/t168_guest_locks.py`。采样结束后恢复隔离存档、日志、清单、缓存、原种子 SHA-256 `571eded1e7a43a9dd79363151148912580a8520572c94436523587ae876a42fa` 及原隔离 APK `98ed56fb5187d6116e73c50100efc5b1b3c1255c010574eefa6a82c438b946e0`。RG477M 正式游戏 PID 7917 未打断；稳定 60 FPS、双机长时音画和闪烁验收仍未完成。
