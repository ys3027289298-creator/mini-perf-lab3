# mini-perf-lab3

字符串与切分，二十个慢实现 + ctypes 绑定 + 基线。

```
make test
make bench
```

## 第三批：二进制 PackBits 风格 RLE

旧 `p3_rle_encode` 是文本格式（`snprintf` 十进制计数）、依赖 `strlen`、非二进制安全、
逐条走 ctypes 封送。第三批在 `src/perf3.c` 增加二进制 RLE，面向服务端编解码路径：

- 字节安全：输入输出都是带长度的字节缓冲，支持含 `\0` 的任意字节域；
- 单趟 O(n)、C 侧零 malloc；重复段按字（8 字节）扫描；
- 整批一次封送：`p3_rle_encode_bin_batch` / `p3_rle_decode_bin_batch`；
- 最坏输出长度 `p3_rle_bin_maxlen(n) = n + ceil(n/3)`，对所有 n>=2 严格 < 1.5n
  （run 长度 <3 时不发重复块、并入字面量，保证每块至少 3 字节）。

### 帧格式

每个块 1 个头字节 `h`：

| h（unsigned） | 含义 |
|---|---|
| `0..127` | 字面量块，后随 h+1 个原样字节（1..128） |
| `129..255` | 重复块，后随 1 字节，重复 257-h 次（3..128；run<3 走字面量） |
| `128` | 保留，解码报错 |

全不同字节时每块只付 1 个头字节，输出严格大于输入但膨胀不超过 1/128。
缓冲不足或输入截断统一返回 `(size_t)-1`。

### Python 接口（`python/perf3.py`）

- `rle_bin(data)` / `rle_bin_decode(data, orig_len=None)`：单条 bytes；
- `rle_bin_view(bytearray)`：零拷贝入口，服务端缓冲直接给 C 读；
- `rle_bin_batch(items)` / `rle_bin_decode_batch(items, orig_sizes=None)`：
  整批各一次封送，返回每条压后 bytes，长度即前端展示的每批压后长度。

### 测试与基准

```
make test        # C 单元测试（含 2000 组随机模糊）+ 原有测试
python3 -I tests/test_rle_bin.py
make bench-rle   # C 热路径（clock_gettime 中位数）+ Python 封送/批量/内存 + 指标验收
```

验收口径：耗时/带宽/提速按 C 热路径（服务端编解码实际所在）；
Python 端到端数字含不可消除的封送与内存复制，作为分层参考一并输出。
