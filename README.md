# mini-perf-lab3

字符串与切分的性能实验仓库：六十余个“慢实现”C 模板 + ctypes 绑定 + 基线
基准（`src/perf3.c` / `python/perf3.py` / `bench/bench.py`）。

本轮（perf lab 4）在同一套工程范式上解决题面的**上报串数字判定与两路分流**
问题：把一条 60 字符串的数字判定从 Python 级的 ~1.1 µs 压到**个位数纳秒**，
把一百万条的批量判定压到**几毫秒**，并把“读上报文件 → 判定 → 服务端/入库
两条路径 → 报表统计”做成可执行、可对账、带 SLA 门禁的完整链路。

```bash
make test          # C 断言（271 项，含 300 万条差分）+ Python 验收（144 项断言，含 SLA 子进程门禁）
make bench         # 旧基线 bench.py + numcheck 专项（写 artifacts/numcheck_bench.json）
make num-pipeline # 生成/读取 data/report_numbers.txt -> 两路管道 -> artifacts/pipeline + data/num_ingest.db
bash scripts/verify.sh   # 一键全门禁（clean -> test -> bench -> pipeline）
make MODE=asan test      # ASan+UBSan 的 C 套件（本轮已跑：271 checks 0 failures，无 sanitizer 报告）
```

## 题面要求与实测证据

环境：WSL2 Ubuntu 24.04，Linux 6.18，AMD Ryzen 7 9700X（16 逻辑核），
gcc 13.3（`-std=c11 -O2`，numcheck 两个 TU 额外 `-O3`，AVX2 TU 加 `-mavx2`），
Python 3.12.3，ctypes。所有数字均为本机真实运行，日志在 `artifacts/`。

| # | 题面要求 | 实现与测量 | 实测（best-of-N） | 门禁 |
|---|---|---|---|---|
| 1 | 判一次 ≤ 20 ns（60 字符串） | `nc_is_number_n` 公共符号 → AVX2 快核（运行时分发，无 AVX2 回退标量）；C 基准 5 轮最佳 | **4.0–5.7 ns/次**（固定全数字热串 4.0–6.0） | `gate_single=PASS`（阈值 20） |
| 2 | 一百万条 ≤ 20 ms | `nc_classify_lines` 单遍 AVX 融合内核，一次 ctypes 调用处理 61 MB / 100 万行；C 基准 9 轮最佳 | **6.1–9.7 ms**（安静窗口 6.1–6.9，中位 ~7） | `gate_batch1m=PASS`（阈值 20） |
| 3 | Python 侧同样达标 | `bench/bench_numcheck.py` 直接计时一次 ctypes 1M 调用（7 轮最佳，含独立预言机对账） | **6.2–6.8 ms**（共享机高负载窗口最差 9.4 ms） | `py_ctypes_batch_1m_ms_le_20=PASS` |
| 4 | 比现在快 50 倍 | 旧 Python 逐字符判定 60 串本机空闲 ~0.9–1.1 µs（与题面 1.1 µs 一致）；新 C 核 ~4.8 ns | 空闲口径 **≈ 200–230×**；验收脚本同轮比值在共享负载下为 565–843×（Python 基线被调度拉长） | `speedup_vs_python_ge_50=PASS` |
| 5 | 带正负号判对 | `+123 / -456 / +3.14 / -.5 / +.5 / -1.` 等 18 个真用例 | 全过；与旧 `p3_is_number`、Python 预言机三方一致 | `tests/test_numcheck.py [A]` |
| 6 | 带一个小数点判对 | `3.14 / 0.0 / 1. / .5 / ±x.y` | 全过；允许多个? 不——两个小数点判假 | 同上 |
| 7 | 空串、带字母判假 | `"" / abc / 1e3 / 0x1F / NaN / 1a` 等 26 个假用例 | 全过 | 同上 |
| 8 | 堆占用为零（判定热路径） | numcheck 热函数无 `malloc`/无 `strlen` 预扫；批量缓冲与 verdict 数组由调用方提供；统计走调用方结构体 | C 代码可审计；ASan+UBSan 271 项通过、零报告 | `artifacts/numcheck_asan.log` |
| 9 | 一万条故事规模 | 确定性生成 `data/report_numbers.txt`（10000 条，固定配额，575 KB） | 旧 Python 逐条判定空闲 ~9–11 ms（题面“判定占一成”≈11 ms 吻合）；新 C 富批量（含标签统计）~1.1–1.6 ms | `story_10k_oracle_agree=true` |
| 10 | 判完分两条路 + 报表统计 | 真→服务端 TSV 收件箱（含 FNV 指纹）；假→SQLite `ingest_records`（含原因）；`report.json` + `pipeline_report` 表统计 | 7800 真 / 2200 假（空 250、字母 1100、多小数点 400、裸符号 150、空白 200、其他 100），`server+db=10000` 对账成立 | `tests/test_numcheck.py [D]` |

> 共享评测机上还有其他任务会话，单次运行数字会随负载波动；所有 SLA 计时都取
> 多轮**最佳**（C 单次 5 轮、C 1M 批量 9 轮、Python ctypes 1M 7 轮），门禁阈值
> 仍为题面原值 20 ns / 20 ms / 50×，不放宽。各次运行的原始 `NCBENCH` 行见
> `artifacts/numcheck_bench.log` 与 `artifacts/numcheck_test.log`，结构化结果见
> `artifacts/numcheck_bench.json`。

## 判定口径（与仓库原有 `p3_is_number` 逐字节同口径）

```
数字串 = 可选的一个正负号（只能在首字节）
       + 若干 ASCII 数字
       + 至多一个小数点（位置不限："1.5"、"1."、".5" 都合法）
       + 至少一个数字
```

因此 `""`、`"+"`、`"-"`、`"."`、`"1.2.3"`、`"1a"`、`"abc"`、`"1e3"`、
`"0x10"`、`" 12"`、含非 ASCII 字节一律判假；`"+123"`、`"-456"`、`"3.14"`、
`"-0.5"`、`"+.5"`、`"1."` 判真。不接受指数/NaN/Inf/十六进制——题面明确
“带字母判假”。该口径由 **300 万条随机串（含任意字节 0x01–0xFF、长度 0–95）
三方差分**（AVX2 快核 / 标量富扫描 / 旧 `p3_is_number`）零分歧保证，另有
20 万条随机批量在“AVX 单遍内核 vs 标量富批”之间逐条对账。

## 为什么能到纳秒 / 毫秒

1. **消灭逐条 ctypes 封送**：一次 Python→C 调用的边界开销就有 ~200–300 ns
   （见基准里的 `逐条 ctypes 调用`），逐条判 60 串不可能进 20 ns。管道与
   基准都改成**整份文件一次调用** `nc_classify_lines(_ex)`，Python 侧只做
   一次封送。
2. **AVX2 单遍融合内核**（`src/numcheck_avx2.c`，`-mavx2`）：每个 32 字节
   向量用无符号偏置区间比较一次求出 数字/小数点/符号/非法 四类 `movemask`，
   60 字符热串走“首块 + 末向量高 28 车道”恰好两条向量覆盖、尾部不回退标量；
   批量内核更进一步——同一趟向量扫描同时求**换行掩码**，在向量内按 `\n`
   位切分记录并累加类计数，每个字节只读一次（旧“标量扫行界 + 逐行再判定”
   要读两遍，光行界扫描就在 61 MB 上花 ~13 ms）。
3. **运行时分发 + 标量回退**：公共入口 `nc_is_number_n` / `nc_classify_lines`
   用 `__builtin_cpu_supports("avx2")` 选择 AVX2 或 `src/numcheck.c` 的融合
   标量内核；短缓冲（<64 B）与不支持 AVX2 的机器走标量，任何输入都正确。
4. **热路径零分配、零 `strlen` 预扫、零 `ctype`**：长度显式；统计写入调用方
   结构体；verdict/label 数组由 Python/C 调用方分配。堆采样“一直是零”由
   设计保证，并经 ASan/LSan 套件验证。
5. **正确性网**：SWAR/ SIMD 最容易在任意字节和边界（32/64 车道、CRLF、
   空行、结尾无换行、cap 截断）出错，因此 C 侧有 271 项断言 + 300 万差分，
   Python 侧有 144 项断言 + 5 万随机差分 + 1 万交付语料全量预言机对账。

## 两条处理路径与产物

```
data/report_numbers.txt (10000 行, 一行一串; scripts/gen_report.py 固定种子生成)
        │  python/num_pipeline.py
        ▼  一次 ctypes: nc_classify_lines_ex → verdicts[10000] + labels + nc_stats_t
        ├── 判真 7800 ──► ServerRoute  服务端路径
        │                  artifacts/pipeline/server_path.tsv
        │                  列: line_no, shape, fnv32(仓库 C FNV), raw
        │                  （服务端收件箱 + 指纹聚合 fnv_checksum）
        └── 判假 2200 ──► DatabaseRoute 入库路径
                           data/num_ingest.db :: ingest_records
                           (input_path, line_no, raw, label, reason, received_at)
                           主键 (input_path, line_no)，重复运行幂等
        报表: artifacts/pipeline/report.json（计数/形态/原因/两路/耗时/对账）
              并写入 SQLite pipeline_report 表
```

- 上报格式：纯文本一行一条（LF/CRLF，空行=空串记录，结尾换行只作终止符不产生
  幽灵空行）；也支持 JSON `{"records": [...]}` / `{"strings": [...]}` /
  `{"items": [...]}` 或顶层数组。
- 对账不变量：`server_rows + db_rows == records`；服务端行号恰为全部判真行号；
  入库行号恰为全部判假行号；每行 raw 再经独立 Python 预言机复核。
- 重新生成数据：`python3 scripts/gen_report.py`（可 `--n 1000000 --out ...`
  造百万行文件；1M SLA 基准默认在内存造数，不往仓库放 61 MB 文件）。

## 新增/改动文件

| 文件 | 作用 |
|---|---|
| `include/numcheck.h` | 快核 API、形态/原因标签枚举、`nc_stats_t` 布局 |
| `src/numcheck.c` | 标量热核、富扫描标签、`_ex` 融合批量、公共分发 |
| `src/numcheck_avx2.c` | AVX2 单次判定 + 单遍融合批量（9 轮基准口径） |
| `python/numcheck.py` | ctypes 绑定（`NCStats` 结构、`is_number`、`classify_lines(_ex)`） |
| `python/numdata.py` | 确定性语料/分类配额、独立 Python 预言机、旧慢判定 |
| `python/num_pipeline.py` | 上报文件 → 批量判定 → 服务端 TSV / SQLite / 报表 |
| `scripts/gen_report.py` | 生成 `data/report_numbers.txt` + manifest |
| `scripts/verify.sh` | 一键全门禁 |
| `tests/test_numcheck.c` | 271 项 C 断言 + 300 万三方差分 + 20 万批量对账 |
| `tests/test_numcheck.py` | 144 项 Python 验收（含 CLI/CRLF/JSON/SLA 子进程） |
| `bench/bench_numcheck.py` | SLA 基准、50× 对照、写 `artifacts/numcheck_bench.json` |
| `Makefile` | 新增 numcheck 对象/测试/基准目标与 `num-bench`/`num-pipeline` |

原有 `p3_*` 六十余个函数、`tests/test_perf3.c` 冒烟程序与 `bench/bench.py`
基线保持不变，`make test` 会先跑原 C 冒烟再跑新套件。

## 证据日志

- `artifacts/numcheck_test.log` —— 官方 `make test` 完整输出（C 套件 + Python 验收）
- `artifacts/numcheck_bench.log` / `numcheck_bench.json` —— `make bench` 与结构化指标
- `artifacts/numcheck_asan.log` —— `make MODE=asan` 的 `test_numcheck`（ASan+UBSan）
- `artifacts/numcheck_pipeline.log` —— 万条管道运行输出
- `artifacts/pipeline/report.json`、`server_path.tsv`、`data/num_ingest.db` —— 链路产物
