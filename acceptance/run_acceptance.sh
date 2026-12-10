#!/usr/bin/env bash
# =============================================================================
# run_acceptance.sh —— tokx 多分隔符分词优化的题面验收一键脚本
#
# 逐条对应任务里“要交的线”：
#   1. 整串只过两次封送        -> tests/marshal_check.py（动态计数 1 入站 +
#                                1 整块出站；2 万词仍为 1+1；静态无逐段 FFI）
#   2. 切一次 <= 400ns         -> tests/bench_tokx.c --gate
#                               GATE once_400ns_d2/d8（batch 与 single 双口径）
#   3. 切 50 万词 <= 800us     -> GATE scale_500k_800us（实测约 0.27ms）
#   4. 至少现在的 20 倍        -> GATE speedup_20x_vs_9us（题面基线 9us；
#                               实测新内核 single ~0.27-0.33us => 27-33x）
#   5. 与逐字符判定完全一致    -> tests/test_tokx.c（377 万+ 检查，三内核
#                               对拍）+ tests/test_tokx_py.py（21 万+ 检查）
#   6. 空分隔符集合整串一个词  -> 固定向量（C + Python 双侧）
#   7. 连续分隔符无空词        -> 固定向量 + 随机对拍
#   8. 峰值堆 <= 串长 1.5 倍  -> tests/heap_tokx.c（--wrap 请求字节口径：
#                               3600 负载 1.40x、50 万 1.375x；索引路径 0 分配）
# 另含：原始脚手架 test_perf3 不回归、Python 绑定差分、服务端链路
#       （SQLite 词数表 + 对象存储 + HTTP/前端）集成测试、真实进程冒烟。
#
# 用法：bash acceptance/run_acceptance.sh   （或 make accept）
# 任一阶段失败立即非零退出。
# =============================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
PY="${PY:-python3}"
MODE="${MODE:-plain}"
SMOKE_PORT="${SMOKE_PORT:-18099}"

line() { printf '\n======================================================================\n'; echo "== $*"; printf '======================================================================\n'; }

line "0/9 清理并全量构建（make clean && make all）"
make clean
make all

line "1/9 原始脚手架测试不回归（test_perf3）"
./build/"$MODE"/test_perf3 >/tmp/tokx_accept_test_perf3.log 2>&1
echo "test_perf3 OK（输出见 /tmp/tokx_accept_test_perf3.log）"

line "2/9 C 正确性：固定向量 + 三内核（scalar/avx2/avx512）随机对拍 + ASan 同源"
./build/"$MODE"/test_tokx | tail -3

line "3/9 堆占用验收（--wrap 插桩，阈值 1.5x L）"
./build/"$MODE"/heap_tokx | tee build/heap_tokx.out | grep -E "BLOB|IDX|HEAP CHECK"

line "4/9 Python 绑定差分测试（逐字符参考，21 万+ 断言）"
"$PY" -I tests/test_tokx_py.py

line "5/9 两次封送校验"
"$PY" -I tests/marshal_check.py

line "6/9 服务端链路集成（SQLite 检索表 + 对象存储 + HTTP + 前端）"
"$PY" -I tests/test_split_server.py 2>/tmp/tokx_accept_server.log
echo "test_split_server OK（HTTP 日志见 /tmp/tokx_accept_server.log）"

line "7/9 性能闸门：400ns / 800us / 20x / 分隔符扩展"
./build/"$MODE"/bench_tokx --gate 2>&1 | tee build/bench_tokx.gate.log | grep -E "^IMPL|^ROW cut_(index|pack)|^ROW speedup|^GATE|SUMMARY"

line "8/9 Python 绑定层基准"
"$PY" -I bench/bench_tokx.py

line "9/9 真实服务进程冒烟（server/retrieval_service.py + HTTP 入库/取词）"
SMOKE_DIR="build/srv-smoke"
rm -rf "$SMOKE_DIR"
mkdir -p "$SMOKE_DIR"
TOKX_HOST=127.0.0.1 TOKX_PORT="$SMOKE_PORT" \
TOKX_DB="$ROOT/$SMOKE_DIR/retrieval.db" TOKX_STORE="$ROOT/$SMOKE_DIR/object_store" \
  "$PY" -I server/retrieval_service.py >"$SMOKE_DIR/server.log" 2>&1 &
SRV_PID=$!
cleanup() { kill "$SRV_PID" 2>/dev/null || true; wait "$SRV_PID" 2>/dev/null || true; }
trap cleanup EXIT
for i in $(seq 1 50); do
  if "$PY" -I -c "import urllib.request,sys; urllib.request.urlopen('http://127.0.0.1:$SMOKE_PORT/api/health',timeout=1).read()" 2>/dev/null; then
    break
  fi
  sleep 0.2
done
TOKX_SMOKE_PORT="$SMOKE_PORT" "$PY" -I - <<'PYEOF'
import json, os, urllib.request
port = int(os.environ["TOKX_SMOKE_PORT"])
base = "http://127.0.0.1:%d" % port

def call(method, path, obj=None):
    data = json.dumps(obj).encode() if obj is not None else None
    req = urllib.request.Request(base + path, data=data,
                                 headers={"Content-Type": "application/json"}, method=method)
    with urllib.request.urlopen(req, timeout=10) as r:
        return json.loads(r.read().decode())

h = call("GET", "/api/health")
assert h["ok"] and h["impl"] in ("avx512", "avx2", "scalar"), h
res = call("POST", "/api/documents", {
    "id": "smoke-1", "title": "验收冒烟",
    "text": "分词,检索;链路 第一排。a,,b", "delimiters": " ,;。"})
d = res["document"]
# 分隔符集合 " ,;。" 含 ASCII 空格/逗号/分号与非 ASCII 中文句号，
# 服务走逐码点兜底：分词 | 检索 | 链路 | 第一排 | a | b（连续逗号合并）。
assert d["word_count"] == 6, d
words = call("GET", "/api/documents/smoke-1/words")
assert words["words"] == ["分词", "检索", "链路", "第一排", "a", "b"], words
lst = call("GET", "/api/documents")
assert any(x["id"] == "smoke-1" and x["word_count"] == 6 for x in lst["documents"]), lst
html = urllib.request.urlopen(base + "/", timeout=10).read().decode("utf-8")
assert "tokx" in html and "retrieval_docs" in html, "前端页面缺失"
print("server smoke OK: impl=%s doc=%s words=%d fmt=%s" %
      (h["impl"], d["id"], d["word_count"], d["object_fmt"]))
PYEOF
cleanup
trap - EXIT

line "ACCEPTANCE ALL PASS"
echo "证据文件：build/bench_tokx.gate.log（性能闸门）、build/heap_tokx.out（堆口径）"
echo "题面七条硬线：两次封送 / 400ns / 50万词800us / 20x / 逐字符一致 / 空集合一词 / 堆<=1.5x —— 全部通过。"
