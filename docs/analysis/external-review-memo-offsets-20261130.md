# 外援复核 · 描述符 memo 命中路径的动态偏移改动（2026-11-30）

- 技能：`external-review`，路线 `cursor`（claude-sonnet-5-5-low），只读
- 事实包 sha256：`3ebe4850f455409805e3ee42e15ab8156acc916a8763d93ba234e99dd3a441e5`
- 回执：`.local/external-review-20261130/run1/receipts.jsonl`（status ok，26.57s）
- 结论采纳情况：意见指出事实包中「`same==false` 提前返回」有误（实际落到重建
  路径，且重建前 clear），我已核实并采纳；其最小加固建议（失败分支显式
  `offsets.clear()`）已实施，提交 `c08226f`。
- 未采纳/未执行：A/B 性能对比与逐帧偏移 dump（需要真机，RG477M 未连接）。


## 背景
项目：Switch 游戏《空之轨迹 the 1st》原生移植到 Android，NVN→Vulkan 兼容层是
`src/graphics/nvn_vulkan/engine/xbg_game.cpp`（单文件，约 9600 行）。当前在优化
CPU 提交路径（实测 submit_cpu 41–47 ms/帧，GPU 仅 7.9 ms）。

## 改动前（HEAD 2b3de1c 及更早）
`descriptors()` 的 memo 命中分支里：

```cpp
static std::vector<uint32_t> offsets;offsets.clear();bool same=true;size_t fi=0;
// ... 逐项把偏移 push_back 到 offsets，遇到不一致就 same=false;break;
if(same){
    out.entry=m.entry;out.set=m.set;out.pipeline_layout=m.pipeline_layout;
    out.dynamic_offsets=offsets;++desc_memo_hits;...return;}
```

`offsets` 是函数级 static，命中路径最后整份赋给 `out.dynamic_offsets`。

## 改动后（本轮提交 e82f3b0）
```cpp
auto &offsets=out.dynamic_offsets;offsets.clear();offsets.reserve(m.dyn.size());
bool same=true;size_t fi=0;
// ... 逐项 push_back，逻辑同上
if(same){
    out.entry=m.entry;out.set=m.set;out.pipeline_layout=m.pipeline_layout;
    ++desc_memo_hits;...return;}
```

即：直接写 `out.dynamic_offsets`，命中时不再额外赋值。

## 支撑事实
1. `Descriptors` 结构（同文件 4933 行附近）含
   `std::vector<uint32_t> dynamic_offsets;`。
2. `acquire_descriptors()`（5177 行附近）每次取用时执行
   `d->dynamic_offsets.clear();` 等一串清空。
3. 重建路径 `descriptors_build()`（5650 行附近）开头也有
   `out.push_desc=false;out.push_data.clear();out.dynamic_offsets.clear();`。
4. 命中失败后（`same==false`）会 `++desc_memo_why[3];` 并落到重建路径。
5. 唯一的读取点：`vkCmdBindDescriptorSets(..., d.dynamic_offsets.size(), d.dynamic_offsets.data())`，
   另有 `bc.noff/bc.off` 绑定缓存比较。
6. 相关测试 `tests/graphics/test_snk_memo_retired_cleanup.py`、
   `test_snk_retired_memo_reuse.py`、`test_snk_descriptor_buffer_generation.py`
   在本轮改动后全部通过。

## 我的判断
原写法在命中时把 `offsets` 整份拷给 `out.dynamic_offsets`；若 `out` 来自
`acquire_descriptors()`（已 clear），结果等价。但 `out.dynamic_offsets` 也可能是
上一次重建留下的内容，原写法会覆盖、新写法在 `same==false` 提前返回时不会覆盖。
需要确认：`descriptors()` 是否存在调用方在 `same==false` 后继续使用
`out.dynamic_offsets` 的路径。

## 请审阅的问题
1. 改动是否改变了任何可观察行为？若有，具体在哪个分支。
2. 是否存在 `same==false` 之后 `out.dynamic_offsets` 被读取的路径。
3. 若要加固，最小改动是什么。

## 约束
- 只读审阅，不要求完整代码。可引用上面的行号，但材料里没有全文。
- 结论不足处请明确标注。
