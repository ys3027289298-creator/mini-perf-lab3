# mini-perf-lab3

字符串与切分，六十余个慢实现 + ctypes 绑定 + 基线。

```bash
make test            # 原有 C 冒烟 + HTML 转义 C 测试 / 分配拦截 / Python 验收
make bench           # 原有小串基线（bench/bench.py）+ HTML 转义专项验收
make bench-escape    # 只跑 HTML 转义验收（退出码非 0 即有标准未达标）
make bench-escape-c  # 纯 C 内核：新 SSE2 实现 vs 旧朴素实现 A/B
```

## HTML 转义：渲染链路最后一步的极限收紧

服务端渲染路径上，转义排在最后：一条 2400 字符的渲染串现状约 16 µs；
采样看到封送/临时拷贝开销约为转义产出本身的两倍；四个特殊字符各出现
一次的密样例（12 字符）转后 27 字符，膨胀 2.25×（题面记为 2.3×）。
转义结果进数据库渲染表、前端按接口看每条转完多长、转好的串进对象存储，
且必须能一路对回去。

四个特殊字符与实体（与仓库既有 `p3_unescape_html` 严格互逆）：

| 字符 | 实体 | 实体长度 | 相对原字符净增 |
| --- | --- | --- | --- |
| `&` | `&amp;` | 5 | +4 |
| `<` | `&lt;` | 4 | +3 |
| `>` | `&gt;` | 4 | +3 |
| `"` | `&quot;` | 6 | +5 |

### 题面标准逐条核对（本机 AMD Ryzen 7 9700X / WSL2 Ubuntu 24.04 / gcc 13.3 / Python 3.12.3，min-of-N；数值取自 `artifacts/escape_bench.log` 与 `artifacts/escape_bench.json` 的多次干净运行）

| 标准 | 验证位置 | 实测 |
| --- | --- | --- |
| 整串只过两次封送 | `tests/test_escape_py.py::test_exactly_two_marshals`（AST 数 `_escape_html_ctypes` 内 encode/decode 各 1 次 + 运行时计数）；产品扩展路径为「UTF-8 指针进、结果 str 出」各一次 | ctypes 路径每次特殊串调用恰好 1 encode + 1 decode、1 次 FFI；无特殊字符时只 encode、原样返回，不做输出封送 |
| 2400 字符转一次 ≤ 1 µs | `bench/bench_escape_accept.py` 第 1 节，`perf3.escape_html(FIX2400)` 采样 20000 次 | **min 0.38–0.43 µs，median 0.40–0.73 µs**（闸口 min 与 median 都 ≤ 1 µs，稳定 PASS） |
| 100 万字符 ≤ 400 µs | 同脚本第 3 节，`FIX1M`（2400 夹具重复到 1,000,000 字符） | **min ≈ 107 µs，median ≈ 111–211 µs**（闸口 min ≤ 400，约 3.7× 余量；逐档表 100k ≈ 11 µs、1M ≈ 106–109 µs，线性） |
| 比现在快到 20 倍 | 第 1/2/3 节：对题面 16 µs 锚点 + 同机纯 Python 逐字符现状实现，**同统计量**（min/min 与 med/med）对照 | 对 16 µs 锚点：min 口径 **≈ 41×**、median 口径 ≈ 36–39×；对 Python 现状基线（2400 档 min ≈ 68.6 / med ≈ 69.8 µs）：**min/min ≈ 170–180×，med/med ≈ 155–168×**；1M 档 ≈ 220–290× |
| 四个特殊字符各自转成对应实体 | `tests/test_escape.c` 固定用例 + 长度 0..4 六字母表 1555 条全穷举；`tests/test_escape_py.py` 9331 条穷举 + 3000 条 fuzz；bench 第 0 节 | 全部与独立参考实现逐字节一致；密样例 `ab&cd<ef>g"h → ab&amp;cd&lt;ef&gt;g&quot;h` |
| 没有特殊字符时原样返回 | `test_escape_py.py::test_identity_when_no_special`；C 侧 `p3_escape_html_has_n`/等长判定 | 扩展路径 `escape_html(s) is s`、`escape_html_bytes(b) is b`（同一对象，零分配）；ctypes 路径返回原 str；2400/1M 纯文本身份路径 min 0.20 / 39 µs |
| 额外开销不超过输出的两成 | `tests/test_escape_alloc.c`（链接期拦截 malloc/calloc/realloc/free，包住内核序列）+ `test_escape_py.py::test_memory_overhead_bound`（tracemalloc） | 内核窗口 **allocs=0、total=0，overhead=0.00%**（2400 与 1M 各档）；tracemalloc 输出之外额外 33 字节，占输出 0.003%–1.36%，均 ≤ 20% |
| 转出来的结果一直能对回去 | C：`test_escape.c` 3000 条 fuzz + 全穷举走 `p3_unescape_html` 往返；Python：`test_roundtrip` 走 `perf3.unescape_html` 与标准库 `html.unescape` | 含中文/emoji 的 UTF-8 串往返逐字符还原；ASan+UBSan 下 C 测试干净 |

### 实现与分层

- **C 内核 `src/escape_html.c`**（声明在 `include/perf3.h`）：
  - `p3_escape_html_n(s, n, out, cap)`：长度显式、单遍扫描+发射。
    x86-64 基线 SSE2 一次 16 字节精确比较四个特殊字符（`cmpeq`，
    对 UTF-8 多字节字节 ≥0x80 不会误命中），干净块直接向量写输出，
    含特殊字符的块退化为块内 16 字节标量查表；尾部标量；
    非 x86/无 SSE2 时有纯 C11 标量回退，语义完全一致。
  - `p3_escape_html_len_n` / `p3_escape_html_has_n`：确切长度与存在性
    （SIMD popcount 计数，净增公式 `n + 3·total + c_& + 2·c_"`）。
  - `p3_escape_html`：既有 NUL 结尾 ABI，容量足够走快路径、不足走
    安全截断路径，旧调用方不变。
  - 内核**零堆分配**，热路径只有寄存器/栈与一张 256 项实体表。
  - 旧朴素实现保留为 `p3_escape_html_legacy`（在 `src/perf3.c`），
    仅供基准 A/B 与测试对照，不在产品路径上。
- **CPython 扩展 `python/_p3escape.c`**（`make` 构建到
  `build/plain/_p3escape<EXT_SUFFIX>`，需要 `Python.h`；本机已具备）：
  - `escape_html_str(s)`：经 `PyUnicode_AsUTF8AndSize` 取输入 UTF-8
    指针（ASCII 紧凑串即对象内部缓冲，零拷贝），最坏上界 `6n+1`
    临时缓冲单遍转义，`PyUnicode_DecodeUTF8` 一次构造结果 str；
    无特殊字符时 `INCREF` 原对象直接返回。
  - `escape_html_bytes(data)`：先算确切长度，结果直接写进
    `PyBytes_FromStringAndSize(NULL, need)` 的内部缓冲，除输出外
    无临时块；bytes 输入且无特殊字符时原样返回同一 bytes。
  - 之所以需要扩展：2400 字符 1 µs 预算下，ctypes 单次固定封送
    开销约 0.3–0.6 µs，再加输出解码，回退路径实测 min ≈ 1.5 µs；
    扩展路径把封送/解码压进 C API，实测 min ≈ 0.38 µs。
- **ctypes 绑定 `python/perf3.py`**：`escape_html()` 优先加载扩展，
  加载失败自动回退 `_escape_html_ctypes()`（一次 `s.encode()`、
  一次 `p3_escape_html_n` FFI、一次 `string_at(...).decode()`，
  严格两次封送）；另提供 `escape_html_bytes()`、`unescape_html()`、
  `escape_html_length` 所需的 `p3_escape_html_len_n` 绑定。
- **验收与证据**：
  - `tests/test_escape.c`：固定向量、四实体、UTF-8、长度函数、
    精确容量/截断安全、1555 条全穷举、3000 条 fuzz + 往返。
  - `tests/test_escape_alloc.c`：分配拦截，逐档断言内核窗口零分配。
  - `tests/test_escape_py.py`：Python 侧穷举/fuzz/往返/同对象身份/
    扩展与 ctypes 对账/两次封送 AST+计数/tracemalloc 开销。
  - `tests/bench_escape_c.c`：纯 C 内核新旧对照（`make bench-escape-c`）。
  - `bench/bench_escape_accept.py`：上述性能/加速比/开销全部闸口，
    写 `artifacts/escape_bench.json` 与 `artifacts/escape_bench.log`。

### 服务端用法

```python
import sys
sys.path.insert(0, "python")
import perf3

# 渲染路径：str 进 str 出；无特殊字符时返回同一个对象
rendered = perf3.escape_html(template_text)

# 前端按接口看每条转完多长（字符数）；入库/对象存储用 UTF-8 字节长度
length_chars = len(rendered)
stored_bytes = perf3.escape_html_bytes(template_text)   # -> bytes，写渲染表/对象存储
length_bytes = len(stored_bytes)

# 从渲染表读回时还原（结果一直能对回去）
original = perf3.unescape_html(rendered)
assert original == template_text
```

命令行复现验收（验证脚本等价序列）：

```bash
make clean && make test          # 全部正确性/开销测试，退出码 0
make bench-escape                # 性能标准闸口 + 分配拦截，退出码 0，约 1 秒
./build/plain/bench_escape_c     # 纯 C 内核新旧 A/B
```

### 口径说明

- 性能一律预热后 min-of-N（绝对 SLO 看 min，小档同时卡 median），
  并打印 median/p90；机器上常有并行任务，墙钟只会被调度拉长，
  min 最接近无干扰的单次能力，与本仓库 glob/rev/b64/subst 各验收一致。
- 20× 加速比同时给 min/min 与 med/med 两个同统计量比值，
  不做「新实现 best 对旧实现 median」的混用；Python 基线是
  教科书式逐字符 if 链 + list join 的真实慢实现，题面 16 µs 锚点
  单独用 `16 / 新实现` 复核。
- “额外开销两成”按输出尺寸的比例口径验证：转义内核零堆分配，
  扩展 bytes 路径只分配返回输出本身；tracemalloc 实测输出之外的
  额外字节占比 ≤ 1.4%。

## lab3 原有内容

`src/perf3.c` 提供 strlen/strcpy/strrev/split/join/trim/大小写/匹配/
切分/频率/转义编码/判定等六十余个字符串函数（多数刻意保留慢写法以作
教学对照），`python/perf3.py` 是其中少量函数的 ctypes 绑定，
`tests/test_perf3.c` 是原有冒烟输出，`bench/bench.py` 是原有小串基线。
