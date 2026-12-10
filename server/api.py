# -*- coding: utf-8 -*-
"""空白压缩服务端 HTTP API（标准库 http.server，零外部依赖）。

路由：
  GET  /                      前端页面（看每次压完多长 + 历史 + 基准）
  GET  /api/health            健康检查
  POST /api/compress          {"text": "..."} -> 压缩；写压缩表 + 对象存储，
                              返回 input_len/output_len/elapsed_us/object_key
  GET  /api/records           压缩表最近记录（前端历史表）
  GET  /api/benchmarks        基准表最近结果
  POST /api/bench/run         跑一档迷你基准并把结果写基准表

环境变量：WS_HOST(127.0.0.1) WS_PORT(18093) WS_DB WS_OBJECT_DIR。
直接运行：python3 -I server/api.py --port 18093
测试用 create_server(host, 0, db_path, store_dir) 起临时实例。
"""
from __future__ import annotations

import argparse
import json
import os
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
if HERE not in sys.path:
    sys.path.insert(0, HERE)

import ws_codec  # noqa: E402
from db import WsDatabase  # noqa: E402
from object_store import FileObjectStore  # noqa: E402

STATIC_INDEX = os.path.join(HERE, "static", "index.html")


def create_server(host: str, port: int, db_path: str, store_dir: str) -> ThreadingHTTPServer:
    database = WsDatabase(db_path)
    store = FileObjectStore(store_dir)

    class WsHandler(BaseHTTPRequestHandler):
        server_version = "WsCompress/1.0"

        def log_message(self, fmt, *args):  # 安静一点，错误仍可由外层记录
            if os.environ.get("WS_HTTP_LOG"):
                super().log_message(fmt, *args)

        # ---- 工具 ----
        def _json(self, status: int, payload: dict):
            body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def _html(self, path: str):
            try:
                with open(path, "rb") as f:
                    body = f.read()
            except OSError:
                self._json(404, {"error": "index.html missing"})
                return
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def _read_json(self):
            length = int(self.headers.get("Content-Length", 0) or 0)
            if length <= 0:
                return {}
            raw = self.rfile.read(length)
            try:
                data = json.loads(raw.decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError):
                raise ValueError("请求体不是合法 JSON")
            if not isinstance(data, dict):
                raise ValueError("请求体必须是 JSON 对象")
            return data

        # ---- GET ----
        def do_GET(self):
            path = urlparse(self.path).path
            if path in ("/", "/index.html"):
                self._html(STATIC_INDEX)
            elif path == "/api/health":
                self._json(200, {"ok": True, "service": "ws-compress"})
            elif path == "/api/records":
                qs = parse_qs(urlparse(self.path).query)
                limit = min(int(qs.get("limit", ["50"])[0]), 500)
                self._json(200, {"records": database.list_compressions(limit)})
            elif path == "/api/benchmarks":
                qs = parse_qs(urlparse(self.path).query)
                limit = min(int(qs.get("limit", ["100"])[0]), 1000)
                self._json(200, {"benchmarks": database.list_benchmarks(limit)})
            else:
                self._json(404, {"error": "not found", "path": path})

        # ---- POST ----
        def do_POST(self):
            path = urlparse(self.path).path
            try:
                data = self._read_json()
                if path == "/api/compress":
                    text = data.get("text", None)
                    if not isinstance(text, str):
                        self._json(400, {"error": "字段 text 必须是字符串"})
                        return
                    result = ws_codec.compress_text(text)
                    meta = store.put(result["object_key"], result["compressed"])
                    rec_id = database.insert_compression(
                        input_len=result["input_len"],
                        output_len=result["output_len"],
                        elapsed_us=result["elapsed_us"],
                        marshal_calls=result["marshal_calls"],
                        object_key=meta.key,
                        sha256=result["sha256"])
                    self._json(200, {
                        "id": rec_id,
                        "input_len": result["input_len"],
                        "output_len": result["output_len"],
                        "elapsed_us": round(result["elapsed_us"], 3),
                        "marshal_calls": result["marshal_calls"],
                        "object_key": meta.key,
                        "sha256": result["sha256"],
                        "compression_ratio": round(
                            (result["output_len"] / result["input_len"])
                            if result["input_len"] else 0.0, 4),
                    })
                elif path == "/api/bench/run":
                    sizes = data.get("sizes", [1200, 10000, 100000, 1_000_000])
                    reps = int(data.get("reps", 30))
                    if not isinstance(sizes, list) or not sizes:
                        self._json(400, {"error": "sizes 必须是非空数组"})
                        return
                    sizes = [int(n) for n in sizes]
                    if any(n < 0 or n > 20_000_000 for n in sizes):
                        self._json(400, {"error": "size 超出允许范围"})
                        return
                    reps = max(1, min(reps, 500))
                    rows = ws_codec.run_benchmark(sizes, reps=reps)
                    ids = []
                    for r in rows:
                        passed = r["best_us"] <= r["limit_us"]
                        ids.append(database.insert_benchmark(
                            n=r["n"], best_us=r["best_us"], limit_us=r["limit_us"],
                            passed=passed, note="api/bench/run"))
                    self._json(200, {"rows": rows, "ids": ids})
                else:
                    self._json(404, {"error": "not found", "path": path})
            except ValueError as exc:
                self._json(400, {"error": str(exc)})
            except Exception as exc:  # noqa: BLE001
                self._json(500, {"error": f"{type(exc).__name__}: {exc}"})

    httpd = ThreadingHTTPServer((host, port), WsHandler)
    httpd.ws_db = database
    httpd.ws_store = store
    return httpd


def main(argv=None):
    ap = argparse.ArgumentParser(description="空白压缩服务")
    ap.add_argument("--host", default=os.environ.get("WS_HOST", "127.0.0.1"))
    ap.add_argument("--port", type=int, default=int(os.environ.get("WS_PORT", "18093")))
    ap.add_argument("--db", default=os.environ.get("WS_DB",
                                                   os.path.join(ROOT, "artifacts", "ws_server.db")))
    ap.add_argument("--object-dir", default=os.environ.get(
        "WS_OBJECT_DIR", os.path.join(ROOT, "artifacts", "object_store")))
    args = ap.parse_args(argv)

    httpd = create_server(args.host, args.port, args.db, args.object_dir)
    actual_port = httpd.server_address[1]
    print(f"WS_SERVER_READY http://{args.host}:{actual_port} "
          f"db={args.db} objects={args.object_dir}", flush=True)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.shutdown()
        httpd.ws_db.close()
        httpd.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
