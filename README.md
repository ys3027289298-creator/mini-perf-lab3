# mini-perf-lab3

字符串与切分，二十个慢实现 + ctypes 绑定 + 基线。

```
make test
make bench
```

## 左补零 `p3_pad_left`（补到十位、前导零）

实现：`src/perf3.c`，ctypes 绑定：`python/perf3.py::pad_left`。

五项硬约束（width=10、fill='0'，详见 `bench/bench_pad_accept.py`）：

1. 补完之后总长等于目标长度；
2. 补的位置上全是零，原数字整体保留在填充位之后；
3. 补完之后解析回来的数字等于原来那个（回归“三位补完解析小十倍”）；
4. 原来够长（>= 目标长度）时原样返回；
5. 单次补零 <= 7 ns，一千万次 <= 75 ms（纯 C `-O2` min 口径）。

```
make test                 # 功能 + 边界 + 金丝雀 + 3 万随机差分
make bench-pad            # 纯 C 微基准（PADBENCH 行）
make bench-accept-pad     # Python 验收记分卡，结果落 artifacts/acceptance_pad_left.json
make MODE=asan test       # ASan/UBSan 下跑内存与 UB 正确性（性能预算只对 plain 成立）
```

内核用 `memmove`（区间重叠，整体含 NUL 右移）+ `memset` 一次填零，
替代原来的逐字节双循环；前导零不改变 `strtol` 解析值。
