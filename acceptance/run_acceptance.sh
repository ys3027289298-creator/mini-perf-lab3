#!/usr/bin/env bash
# =============================================================================
# run_acceptance.sh —— mini-perf-lab3 单分隔符高速切分的题面八条判据一键验收
#
# 对应题面：
#   C1 整串只过两次封送            -> acceptance/accept.py 调 tests/marshal_check.py
#   C2 切两千段 <= 10 µs            -> acceptance/accept.py 性能硬线（best-of-81）
#   C3 切二十万段 <= 1 ms           -> acceptance/accept.py 性能硬线（best-of-31）
#   C4 与按分隔符逐段取完全一致      -> tests/test_splitfast.c（53 万+ 断言）
#                                      + tests/test_split_py.py（全枚举/随机/20 万）
#   C5 空段保留                     -> 两侧固定向量 + accept.py 空段专项
#   C6 各段都能单独释放             -> C 测试 solo-free + tests/heap_split.c 记账
#                                      + test_split_py OwnedSegments.release
#   C7 堆占用 <= 串长 1.5 倍        -> tests/heap_split.c（--wrap 请求字节口径）
#   C8 1..200,000 逐档放大都达标    -> acceptance/accept.py 23 档扫描 + 落基准表
# 服务端链路：tests/test_server_split.py（真实端口+SQLite+前端）
#             + 本脚本末尾的真实 server 进程冒烟。
#
# 用法：bash acceptance/run_acceptance.sh   （或 make accept）
# 任一阶段失败立即非零退出；证据在 acceptance/REPORT.md 与 build/plain/*.json。
# =============================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
PY="${PY:-python3}"
MODE="${MODE:-plain}"

line() { printf '\n======================================================================\n'; echo "== $*"; printf '======================================================================\n'; }

line "0/8 全量构建（make clean && make all，MODE=$MODE）"
make clean
make all

line "1/8 旧脚手架 test_perf3 不回归"
./build/"$MODE"/test_perf3 > build/test_perf3.log 2>&1
echo "test_perf3 OK（日志 build/test_perf3.log）"

line "2/8 C 切分正确性（固定向量/全枚举/随机对拍/20 万规模/单独释放）"
./build/"$MODE"/test_splitfast | tee build/test_splitfast.log

line "3/8 Python 绑定差分 + 所有权释放测试"
"$PY" -I tests/test_split_py.py 2>&1 | tee build/test_split_py.log | tail -6

line "4/8 服务端集成测试（HTTP 真实端口 + SQLite 基准表 + 前端页面）"
"$PY" -I -m unittest discover -s tests -p 'test_server_split.py' 2>&1 \
  | tee build/test_server_split.log | tail -8

line "5/8 验收总闸门：两条性能硬线 + 23 档扫描 + 堆/封送汇总 + 报告"
"$PY" -I acceptance/accept.py 2>&1 | tee build/accept_gate.log

line "6/8 堆占用探针（--wrap 记账，独立再跑一次留控制台证据）"
./build/"$MODE"/heap_split build/"$MODE"/heap_split.json 2>&1 | grep -E '^  |^--|HEAP CHECK' | tee build/heap_split.summary.log

line "7/8 两次封送核对（独立再跑一次）"
"$PY" -I tests/marshal_check.py 2>&1 | tee build/marshal_check.log | tail -4

line "8/8 真实服务进程冒烟（server/split_server.py + HTTP 入库 + 前端）"
SMOKE_DIR="$ROOT/build/accept-smoke"
rm -rf "$SMOKE_DIR"
mkdir -p "$SMOKE_DIR"
SMOKE_PORT="$("$PY" -I -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')"
SPLIT_HOST=127.0.0.1 SPLIT_PORT="$SMOKE_PORT" SPLIT_DB="$SMOKE_DIR/smoke.db" \
  "$PY" -I server/split_server.py --port "$SMOKE_PORT" --db "$SMOKE_DIR/smoke.db" \
  >"$SMOKE_DIR/server.log" 2>&1 &
SRV_PID=$!
cleanup() { kill "$SRV_PID" 2>/dev/null || true; wait "$SRV_PID" 2>/dev/null || true; }
trap cleanup EXIT
for _ in $(seq 1 50); do
  if "$PY" -I -c "import urllib.request; urllib.request.urlopen('http://127.0.0.1:$SMOKE_PORT/api/health', timeout=1).read()" 2>/dev/null; then
    break
  fi
  sleep 0.2
done
SMOKE_PORT="$SMOKE_PORT" SMOKE_DB="$SMOKE_DIR/smoke.db" "$PY" -I - <<'PYEOF'
import json, os, sqlite3, time, urllib.error, urllib.request
port = int(os.environ["SMOKE_PORT"])
base = "http://127.0.0.1:%d" % port

def call(method, path, obj=None, attempts=5):
    data = json.dumps(obj, ensure_ascii=False).encode("utf-8") if obj is not None else None
    last = None
    for k in range(attempts):
        try:
            req = urllib.request.Request(base + path, data=data,
                                         headers={"Content-Type": "application/json"}, method=method)
            with urllib.request.urlopen(req, timeout=15) as r:
                return json.loads(r.read().decode("utf-8"))
        except (urllib.error.URLError, TimeoutError, ConnectionError, OSError) as e:
            last = e
            time.sleep(0.5 * (k + 1))
    raise last

h = call("GET", "/api/health")
assert h["ok"] and h["impl"] in ("avx2", "scalar"), h
d = call("POST", "/api/split", {"text": "a,b,,c,", "sep": ",", "preview": 10})
assert d["segment_count"] == 5 and d["preview"] == ["a", "b", "", "c", ""], d
big = ",".join("seg%017d" % i for i in range(2000))
d2 = call("POST", "/api/split", {"text": big, "sep": ","})
assert d2["segment_count"] == 2000, d2
runs = call("GET", "/api/runs?limit=10")
assert any(r["segment_count"] == 2000 and r["source"] == "api" for r in runs["runs"]), runs
html = urllib.request.urlopen(base + "/", timeout=10).read().decode("utf-8")
assert "split_bench" in html and "/api/runs" in html and "切分并入库" in html
con = sqlite3.connect(os.environ["SMOKE_DB"])
n = con.execute("SELECT COUNT(*) FROM split_bench WHERE segment_count IN (5,2000)").fetchone()[0]
assert n == 2, n
con.close()
print("server smoke OK: impl=%s count5=%s count2000=%s db_rows_checked=2" %
      (h["impl"], d["segment_count"], d2["segment_count"]))
PYEOF
cleanup
trap - EXIT

line "ACCEPTANCE ALL PASS"
echo "报告：acceptance/REPORT.md（机器可读 acceptance/split_acceptance.json）"
echo "关键证据：build/test_splitfast.log、build/heap_split.json、build/accept_gate.log、"
echo "          build/test_server_split.log、build/marshal_check.log、$SMOKE_DIR/server.log"
