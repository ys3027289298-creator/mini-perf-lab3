# mini-perf-lab3

字符串与切分，二十个慢实现 + ctypes 绑定 + 基线。

```
make test
make bench
```

## p3_append：缓冲区追加（20M / 40M 硬 SLO）

任务要求的五条硬判据，一条不落：

| # | 判据 | 实现保证 | 固化位置 |
|---|---|---|---|
| C1 | 追加后长度等于两段之和 | `n=strlen(dst)`、`m=strlen(src)`，返回 `n+k`，`k` 为按字节精确的拷贝数 | `tests/test_append.c` 全部 1515 项断言；Python 记分卡 637 组长度网格 + 30000 组随机差分 |
| C2 | 追加空串时输出等于原串 | `m=0` 时不拷贝，只在原终止位写 `'\0'`；返回 `n`（**不**把终止符计入长度） | 点名用例 + 20M 原串空追加逐字节相等检查 |
| C3 | 原串内容一个字符都没动 | 只写 `dst+n .. dst+n+k` 与新终止符，`dst[0..n-1]` 前缀从不改写；`src` 为 `const`，`memcpy` 只读 | 1MiB 前缀快照 `memcmp`；ASan/UBSan 全量跑过 |
| C4 | 两段都为空时输出为空 | `n=m=0` → `dst[0]=0`，返回 0 | 显式用例 + ctypes 缓冲层用例 |
| C5 | 20M ≤ 27 ms、40M ≤ 54 ms | libc 向量化 `strlen` + 运行时向量 `memcpy`，整段按字节搬运，没有“按对循环 + 漏尾字节”的奇偶缺陷 | C 测试内 4 种形态 × 9 轮，**每一轮**都过 SLO 才退出 0；`bench/bench_append_accept.py` 出 JSON |

> 题面采样到的三类故障——追加长度偶数对、奇数少一个、空串长度多一——
> 分别对应“按 2 字节/字配对循环却不处理奇数尾”和“把终止符算进返回
> 长度”。本实现不做任何按宽度的配对循环：`memcpy(dst+n, src, k)` 的
> `k` 就是精确字节数，0/奇/偶/任意字长边界行为完全一致。

### API 契约

```c
size_t p3_append(char *dst, size_t cap, const char *src);
```

`dst` 是容量 `cap` 字节的缓冲区（`cap` 含终止符），其中原有一条
NUL 结尾串；`src` 也是 NUL 结尾串。返回追加后的**字符数**（不含
NUL）。空间不足时按 `cap-1-n` 截断并始终写终止符；`cap==0` 或
NULL 入参安全返回 0。Python 绑定 `perf3.append(a, b)` 接受 `str`
（UTF-8）或 `bytes`，返回精确长度的 `bytes`。

### 验证命令

```bash
make clean && make            # 零 warning 构建 libperf3.so / test_perf3 / test_append
make test                     # 原冒烟测试 + test_append（含规模 SLO 门禁）
make bench-append-accept      # Python 记分卡：差分 + 计时，写 artifacts/acceptance_append.json
make MODE=asan test-append    # ASan+UBSan+LeakSanitizer 真实插桩构建并运行
```

`make bench-append-accept` 的 JSON 顶层为
`{"task": "p3-append-fast", "all_ok": true, "checks": [...], "metrics": {...}}`，
C 专项测试完整输出保存在 `artifacts/evidence_test_append.txt`。

### 计时口径与实测

SLO 计量的是 **`p3_append` 这一次 C 调用本身**：缓冲区预先分配并填满、
预热 2 轮，正式 9 轮中每轮在计时外把 `dst` 复位成原串，`clock_gettime
(CLOCK_MONOTONIC)` 只包住调用；保留全部样本并报告 min/median/max，
门禁是 9 轮最大值也不超过阈值（不是只留最快的一次）。两种形态：

- `tail`：N 字符原串 + 64 字节追加段（对应“原串两千万”的扫描主导场景）；
- `pair`：N 字符原串 + N 字符追加段（两段等大，搬运量最大的场景）。

本机 AMD Ryzen 7 9700X / WSL2 Ubuntu 24.04 / gcc 13 `-O2` 上，
`make test` 与记分卡多轮运行（含同机其他批量基准把 load 打到 10–19
的争用窗口）全部通过，典型中位数与观测到的最差单轮：

| 形态 | SLO | 典型 median | 争用下最差单轮（多次运行） |
|---|---:|---:|---:|
| 20M + 64B tail | 27 ms | ~0.7 ms | 13.6 ms |
| 20M + 20M pair | 27 ms | ~3.5–4.6 ms | 13.7 ms |
| 40M + 64B tail | 54 ms | ~1.5 ms | 4.7 ms |
| 40M + 40M pair | 54 ms | ~7–10 ms | 28.1 ms |

ASan/UBSan/LeakSanitizer 构建下 1515 项断言同样全过、无任何
sanitizer 报告，计时门禁仍达标。`metrics.wrapper_e2e` 另记
`perf3.append` 高层绑定端到端耗时（含缓冲区分配、ctypes 封送与
结果拷出），它不是题面 SLO 的计量对象。
