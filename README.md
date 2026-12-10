# mini-perf-lab3

字符串与切分，二十个慢实现 + ctypes 绑定 + 基线。

```
make test      # 原有 test_perf3 + 严格百分号解码 test_url_dec（30 万差分 + 稠密扫描 + guard page）
make bench     # 原有五项基线 + URL 解码段（正确性断言 + 6.4M 对照）
make bench-url-dec   # C 裸基准：旧 p3_url_decode vs 新严格内核 vs 探路，多轮 min/median
make heap-url  # malloc 插桩内存账：内核零分配、alloc 恰为 k+1、10 万次无泄漏
make bench-accept    # 15 项验收记分卡 -> artifacts/acceptance_url_decode.json
make test MODE=asan  # ASan/UBSan 全量（已验证通过）
```

## 严格百分号解码（性能任务交付）

任务书：640 万字符编码串、10 MB ≤ 3 ms、单次 ≤ 1 µs、比现状快 20×、
非法十六进制 / 不成对 `%` 返回失败、额外内存 ≤ 输出一成、输入不变、
结果与原始串逐字节一致。

新增独立模块（不改动仓库原有慢实现与基线，旧 `p3_url_decode` 保留为对照）：

- `include/p3_url_dec.h` / `src/p3_url_dec.c`
  - `p3_url_dec_decode(s, n, out, cap, &len)`：状态码
    `P3_URD_OK / EINVAL / ENOSPC`；长度显式、可含 NUL、输入 const。
  - `p3_url_dec_length(s, n)`：只校验 + 精确计数（精确尺寸分配的第一遍）。
  - `p3_url_dec_alloc(s, n, **out, &len)` / `p3_url_dec_free`：
    内部探路后按 `k+1` 精确分配唯一输出缓冲。
  - `p3_url_decode_strict_n` / `p3_url_decode_strict`：仓库风格 size_t +
    `P3_URL_DEC_ERR_INVALID/NOSPACE` 哨兵包装。
  - 内核三层：标量严格回退（字面游程 memcpy）、AVX-512 VBMI/VBMI2/BW
    双 64B 块（128 项查表 + `permutex2var` 解两个半字节并判合法性、
    `VPCOMPRESSB` 把 `%HH` 三元组压成 1 字节）、构造函数运行时分发；
    跨块孤儿转义用 carry 掩码在下一块压缩时抑制，每块走完整向量路径；
    无堆分配，唯一静态数据是两张查表。
  - 构建对 `p3_url_dec.o` 使用 `-O3 -march=native`（函数级 target 属性
    保证在不支持 AVX-512 的机器上仍可编译并回退标量）。
- `python/perf3.py`：新增 `url_decode(bytes) -> bytes`（严格，非法抛
  `UrlDecodeError`，精确分配路径）、`url_decode_len`、`url_decode_into`
  （复用 bytearray）、`url_decode_legacy`（基线对照）。
- `tests/test_url_dec.c`：手工语义用例、30 万随机/变异差分、稠密尺寸
  扫描（含块边界/循环过渡点）、cap/NUL/内嵌 NUL/输入不变、页边界
  guard page。
- `tests/bench_url_dec.c`：C 微基准，输出 `URDBENCH` / `URDBENCH_RATIO`。
- `tests/heap_check_url_dec.c`：malloc 拦截的分配计数/尺寸/存活账。
- `bench/bench_url_decode_accept.py`：15 项验收记分卡，写
  `artifacts/acceptance_url_decode.json`；证据见 `artifacts/`。

本机（Ryzen 7 9700X / AVX-512，共享机器多轮 min 口径）典型结果：
6.4M 混合语料 C 内核 ~0.38–0.51 ms（对仓库基线 ~8.3–11.7 ms，
专用 C 基准加速 ≥ 21×）；10M 内核 ≤ 0.87 ms、Python 精确分配端到端
≤ 2.14 ms（预算 3 ms）；小串 ctypes 内核最佳 ~0.5 µs；
对同语义纯 Python 严格解码 ~220×；新路径额外 C 内存 = 1 字节/输出
（~0.00003%），旧 n+1 缓冲对照超额 ~79%。
