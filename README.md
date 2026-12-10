# mini-perf-lab3 · 后缀判定专项（批量 C 内核 + 两次封送 + 路由服务）

字符串与切分 lab（六十余个慢实现 + ctypes 绑定 + 基线）。本分支针对
**后缀判定（`ends_with`）在服务端路由路径上的性能与交付闭环**做了完整重做：

- 旧 `p3_ends_with(s, suffix)` 内部先 `p3_strlen(s)` **全串扫描**求长度，
  复杂度 O(串长)。实测串长 8 000 → 160 000（20×）时单次耗时 32 ns →
  753 ns（约 20×），与题面采样一致；
- Python 侧逐条 `encode()` + 一次 ctypes 调用，一万次判定 = 一万次封送，
  封送与全扫占了绝大部分时间；
- 新内核 `p3_ends_with_len(hay, hlen, suffix, slen)` 长度显式传入、
  **只比较末尾 `slen` 字节**，复杂度 O(后缀长)，与串长无关；
- 新批量 ABI `p3_ew_batch_packed` 把一万条记录打成**一块线格式请求**，
  整批只有 **1 次 C 调用**；Python 绑定侧对应**两次封送**
  （输入缓冲交入 + 结果缓冲交回），钩子实测计数 `{in:1, out:1, c:1}`；
- 服务端 `server/app.py` 提供路由 HTTP 接口，四条命名路由
  （`c-packed` / `c-scalar` / `c-legacy` / `py-char`），每批写入
  SQLite 路由表 `route_batch` 与逐条判定表 `route_judgement`，
  前端 `server/static/index.html` 按接口展示**每批走了哪条路由**、
  封送计数、耗时、加速比与七条验收门禁。

仅依赖 gcc / Python 3 标准库（ctypes、sqlite3、http.server、unittest），
无外部服务、无第三方 Python 包。

## 一键验收

```bash
make check        # = make test + make test-py + make bench-suffix
```

`make check` 任一门禁失败都会以非零退出：

| 阶段 | 内容 | 失败信号 |
| --- | --- | --- |
| `make test` | 原有 `tests/test_perf3.c` 冒烟 + `tests/test_suffix_batch.c` 后缀专项（正确性 + 全部原生性能硬门禁） | C 测试 `fails>0`，退出码 1 |
| `make test-py` | `tests/test_suffix_batch.py`（契约/钩子/随机一致性/落库，10 例）+ `tests/test_server.py`（HTTP/DB/前端，8 例） | unittest 非 OK |
| `make bench-suffix` | `bench/bench_suffix.py` 七条判据汇总、10k 封送钩子、100× 守门、写 `bench/last_run.json` 与 `bench/route.db` | 打印 `FAIL`，退出码 1 |

也可以分开跑：

```bash
make test            # C 侧全部测试（含 50ns / 40us / 缩放 / 100x 硬门禁）
python3 bench/bench_suffix.py   # 仅 Python 验收基准（会复跑 C 门禁并汇总）
python3 tests/test_suffix_batch.py
python3 tests/test_server.py
make report          # 命令行查看 route.db 最近批次与门禁
make server          # 启动路由服务 http://127.0.0.1:8773/
make bench           # 原有 lab 基线基准（bench/bench.py，保持可用）
```

## 题面七条判据 → 门禁与证据

| 题面判据 | 门槛 | 强制位置（不是只打印） | 最近一次干净 `make check` 实测 |
| --- | --- | --- | --- |
| 一万次整批只过两次封送 | 钩子 `{in:1,out:1,c:1}` | `bench/bench_suffix.py::count_crossings`（gate `batch-crossings==2`）；`tests/test_suffix_batch.py::test_hook_counts_two_marshals_one_call` | `{'in':1,'out':1,'c':1}`，旧路径为 10000 次 C 调用 |
| 判一次不超过 50 ns | C 内核均值 ≤ 50 ns，计入 `g_fails` | `tests/test_suffix_batch.c` 的 `GATE single kernel`（2000 万次环测，`check(single_ok,…)`），结果写 `bench/c_latency.json` 的 `single_ok` | 本次 2.16 ns/call（多次重复 2.1–3.1，约 16–24× 余量） |
| 一百万字符不超过 40 µs | 单判 ≤ 40 000 ns，硬门禁 | 同文件 `GATE one 1e6-char judgement`；Python ctypes 口径旁证在 bench `[3]` | C 内核 1.86 ns（0.0019 µs）；含 ctypes 封送的 Python 绑定中位 ~0.4–0.7 µs |
| 提速到一百倍 | ≥ 100×，两个口径都守门 | ① C 内核：160k 档旧 `p3_ends_with`/新 `p3_ends_with_len` 比值，C 测试 `GATE kernel speedup` + JSON `speedup_ok`；② Python 架构：10000×32k 串，旧一万次逐条封送 vs 一次批量调用，bench `[4]` gate | ① @160k = 383×（多次重复 257–428×），@1M = 2374×；② @32k best 318× / 中位 249×（前一次干净运行 410×/420×；8k 档 102–172×） |
| 结果与逐字符比完全一致 | 0 不一致 | C：20 万随机用例对独立 `oracle_ends` + 10k 打包批量逐条；Python：10k 路由用例全量对 `suffix_batch.ends_with_oracle`（显式下标循环，不用 `endswith`），四条路由互相对齐；`tests/test_suffix_batch.py::test_random_matches_oracle`（4000 随机） | C 随机 200 000 + 批 10 000 + Python 10 000，全部 0 不一致 |
| 后缀比串还长时返回假 | 语义边界 | C 固定用例（`abc`/`abcdefgh`、`""`/`"a"` 等）+ 随机超长；Python `edge_cases` 与 `ScalarSemanticsTest`；服务端测试 | 全部返回 0；空后缀返回 1、全等返回 1、内嵌 NUL 按显式长度正确 |
| 串长 1 000→1 000 000 放大不变 | ring 均值比值 ≤ 2.0 且每档 ≤ 50 ns | `tests/test_suffix_batch.c` 的 `GATE scale invariance`（1k/8k/160k/1M 四档，每档 200 万次环测）；Python ctypes 四档比值旁证 | 本次 ring 比值 0.998、每档 ≤ 2.84 ns（多次比值 0.74–1.69、max ≤ 4.3 ns）；Python 口径比值 ~0.5–1.0（封送地板恒定） |

另：一万条短路由串的批量边界调用中位 ~25 µs（4.4 ns/条，一次 C 调用）；
ASan+UBSan 构建下 C 专项测试同样退出码 0、无内存/未定义行为报告。

总判据写入 `bench/last_run.json` 的 `all_ok` 与 `prompt_clauses`；
`bench/bench_suffix.py` 末尾 `return 0 if all_ok else 1`，
C 测试 `return g_fails ? 1 : 0`，因此 **`make check` 的退出码就是验收结论**。
数值随机器负载有小幅波动，权威值以你本机运行生成的
`bench/last_run.json` / `bench/c_latency.json` 为准；阈值均有数量级余量。

## 架构与数据流

```
浏览器 server/static/index.html
   │  GET /api/gates, /api/routes, /api/batches, /api/batches/<id>
   │  POST /api/suffix/batch  (JSON：items 或生成 n；route 可选)
   │  POST /api/suffix/wire   (线格式字节；?format=raw 回结果流)
   ▼
server/app.py（stdlib http.server，ThreadingHTTPServer）
   │  路由选择 suffix_batch.ROUTES：
   │    c-packed  → run_batch()  打包线格式 → 1 次 p3_ew_batch_packed
   │    c-scalar  → 逐条 p3_ends_with_len（n 次 ctypes，无全扫）
   │    c-legacy  → 逐条原 p3_ends_with（encode + 全串 strlen，题面旧路径）
   │    py-char   → Python 显式逐字符 oracle
   │  全量 oracle 核对 + 计时
   ▼
python/suffix_batch.py（ctypes 绑定 + 线格式打包 + 路由注册表 + 封送钩子点）
   ▼
build/plain/libperf3.so
   ├─ src/perf3.c          原有 60+ 模板与旧 p3_ends_with（保留作基线/对照）
   └─ src/suffix_batch.c  p3_ends_with_len / p3_ew_batch_packed（新快路径）
   ▼
python/routedb.py → bench/route.db（SQLite）
   ├─ route_batch      路由表：每批一行（route/source/pattern/n、封送计数、
   │                   elapsed、ns/条、baseline、speedup、true_count、
   │                   correct、ok、detail）
   └─ route_judgement 判定明细：batch_id/seq/hay_len/suffix_len/result/route
```

“两次封送”的精确口径（与 `bench/bench_popcount.py` 同类钩子一致）：
`_marshal_in` 把整批 `(hay,suffix)` 打成一块小端线格式
（`u32 count; 每条 u32 hlen,u32 slen + hay + suffix`）计 **封送①进**；
结果写入调用方提供的 `bytearray(n)` 计 **封送②出**；
中间只有一次 `p3_ew_batch_packed` ctypes 调用（钩子计数 `c=1`）。
旧路径对照是每条一次 `p3_ends_with` 调用（n 次封送，且 C 内全串扫描）。

线格式在 C 侧做了防御性解析：计数/长度截断或长度撒谎时立即安全停止，
不越界读；Python 打包端保证格式合法。

## 服务与前端

```bash
make server            # 或 python3 server/app.py --port 8773
# 环境变量：PORT、HOST；P3_ROUTE_DB 可把路由库指向临时路径（测试即用）
```

- 打开 <http://127.0.0.1:8773/>：
  - **验收门禁**面板：拉 `/api/gates` 渲染七条判据 PASS/FAIL 与实测值（15s 刷新）；
  - **发起批次**：选路由（auto 默认 `c-packed`）、生成 100/1 000/10 000 条
    路由形态用例，或粘贴自定义 `路径,后缀` 文本；提交后展示批次号、实际路由
    徽标、命中数、耗时、ns/条、封送计数、oracle 一致性与前 5000 条结果；
  - **每批走了哪条路由**表：拉 `/api/batches?limit=50`，5s 自动刷新，
    每行显示路由彩色徽标、来源（bench/server/wire）、条数、命中、耗时、
    加速比、`in/out/C` 封送计数、一致/达标；点击行展开
    `/api/batches/<id>` 的逐条判定明细（串长/后缀长/结果）；
  - **路由目录**：`/api/routes` 的四条路由封送模型与复杂度。
- 接口测试 `tests/test_server.py` 用随机端口 + 临时库起真实 HTTP 服务，
  覆盖健康检查、页面文案、JSON/生成/四种路由、wire JSON 与 raw 流、
  批次与明细、落库行数、400/404。

## 目录与新增文件

```
include/suffix_batch.h     新 ABI 声明（显式长度内核 + 打包批量）
src/suffix_batch.c         新内核与线格式批量实现（memcmp 尾比较、安全解析）
python/suffix_batch.py     ctypes 绑定、线格式打包/解包、oracle、四条路由
python/routedb.py           route_batch / route_judgement 的建表与读写
server/app.py              HTTP 路由服务 + 每批落库 + 全部 JSON/raw 接口
server/static/index.html   零依赖单文件前端（门禁/提交/路由表/明细/目录）
bench/bench_suffix.py       题面七条验收的权威基准（硬门禁 + last_run.json + 入库）
bench/report.py             命令行取数 + 服务端行序列化
tests/test_suffix_batch.c   C 正确性（固定+20万随机+1万批量+截断）与原生性能硬门禁
tests/test_suffix_batch.py  Python 契约/钩子/随机一致性/路由/落库测试
tests/test_server.py        HTTP 端到端测试
Makefile                   增加 test-suffix / test-py / bench-suffix / report / server / check
```

原有 `src/perf3.c`、`include/perf3.h`、`python/perf3.py`、`bench/bench.py`、
`tests/test_perf3.c` 全部保留，`make test`（原冒烟）与 `make bench` 仍可运行；
新代码以独立翻译单元 `suffix_batch.c` 链入同一个 `libperf3.so`。

## 复现说明

- 构建参数沿用仓库 `-std=c11 -Wall -Wextra -O2 -g -Iinclude -fPIC`（见 `Makefile`），
  性能数字是本机 WSL2 / gcc 13.3 / 16 核环境下的实测中位数或最佳窗口；
  性能门禁均为**断言**（失败即非零退出），不存在“只 printf 不判定”的计时项。
- `bench/route.db`、`bench/last_run.json`、`bench/c_latency.json` 是
  `make check` 的可复现产物（已在 `.gitignore`），入库的是脚本与代码而非结果。
- 想单独看 C 原生延迟证据：`./build/plain/test_suffix_batch`
  （可用 `P3_LATENCY_JSON=/path.json` 指定 JSON 输出位置）。
