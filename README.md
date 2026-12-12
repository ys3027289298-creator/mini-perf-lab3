# mini-perf-lab3

字符串与切分，二十个慢实现 + ctypes 绑定 + 基线。

```
make test
make bench
```

## 全部替换 `p3_replace_all`

实现：`src/perf3.c`，ctypes 绑定：`python/perf3.py::replace_all`。
语义：从左到右、不重叠，与 `str.replace` 一致（`"aaa"` 把 `"aa"` 换成
`"b"` 得 `"ba"`）；`from` 为空时原样返回。

五项硬约束（详见 `bench/bench_replace_accept.py`）：

1. 串里所有该字符（子串）都被换掉，不只第一个；
2. 换完之后长度等于该有的长度（返回值与结果串一致）；
3. 换的比原串长时长度跟着变长；
4. 换的为空时长度变短，命中全部删掉；
5. 单次替换 <= 9 us，一千万字符 <= 900 ms（纯 C `-O2` min 口径）。

```
make test                  # 功能 + 边界 + 金丝雀 + 3 万随机差分
make bench-replace         # 纯 C 微基准（REPLBENCH 行）
make bench-accept-replace  # Python 验收记分卡，结果落 artifacts/acceptance_replace_all.json
make MODE=asan test        # ASan/UBSan 下跑内存与 UB 正确性（性能预算只对 plain 成立）
```

内核分两条路径：`to` 不比 `from` 长时就地单趟（写指针永不越过读指针，
零分配）；`to` 更长时先落临时缓冲再整体拷回，`cap` 不够时截断。
