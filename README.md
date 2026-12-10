# mini-perf-lab3

字符串与切分，二十个慢实现 + ctypes 绑定 + 基线。

```
make test            # C 单元测试（含 RLE 解码 13 项）
make bench           # 旧基线
make test-rle        # Python 绑定/正确性测试
make bench-rle       # RLE 解码验收基准（逐条核对验收标准）
make MODE=asan test  # ASan + UBSan 内存安全测试
```

## 高性能游程解码（第三批）

服务端编解码路径用：压缩表存 RLE 串，按批解码。C 实现在 `src/perf3.c`，
ctypes 绑定在 `python/perf3.py`。

### C 接口

| 接口 | 用途 |
|---|---|
| `p3_rle_decode_alloc(src, n, &len)` | 一次调用：单遍增长解码，末尾 `realloc` 收缩到精确尺寸；返回 malloc 缓冲，用 `p3_free` 释放 |
| `p3_rle_decode_n(src, n, out, cap)` | 解码进调用方预分配缓冲，零 malloc；cap 不足返回 `(size_t)-1` |
| `p3_rle_dst_len(src, n)` | 只算输出长度，不解码不分配 |
| `p3_usable_size(p)` | 缓冲在分配器里的真实占用（内存验收用） |
| `p3_rle_decode(s, out, cap)` | 旧 NUL 结尾接口，已一并优化，行为保持 |

设计要点：

- **单遍解析**：数字只解析一次（旧实现两遍：先 `strlen` 再解码）。
- **手写数字判定** `(unsigned)(c-'0') > 9`，不走带 locale 的 `isdigit`。
- **长 run 用 `memset`**（run >= 16），短 run 展开写。
- **零计数段天然跳过**：run=0 时不产生任何字节。
- **二进制安全**：带长度接口不靠 `strlen`，字面字节可以是 NUL / 0xFF。
- **内存红线**：增长期容量按 2 倍扩，结束 `realloc` 收缩；收缩后
  `malloc_usable_size / 输出长度 <= 1.01`。

### Python 接口

```python
import perf3
perf3.rle_decode(b"3a3b0x2c")          # -> b"aaacc"，整批一次封送，返回 bytes
view, buf = perf3.rle_decode_into(     # 服务端主路径：缓冲跨批次复用
    data, out_cap, out=reuse_buf)      # 零 malloc、零回拷，延迟最低
perf3.rle_dst_len(data)                # 只算长度
perf3.rle_decode_py(data)              # 纯 Python 参考实现（加速比基线）
```

无内嵌 NUL 的输入走 `c_char_p` 零拷贝快路径；含 NUL 自动切 ubyte 指针缓冲。

### 验收结果（本机 WSL2，gcc 13 -O2）

| 标准 | 结果 |
|---|---|
| 一整份只过两次封送 | 一次 C 调用（入参/出参各一次） |
| 解 2400B <= 2 us | 预分配复用路径 ~1.9 us |
| 1MB <= 500 us | ~200 us |
| 加速比 >= 20x | 2400B ~65x，1MB ~110x（对纯 Python） |
| 逐字节一致 | 多分布 + 2 万随机样本全过 |
| 零计数段跳过 | 通过 |
| 额外内存 <= 1.5x 输出 | 复用路径 1.00x；alloc 收缩后 1.003x |
