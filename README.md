# mini-perf-lab3

字符串与切分，六十余个慢实现 + ctypes 绑定 + 基线。本仓库在原始
perf-lab3 基础上完成了 **HTML 实体还原（unescape）专项**：前端上报串里
五个实体 `&amp; &lt; &gt; &quot; &#39;` 一次性还原为原字符，产品入口
`perf3.unescape_html` 走 CPython 扩展 + SSE2 C 内核，全部题面闸口达标。

```bash
make test             # 原有 C 冒烟 + 还原 C 测试 / 分配拦截 / Python 契约测试
make bench            # 原有小串基线（bench/bench.py）+ 还原专项验收
make bench-unescape   # 只跑还原验收（退出码非 0 即有标准未达标）
make bench-unescape-c # 纯 C 内核：新 SSE2 实现 vs 旧四实体朴素实现 A/B
```

## HTML 实体还原：把转义还原回去

这批串从前端上报来，还原完入库，导出报表也用它。题面给的现状画像：

- 同一条 2400 字符的串，现状（纯 Python 逐字符实现）约 **14 µs**；
- 跟踪到峰值内存约为输出的 **1.8 倍**（多轮 replace / 临时 list / 中间串）；
- 输入从 3600 字符加到 720000（200 倍），耗时涨到约 200 倍——线性，
  没有二次复杂度，但绝对吞吐不够；
- 硬标准：还原一次（2400 档）**≤ 1 µs**；100 万字符 **≤ 300 µs**；
  比现在**快 ≥ 15 倍**；**五个实体**各自还原成原字符；没有实体时
  **原样返回**；峰值内存 **≤ 输出的 1.2 倍**；还原结果始终能跟原始对上。

五个实体与原字符（另兼容同一字符的等价写法，见下）：

| 实体 | 原字符 | 实体字节数 | 压缩收益 |
| --- | --- | --- | --- |
| `&amp;` | `&` | 5 | 省 4 |
| `&lt;` | `<` | 4 | 省 3 |
| `&gt;` | `>` | 4 | 省 3 |
| `&quot;` | `"` | 6 | 省 5 |
| `&#39;` | `'` | 5 | 省 4（前端上报最常见的撇号写法） |

内核同时接受第五个字符的等价写法 `&apos;`、`&#x27;`/`&#X27;`，以及
五个字符的十进制/十六进制数字引用（`&#38; &#60; &#62; &#34;`、
`&#x26; &#x3c; &#x3e; &#x22;` 等）。任何无法识别的 `&...` 序列逐字节
原样保留（与仓库旧 `p3_unescape_html_legacy` 语义一致）；扫描单遍、
不递归，`&amp;lt;` 只还原一层得到 `&lt;`。

### 题面标准逐条核对（本机 AMD Ryzen 7 9700X / WSL2 Ubuntu 24.04 / gcc 13.3 / Python 3.12.3，min-of-N；数值取自 `artifacts/unescape_bench.json` / `unescape_bench.log`）

| 标准 | 验证位置 | 实测 |
| --- | --- | --- |
| 五个实体各自还原成原字符 | `tests/test_unescape.c` 固定向量 + 16 字母表长度 0..6 共 **1789 万条**全穷举 + 4000 条 fuzz；`tests/test_unescape_py.py` 五实体/别名/固定用例 + **137257 条** Python 穷举 + 3000 fuzz | 扩展、ctypes、独立参考三者逐串一致；含中文/emoji 的 UTF-8 透传正确；ASan+UBSan 下 C 测试干净 |
| 还原结果一直能跟原始对上 | C 侧 4000 条 fuzz 走五实体转义参考往返；Python `test_roundtrip`（含 2400/720000 确定性夹具、中文/emoji、`html.unescape` 对账） | 往返全部回到原串 |
| 2400 字符还原一次 ≤ 1 µs | `bench/bench_unescape_accept.py` 第 1 节，`perf3.unescape_html(FIX2400)` 采样 20000 次 | **min ≈ 0.26 µs，median ≈ 0.28 µs，p90 ≈ 0.43 µs**（min/median 双闸口稳定 PASS） |
| 对题面 14 µs 基线快 ≥ 15 倍 | 第 1 节按 `14/15 = 0.933 µs` 锚点闸 | 新实现 min 0.26 µs，对 14 µs 锚点 **≈ 53×**（median 口径 ≈ 49×） |
| 同机「现在」实现 ≥ 15 倍 | 第 2/3 节对照忠实的纯 Python 逐字符 if 链 + list join 现状实现，**同统计量** min/min 与 med/med | 2400 档旧实现 min ≈ 93 / med ≈ 100 µs → **min/min ≈ 356×，med/med ≈ 352×**；1M 档旧实现 ≈ 47 ms → **≈ 700×** |
| 100 万字符 ≤ 300 µs | 第 3 节 `FIX1M`（长度严格 1,000,000 的五实体上报串）采样 100 次 | **min ≈ 65–67 µs，median ≈ 69–73 µs**（闸口 300 µs，约 4.5× 余量） |
| 放大线性（3600 → 720000） | 第 4 节逐档 2400/3600/10k/100k/720k/1M，每档正确性核对 | 3600 档 min ≈ 0.35 µs、720k 档 ≈ 48 µs、1M 档 ≈ 66 µs，线性且每档与参考一致 |
| 没有实体时原样返回 | `test_unescape_py.py::test_identity_when_no_entity`；bench 第 1/3 节身份路径计时 | 扩展路径 `unescape_html(s) is s`、`unescape_html_bytes(b) is b`（同一对象、零分配）；纯文本 2400 身份路径 min ≈ 0.12 µs、1M ≈ 13 µs（仅一次 SIMD 找 `&` 扫描） |
| 峰值内存 ≤ 输出 1.2 倍 | bench 第 5 节 + `test_unescape_py.py::test_memory_ratio_bound`：tracemalloc 包住产品入口测峰值 Python 堆/输出字节；`tests/test_unescape_alloc.c` 链接期拦截 malloc 包住内核序列 | tracemalloc 比例：2400 档 **1.0174**（对象头 41 字节）、720k 档 **1.0001**、1M 档 **1.0000**，均 ≤ 1.2；C 内核窗口 **allocs=0、total=0** |
| 旧 C 内核对照（教学基线） | `tests/bench_unescape_c.c` / bench 第 1 节经 ctypes 调 `p3_unescape_html_legacy` | 旧四实体 strncmp 内核 2400 ≈ 0.92 µs（纯 C 计时）/ ctypes 产品口径 ≈ 1.6 µs；新 SSE2 内核纯 C 2400 ≈ 0.16 µs、1M ≈ 65 µs，**快约 6×** |

### 实现与分层

- **C 内核 `src/unescape_html.c`**（声明在 `include/perf3.h`）：
  - `p3_unescape_html_n(s, n, out, cap)`：长度显式、单遍扫描 + 压缩发射。
    x86-64 基线 SSE2 一次 16 字节 `cmpeq` 定位 `&`（UTF-8 多字节字节
    ≥ 0x80 不会误命中）；不含 `&` 的干净块直接 16 字节向量拷贝到输出；
    命中 `&` 退化为标量实体匹配，跨 16 字节块边界按全局长度 `n` 正确
    判定；尾部不足 16 字节走标量。非 x86 / 无 SSE2 时有纯 C11 标量回退。
  - `p3_unescape_html_len_n` / `p3_unescape_html_has_n`：确切输出长度
    （`n - Σ(实体长度-1)`）与存在性，供扩展先定长再分配返回对象。
  - `p3_unescape_html`：既有 NUL 结尾 ABI，cap=0 只探测长度，容量足够
    走快路径、不足走安全截断（始终 NUL 结尾、不越界，`test_unescape.c`
    逐 cap 哨兵验证）。
  - 内核**零堆分配**，热路径只有寄存器/栈；输出缓冲由调用方持有。
  - 仓库最初的四实体朴素实现保留为 `p3_unescape_html_legacy`
    （`src/perf3.c`，原 `p3_unescape_html` 改名），仅供 A/B 与对照，
    不在产品路径上。
- **CPython 扩展 `python/_p3unescape.c`**（`make` 构建到
  `build/plain/_p3unescape<EXT_SUFFIX>`，需要 `Python.h`，本机已具备）：
  - `unescape_html_str(s)`：经 `PyUnicode_AsUTF8AndSize` 取输入指针
    （ASCII 紧凑 str 即对象内部缓冲，零拷贝）；先 `len_n` 求确切长度；
    无实体时 `INCREF` 原对象直接返回；**ASCII 快路径**用
    `PyUnicode_New(out_n, 127)` 建紧凑 ASCII str，内核直接把结果写进
    `PyUnicode_1BYTE_DATA`——调用期唯一堆块就是返回的 str，没有临时
    缓冲、没有 decode 二次拷贝，这是内存比例能压到 ≈1.0 的关键；
    含非 ASCII 的 str 走精确大小临时缓冲 + `PyUnicode_DecodeUTF8`
    的正确回退路径。
  - `unescape_html_bytes(data)`：结果直接写进
    `PyBytes_FromStringAndSize(NULL, need)` 的内部缓冲；bytes 输入且
    无实体时原样返回同一 bytes。
- **ctypes 绑定 `python/perf3.py`**：`unescape_html()` 优先加载扩展，
  失败自动回退 `_unescape_html_ctypes()`（一次 `s.encode()`、一次
  `len_n` FFI 定长、一次 `_n` FFI、一次 `.decode()`；无实体时只
  encode 并原样返回）；另提供 `unescape_html_bytes()` 与
  `_unescape_html_ctypes()` / `_unescape_html_bytes_ctypes()` 供对账。
  扩展缺失时 ctypes 产品路径 2400 档 min ≈ 1.9 µs，达不到 1 µs 闸，
  所以 `make` 默认构建扩展（验收也断言扩展已加载）。
- **验收与证据**：
  - `tests/test_unescape.c`：固定向量、五实体/别名/未知序列、UTF-8、
    长度 API、精确容量与 cap 截断、1789 万条全穷举、4000 条 fuzz + 往返。
  - `tests/test_unescape_alloc.c`：malloc/calloc/realloc/free 链接期
    拦截，逐档（含 2400/3600/720000/1M）断言内核窗口零分配。
  - `tests/test_unescape_py.py`：Python 穷举/fuzz/往返/同对象身份/
    扩展与 ctypes 对账/tracemalloc 1.2 倍内存闸/长度 API。
  - `tests/bench_unescape_c.c`：纯 C 新旧内核 A/B。
  - `bench/bench_unescape_accept.py`：题面全部性能/加速比/内存/正确性
    闸口，写 `artifacts/unescape_bench.json` 与 `unescape_bench.log`，
    退出码 0 全达标 / 1 性能内存失败 / 2 正确性失败。

### 服务端用法

```python
import sys
sys.path.insert(0, "python")
import perf3

# 前端上报串（含 &amp; &lt; &gt; &quot; &#39;）-> 原始文本，入库 / 报表导出
original = perf3.unescape_html(reported)

# 没有实体时返回同一个 str 对象（零拷贝、零分配），可直接走原路径
assert perf3.unescape_html("plain report line") == "plain report line"

# 入库 / 导出需要 UTF-8 字节形态时
stored = perf3.unescape_html_bytes(reported)   # -> bytes，结果直接在 PyBytes 内

# 与前端转义方向互逆，可做往返对账
assert perf3.unescape_html("ab&amp;cd&#39;") == "ab&cd'"
```

命令行复现验收（验证脚本等价序列，干净环境从头跑）：

```bash
make clean && make test           # 全部正确性/分配/内存测试，退出码 0
make bench-unescape               # 题面性能与内存闸口，约数秒，退出码 0
./build/plain/bench_unescape_c    # 纯 C 内核新旧 A/B
```

### 口径说明

- 性能一律预热后 min-of-N（绝对 SLO 看 min，2400 小档同时卡 median），
  并打印 median/p90；机器上常有并行任务，墙钟只会被调度拉长，min 最
  接近无干扰的单次能力，与本仓库 glob/escape/hash/b64/subst 各验收一致。
- 15× 加速比同时给 min/min 与 med/med 两个同统计量比值，不做「新实现
  best 对旧实现 median」的混用；题面 14 µs 锚点单独用 `14 / 新实现` 与
  `14/15 = 0.933 µs` 闸口复核。
- 「峰值内存 ≤ 输出 1.2 倍」按分配口径双层验证：Python 产品入口用
  tracemalloc 实测调用期峰值堆/输出字节（扩展直写路径 ≈ 1.00–1.02），
  C 内核窗口用链接期 malloc 拦截证明零堆分配；产品扩展路径除返回的
  str/bytes 外没有任何临时堆块。

## lab3 原有内容

`src/perf3.c` 提供 strlen/strcpy/strrev/split/join/trim/大小写/匹配/
切分/频率/转义编码/判定等六十余个字符串函数（多数刻意保留慢写法以作
教学对照），`python/perf3.py` 是其中少量函数的 ctypes 绑定，
`tests/test_perf3.c` 是原有冒烟输出，`bench/bench.py` 是原有小串基线。
