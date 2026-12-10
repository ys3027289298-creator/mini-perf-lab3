#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
upper_server —— 大写转换的服务端编解码路径演示（零第三方依赖）。

接口：
  GET  /                      前端看板 server/static/index.html
  GET  /api/health            内核档位 / DB / 累计批次与字符
  POST /api/upper             {"text": "..."} 单串；或 {"strings": [...]} 批量
                              转换经 python/perf3.py 的 ctypes 快内核，
                              每批写 SQLite batch_log（前端按接口看每批转了多少）
  GET  /api/batches?limit=N   最近批次记录
  GET  /api/bench             最近一次档位矩阵（bench_tier）
  GET  /api/bench-c           C 内核硬门限证据 artifacts/upper_acceptance.json
  POST /api/bench/run         重跑 1000..1e6 档位矩阵并写基准表

环境变量：UPPER_DB 覆盖 SQLite 路径（测试用临时库）；UPPER_PORT/--port。
运行：python3 -I server/upper_server.py --port 8771
"""
import argparse
import json
import os
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PYDIR = os.path.join(ROOT, "python")
STATIC_DIR = os.path.join(HERE, "static")
ART_DIR = os.path.join(ROOT, "artifacts")
C_EVIDENCE = os.path.join(ART_DIR, "upper_acceptance.json")

sys.path.insert(0, PYDIR)
import perf3  # noqa: E402
import upper_store as us  # noqa: E402

DB_PATH = os.environ.get("UPPER_DB", us.DEFAULT_DB)
# C 内核调用与 DB 写入串行化：账本计数器与 SQLite 都按批使用，
# 演示服务并发不高，一把锁足够，也让 /api/bench/run 与转换互不交错。
LOCK = threading.Lock()


class UpperHandler(BaseHTTPRequestHandler):
    server_version = "UpperLab/1.0"
    db_path = DB_PATH  # 可由 make_server / 测试子类覆盖

    def log_message(self, fmt, *args):
        sys.stderr.write("[upper_server] %s - %s\n" % (self.address_string(), fmt % args))

    # ---- 工具 ----
    def _send_json(self, obj, status=200):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _send_file(self, path, ctype):
        try:
            with open(path, "rb") as f:
                body = f.read()
        except OSError:
            self._send_json({"error": "not found", "path": path}, 404)
            return
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _read_json_body(self):
        length = int(self.headers.get("Content-Length", 0) or 0)
        if length <= 0:
            return {}
        raw = self.rfile.read(length)
        try:
            return json.loads(raw.decode("utf-8"))
        except (ValueError, UnicodeDecodeError):
            return None

    # ---- GET ----
    def do_GET(self):
        parsed = urlparse(self.path)
        path = parsed.path
        q = parse_qs(parsed.query)
        if path in ("/", "/index.html"):
            self._send_file(os.path.join(STATIC_DIR, "index.html"),
                            "text/html; charset=utf-8")
        elif path == "/api/health":
            with LOCK:
                totals = us.all_batches_count(self.db_path)
                stats = perf3.upper_stats()
            self._send_json({"ok": True, "kernel": perf3.upper_core(),
                             "db": self.db_path, "batches": totals,
                             "c_stats": stats})
        elif path == "/api/batches":
            limit = int(q.get("limit", ["50"])[0])
            limit = max(1, min(500, limit))
            self._send_json({"batches": us.recent_batches(self.db_path, limit)})
        elif path == "/api/bench":
            meta, rows = us.latest_bench(self.db_path)
            self._send_json({"run": meta, "rows": rows})
        elif path == "/api/bench-c":
            if os.path.exists(C_EVIDENCE):
                with open(C_EVIDENCE, encoding="utf-8") as f:
                    self._send_json(json.load(f))
            else:
                self._send_json({"available": False,
                                 "hint": "先在仓库根运行 make test 生成 C 硬门限证据"})
        else:
            self._send_json({"error": "unknown route", "path": path}, 404)

    # ---- POST ----
    def do_POST(self):
        path = urlparse(self.path).path
        if path == "/api/upper":
            self._handle_upper()
        elif path == "/api/bench/run":
            self._handle_bench_run()
        else:
            self._send_json({"error": "unknown route", "path": path}, 404)

    def _handle_upper(self):
        payload = self._read_json_body()
        if payload is None:
            self._send_json({"error": "请求体不是合法 JSON"}, 400)
            return
        try:
            if "strings" in payload:
                strings = payload["strings"]
                if not isinstance(strings, list) or not all(isinstance(s, str) for s in strings):
                    self._send_json({"error": "strings 必须是字符串数组"}, 400)
                    return
                mode = "batch" if len(strings) > 1 else "single"
                with LOCK:
                    t0 = time.perf_counter_ns()
                    result = perf3.upper_batch(strings)
                    elapsed = time.perf_counter_ns() - t0
                    n_chars = sum(len(s) for s in strings)
                    batch_id = us.record_batch(
                        self.db_path, mode, len(strings), n_chars, elapsed,
                        preview=strings[0][:80] if strings else "")
                    stats = perf3.upper_stats()
                self._send_json({
                    "ok": True, "batch_id": batch_id, "mode": mode,
                    "result": result if len(strings) > 1 else result[0],
                    "results": result,
                    "n_strings": len(strings), "n_chars": n_chars,
                    "elapsed_ns": elapsed, "kernel": perf3.upper_core(),
                    "c_stats": stats,
                })
            elif "text" in payload:
                text = payload["text"]
                if not isinstance(text, str):
                    self._send_json({"error": "text 必须是字符串"}, 400)
                    return
                with LOCK:
                    t0 = time.perf_counter_ns()
                    out = perf3.upper(text)
                    elapsed = time.perf_counter_ns() - t0
                    batch_id = us.record_batch(
                        self.db_path, "single", 1, len(text), elapsed,
                        preview=text[:80])
                    stats = perf3.upper_stats()
                self._send_json({
                    "ok": True, "batch_id": batch_id, "mode": "single",
                    "result": out, "results": [out],
                    "n_strings": 1, "n_chars": len(text),
                    "elapsed_ns": elapsed, "kernel": perf3.upper_core(),
                    "c_stats": stats,
                })
            else:
                self._send_json({"error": "需要 text 或 strings 字段"}, 400)
        except Exception as exc:  # noqa: BLE001 - 演示服务把错误回给前端
            self._send_json({"ok": False, "error": f"{type(exc).__name__}: {exc}"}, 500)

    def _handle_bench_run(self):
        with LOCK:
            run_id, rows = us.run_matrix(self.db_path, write=True)
        all_pass = all(r["pass"] and r["correct"] for r in rows)
        self._send_json({"ok": True, "run_id": run_id,
                         "all_pass": all_pass, "rows": rows})


def make_server(db_path=DB_PATH, host="127.0.0.1", port=0):
    """供测试使用：用指定 DB 路径构造 HTTP 服务（端口 0 由内核分配）。"""
    handler = type("UpperHandlerWithDB", (UpperHandler,), {"db_path": db_path})

    class _Server(ThreadingHTTPServer):
        daemon_threads = True
        allow_reuse_address = True

    httpd = _Server((host, port), handler)
    return httpd


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=int(os.environ.get("UPPER_PORT", "8771")))
    ap.add_argument("--db", default=DB_PATH)
    args = ap.parse_args()

    us.init_db(args.db)
    httpd = make_server(args.db, args.host, args.port)
    actual_port = httpd.server_address[1]
    print(f"upper_server 监听 http://{args.host}:{actual_port}  db={args.db}  "
          f"kernel={perf3.upper_core()}")
    print("接口：POST /api/upper {\"text\"|\"strings\"}；GET /api/batches；"
          "GET /api/bench；页面 /")
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\nshutting down")
    finally:
        httpd.server_close()


if __name__ == "__main__":
    main()
