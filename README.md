# mini-perf-lab3

字符串与切分，二十个慢实现 + ctypes 绑定 + 基线。

```
make test      # 原有 test_perf3 + 居中补字符 test_center（546 万断言：稠密扫描 + 20 万差分 + guard page）
make bench     # 原有五项基线
make bench-center        # C 裸基准：新内核 vs 仓库基线 p3_center，两种 18M 字符负载
make bench-center-accept # 10 项验收记分卡 -> artifacts/acceptance_center.json
make test MODE=asan      # ASan/UBSan 全量（已验证通过）
```

## 居中补字符（性能任务交付）

任务书：居中补空格到目标宽度，五条硬约束一条不落——补完总长 == 目标、
左右填充数之差 <= 1、原长超过目标原样返回（不截断）、目标为零返回空串、
一千八百万字符 <= 24 ms。

新增独立模块（不改动仓库原有慢实现与基线，旧 `p3_center` 保留为对照）：

- `include/p3_center.h` / `src/p3_center.c`
  - `p3_center_n(s, n, width, fill, out, cap, &len)`：状态码
    `P3_CTR_OK / ENOSPC`；长度显式、可含内嵌 NUL、输入 const；
    `out == NULL` 时探路只报精确长度。
  - `p3_center_length(n, width)`：精确输出长度 `max(n, width)`。
  - `p3_center_alloc(...)` / `p3_center_free`：按 `k+1` 精确分配唯一
    一块输出缓冲，内核热路径零堆分配。
  - 约定：奇数个填充时**左边多一个**（`left = (total+1)/2`），左边
    绝不比右边少；`n >= width` 走 memmove 原样路径，填充路径按
    “先搬中段、再填两端”顺序写，`out == s` 原地扩张也安全。
  - 内核就是 memset/memmove/memcpy 三段式，无逐字节循环；构建对
    `p3_center.o` 使用 `-O3 -march=native`。
- `python/perf3.py`：新增 `center(data, width, fill=b" ") -> bytes`
  （精确分配路径，可含内嵌 NUL）、`center_into`（复用 bytearray）、
  `center_legacy`（基线对照；注意基线是“右多”约定）。
- `tests/test_center.c`：五条规则逐条 + 稠密尺寸扫描（n≤70 × w≤80）+
  20 万随机差分 + 原地两路径 + 探路/ENOSPC + alloc 精确尺寸 +
  输入不变 + 双侧 guard page，共 546 万断言。
- `tests/bench_center.c`：C 微基准，输出 `CTRBENCH` / `CTRBENCH_GATE`。
  口径说明：18,000,000 若按“调用次数”理解，24 ms 约 1.3 ns/次，低于
  一次调用 + 40 字节搬运的物理下限，故按“输出字符总量”理解，两种
  负载：单次超宽（n=7 → width=18M）与批量小串（45 万次 × width=40）。
- `bench/bench_center_accept.py`：10 项验收记分卡，写
  `artifacts/acceptance_center.json`。

本机典型结果（min 口径）：18M 字符单次超宽 ~0.8 ms、批量 ~1.9 ms
（预算 24 ms；仓库基线批量 ~6.1 ms），Python ctypes 端到端单次
超宽 ~5 ms。
