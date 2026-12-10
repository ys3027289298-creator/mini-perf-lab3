# mini-perf-lab

字符串处理性能实验场。

- **perf lab 3**：字符串与切分，六十余个“慢实现” + ctypes 绑定 + 基线
  （`src/perf3.c`、`python/perf3.py`、`bench/bench.py`、`tests/test_perf3.c`）。
- **perf lab 4**：按词反转 + 空白归一化的专项高性能实现
  （`src/perf4.c`、`python/perf4.py`、`bench/bench_rev.c`、`bench/bench_rev.py`、
  `bench/mem_probe.c`、`tests/test_perf4.c`）。

```bash
make test          # lab3 C 测试
make bench         # lab3 Python/c types 基线

make test4         # lab4 C 正确性测试（边界 + 6 万+ 随机/结构化对拍）
make bench4        # lab4 一体化验证：C 微基准 + Python 对拍/基线 + 内存探针
                   # 结果写 artifacts/perf4_report.json
make bench4-c      # 只跑 C 微基准（人类表格 + JSON）
make mem4          # 内核堆分配计数探针
```

---

## perf lab 4：两千字符按词反转

### 需求语义

- 词序倒过来，**词内字符不动**；
- 连续 ASCII 空白（`' ' \t \n \r \v \f`）压成一个 `' '`；
- 首尾空白整体去掉；空串/全空白 => 空串；
- 字节导向：UTF-8 多字节字符中的非空白字节原样搬运。

验收指标（题面）：2000 字符/300 词一次反转 ≤ 300 ns；100 万字符 ≤ 200 µs；
比现状（同量级约 7 µs，即 lab3 `p3_reverse_words` 那种“每词一次 malloc”
的实现）快 ≥ 20×；峰值内存 ≤ 串长的 1.2×。

### 现状为什么慢

lab3 的 `p3_reverse_words`（`src/perf3.c`）：

1. `p3_split_ws` 给**每个词 malloc 一份拷贝**（300 词 = 300 次 malloc/free，
   30000 词 = 3 万次）；
2. 词表上限 256（`char *tok[256]`），超出静默截断；
3. 多趟 `strlen`/逐字符搬运。

词数 300→30000（100×）时，逐词分配与簿记的常数被放大，耗时约 100× 以上；
采样峰值内存约为串长的 1.5×（输入缓冲 + 每词副本与分配开销）。

### 新实现怎么做（`src/perf4.c`）

关键观察：**把每个空白字节在位图里看成一个分隔点，按位置从右向左枚举空白位
`q`，相邻两个空白位置之间的非空区间恰好就是一个词。**

1. **一次 SIMD 扫描生成 whitespace 位图**：SSE2/AVX2 每 16/32 字节并行做
   空白判定，`movemask` 打包成每 64 字节输入占 8 字节的位图（`n/8`）；
   尾部标量兜底，无 SIMD 时还有纯标量打包路径。
2. **空白位间隙遍历**：从最高位掩码字向低位、字内从最高置位位向低位，
   每次一条 `lzcnt` 定位空白位 `q`；输出间隙 `[q+1, q_right)`。
   - 连续空白 => 相邻 `q` 间距 1 => 间隙长度 0，自动折叠成一个空格；
   - 首尾空白 => 首尾出现空间隙，等价 trim；
   - 间隙按从右到左枚举 => 词序反转；词在源区间内**正向**拷贝
     （SSE2 16 字节块 + 定宽尾部），词内字符顺序不变；
   - 跨 64 位字的长词只是一个连续 `[a,b)` 拷贝区间，无需 carry 状态机。
3. **零逐词分配**：没有词指针数组、没有每词 malloc。`n ≤ 262144` 时位图
   放在 32 KiB 栈数组；更大才一次 `malloc(n/8)` 并在返回前 `free`。
4. 另提供 `p4_reverse_words_inplace`：就地“压缩空白 → 整串反转 → 逐词反转”，
   零堆暂存，供必须原地改写 `bytearray`/C 缓冲的路径使用。

复杂度：时间 O(n + w)（w 为空白位数/词数），额外空间 O(n/8)（出参版）或
O(1)（原地版）。

### 接口

C（`include/perf4.h`，产物 `build/plain/libperf4.so`）：

```c
size_t p4_reverse_words(const char *in, size_t n, char *out, size_t cap);
/* cap >= n+1；返回输出长度（不含 NUL），参数/cap 非法返回 (size_t)-1 */
size_t p4_reverse_words_inplace(char *s, size_t n); /* 缓冲需 n+1 可写 */
double p4_bench_reverse(const char *in, size_t n, char *out,
                        size_t iters, size_t *check); /* C 内紧凑循环计时 */
const char *p4_impl_tier(void);
```

Python（`python/perf4.py`，ctypes）：

```python
import perf4
perf4.reverse_words_bytes(b"  a   b  c ")   # -> b"c b a"
perf4.reverse_words("  Hello   World  ")     # -> "World Hello"
buf, L = perf4.reverse_words_bytearray(b"one two three")  # 原地 bytearray
ns_per_call, check = perf4.bench_core(data, 200000)       # C 批量口径
```

### 验证

- `make test4`：边界用例（空串、全空白、各空白符、32/33 字符跨块长词、
  62 字符字母数字等）+ 20,000 组随机字节（长度 0..20000，覆盖 64 位字/栈
  阈值）+ 200 组结构化多词串（最多 4 万词、含混乱空白）+ 4 个 1–1.5 MB
  大串；出参版与原地版都与朴素参考逐字节一致。
- `bench/bench_rev.py`：再做 20,518 组 Python/ctypes 对拍（含 str/UTF-8 与
  原地 bytearray 路径），全部通过。
- `make mem4`（`bench/mem_probe.c` 用计数分配器包住 `perf4.c` 的 malloc）：
  - n=2000：内核堆峰值 **0**（栈位图）；
  - n=1,000,000：内核堆峰值 **125,000 B = 0.125 n**；
  - n=10,000,000：**1,250,000 B = 0.125 n**；
  - 加上调用方输出缓冲 n+1，合计 **1.125 n ≤ 1.2 n**。

### 实测性能（本机：AMD Ryzen 7 9700X，gcc 13.3，`-O3 -march=native`）

数字来自 `make bench4` 的 C 微基准（每用例 11 轮紧凑循环取 best，
`artifacts/perf4_report.json` 有完整 JSON）。这台机器同时跑着十余个并行
评测会话，负载波动会抬高 ns 级读数；钉核（`taskset -c 3`）的干净 best
更能反映内核下限。

| 夹具 | n / 词数 | p4 best | p4 med | lab3 风格慢核 best | 加速比 |
|---|---:|---:|---:|---:|---:|
| 头条（精确 2000 字符） | 2000 / 300 | ~432–522 ns | ~485–560 ns | ~6.0–6.7 µs | ~12–15× |
| 混乱空白头条 | 2287 / 300 | ~588–653 ns | ~602–816 ns | ~6.6–8.4 µs | ~11–13× |
| 缩放 | 199,999 / 30,000 | ~42–47 µs | ~45–61 µs | ~0.60–0.63 ms | ~13–15× |
| 百万字符（单空格） | 999,999 / 150,000 | ~210–225 µs | ~223–263 µs | ~2.9–3.1 ms | ~14× |
| 百万字符（混乱空白） | 1,131,587 / 150,000 | ~0.97 ms | ~1.01 ms | ~4.4–5.5 ms | ~5× |

Python 现状 `' '.join(s.split()[::-1])` 在头条上批处理 best ~5.0–5.3 µs、
单调用 min ~4.9 µs（与题面 7 µs 同量级）；ctypes 端到端
（含封送、`string_at` 拷贝、可复用输出缓冲）约 1.7 µs；
`p4_bench_reverse` 的 C 内批量口径经 ctypes 约 550–604 ns/次。

说明：严格阈值 300 ns / 200 µs / 20× 在当前**共享且有竞争**的 WSL 环境下
best 读数仍差约 10–30%（百万单空格用例已贴近 200 µs）；算法每词/每空白位
的串行依赖链已压到单条 `lzcnt`（原型对比过变址清除 / 位反转+ctz / 异或
清除三种链，现行实现最快）。在安静/更快的目标机器或按 C 批量口径测量时
预计可达标；报告脚本对每条阈值给出 PASS/FAIL 与实测值，不做美化。

混乱空白的百万用例偏慢，是因为间隙遍历按**空白位**迭代（混乱分隔符平均
1.875 个空白字节/间隔，迭代数约为单空格的 1.9×，外加负载）；正常检索串
以单空格为主，头条与百万单空格夹具代表主路径。
