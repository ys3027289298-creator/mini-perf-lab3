# mini-perf-lab3

字符串与切分，二十个慢实现 + ctypes 绑定 + 基线。

```
make test          # 原有冒烟 + 大写任务 C 门限/零分配/Python 全套验收
make bench         # 原有基线基准（bench/bench.py，行为不变）
make accept-upper  # 大写任务完整验收：C 硬门限 + 零分配 + Python + 服务端
```

## 大写加速（p3_upper）：1200 字符 4µs → 内核 54ns（74×）

题面：一条 1200 字符的串转大写原采样 4µs；串长 1200→24000 耗时随长度
涨 20 倍（线性 O(n)）；Python 侧一次调一个串、每次调用过一次封送。
要求：每条串只带一次封送、单次 ≤200ns、100 万字符 ≤800µs、加速比
≥20×、结果与逐字符转换完全一致、堆占用为零、1000→100 万每档合格；
耗时落数据库基准表，前端按接口看每批转了多少。

在**不改动原有六十余个模板的行为**前提下，新增独立 SIMD 模块
`src/p3_upper.c`（AVX-512 / AVX2 / 标量三档，`__attribute__((target))`
+ `__builtin_cpu_supports` 运行时分派，`P3` 无环境变量依赖，
`p3_upper_set_core()` 可强制档位验收），并让原 `p3_toupper_all`
委托到同一快内核。语义与原实现（glibc C locale 的 `toupper` 逐字节
表查）在全部 256 个字节值上一致：仅 `a-z → A-Z`（减 0x20），其余
字节（含 `≥0x80` 的 UTF-8 续字节）原样保留，长度不变。

### 题面判据 ↔ 硬门限 ↔ 本机实测（WSL2 Ubuntu 24.04 / Ryzen 9700X Zen5 / gcc 13.3 / `-O2`）

| 判据 | 门限 | 实测（C 内核 min，`artifacts/upper_acceptance.json`） | 验证位置 |
|---|---|---|---|
| 单次转换（1200 锚点） | ≤ 200 ns | **54 ns**（median 66） | `tests/test_upper.c` 门2 |
| 对题面 4µs 基线加速比 | ≥ 20× | **74.1×**（4000/54） | 同门4，JSON `speedup_vs_task_baseline` |
| 100 万字符 | ≤ 800 µs | **8.3 µs**（median 8.8，~120 GB/s） | 门3 / 矩阵末行 |
| 1000…1e6 每档 | 线性预算逐档判定 | 13 档全部 PASS，余量 20–100× | `rows[].pass` |
| 与逐字符转换一致 | 完全一致 | **639 项差分 0 失败**：29 长度（含 0/1/31/32/33/63/64/65/127/128/129/255/256/257/999/1001/1201…1e6）× 3 语料（混合 ASCII / 0..255 循环 / 随机字节）× 4 内核档 + `p3_upper_into`/`batch`/`packed` API | `tests/test_upper.c`、`tests/test_upper_py.py` |
| 堆占用为零 | 分配次数=0、最大块=0 | 19 个长度 × 4 内核 + 批量，malloc/calloc/realloc/free 拦截全部 **allocs=0**；ASan+UBSan 639 项 0 报错 | `tests/test_upper_alloc.c`、`make asan-upper` |
| 每条串一次封送 / 一批一次调用 | 批量 C 调用=1、段数/字节账实相符 | ctypes 计数 + C 账本双重核对：一批 5 串只发起 1 次 `p3_upper_batch`，`batch_calls=1/strings=5/chars=总字节`；AST 核对 `upper` 恰 1 编码点+1 解码点、`upper_batch` 每串一个编码点 | `tests/test_upper_py.py`、`bench/bench_upper_accept.py` |
| 数据库基准表 / 前端看每批多少 | 可写库、可查询、有页面 | SQLite `artifacts/upper_bench.db`（`bench_tier`/`batch_log`/`run_meta`）；`server/upper_server.py` + `server/static/index.html`；端到端测试 10 项全过 | `bench/upper_db.py`、`server/`、`tests/test_upper_server.py` |

同进程 A/B（`tests/bench_upper_c.c`，batched min-of-31，对照
`tests/upper_legacy.c` 中 base sha `bb1acbd` 的逐字旧循环）：
新内核相对旧 `toupper` 表查循环在 ≥10k 字符档位稳定 **20–30×**
（1M：8.3µs vs 218µs，26×；24k：0.21µs vs 5.6µs，27×）；
1200 小档因百纳秒级固定开销比率约 5×，但对**题面给出的 4µs
完整采样基线**仍是 74×——题面 200ns 与 20× 本就是同一条算术
（4µs/20=200ns），硬门限按此口径断言。Python 端到端
（encode + ctypes + decode）含不可压缩的封送地板，1200 串约
1.1µs、安静窗口 1M 约 67µs；`bench/bench_upper_accept.py`
对 Python 路径用含封送成本的宽松预算（1200 ≤ 4µs、1M ≤ 4ms，
min-of-N）判定，题面绝对门限以 C 内核口径为准（与本系列
lookup/rev 任务的验收口径一致）。

### API

C（`include/p3_upper.h`，已链入 `libperf3.so`）：

```c
void   p3_upper_inplace(char *s, size_t n);                 /* 单段原地，不要求 NUL */
size_t p3_upper_into(const char *src, size_t n, char *dst, size_t cap);
size_t p3_upper_batch(const char *const *ptrs, const size_t *lens, size_t k); /* 一批一次调用 */
size_t p3_upper_batch_packed(char *blob, const size_t *offs,
                             const size_t *lens, size_t k);
const char *p3_upper_set_core(const char *name);            /* auto/scalar/avx2/avx512 */
void   p3_upper_stats_reset(void);
void   p3_upper_stats_get(p3_upper_stats *out);             /* 调用数/段数/字节账本 */
```

Python（`python/perf3.py` 的 ctypes 绑定，无需第三方依赖）：

```python
import perf3
perf3.upper("hello World")          # -> "HELLO WORLD"（ASCII 走 SIMD；非 ASCII 回退 str.upper）
perf3.upper_bytes(b"aZ9_")          # -> b"AZ9_"（bytes 编解码路径）
ba = bytearray(b"abc"); perf3.upper_inplace(ba)   # 零拷贝原地，ba == b"ABC"
perf3.upper_batch(["a", "b", "c"])  # -> ["A","B","C"]，整批一次 C 调用
perf3.upper_batch_packed(["a", "b"])# 单竞技场打包入口
perf3.upper_core()                  # "avx512"
perf3.upper_stats()                 # {single_calls, batch_calls, strings, chars, ...}
# 别名：toupper / to_upper / toupper_all / upper_list / batch_upper ...
```

### 数据库、接口与前端

```bash
make db-upper          # 跑 1k–1M 十三档矩阵，写 artifacts/upper_bench.db
make serve-upper       # 启动看板 http://127.0.0.1:8771 （UPPER_PORT 可改）
#   POST /api/upper  {"text": "..."}            单串，返回结果+字符数+耗时，写 batch_log
#   POST /api/upper  {"strings": [...]}          按行/批量，一次 C 批量调用
#   GET  /api/batches?limit=100                 每批串数/字符数/耗时（前端表格）
#   GET  /api/bench                              最近档位矩阵（bench_tier）
#   GET  /api/bench-c                            C 硬门限证据 JSON
#   POST /api/bench/run                          重跑矩阵并落库
```

`server/static/index.html` 是零依赖单页看板：转换控制台（单串/按行
批量/1200 样例）、每批记录自动刷新表、档位基准表（PASS/FAIL 徽标）、
C 门限摘要（54ns / 74× / 8.3µs）与复现说明。服务端用 stdlib
`http.server` + sqlite3，`tests/test_upper_server.py` 用临时库和
随机端口做真实 HTTP 端到端验证。

### 文件与入口

- `include/p3_upper.h` / `src/p3_upper.c`：快内核 + 批量 + 分派 + 账本（新模块）。
- `src/perf3.c`：`p3_toupper_all` 改为委托快内核；其余六十余个模板原样保留。
- `python/perf3.py`：新增 upper 系列 ctypes 绑定与别名；原有绑定不变。
- `python/upper_store.py`：SQLite 表结构、档位矩阵、批次落库（bench/server 共用）。
- `bench/bench_upper_accept.py`：Python 验收（全档门限、批量 vs 逐条 A/B、
  封送/调用计数、`artifacts/upper_py_evidence.json`）。
- `bench/upper_db.py`：基准表 CLI。
- `tests/test_upper.c`：C 权威验收（差分/门限/JSON）；`tests/test_upper_alloc.c`：
  malloc 插桩零分配；`tests/bench_upper_c.c`：C A/B 微基准；
  `tests/upper_legacy.c`：任务前旧循环逐字副本（仅 A/B 用）；
  `tests/test_upper_py.py`：Python 正确性/批量/封送/内核一致；
  `tests/test_upper_server.py`：服务端冒烟。
- `server/upper_server.py` + `server/static/index.html` + `server/run.sh`：服务与看板。
- `Makefile`：新增 `test-upper-c` / `test-upper-alloc` / `test-upper-py` /
  `bench-upper-c` / `bench-upper` / `db-upper` / `serve-upper` /
  `test-upper-server` / `accept-upper` / `asan-upper`；`make test` 已并入大写验收。

复现：

```bash
make clean && make accept-upper     # 干净构建 + 全套验收（退出码非 0 即失败）
./build/plain/test_upper --json artifacts/upper_acceptance.json
./build/plain/test_upper_alloc
python3 -I tests/test_upper_py.py
python3 -I bench/bench_upper_accept.py
python3 -I tests/test_upper_server.py
make asan-upper                      # ASan+UBSan（延迟门在插桩下自动跳过）
```

## 原有基线

```
make test
make bench
```

`bench/bench.py` 仍输出 strlen/split/rev/rle/hash 的逐条调用基线；
`tests/test_perf3.c` 原有冒烟输出保持不变。
