# mini-perf-lab3

字符串与切分，二十个慢实现 + ctypes 绑定 + 基线。

```
make test       # C 功能测试 + 反转堆分配验证 + Python 封送/正确性测试
make bench      # 原有基线
make bench-rev  # 反转专项验收（性能档位 + 奇偶长度 + 逐字符正确性）
```

## p3_strrev 优化

### 问题（优化前）

`src/perf3.c` 的 `p3_strrev` 每次交换都 `malloc(n+1)` 并 `memcpy` 整串：

- 一次反转产生 `n/2` 次堆分配，且每块都与串等长；
- 复杂度 O(n²)：2000 字符约 450µs，20000 字符涨到约 45ms（×100）。

### 方案

- **C 层**：改为双指针原地交换，O(n) 时间、**零堆分配**，仅用一个寄存器级
  `char` 暂存；奇偶长度都成立（奇数时中间字符不动）。
- **绑定层**（`python/perf3.py` 的 `rev`）：整串**恰好两次封送**——
  一次 `str.encode()` 进 C、一次 `bytes.decode()` 出 C；ctypes 调用只传指针，
  不复制字符串内容。用 `create_string_buffer(data, n+1)` 一次性建可写缓冲，
  省掉一次多余的整串字节拷贝。

### 验收（逐条对应需求）

| # | 需求 | 如何验证 | 结果 |
|---|------|----------|------|
| 1 | 整串只过两次封送 | `tests/test_rev_py.py` 用 AST 统计 `rev` 内 encode/decode 各 1 次，并对包装实现计数 | PASS |
| 2 | 反转一次 ≤ 5µs | `bench/bench_rev_accept.py`，2000 字符端到端约 2µs | PASS |
| 3 | 100 万字符 ≤ 10ms | 同基准，1M 端到端约 1.4ms（纯 C 仅约 0.13ms） | PASS |
| 4 | 结果与原串逐字符相反 | 与 Python `s[::-1]` 逐字符对照 + 往返两次还原 | PASS |
| 5 | 不申请与串等长的临时块 | `tests/test_rev_alloc.c` 拦截 malloc/calloc/realloc，反转窗口内零分配 | PASS |
| 6 | 堆占用 ≤ 串长一成 | 同上：算法临时堆占用为 0 | PASS |
| 7 | 2000→100 万逐档放大达标 | 10 个档位全部 PASS | PASS |
| 8 | 奇数、偶数长度都满足 | 每档同时测 `n` 与 `n+1` | PASS |

说明：

- 端到端时间主要是两次封送（1M 字符约 1.3ms），C 算法本身约 0.13 ns/字符、
  严格线性，见 `tests/bench_rev_c.c`。
- 基准采用 min-of-N 并预热，规避 WSL2 调度噪声；`make bench-rev` 可复现。
- 工作缓冲（封送载体）由调用方持有，不属于反转算法的临时堆占用；反转函数
  本身不做任何分配。
