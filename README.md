# mini-perf-lab3

字符串与切分，二十个慢实现 + ctypes 绑定 + 基线。

```
make test     # C 单元测试 + glob 穷举等价（C 与 Python 两侧）
make bench    # 基线 + 通配匹配性能基准
```

## 通配匹配 `p3_glob_match`

`*` 匹配任意长度（含空）、`?` 匹配单个字符。

- `p3_glob_match_rec`：递归回溯基准，语义参照，最坏指数级，仅用于测试对照。
- `p3_glob_match`：线性实现。模式按 `*` 切字面段，首段锚串首、末段锚串尾，
  其余段用 `memmem`（含 `?` 段做定长扫描）顺序定位，全程不回溯，
  星号个数不进复杂度。

### 性能判据与验证位置

| 判据 | 验证 |
| --- | --- |
| 整次匹配只过两次封送（一次 FFI：入参进、结果出） | `tests/test_glob.py::test_single_marshal` |
| 64 字符匹配一次 ≤ 5 µs | `bench/bench_glob.py` 第 1–3 节 |
| 星号五个时 ≤ 20 µs | `bench/bench_glob.py` 第 1、2、5 节 |
| 结果与逐个回溯完全一致 | `tests/test_glob.{c,py}` 穷举 + fuzz 对照 |
| 空模式只匹配空串 | 两套测试的 fixed cases |
| 模式长度 1..32 逐档达标 | `bench/bench_glob.py` 第 3 节 |
| 串长 0..10000 逐档满足前三条 | `bench/bench_glob.py` 第 4 节 |

实测（WSL2 / gcc 13 -O2，min-of-N）：64 字符任意星号数 ~0.25 µs，
万字符 5 星号 ~0.4 µs；同场递归回溯在 5 星号失配模式上 ~177 ms。
