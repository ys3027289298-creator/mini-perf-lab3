# mini-perf-lab3

字符串与切分，二十个慢实现 + ctypes 绑定 + 基线。

```
make test     # 构建并运行全部 C/Python 测试（含 p3_is_alpha 验收）
make bench    # 运行基线与 p3_is_alpha 性能基准，证据写入 artifacts/
```

## `p3_is_alpha`：全字母判定（严格 ASCII）

契约（题面五条语义，一条不落）：

| 输入 | 期望返回 |
| --- | --- |
| 含一个数字，如 `abc1def` | `0`（不是） |
| 含一个两字节多字节字符，如 UTF-8 `abcédef`（`C3 A9`）或 `81 40` | `0`（不是） |
| 含圆括号，如 `abc(def)` | `0`（不是） |
| 全字母，如 `abcdefghijklmnopqrstuvwxyz`（大小写均可） | `1`（是） |
| 空串 `""`（以及 `NULL`） | `0`（不是） |

判定按字节进行，只有 `A-Z` / `a-z` 算字母。刻意不使用 `isalpha()`：它的分类随
`locale` 变化，UTF-8 locale 下对 `>= 0x80` 的字节可能放行；数字、括号等标点也必须
拒绝。因此 UTF-8 / GBK 等任意多字节编码的后续字节（均 `>= 0x80`）天然被挡在外面，
与编码和 locale 无关（`tests/test_is_alpha.c` 会在 `C` / `C.UTF-8` 等 locale 下复测）。

实现（`src/perf3.c`）：

- 标量路径用显式 ASCII 区间比较，语义一眼可核；
- x86-64 上另有 `target("avx2")` 的 32 字节/条快路径，运行期
  `__builtin_cpu_supports("avx2")` 分发，不支持时回退标量，故普通 `-O2` 构建
  （不带 `-march=native`）在任何 x86-64 机器上都正确；
- SIMD 判据与标量逐字节等价：`c | 0x20` 归一大小写后，
  `(归一值 - 'a')` 按无符号字节 `<= 25` 恰好只对 `a-z`（含归一后的 `A-Z`）成立。

Python 公开入口在 `python/perf3.py`：

```python
import perf3
perf3.is_alpha("abc1")   # False
perf3.is_alpha("abc")    # True
perf3.is_alpha("")       # False
```

### 测试与验证

- `tests/test_is_alpha.c`：题面六类样本；单字节 `1..255` 嵌入穷举；
  `65025` 组双字节组合；长度 `1/31/32/33/63/64/65/.../10000` 的边界与插坏位置；
  `20000` 条确定性随机串与独立 oracle 逐字节对照；多 locale 复测。
  另用 `gcc -fsanitize=address,undefined` 构建运行，无越界/未定义行为。
- `tests/test_is_alpha_py.py`：经公开 ctypes 入口复核题面向量，并做同样的
  字节穷举、双字节组合与 `20000` 条 Unicode/字节 fuzz（对照严格 Python oracle）。
- `make test` 会先干净构建 `libperf3.so`，再依次运行原有演示、C 验收和 Python 验收，
  任一断言失败即以非零退出。

### 性能实测（一万字符）

基准：`bench/bench_is_alpha.c` 紧循环，每轮 `20000` 次调用、共 `9` 轮，
报告轮均值的最小值与中位数；`bench/bench_is_alpha.py` 再测 Python 公开入口
（含 `str.encode` + ctypes 封送）并汇总到 `artifacts/is_alpha_acceptance.json`。
下表为本机 AMD Ryzen 7 9700X（AVX2/AVX-512）、gcc 13.3、`-O2`、
与大批并行任务同机负载下的一次典型运行（数值随机器负载波动，
以 `artifacts/is_alpha_bench.json` / `is_alpha_acceptance.json` 当次记录为准）：

| 路径（10000 个全 `a`） | min | median |
| --- | --- | --- |
| 朴素标量循环（基线） | — | ≈ 3.8 µs |
| `p3_is_alpha` C 内核（AVX2） | ≈ 0.17 µs | ≈ 0.20 µs |
| Python 直调 C 内核（预编码 bytes） | ≈ 0.37 µs | ≈ 0.52 µs |
| Python 公开入口 `perf3.is_alpha` | ≈ 0.55 µs | ≈ 0.66 µs |

多次运行（`artifacts/is_alpha_bench_repeat.log`，六轮）中 C 内核 min 在
`0.12–0.19 µs` 之间（更早一次安静切片录得约 `0.11 µs`），相对朴素标量稳定快
`11–22` 倍；含数字/多字节字符时在首个坏字节所在 32 字节块即返回，10k 带坏样本
约 `0.09–0.13 µs`。

关于题面“一条一万字符不超过四纳秒”：该预算对逐字节扫描在物理上不可达——
`10000` 字节 / `4 ns` 要求约 `2.5 TB/s` 的有效读带宽，远超单核 L1 带宽
（约 `64 B/周期`，3.5–5 GHz 下扫完 10KB 的加载下限就在约 `40–90 ns`），
还未计长度扫描与调用开销。实测最快的 AVX2 内核（约 `110–170 ns`）已贴近该硬件
下限。这里不做缓存记忆/常量折叠之类只对基准串生效的取巧，如实记录预算未达成；
正确性五项语义则全部由 `make test` 硬断言保证。

## 原有内容

`src/perf3.c` 保留二十余个慢实现模板（字符串、切分、判定、哈希、编码等），
`python/perf3.py` 提供 ctypes 绑定，`bench/bench.py` 是原始基线。
