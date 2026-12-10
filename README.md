# mini-perf-lab3

字符串与切分实验室：仓库自带约六十个**慢实现** C 函数（`src/perf3.c`）
+ ctypes 绑定（`python/perf3.py`）+ 基线基准（`bench/bench.py`）。

本仓库在基线之上交付了题面要求的**高速单分隔符切分 `splitfast`**：
针对旧 `p3_split`「每段一次 malloc、两千段两千个互不相邻小块、六成时间
花在申请上」的病理，改为一趟 AVX2 边界扫描 + 精确尺寸边界表 / 单块结果，
并配套服务端编解码接口、SQLite 基准表与前端页面。

## 一键验收（题面八条判据）

```bash
make accept          # = bash acceptance/run_acceptance.sh
```

脚本依次：全量构建 → 旧脚手架回归 → C 正确性（53 万+ 断言）→ Python
差分/所有权测试 → 服务端集成（真实端口+SQLite+前端）→ 性能硬线与
1..200,000 逐档扫描 → 堆插桩 → 两次封送核对 → 真实服务进程冒烟。

最新一次实测（AMD Ryzen 7 9700X / WSL2 / 并行评测负载下，best-of 采样）：

| 判据 | 阈值（题面原值） | 实测（公开 `split_fast` 端到端 best） |
|---|---:|---:|
| 切 2,000 段 | ≤ 10 µs | ≈ 3.1 µs（median ≈ 3.2） |
| 切 200,000 段 | ≤ 1,000 µs | ≈ 137 µs（median ≈ 141） |
| 堆占用 / 串长 | ≤ 1.5 | 索引路径 ≈ 0.19；单块 blob 规模档 ≈ 1.19；逐段独立块路径最大 1.45（请求字节口径） |
| 段数 1→200,000 逐档 | 逐档达标 | 23 档全部与 `bytes.split` 一致、落在题面锚点线性预算内 |

完整数字、逐档表、堆表与复现命令见 **[`acceptance/REPORT.md`](acceptance/REPORT.md)**
与机器可读的 [`acceptance/split_acceptance.json`](acceptance/split_acceptance.json)
（每次 `make accept` 重新生成）。

## 常用命令

```bash
make                 # 构建 build/plain/libperf3.so 与全部 C 测试/堆探针
make test            # 旧 test_perf3 + C 切分测试 + Python 差分测试
make test-py         # 发现并运行全部 tests/test_*.py（含服务端集成）
make heap            # --wrap 堆占用/分配次数探针（写 build/plain/heap_split.json）
make bench           # 旧基线 bench.py + 新切分基准 bench/bench_split_fast.py
make gate            # 只跑 acceptance/accept.py（性能闸门+逐档+报告）
make serve           # 启动切分服务 http://127.0.0.1:18103
make MODE=asan test-c   # ASan+UBSan 构建并运行 C 测试（53 万+ 检查无报错）
```

依赖：gcc（C11）、make、Python 3.12 标准库（ctypes / sqlite3 / http.server），
无第三方 Python 包、无网络依赖。x86_64 上热循环有 AVX2 运行时分发，
不支持时自动回退到紧凑标量循环。

## 代码布局

| 路径 | 内容 |
|---|---|
| `include/splitfast.h` / `src/splitfast.c` | 高速切分 C 内核：`sf_scan_ends`（零分配扫描，AVX2+标量）、`sf_index_alloc`（精确边界表，服务热路径）、`sf_cut_blob`（单块 `头+ends+整串副本`，一次 malloc）、`sf_split_owned`（每段独立 malloc，`sf_seg_free` 可单段释放）、调用账本与 `sf_impl_name` |
| `python/splitfast.py` | ctypes 绑定：`split_fast`（返回 `SplitIndex` 零拷贝视图）、`split_packed`（`SplitBlob`）、`split_owned`（`OwnedSegments.release(i)` 单段释放）、封送账本 |
| `tests/test_splitfast.c` | C 断言：固定向量、长度 0..6 三字母表全枚举、4000 组随机/二进制对拍、20 万规模、单独释放、非法参数、统计账本（53 万+ 检查） |
| `tests/heap_split.c` | `-Wl,--wrap` 分配记账：blob/index/scan/owned/旧 `p3_split` 各档峰值字节、malloc 次数、逐段释放记账，输出 JSON |
| `tests/test_split_py.py` | Python 侧全枚举+随机+2k/200k 与 `bytes.split` 对拍、`OwnedSegments` 单段释放、旧绑定回归 |
| `tests/marshal_check.py` | 两次封送核对：AST 静态证明循环内无逐段 FFI + 动态账本（每档 1 次 FFI、整串字节一次入站） |
| `tests/test_server_split.py` | 真实端口 HTTP 集成：health/split/runs/stats、SQLite 落库核对、前端标记、错误分支 |
| `server/split_server.py` | stdlib `ThreadingHTTPServer`：`POST /api/split`、`GET /api/health|runs|stats`、静态前端 |
| `server/split_db.py` | SQLite `split_bench` 基准表（每次切分的段数/串长/耗时/内核），`SPLIT_DB` 可改库路径 |
| `server/static/index.html` | 零依赖中文前端：生成 2k/20k/200k 样本、切分并入库、大字段数与空段预览、基准表自动刷新 |
| `acceptance/` | 一键验收脚本、总闸门与生成的报告 |
| `bench/bench_split_fast.py` | 新路径各口径基准 + 旧 `p3_split` 对照 |

## 语义与所有权契约

- 与 Python `bytes.split(sep)` 逐字节一致：单字节分隔符、**空段保留**
  （连续分隔符、首尾分隔符、空串都不吞段）；长度显式传入，二进制安全。
- 性能闸门计时的是批量内核/公开批量 API；段的 Python 对象物化
  （`to_list()`）只在正确性对拍时进行。
- 三种所有权口径并存：索引/块结果由对应 `close()`/`free` 整体释放；
  `sf_split_owned` / `OwnedSegments` 的每个段都是独立堆块，可逐段
  `sf_seg_free` / `release(i)` 单独释放，其余段不受影响。

## 服务端链路

切分用于编解码路径：`POST /api/split` 接收 `{"text","sep","preview"}`，
返回 `segment_count` 等结果，并把每次调用的段数与耗时写入 SQLite
`split_bench` 表；前端首页经 `GET /api/runs` 展示「每次切了多少段」
与逐次耗时。默认库 `server/data/split_bench.db`（验收逐档扫描以
`source='sweep'` 写入同一表），冒烟/测试使用临时库。
