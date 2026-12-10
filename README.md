# mini-perf-lab3

字符串与切分，六十余个慢实现 + ctypes 绑定 + 基线。

```
make test      # C 单测（test_perf3 + test_ws）+ Python 验收（test_ws_py）+ 服务冒烟（test_ws_server）
make bench     # 原有 lab 基准（bench/bench.py）+ 空白压缩任务验收（bench/ws_acceptance.py）
```

## 本次任务：空白压缩（C 内核 + ctypes 单封送）

题面现象：一条 1200 字符的串压缩空白要 ~150 µs，比预期慢约一百倍；
全空白串输出空串、无空白串原样返回，两种极端同样慢；跟踪“多占的那块”
计数恒为零，值始终正确。结论：成本不在多余分配，而在**逐字符 Python
循环本身**（每字符一次解释器分支，与空白分布无关）。修复方式是把整串
一次性封送进 C，用单趟查表内核完成全部判定与折叠。

### 语义契约（与逐字符处理完全一致）

空白集合取 ASCII 六个：`\t \n \v \f \r` 与空格，与 C locale `isspace()`
及 Python `str.isspace()` 的 ASCII 子集一致：

- 首尾空白一起去掉（前导 run 不产出；尾部 run 不落下分隔空格）；
- 内部任意长度的连续空白折叠成**一个** ASCII 空格；
- 全空白 → `""`；无空白 → 原字节原样返回；
- UTF-8 非 ASCII 字节（≥0x80）原样保留。

### 改动清单

| 文件 | 内容 |
| --- | --- |
| `src/perf3.c` | 新增 `p3_ws_compress_n / _n_inplace / _compress / _inplace` 快内核：256 项空白查表、单趟、零堆分配；`p3_normalize_space` 改为复用同一内核（输出逐字节不变）；附带 `p3_ws_stats_*` 调用账本 |
| `include/perf3.h` | 声明上述 ABI |
| `python/perf3.py` | 新增 `compress_ws(s)`（str→str，单缓冲原地：1 次 encode + 1 次 C 调用 + 1 次 decode）、`compress_ws_bytes(bytes/str)`（服务端 lean 入口）、`normalize_space(s)` 绑定，以及别名 `compress_whitespace / compress_space`、`ws_stats*` |
| `python/ws_baseline.py` | 三份独立纯 Python 逐字符参考（`compress_ws_py` / 下标版 / `' '.join(s.split())`），作正确性 oracle 与加速基线 |
| `tests/test_ws.c` | C ABI 单测：向量、1200 锚点、20 轮随机长串对 `isspace` 朴素参考、账本、防御性入参 |
| `tests/test_ws_py.py` | Python 验收：长度 0..4 八字母表 **4681 串穷举**、随机 fuzz 到 1M、AST 封送结构计数、内核账本 calls==1、别名 |
| `tests/bench_ws_c.c` | 原生 C 基准（绕开 Python）：1k..1M min-of-N + 裸拷贝对照 + 随机分支压力行；`make bench-ws-c` |
| `bench/ws_acceptance.py` | 任务书逐条判据 W1..W8 的可重复验收，产出 `artifacts/ws_acceptance.json` / `.md`，退出码即结论 |
| `server/` | 服务端编解码切片：`ws_codec.py`（计时/账本/key）、`db.py`（SQLite `compress_records` 压缩表 + `benchmark_results` 基准表）、`object_store.py`（S3 风格本地对象存储）、`api.py`（HTTP JSON API）、`static/index.html`（前端：每次压完长度 + 记录表 + 基准面板） |
| `tests/test_ws_server.py` | 临时端口/临时目录的端到端冒烟：HTTP API、双表落库、对象字节往返、前端页面、400/404 |
| `Makefile` | 接入新测试/基准/服务目标，Python 统一 `python3 -I` |

### 指标（本机 WSL2 / Ryzen 9700X / gcc 13 -O2，min-of-N）

- 1200 字符：`compress_ws` 完整 str 往返最佳约 **1.5–1.6 µs**（门限 2 µs）；
  单封送 codec 入口约 1.45–1.53 µs；原生 C 内核约 0.45 µs。
- 1,000,000 字符：str 完整往返最佳约 **0.6 ms**（bytes 入口约 0.37 ms；
  原生周期语料内核约 0.37 ms），门限 1.5 ms，余量 >2×。
- 1k→1M 同分布周期语料每字符成本平稳（约 0.37–1.4 ns/char，小档被
  ctypes 固定地板主导），各档均满足线性预算 `max(2µs, 1.5ms·n/1e6)`。
- 对题面 150 µs 锚点的名义加速约 **100×**（最佳地板口径）；对本机
  Python 3.12 紧密逐字符循环的实测加速：1200 档约 14–15×（FFI 固定
  开销主导小串），1M 档约 30–45×（Python 逐字符成本 ~18–23 ms）。
  题面 150 µs 锚点对应更重的逐字符路径/参考环境（同仓库 rev 题锚点
  450 µs 在本机慢实现实测仅 ~29 µs，说明锚点来自更慢的参考环境）。
- 全空白 1200 → `""`（~1.0 µs）；无空白 1200 → 原样（~1.6 µs）；
  1M 全空白 → `""`（~0.25 ms）。

> 共享评测机上有十余个并行 agent，绝对耗时有调度噪声；验收一律
> 预热 + min-of-N（多轮取最小），并把 median 一并写入报告。

### 服务端运行

```
make run-server          # 默认 127.0.0.1:18093，DB=artifacts/ws_server.db，对象=artifacts/object_store
# 或：python3 -I server/api.py --port 18093
curl --noproxy '*' -s -X POST http://127.0.0.1:18093/api/compress \
  -H 'Content-Type: application/json' -d '{"text":"  a   b\tc\n  "}'
curl --noproxy '*' -s http://127.0.0.1:18093/api/records
```

注意本机 shell 有 `http_proxy=127.0.0.1:7897`，访问 localhost 需
`curl --noproxy '*'`（Python 测试已用空 `ProxyHandler` 绕过）。

### 原有 lab

`python/perf3.py` 是 ctypes 绑定（strlen/split/rev/rle/hash 等），
`bench/bench.py` 是最初的逐条调用基准；`tests/test_perf3.c` 是原 C 单测，
均保持可用。
