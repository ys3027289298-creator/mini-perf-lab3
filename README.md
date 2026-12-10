# mini-perf-lab3

字符串与切分，二十个慢实现 + ctypes 绑定 + 基线。

```
make test       # 正确性（含 2000 组随机往返、全 256 字节、内嵌 NUL、截断、畸形转义）
make bench      # Python 基线对比
make bench-url  # 纯 C 微基准（剥离 ctypes 封送，量编码本身的裸吞吐）
```

## 快速百分号编码

保留字符 `A-Z a-z 0-9 - _ . ~` 原样输出，其余每个字节输出 `%XX`（大写两位
十六进制），编出的结果能用同一套解码还原。

- `p3_url_encode_fast(src, n, out, cap)` / `p3_url_decode_fast(...)`：长度显式，
  支持内嵌 `NUL`（旧 `p3_url_encode` 靠 `strlen` 取长，遇 `0` 会截断）。
- `p3_url_encoded_len(src, n)`：编码所需字节数（不含结尾 NUL）。
- 旧的 NUL 结尾字符串接口 `p3_url_encode/decode` 保留，改为薄包装，语义不变。

实现按 CPU 特性运行时分派，编码语义完全一致：

| 路径 | 触发条件 | 做法 |
|---|---|---|
| AVX-512 VBMI/VBMI2 | Zen4+/IceLake+ | 8 字节子块 + 256 项 `vpermb` 置换表（常驻 L1），4 块展开；hex 用 `pshufb` nibble 查表 |
| AVX2 / SSE2 | x86-64 通用 | 向量无符号范围分类，保留段整块 `memcpy`，转义点标量补 `%XX` |
| 标量 | 其余架构 / 紧缓冲 | 256 项分类表 + 一次写两字节 hex |

向量指令按整向量 load/store，会越过有效数据/缓冲尾部访问，因此输入太短或
输出缓冲没有余量（要求 `cap >= 3n+32`）时自动退回标量，保证任何缓冲大小都
不越界；容量不足时按旧语义截断。

### 实测（AMD Ryzen 7 9700X，gcc 13 -O2）

这是 1→3 倍的“数据相关变长展开”，输出位置依赖逐块累计，无法像定宽变换那样
无限向量化，工程上限约 2–2.5 GB/s（输入）。

| 输入 | 本库（纯 C） | Python `urllib.parse.quote` |
|---|---|---|
| 4800 字节，~15% 转义 | ~1.9 µs | ~85 µs |
| 10 MB，~13% 转义 | ~5.6 ms（1.86 GB/s） | — |

经 ctypes 端到端（含封送）对 `urllib.parse.quote` 约 **27–32 倍**加速，输出
与 `urllib.parse.quote(data, safe='')` 逐字节一致。
