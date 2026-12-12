# mini-perf-lab3

字符串与切分，二十个慢实现 + ctypes 绑定 + 基线。

```
make test
make bench
```

## p3_strchr：字符首次出现位置（80M / 43 ms 硬 SLO）

题面五条硬判据，一条不落：

| # | 判据 | 实现保证 | 固化位置 |
|---|---|---|---|
| C1 | 返回位置上是该字符 | 只在字节区间 `[0, strlen(s))` 内做精确字节匹配，命中点即 `memchr` 返回处；测试对每个返回值复核 `buf[ret]==c` | `tests/test_strchr.c` 全部断言；`bench/bench_strchr_accept.py` 手工用例 C1 复核 |
| C2 | 它之前没有该字符（是第一次） | 从低地址向高地址的首次匹配，`memchr` 返回区间内第一个命中；绝不倒扫、不保留“最后一次” | 三次用例 `"abxcdxefxgh"` 必须返回 2（不是 8）；20 万组随机差分对拍朴素左扫 oracle；80M 规模用 `memchr(buf,c,ret)` 复核前缀无目标 |
| C3 | 字符不在串里返回 -1 | `memchr` 返回 NULL 即 `return -1`；空串、`c==0`（内容不含 NUL）、`s==NULL` 都返回 -1，不会把串长当结果 | 显式用例 + fuzz 中 `c=0` 全量覆盖 |
| C4 | 含两字节字符时位置按字节算 | 返回值是指针差（字节偏移），不做任何字符序号换算；字节扫描对 UTF-8/GBK 等编码天然成立 | `"ééx"`（UTF-8 `C3 A9 C3 A9 78`）找 `x` 返回 4（字符序号 2，正好差 2，复现采样现象）；GBK `"中文x"`（`D6 D0 CE C4 78`）返回 4 |
| C5 | 八千万不超过 43 ms | 一次 libc 向量化 `strlen` 定界 + 一次向量化 `memchr` 首匹配，无标量逐字节循环、无拷贝、无 malloc | C 专项 4 种 80M 形态 × 11 轮，best/median 都过 43 ms 才退出 0；Python 记分卡 9 轮留全样本并写 JSON |

> 采样到的三类故障——只出现一次时对、出现三次给最后一次、不在串里给串长——
> 分别对应“倒序扫描/只记录最后命中”和“循环走完把下标 n 当结果”。本实现是
> 正向首匹配，找不到统一返回 -1。“两字节字符导致位置与字符序号差两个”
> 则是把 Unicode 字符序号当成了字节偏移；本契约的位置口径固定为字节。

### API 契约

```c
int p3_strchr(const char *s, int c);
```

在 NUL 结尾字节串 `s` 的内容区间（不含结尾 NUL）里，从低到高找第一个
等于 `(unsigned char)c` 的字节，返回它相对 `s` 的字节偏移（`int`，
80,000,000 远小于 `INT_MAX`）；找不到或 `s==NULL` 返回 `-1`。

Python ctypes 绑定（`python/perf3.py`，导入即绑定好 argtypes）：

```python
import sys; sys.path.insert(0, "python")
import perf3

perf3.strchr("abxcdxefxgh", "x")          # 2  —— 第一次
perf3.strchr("hello", "z")                # -1 —— 不在串里
perf3.strchr("ééx", "x")                  # 4  —— 字节偏移（不是字符序号 2）
perf3.strchr("中文x".encode("gbk"), b"x")  # 4  —— bytes 入参，GBK 两字节汉字
perf3.strchr(b"abc\xff", 0xFF)           # 3  —— int 表示字节值 0..255
perf3.find_first_char("zzz", "z")        # 0  —— 同义别名
perf3._LIB.p3_strchr(b"abc", ord("c"))   # 2  —— 直接调 C 符号
```

`str` 入参按 UTF-8 编码成字节后搜索；`ch` 可以是单字符 `str`、0..255
的 int 或 bytes；多字节字符作为整体按字节序列首次定位，返回字节偏移。
类型不对抛 `TypeError`，字节值越界或空 needle 抛 `ValueError`。

### 计时口径

SLO 计量的是 **`p3_strchr` 这一次 C 调用本身**：80,000,000 字节缓冲
预先分配并填满、预热 2 轮，`clock_gettime(CLOCK_MONOTONIC)`（C 测试）或
`time.perf_counter`（记分卡，直接经 ctypes 调同一符号）只包住调用，
缓冲复用、不包含任何分配/编码。四种形态：`tail`（目标在末尾，整趟）、
`absent`（目标不存在，最长扫描）、`head`（目标在开头）、`mb2`（整串
两字节序列 `C3 A9` 铺满）。保留全部样本，门禁看 best 与 median
（max 受整机并行任务的调度抢占影响，原样留证但不做退出码条件）。

Python 高层 `perf3.strchr(str, ch)` 的端到端耗时另记
`metrics.wrapper_e2e_tail80m`：传 `str` 时每次要把 80M 字符编码成
新的 80MB bytes（大缓冲分配/缺页在本机就要约 35–45 ms），这部分不是
搜索成本，也不是题面 SLO 的计量对象；按字节计时请像 C 测试那样复用
预建的 `bytes`/缓冲。

### 验证命令

```bash
make clean && make            # 零 warning 构建 libperf3.so / test_perf3 / test_strchr
make test                     # 原冒烟测试 + test_strchr（含 20 万差分与 80M 门禁）
make test-strchr               # 只跑字符首现专项
make bench-strchr-accept       # Python 记分卡 -> artifacts/acceptance_strchr.json
make MODE=asan test-strchr     # ASan+UBSan 构建下跑同一套断言
```

本机 AMD Ryzen 7 9700X / WSL2 Ubuntu 24.04 / gcc 13 `-O2`、16 核且
同机有大批并行基准（load 一度 40）时，`test_strchr` 多轮实测
（80M，11 轮样本）：

| 形态 | SLO | best | median | 观测 max |
|---|---:|---:|---:|---:|
| tail（目标在末尾） | 43 ms | ~3.6 ms | ~4.1 ms | 4.9 ms |
| absent（不存在） | 43 ms | ~3.6 ms | ~4.1–5.5 ms | 13.4 ms（调度尖峰） |
| head（目标在开头） | 43 ms | ~2.0 ms | ~2.1–2.8 ms | 4.1 ms |
| mb2（两字节序列铺满） | 43 ms | ~3.3–5.0 ms | ~3.5–6.2 ms | 8.9 ms |

相对 43 ms 门禁有 5 倍以上的中位余量；ASan/UBSan 构建下全部断言
同样通过、无 sanitizer 报告。C 专项完整输出在
`artifacts/evidence_test_strchr.txt`，结构化记分在
`artifacts/acceptance_strchr.json`。
