# mini-perf-lab3

字符串与切分，六十余个慢实现 + ctypes 绑定 + 基线。

```
make test        # 原有冒烟 + 哈希专项 C/Python 验收（全部退出码非 0 即失败）
make bench       # 原始小串基线（bench/bench.py）
make bench-hash  # 长串哈希八条约束完整验收：纯 C 档位 + Python 判定表
```

## 长串哈希：去掉量长度的第二遍（FNV-1a 32，服务端索引路径）

旧 `p3_hash_fnv` 先 `p3_strlen(s)` 把整条串量一遍，再从头跑 FNV 循环——
每条串在内存上走两遍，量长度那段在慢路径采样里约占四成时间，串越长
两遍差距越明显（题面采样：1 MiB 28 ms → 100 MiB 2.8 s）。哈希结果落
数据库索引表、前端按接口看桶号，要求结果与逐字节实现**逐位一致**、
空串等于 FNV 偏移基值。

### 改动

- `src/perf3.c` / `include/perf3.h`
  - 新增 `p3_hash_fnv_len(const void *data, size_t n)`：长度由调用方
    显式给出，函数体内只有**一个**以 `n` 为界的字节循环，即 FNV-1a 32
    唯一核心（初值 `P3_FNV1A_OFFSET_BASIS_32 = 2166136261`，素数
    `16777619`，unsigned 自然模 2³²）。无 `strlen` 预扫、无任何堆分配，
    临时状态只有一个 `unsigned`，堆占用 O(1) 且与串长无关。
  - `p3_hash_fnv(s)` 改为 `return p3_hash_fnv_len(s, p3_strlen(s))`，
    旧 NUL 结尾 ABI 与所有既有调用结果不变。
  - 新增 `p3_hash_fnv_batch(ptrs, lens, out, n)`：整批一次调用处理 N 条串，
    结果写入调用方数组；每条串恰好一遍、零分配。
- `python/perf3.py`
  - `hash_fnv(s)` / 新增 `hash_fnv_len(data)`：编码后长度 O(1) 显式传入，
    不再让 C 侧量长度。`str` 入口优先经 `PyUnicode_AsUTF8AndSize` 取
    CPython 内部 UTF-8 指针**零拷贝**进 C（纯 ASCII 直接用内部一字节缓冲；
    非 ASCII 用解释器缓存的 UTF-8），拿不到时回退 `s.encode()`，两条路径
    喂给 C 的字节完全相同。
  - 新增 `hash_fnv_batch(strings)`：整批只发起**一次** ctypes 调用——
    指针数组 + 长度数组入（字符串字节不复制，只传指针），`uint32` 结果
    数组出；数组大小只取决于条数，与单条串长无关。
  - 新增 `bucket_fnv(s, nbuckets=1024)`：索引表/前端桶号 `hash % nbuckets`。

### 八条约束与证据（`make bench-hash` 可复现，min-of-N 并预热）

| # | 约束 | 验证手段 | 本机实测（Ryzen 7 9700X / WSL2 / gcc 13.3 -O2 / Py 3.12） |
|---|------|----------|------|
| 1 | 一兆整批只过两次封送 | `tests/test_hash_py.py` 动态包装计数 + AST 断言生产函数仅 1 个 FFI 调用点；`bench/bench_hash_accept.py` 跑 1024×1 KiB=1 MiB 整批 | 整批 FFI 计数=1（对照逐条 64 次=64）；整批含建数组 best ≈ 1.05 ms |
| 2 | 1 MiB 算完 ≤ 1.5 ms | 验收表 1 MiB 档 best/min-of-N；`tests/bench_hash_c.c` 纯 C 锚点 | bytes 热入口 ≈ 0.82 ms；str 零拷贝入口 ≈ 0.84 ms（余量约 1.8×） |
| 3 | 100 MiB ≤ 150 ms | 同上 100 MiB 锚点；单次调用分布另测 | bytes ≈ 83–87 ms；str ≈ 85 ms；9 次单发最大 102 ms |
| 4 | 与逐字节算完全一致 | C：`tests/test_hash.c` 独立 oracle + 标准向量 + 28 种边界长度/随机全字节/内嵌 NUL/300 条 c-string；Py：`tests/test_hash_py.py` 独立 Python oracle 1100+ 断言（含 1 MiB） | 全部逐位相等；`"abc"=0x1a47e90b`、`"hello world"=0xd58b3fa7` |
| 5 | 空串是偏移基值 | C/Py 双侧断言 `p3_hash_fnv_len("",0)==hash_fnv_len(b"")==2166136261(0x811c9dc5)` | PASS；空串 1024 桶桶号 453 |
| 6 | 算的期间只走一遍串 | C 核心单循环（源码结构断言无 `strlen`）；`tests/test_hash.c` guard-page：数据贴页尾、次页 `PROT_NONE`，越界预扫必 SIGSEGV | 源码断言 + guard-page 全档通过；ASan/UBSan 构建亦干净 |
| 7 | 堆占用不随串长增长 | `tests/test_hash_alloc.c` 链接期拦截 malloc/calloc/realloc/free，哈希窗口计数；bench 用 `mallinfo2.uordblks` 看每档增量 | 1 MiB 单串与 128×8 KiB 批量窗口 `allocs=0 maxblock=0`；七档 heapΔ 全 0 |
| 8 | 1→100 MiB 逐档放大达标 | `bench/bench_hash_accept.py` 档位 1/2/5/10/20/50/100 MiB，按 1.5 ms/MiB 线性预算逐档判定；C 微基准同档 | 七档全 PASS，吞吐恒定 ≈ 0.79–0.84 ns/byte，严格线性 |

`make test` 会依次运行原有 `test_perf3` 冒烟、`test_hash`、`test_hash_alloc`
与 `python3 -I tests/test_hash_py.py`；任一失败目标返回非零。
`tests/bench_hash_c.c` 是不含 Python/封送成本的纯 C 档位微基准，
`make bench-hash` 会先跑它再跑 Python 八条判定。
