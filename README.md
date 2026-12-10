# mini-perf-lab3

字符串与切分，六十余个慢实现 + ctypes 绑定 + 基线；
另有一个字符置换（日志入库/导出往返）的 SIMD 快路径实验（perf lab 4）。

## 快速开始

```
make test          # lab3 演示 + p3_subst 断言测试（默认分派，并强制 scalar/avx2 各跑一遍）
make bench         # lab3 原有小基准（strlen/split/rev/rle/hash）+ 字符置换 SLO 基准
make bench-subst   # 只跑字符置换 SLO 基准：1.2M / 12M 日志串，自动判定并写 artifacts/subst_bench.json
```

## 字符置换快路径（`subst`）

业务场景：日志串读入后做一次字母置换再入库，报告导出时再换一次；
映射自逆（换两次还原），只有 `A-Z/a-z` 参与，非字母原样，大小写映射各自独立。

题面验收口径与本机（AMD Ryzen 7 9700X / WSL2，gcc 13，AVX-512；
数字取自 `artifacts/subst_bench.log` 的干净构建运行，基准多次运行有正常抖动）实测：

| 口径 | 要求 | 实测（`make bench-subst`） |
|---|---|---|
| 120 万字符换一次 | ≤ 50 µs | **21–29 µs**（最优单次；median 22–29）：保存日志中重复块 min 28.6 / med 29.3，多样真实日志 min 21.1 / med 21.7；最快一轮重复块 20.8 |
| 1200 万字符换一次 | ≤ 500 ms | **0.21 ms**（就地 min，med 0.22）；bytes→bytes 0.46 ms |
| 比现状快 ≥ 20× | ≥ 20× | 多样真实日志上对仓库旧 `p3_rot13`（朴素分支+`%26`+`strlen`，2778 µs）**≈132×**（21.1 µs）；对纯 Python 逐字符基线（~30 ms）**≈1000×+** |
| 正确性 | 字母映射/非字母保留/两次还原 | `tests/test_subst.c` 全部断言通过（默认/scalar/avx2 三种分派）；ASan+UBSan 干净；Python 基准内置独立参考比对 |

强制 AVX2 分派（`P3_SUBST_FORCE=avx2 make bench-subst`）时 1.2M 约 **38 µs**
（min 37.6），仍满足 50 µs、对多样日志旧内核约 75×；无 AVX2 的机器自动落到
标量表查内核（约 0.25–0.4 ms@1.2M，正确但不满足该 SLO——50 µs 量级本身要求 SIMD）。

### 设计

- `include/subst.h` / `src/subst.c`：
  - `p3_subst_letters(in, out, n, upper[26], lower[26])`：字母置换主入口，
    运行时分派 **AVX-512（64B/轮，掩码融合）→ AVX2（32B/轮，nibble 双 pshufb
    查 26 项表）→ 标量**；尾部标量处理，`in==out` 就地安全。
  - `p3_subst_apply(in, out, n, table[256])`：通用 256 字节表；识别出
    “仅字母改变”的表后复用字母 SIMD 路径；任意表在 AVX-512 VBMI 上走
    4×64 分块 `VPERMB` 内核，否则标量。
  - 全部内核**零堆分配**，贴合“跟踪峰值占用为零”的管线要求。
  - 字节级处理：ASCII 字母映射对 UTF-8 日志同样安全（多字节序列续字节 ≥ 0x80，
    不会命中字母表，且逐字节原样保留）。
  - `P3_SUBST_FORCE=scalar|avx2|avx512` 可强制级别，便于对照与测试。
- `python/subst.py`：ctypes 绑定，加载同一个 `build/plain/libperf3.so`。
  - `subst.transform_inplace(bytearray)`：推荐热路径，就地改写、无大块拷贝，
    配合可复用缓冲；同一映射连调两次即还原。
  - `subst.rot13(bytes) -> bytes` / `subst.substitute(data, upper, lower)` /
    `subst.apply_table(data, table)`：返回新 bytes，结果直接写入新建 bytes 的
    内部缓冲（`PyBytes_FromStringAndSize(NULL, n)`），无中间拷贝。
  - `subst.make_alphabet(upper26, lower26)`：配置任意大小写置换映射。
- `tests/test_subst.c`：穷举 0–255、SIMD 宽度边界长度、随机自定义映射、
  任意 256 表（随机洗牌）、自逆映射往返、1.2M 日志双次还原、就地/非就地一致。
- `bench/bench_subst.py`：确定性日志数据（重复块 + 逐行不同的多样日志）、
  纯 Python 基线、旧 `p3_rot13` 基线、新内核各路径，min/median/p90 与
  SLO 判定，失败时退出码非零；结果写 `artifacts/subst_bench.json`，
  最近一次完整输出在 `artifacts/subst_bench.log`。

### Python 用法示例

```python
import sys
sys.path.insert(0, "python")
import subst

raw = open("app.log", "rb").read()      # 服务端读日志
stored = subst.rot13(raw)               # 换一次入库（ROT13 自逆）
exported = subst.rot13(stored)          # 报告导出再换一次
assert exported == raw

buf = bytearray(raw)                    # 复用缓冲的零分配热路径
subst.transform_inplace(buf)            # 就地置换
subst.transform_inplace(buf)            # 再换一次还原
assert bytes(buf) == raw
```

## lab3 原有内容

`src/perf3.c` 提供 strlen/strcpy/strrev/split/join/trim/大小写/匹配/
切分/频率/转义编码/判定等六十余个字符串函数（多数刻意保留慢写法以作教学对照），
`python/perf3.py` 是其中少量函数的 ctypes 绑定，`tests/test_perf3.c` 是演示输出。
