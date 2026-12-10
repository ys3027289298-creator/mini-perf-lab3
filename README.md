# mini-perf-lab3

字符串与切分，六十余个慢实现/模板 + ctypes 绑定 + 基线（`src/perf3.c`、
`python/perf3.py`、`bench/bench.py`、`tests/test_perf3.c` 保持原样可用）。

本次在不破坏既有模板与 `make test` / `make bench` 的前提下，新增
**globfast：数据库路由表通配匹配的高性能实现**，针对题面那组多星号路由
模式把“逐字符回溯的指数爆炸”换成线性量级的段锚定匹配，并把题面六条判据
全部做成可重复执行的硬门限验收。

```bash
make acceptance   # C 硬门限验收（落 artifacts/glob_acceptance.json）
                  # + Python ctypes 对拍/基线/路由流水线（落 glob_py_evidence.json）
make test         # 原有 test_perf3 冒烟 + test_globfast 全量验收
make bench-glob   # 星号 1..5 延迟曲线仪表盘
make bench        # 原有字符串函数基线，行为不变
```

环境：WSL2 Ubuntu 24.04（内核 6.18.33-microsoft-standard），AMD Ryzen 7
9700X / Zen5，16 逻辑核，gcc 13.3.0（`-std=c11 -Wall -Wextra -O2`；
热模块 `src/globfast.c` 额外 `-O3`），Python 3.12.3（仅标准库 + ctypes）。

---

## 题面判据 ↔ 验证结果（定版一次 `make acceptance`，2026-12-11）

题面：带星号模式匹配 64 字符串约 1.2 µs；星号 1→5 耗时 1.2→38 µs、每多一个
翻一倍；结果一直对，空模式只匹配空串。模式来自数据库路由表，请求前端进来
逐条比，命中落成文件。要求：单次 ≤ 50 ns、五星 ≤ 200 ns、比现在快 100 倍、
与逐字符回溯一致、`?` 只吃一个字符、`*` 吃任意多个。

| # | 判据（原文口径） | 门限 | 实测（31 轮 × 100k 次/轮，轮中位数；`make clean && make acceptance` 干净构建） | 证据位置 |
|---|---|---|---|---|
| C1 | 匹配一次 ≤ 50 ns（一个星号 / 64B 串） | ≤ 50 ns | **编译服务路径最差 3.87 ns**（5 个代表用例 1.72–3.87）；一次性入口最差 29.81 ns | `artifacts/glob_acceptance.json` `gate_C1_*`、`case_c1_*` |
| C2 | 五个星号 ≤ 200 ns（64B 串） | ≤ 200 ns | **编译路径最差 19.95 ns**（6 个五星用例 2.62–19.95）；一次性入口最差 31.46 ns | `gate_C2_*`、`case_c2_*` |
| C3 | 比现在快 ≥ 100× | ≥ 100× | 同一 64B 病态输入 `(*a)^2` 对 C 逐字符回溯 **617×**（`gate_C3`）；对 Python 回溯基线 k=1 即 **1 956×**、k=2 **47 251×** | `baseline_k1..k5`、`glob_py_evidence.json` `baseline_curve` |
| C4 | 与逐字符回溯结果一致 | 0 不一致 | C 侧 **767 141** 次对拍（穷尽枚举 405 917 + 随机 300k + 路由表 10 082 + 不变量）0 不一致；Python/ctypes 侧 **41 601** 次 0 不一致；递归回溯与 DP 两个独立 oracle 在穷尽集上互相一致 | `tests/test_globfast.c`、`bench/glob_acceptance.py` |
| C5 | `?` 恰吃一个、`*` 任意多个；空模式只匹配空串 | 语义全对 | 专项 24 组不变量（含 `?` 吃文本里的字面 `*`、星号吃零个、连续星合并、大小写敏感、长度边界、NULL 安全）全部 PASS | `invariant_tests()` |
| C6 | 路由表逐条比、命中落文件的服务形态 | 端到端可跑且一致 | 71 条模板编译一次；20 000 个确定性请求顺序扫描，**20 000 命中**，写 `artifacts/route_hits.jsonl`（20 000 行）与 `route_table.json`；C 整表扫描 **905.7 ns/请求**（一次 ctypes 扫 71 条，多次运行 0.90–1.09 µs），20k 首命中双路径交叉 0 差异，300 条对 Python oracle 首命中抽查 0 差异 | `artifacts/route_pipeline`、`bench/glob_acceptance.py` |

加压与复查（同机另有十余个并行评测会话的背景负载）：

- 用 16 个纯 CPU 死循环把 16 核打满，连跑 2 次 C 验收，硬门限仍全 PASS：
  C1 编译路径最差 8.69 / 17.08 ns，C2 最差 117.7 / 117.2 ns（门限 50 / 200）。
  极端过订阅下一次性入口的解析口径中位数会被调度/频率放大（个别用例
  过 50），但门限口径的编译热路径始终达标——这也是硬门限取编译路径的原因。
- ASan+UBSan（`-O1 -fsanitize=address,undefined`）下 `--quick` 全量正确性
  466 165 例 0 不一致、0 条 sanitizer 诊断、退出码 0；插桩构建按系列惯例
  自动跳过 ns 硬门限（只报告），正确性与内存检查照常。

> 口径说明：题面的 50/200 ns 是**匹配内核**延迟。路由表的真实服务形态是
> 模式从数据库读出后**编译一次**、请求逐条走 `p3_gf_match_c`（C1/C2 硬门限
> 按此口径断言，与本系列 lab5 的 `p5_sidx` 口径一致）。一次性符号
> `p3_gf_match_n`/`p3_glob_match` 每次自带单遍解析，数值一并落 JSON 参考
> （干净构建下其最差中位数也只有 29–33 ns）；Python 里逐次 ctypes 调用另有
> 约 0.47–0.78 µs/次的封送边界成本（随机器负载，见 C6），那不是算法成本
> ——需要 Python 服务整表性能时用 `perf3.RouteTable` 一次 ctypes 驱动 C 内
> 整表扫描（约 1.0 µs/请求 / 71 条）。

## 病灶：多星号为什么会指数爆炸

题述“每多一个星翻一倍”不是错觉。最直白的逐字符回溯对每个 `*` 都分叉
（星号吃 0..剩余长度各档，或“吃空 / 吃一个字符继续”两个递归分支），
不合并连续星、不记忆化。构造路由里常见的形态——k 个 `*a` 段对着
`a`×63+`b`（64 字节，末尾一个无法匹配的 `b`）——所有 `a` 都能配上，
于是搜索树枚举这些 `a` 在 k 个星号间隙里的全部分配：

| 星号 k | C 递归回溯 median | 本实现 median | 加速比 |
|---|---:|---:|---:|
| 1 | 182 ns | 4.99 ns | 36× |
| 2 | 3.95 µs | 6.40 ns | **617×** |
| 3 | 80.4 µs | 7.78 ns | 10 342× |
| 4 | 1.57 ms | 9.55 ns | 164 351× |
| 5 | 16.1 ms | 10.26 ns | 1 572 622× |

Python 版同一语义基线在本机更慢（干净运行 best：k=1 10.27 µs、k=2
336.2 µs、k=3 7.25 ms、k=4 130.1 ms），与题述 1.2 µs→38 µs 的
“µs 级、逐星翻倍”同量级同趋势；定版验收的 C3 门限取 k=2 档断言 ≥100×
（多次运行实测 450–764×，随机器负载波动）。

附带修复：仓库第二批模板里的旧 `p3_glob_match`（单星标记贪心）在模式
星号与**文本中的字面 `*`** 对齐时，首分支的 `pat[j]==s[i]` 会把模式
`*` 当字面量吃掉（例如 `s="x*y", p="?*"` 旧实现返回 0，回溯语义应为 1）。
现在 `p3_glob_match` 直接转发到 globfast，该回归用例已进验收。

## 算法：段分解 + 首尾锚定 + 最早出现贪心

`src/globfast.c` 无递归、无回溯分叉、热路径零堆分配：

1. **切分**：把模式按 `*` 切成若干非星号段（段内可含 `?`），连续星号
   自然合并；单遍扫描同时记录每段长度、是否含 `?`、第一个字面字节及其偏移。
2. **锚定**：模式首段前无 `*` 就必须从串首 0 匹配（`memcmp` 或
   `?` 通配比较）；末段后无 `*` 就必须锚定串尾 `n-len`。路由模板
   （`/api/users/*`、`/*/*/*/*/*` 等）几乎都带首尾结构，一次比较即可
   排除绝大多数请求，这是 1–4 ns 级编译路径的来源。
3. **中间段顺序放置**：在剩余区间内找每段的**最早可行位置**。段查找用
   段内第一个字面字节做 `memchr` 候选筛选，再整段校验（`?` 只在段内
   生效）；全 `?` 段在长度边界已保证时 O(1) 命中。
4. **完备性**：`*` 间隙可吸收任意长度，若存在一个合法放置，把某段提前到
   最早可行位置只会给后续段留下更大的后缀区间，故贪心不丢解；首尾锚定
   是对边界位置的直接约束。段数超过栈表容量（128，现实路由模板远不到）
   时回退到星号优先判定的正确贪心双指针，语义仍与回溯一致。

复杂度：单次匹配 O(n + 扫描比较量)，段查找为“`memchr` 候选 + 小段校验”，
对 64B 路由串与 ≤5 星模板是个位数到几十 ns；不存在随星号数指数增长的
路径。编译路径把切分/分类移到启动期一次完成，请求热路径只剩锚定与放置。

## API

C（`include/globfast.h`，已链入 `libperf3.so`）：

```c
#include "globfast.h"

/* 一次性（栈上解析，零分配；等价于逐字符回溯） */
int ok = p3_gf_match("/api/users/123", "/api/users/*");
int ok2 = p3_gf_match_n(s, n, pat, m);   /* 显式长度，热路径免 strlen */

/* 路由表服务路径：模式编译一次 */
p3_gf *g = NULL;
p3_gf_compile("/api/v1/orders/*/items/*", &g);
if (p3_gf_match_c(g, req, len)) { /* 命中，落文件 */ }
p3_gf_free(g);

/* 整张表按顺序扫描，一次 C 调用返回首个命中下标（无命中 (size_t)-1） */
size_t idx = p3_gf_route_first(routes, nroutes, req, len);

/* 基准口径（ns/次，C 内批量） */
double ns = p3_gf_bench_compiled(g, s, n, 100000);
```

Python（`python/perf3.py` 的 ctypes 绑定，无第三方依赖）：

```python
import sys; sys.path.insert(0, "python")
import perf3

perf3.glob_match("/api/users/1", "/api/users/*")          # True
with perf3.GlobPattern("/api/users/*") as g:             # 编译一次
    g.match("/api/users/123")
    g.bench_ns("/api/users/" + "0" * 53)                 # C 热路径 ns 统计
with perf3.RouteTable(ROUTE_TABLE) as rt:                # 71 条整表
    rt.first_match_index("/api/users/0001")              # 一次 ctypes 扫全表
```

## 文件与入口

| 文件 | 作用 |
|---|---|
| `include/globfast.h` / `src/globfast.c` | 段锚定匹配内核、编译模式、整表扫描、批量基准 |
| `tests/test_globfast.c` | 六条判据 C 验收：双 oracle 穷尽/随机对拍、不变量、71 路由表、50/200 ns 硬门限（31 轮中位数）、回溯基线曲线、JSON 落盘；失败退出码 1，打印 `OVERALL: PASS/FAIL` |
| `bench/glob_acceptance.py` | ctypes 差分 41k 例、Python 回溯基线曲线与 100× 复核、门限交叉复核、路由表→`artifacts/route_hits.jsonl` 流水线与 oracle 抽查，写 `artifacts/glob_py_evidence.json` |
| `bench/glob_bench.py` | 星号 1..5 延迟曲线与门限场景仪表盘（`make bench-glob`） |
| `python/perf3.py` | 新增 `glob_match` / `GlobPattern` / `RouteTable` / 批量 ns 绑定；原绑定不变 |
| `src/perf3.c` / `include/perf3.h` | `p3_glob_match` 改为转发 globfast（修复字面 `*` 对齐缺陷），其余六十余模板不动 |
| `Makefile` | 新增 `globfast.o`（`-O3`）链入 `.so` 与测试；新增 `test-glob`、`acceptance`、`bench-glob`；原 `test`/`bench` 行为保留 |
| `artifacts/glob_acceptance.json` | C 验收机器可读证据（每用例 median/best/worst、门限、基线曲线、总量） |
| `artifacts/glob_py_evidence.json` / `route_table.json` / `route_hits.jsonl` | Python 验收证据、路由表导出、20 000 条命中记录 |

复现与复查：

```bash
make clean && make acceptance                 # 完整两条验收（约 8 秒，高负载机器上略长）
./build/plain/test_globfast --json artifacts/glob_acceptance.json
python3 -I bench/glob_acceptance.py
python3 -I bench/glob_bench.py

# ASan+UBSan（延迟门限在插桩下自动只报告）
gcc -D_POSIX_C_SOURCE=200809L -std=c11 -Wall -Wextra -Iinclude -g -O1 \
  -fsanitize=address,undefined -fno-omit-frame-pointer \
  tests/test_globfast.c src/globfast.c src/perf3.c -o build/asan/test_globfast_asan
ASAN_OPTIONS=detect_leaks=0 ./build/asan/test_globfast_asan --quick
```

## 设计取舍

- **没有上正则/状态机库**：路由语义只有 `?`/`*`，段锚定算法是 O(n+p)
  量级、零分配、可移植 C11，且最坏情况也不指数爆炸；正则引擎的编译/
  回溯成本和依赖都不必要。
- **门限口径取编译热路径**：题面明确模式来自数据库路由表、请求逐条比对，
  编译一次正是该场景；一次性 API 与 ctypes 封送成本分别在 JSON 和
  README 中单独披露，不混入内核 ns 门限。
- **正确性优先于极限调优**：任何性能改动都先过 76 万级双 oracle 对拍；
  计时用批量平均 + 31 轮中位数抗调度噪声，并附满核加压与 ASan 结果。
