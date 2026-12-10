# mini-perf-lab3

字符串与切分，二十个慢实现 + ctypes 绑定 + 基线。

```
make test     # C 单元测试 + 去空白堆分配验证 + Python 侧验收
make bench    # 原有基线 + 去空白性能基准
```

## 去空白 `p3_trim`

空白定义与 C 语言环境下的 `isspace` 一致：空格与 `\t\n\v\f\r`。
结果与「只截取中间那段」逐字符相同，全空白串变成空串。

### 原实现的问题

- 定边界后**逐字符**把中间段往前挪，每挪一次还重新调用 `p3_strlen`
  （又是 O(n)），尾段整体前移一遍；
- 挪完再把 `[len, n)` 整段**清零**，等于白写一遍尾部的内存；
- 无堆分配，但属于纯搬移 + 清零的冗余写带宽，且 `p3_strlen` 是标量循环。

### 现在的做法

| 层 | 做法 |
|----|------|
| C 核心 | `p3_trim_span_n` 只扫两端边界（前缀走 `strspn` 的 SIMD 扫描，后缀逐字节回扫），不写、不分配；`p3_trim` 用一次 `memmove` 搬中间段，只补一个 `'\0'`，不再清零尾部；`p3_trim_len` 只回长度 |
| 绑定层 | `python/perf3_native.c` 编译成 CPython 扩展时，`trim`/`trim_len` 是单次 `METH_O` 调用：C 直接在 str 的 UTF-8 缓冲上定边界并构造结果，整串只做一次内容复制（结果本身），不经过 encod/decode 或 bytes |
| 兜底 | 没有 Python 开发头文件时，`perf3.py` 的 ctypes 路径用 `PyUnicode_AsUTF8` 取得同一份缓冲指针，只把指针交给 C、只把中间段构造回 str；含孤立代理项等无法编码的串退回纯 Python 切片 |

### 验收（逐条对应需求）

| # | 需求 | 如何验证 | 实测 |
|---|------|----------|------|
| 1 | 整串只过两次封送 | `tests/test_trim_py.py::test_exactly_two_marshals`（AST 检查两条实现：无 encode/decode、无 bytes 往返，原生一次调用 / ctypes 指针进 + 结果出） | PASS |
| 2 | 去空白不超过 1 µs | `bench/bench_trim.py` 1000 字符档 | 0.11–0.13 µs |
| 3 | 一百万字符不超过 1 ms | 同上 1M 档 | 40–45 µs |
| 4 | 结果与只截取中间那段完全一致 | `test_trim_py.py` 固定用例 + 3000 条随机串逐字符对照；C 侧 `test_perf3.c` | PASS |
| 5 | 全空白串变成空串 | `test_trim_py.py::test_all_whitespace`、`test_trim_alloc.c` 全空白档 | PASS |
| 6 | 去完之后原位置之外的内容不参与结果 | 结果只按 `[start, end)` 构造；等价性测试同时断言结果不含首尾空白 | PASS |
| 7 | 堆占用不超过串长一成 | `tests/test_trim_alloc.c` 链接期拦截 malloc/calloc/realloc：去空白窗口内 0 次分配、0 字节 | 0 |
| 8 | 1000 到 1M 逐档放大都达标 | `bench/bench_trim.py` 11 个档位（1000/2000/5000/…/1M），预算 1 ns/字符 | 全部 PASS |

`bench/bench_trim.py` 打印 min / p10 / median 三个数：WSL2 上单次墙钟会被
调度抢占拉长，判定用中位值，最小值与 p10 用来看有没有长尾分配。
1M 档还额外跑「两端有空白 / 全空白 / 无空白」三种形态。

### 备注

- 1M 档的成本已经接近一次 `memcpy` 的带宽（40 µs ≈ 25 GB/s），
  剩余差异主要是结果串的构造本身，没有多余的整串往返。
- 原生扩展需要 `python3-config`（Ubuntu 上是 `python3-dev`）；
  `make` 检测不到就静默跳过，ctypes 兜底路径的指标同样全部达标。
- 基准里 C 算法只扫描边界，因此「去空白」本身（`p3_trim_len`）1M 档约 0.08 µs。
