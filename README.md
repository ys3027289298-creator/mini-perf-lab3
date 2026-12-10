# mini-perf-lab3 · 限段切分（报文路径高性能版）

字符串与切分实验仓：六十余个慢实现模板 + ctypes 绑定 + 基线。
本次在不改动既有模板行为的前提下，为服务端报文路径新增了**限段切分**
的高性能内核与完整落地链路：

- C 内核 `p3_split_limited_ends`：一趟扫描产出段结束偏移表，**内核零堆分配**；
  x86-64 上 AVX2 掩码记账 + 标量兜底（运行时分发，输出逐字节一致）；
  段数上限达到后**前缀早停**（`max_segments=4` 时不必扫完百万字节报文）。
- ctypes 绑定 `python/perf3.py` 的 `split_ends / SplitIndex / split_limited /
  split_limited_bytes / split_n`：整串只过一次批量 FFI，偏移表由调用方数组
  承载，段在 Python 侧按偏移切片，**没有任何逐段封送、没有逐段 malloc**。
- 服务端落地 `python/message_service.py` + `server/app.py` +
  `server/static/index.html`：切分 → 段写对象存储（本地目录实现，可换 S3/OSS）
  → 段数落 sqlite `messages` 报文表 → HTTP 接口与前端看板按接口展示每条报文
  切了几段。零第三方依赖（仅 gcc / Python 3.12 标准库）。

## 语义

`split_limited(s, sep, M)` 与 Python 内建严格等价：

```python
perf3.split_limited("a,b,c,d,e", ",", 4)   # ['a','b','c','d,e']
s.split(",", 3)                            # 同上
```

即 `M` 是段数上限，等价于 `s.split(sep, M - 1)`：

- 最多 `M` 段；自然段数更多时，第 `M` 段从第 `M-1` 个切点之后一直收到串尾，
  剩余分隔符全部留在最后一段（尾段收底）；
- `M=1` → 整串一段，内核直接返回、不扫描；
- 空段保留：连续分隔符、首尾分隔符、空串都与 `str.split` 口径一致；
- 分隔符为**单字节**（C ABI 的 `char sep`，ASCII 协议分隔符均可）；
  报文内容可以是任意 UTF-8 / 二进制（ASCII 分隔符不会落在多字节序列内部）。

偏移表约定：`ends[i]` 是第 `i` 段在原串中的排他结束偏移；第 `i` 段起点为
`0`（`i=0`）或 `ends[i-1] + 1`（段间恰有一个分隔符）。

## 实测指标（本机 Ryzen 7 9700X / Ubuntu 24.04 WSL / Python 3.12.3 / gcc 13）

权威可复现报告：`artifacts/split_limit_acceptance.json` 与
`artifacts/split_limit_acceptance.md`（`make accept` 重新生成）。
下表为一次典型运行的最佳样本（min-of-N，与仓内既有 bench 惯例一致）：

| 判据 | 要求 | 实测 best | 余量 |
|---|---|---|---|
| 四段切分（`k0,k1,k2,k3`，11 B） | ≤ 300 ns | **229 ns**（中位 252） | 1.3× |
| 二十万段（`"k0,…,k199999"`，1,488,889 B） | ≤ 400 µs | **107 µs**（中位 118） | 3.7× |
| 相对旧 C `p3_split`（20 万段，逐段 malloc） | ≥ 20× | **43×**（旧 4.59 ms） | — |
| 相对旧 `perf3.split` 绑定（20 万段，逐段 ctypes+decode） | ≥ 20× | **1079×**（旧 115 ms） | — |
| 题面叙事对照：旧绑定四段约 5 µs vs 新内核 229 ns | ≥ 20× | **21.8×** | — |
| 内存：偏移表/串长（4/40/2k/20k/200k 档） | ≤ 1.5 | 最大 **1.454**（四段档 16 B/11 B），其余 ≤1.07 | — |
| C 内核堆增长（2000 次 20 万段调用，mallinfo2 插桩） | 0 | **0 B** | — |

正确性证据：C 侧 `tests/test_split_limit.c` 约 **71 万项**枚举/模糊/不变量
检查 0 失败（含 ASan+UBSan 构建）；Python 侧 26 个 unittest 全绿，其中限段
契约测试 19 个（长度 0..8 全枚举 × 所有上限、7623 例字符串对照、3500 组随机、
20 万段三方一致、AVX/标量 300 组对照、封送计数、内存预算），服务/HTTP 7 个。

## 快速开始

```bash
make clean && make          # 构建 build/plain/libperf3.so 与两个 C 测试程序
make test                   # 旧 C 冒烟 + test_split_limit(C) + Python 契约测试
make test-py                # unittest discover：含服务端/HTTP 端到端（26 例）
make bench                  # 旧基线 bench/bench.py + 判据验收 bench/bench_split_limit.py
make accept                 # 只跑判据验收（写 artifacts/split_limit_acceptance.{json,md}）
make serve                  # 启动报文服务 http://127.0.0.1:8766 ，前端看板在 /
```

也可以直接跑：

```bash
python3 -I tests/test_split_limit.py          # 限段切分契约测试
python3 -m unittest discover -s tests -p 'test_*.py' -v
python3 -I bench/bench_split_limit.py         # 八条判据验收，失败时退出码 1
```

### Python API

```python
import sys; sys.path.insert(0, "python")
import perf3

# 生产入口：str -> list[str]，语义 == s.split(sep, M-1)
perf3.split_limited("a,b,c,d,e", ",", 4)          # ['a', 'b', 'c', 'd,e']
perf3.split_limited("a,b,c", ",")                 # 不限段 == s.split(",")

# bytes 进、list[bytes] 出（报文多为 bytes、段直接进对象存储时用）
perf3.split_limited_bytes(b"a,b,c", b",", 2)      # [b'a', b'b,c']

# 极限路径：复用偏移表、一次 FFI（bench 的 300ns/400µs 门限测的就是这一层）
data = b"k0,k1,k2,k3"
table = perf3.split_table(4)                       # (c_uint32 * 4)
k = perf3.split_ends(data, 44, 4, table)          # 44 == ord(',')
idx = perf3.SplitIndex(data, ",", max_segments=4, table=table, _data_ready=True)
idx.to_bytes_list()                                # 按偏移切片，不再跨边界
```

### 服务端链路

```bash
make serve                 # 默认 127.0.0.1:8766，数据在 build/message_service/
```

```bash
curl -s http://127.0.0.1:8766/api/health
curl -s -X POST -H 'Content-Type: application/json' \
  -d '{"message_id":"m1","payload":"a,b,c,d,e","sep":",","max_segments":4}' \
  http://127.0.0.1:8766/api/messages
curl -s http://127.0.0.1:8766/api/messages/m1          # 前端按接口看 segment_count
curl -s http://127.0.0.1:8766/api/messages/m1/segments # 段元数据 + 对象 key
curl -s http://127.0.0.1:8766/api/messages/m1/segments/3   # 取最后一段原始字节
```

打开 `http://127.0.0.1:8766/` 是段数看板：提交报文、查看报文表的段数徽标、
点击报文浏览每个段的内容与对象 key。对象存储与数据库均为可替换的薄适配器
（`python/message_service.py` 的 `ObjectStore` / `MessageDB`），
线上把 `ObjectStore` 换成 S3/OSS 实现、把 sqlite 换成报文表即可，切分内核不变。

## 关键设计与取舍

1. **为什么旧路径四段要 ~5 µs**：旧 `perf3.split` 对 4 个段也要走
   `s.encode()` + 固定 64 容量指针数组 + C 内每段一次 `malloc/memcpy` +
   Python 侧每段一次 `ctypes.cast(...).value` 与 `decode`——N 段就有 N 次
   逐段封送和 N 块堆分配。新路径把“扫描 + 边界记账”融在一趟 C 遍历里，
   只回一张偏移表，段切片是调用方持有的纯 Python bytes 操作。
2. **封送计数是实测的，不是常量**：C 侧有 `p3_split_limit_stats` 调用账本；
   Python 测试包装绑定函数核对每次切分恰好 1 次内核调用、入参字节数等于整串；
   服务层 `MarshalLedger` 真实包装 ctypes 绑定记录调用参数，
   `marshal_crossings = 2 × 实际内核调用数`（整串交入 + 索引结果交回），
   逐段封送恒为 0。
3. **热绑定刻意不设 `argtypes`**：Python 3.12 的 argtypes 逐参转换在本机把
   一次 ctypes 调用从 ~130 ns 抬到 ~300 ns。热函数 `split_ends` 不设
   argtypes，所有实参由本模块按固定类型构造（bytes→`c_char_p` 零拷贝指针、
   受缓冲长度约束的整数、ctypes 数组→指针），并在高层入口做类型/范围校验
   （串长与上限拒绝超过 `uint32`）。需要完整类型检查的调用方可直接用
   `SplitIndex` / `split_limited`。
4. **内存口径**：切分机制自身的新增峰值缓冲只有偏移表 `4·k` 字节（内核不
   malloc）。四段 `k0..k3` 构造下表/串 = 16/11 = 1.454，是各档最紧的一档，
   仍 ≤ 1.5；段物化后的 `list[bytes/str]` 是交付结果（要进对象存储的内容
   本身），与旧实现“切分过程中逐段 malloc 的碎片堆”不是同一口径，
   验收报告中分别计量、不混算。
5. **可移植性**：AVX2 路径用 `__attribute__((target("avx2")))` +
   `__builtin_cpu_supports` 运行时分发，无 AVX2 的机器自动走等价标量内核；
   新模块单独以 `-O3` 编译（Makefile `FAST_OPT`），其余模板仍按原 `-O2`
   构建，旧函数行为不变。`MODE=asan make test` 可带 AddressSanitizer/
   UBSan 构建 C 测试。

## 文件地图

| 路径 | 作用 |
|---|---|
| `src/split_limit.c` / `include/split_limit.h` | 限段索引内核（标量 + AVX2 + 统计账本 + 旧风格对照参考） |
| `src/perf3.c` / `include/perf3.h` | 仓内原有六十余个慢实现模板（未改行为） |
| `python/perf3.py` | ctypes 绑定：新增 `split_ends/SplitIndex/split_limited/split_limited_bytes/split_n` |
| `python/message_service.py` | 报文服务层：`ObjectStore`、`MessageDB`(sqlite 报文表)、`MarshalLedger`、`split_message` |
| `server/app.py` | 标准库 HTTP 服务（接口 + 静态前端），默认 8766 |
| `server/static/index.html` | 前端段数看板 |
| `tests/test_split_limit.c` | C 侧 71 万项枚举/模糊/计时/零堆增长验收 |
| `tests/test_split_limit.py` | Python 契约测试（19 例，unittest） |
| `tests/test_message_server.py` | 服务层 + 真实 HTTP 端口端到端测试（7 例） |
| `bench/bench_split_limit.py` | 八条判据验收，产出 `artifacts/split_limit_acceptance.{json,md}` |
| `bench/bench.py` | 原有基线基准（`make bench` 先跑它） |
| `artifacts/split_limit_acceptance.json/.md` | 最近一次验收的完整证据与数值 |
