# -*- coding: utf-8 -*-
"""split_server —— 编解码链路上的高速切分服务。

只依赖 Python 标准库 + 仓库内的 splitfast ctypes 绑定 + split_db 基准表：

  GET  /api/health                 健康检查（含实际 SIMD 内核、DB 路径）
  POST /api/split                  切分一条报文并把段数落库
       请求: {"text": "a,b,,c", "sep": ",", "preview": 20}
       响应: {ok, segment_count, n_bytes, sep, elapsed_us, impl,
              ffi_calls, preview: [...]}
  GET  /api/runs?limit=100         基准表最近记录（前端表格数据源）
  GET  /api/stats                  基准表汇总
  GET  /                           前端页面 server/static/index.html

启动：
  python3 -I server/split_server.py --port 18103
  SPLIT_DB=/tmp/x.db SPLIT_PORT=18103 python3 -I server/split_server.py
测试里可直接 create_server(port=0, db_path=...) 起在临时端口。
"""
from __future__ import annotations

import argparse
import ctypes
import json
import os
import sys
import time
import traceback
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)
sys.path.insert(0, os.path.join(_ROOT, "python"))
sys.path.insert(0, _HERE)

import splitfast  # noqa: E402
import split_db  # noqa: E402

STATIC_DIR = os.path.join(_HERE, "static")
INDEX_HTML = os.path.join(STATIC_DIR, "index.html")

# 运行期可被测试/ main 覆盖；请求处理时实时读取模块全局。
DB_PATH: str | None = split_db.default_db_path()
try:
    splitfast.LIB.sf_impl_name.argtypes = []
    splitfast.LIB.sf_impl_name.restype = ctypes.c_char_p
    IMPL_NAME = splitfast.LIB.sf_impl_name().decode()
except Exception:  # pragma: no cover - 绑定异常时健康检查仍要能起服务
    IMPL_NAME = "unknown"

MAX_PREVIEW = 200
MAX_BODY = 64 * 1024 * 1024  # 单次报文上限 64MiB（覆盖 20 万段 4.2MB 负载）


def _json_bytes(obj: dict) -> bytes:
    return json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


class SplitHandler(BaseHTTPRequestHandler):
    server_version = "splitfast/1.0"
    protocol_version = "HTTP/1.1"

    # ---- 工具 ----
    def _send_json(self, status: int, obj: dict) -> None:
        body = _json_bytes(obj)
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _send_html(self, status: int, html: bytes) -> None:
        self.send_response(status)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(html)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(html)

    def log_message(self, fmt: str, *args) -> None:
        sys.stderr.write("[split_server] %s - %s\n" % (self.address_string(), fmt % args))

    # ---- 路由 ----
    def do_GET(self) -> None:  # noqa: N802
        parsed = urlparse(self.path)
        path = parsed.path
        try:
            if path in ("/", "/index.html"):
                with open(INDEX_HTML, "rb") as f:
                    self._send_html(200, f.read())
            elif path == "/api/health":
                self._send_json(200, {
                    "ok": True, "service": "splitfast-codec",
                    "impl": IMPL_NAME, "lib": splitfast.LIB_PATH,
                    "db": DB_PATH or split_db.default_db_path(),
                })
            elif path == "/api/runs":
                q = parse_qs(parsed.query)
                limit = int(q.get("limit", ["50"])[0])
                self._send_json(200, {"ok": True, "runs": split_db.recent_runs(DB_PATH, limit)})
            elif path == "/api/stats":
                self._send_json(200, {"ok": True, "stats": split_db.stats(DB_PATH)})
            elif path == "/favicon.ico":
                self.send_response(204)
                self.end_headers()
            else:
                self._send_json(404, {"ok": False, "error": "not found: %s" % path})
        except Exception as exc:  # pragma: no cover - 防御性
            traceback.print_exc()
            self._send_json(500, {"ok": False, "error": str(exc)})

    def do_POST(self) -> None:  # noqa: N802
        parsed = urlparse(self.path)
        if parsed.path != "/api/split":
            self._send_json(404, {"ok": False, "error": "not found: %s" % parsed.path})
            return
        try:
            length = int(self.headers.get("Content-Length", "0") or "0")
            if length <= 0:
                self._send_json(400, {"ok": False, "error": "empty body"})
                return
            if length > MAX_BODY:
                self._send_json(413, {"ok": False, "error": "body too large"})
                return
            raw = self.rfile.read(length)
            try:
                req = json.loads(raw.decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError) as exc:
                self._send_json(400, {"ok": False, "error": "invalid JSON: %s" % exc})
                return
            if not isinstance(req, dict) or "text" not in req:
                self._send_json(400, {"ok": False, "error": "request must contain 'text'"})
                return

            text = req["text"]
            if not isinstance(text, str):
                self._send_json(400, {"ok": False, "error": "'text' must be a string"})
                return
            sep_arg = req.get("sep", ",")
            try:
                sep_byte = splitfast.sep_byte(sep_arg)
            except (ValueError, TypeError) as exc:
                self._send_json(400, {"ok": False, "error": "bad sep: %s" % exc})
                return
            preview_n = req.get("preview", 0)
            try:
                preview_n = max(0, min(int(preview_n), MAX_PREVIEW))
            except (TypeError, ValueError):
                preview_n = 0

            data = text.encode("utf-8")
            t0 = time.perf_counter()
            with splitfast.split_fast(data, sep_byte) as res:
                count = res.count
                preview = [res.segment_bytes(i).decode("utf-8", "replace")
                           for i in range(min(preview_n, count))]
            elapsed_us = (time.perf_counter() - t0) * 1e6

            run_id = split_db.record_run(
                DB_PATH, source="api", n_bytes=len(data),
                sep=split_db.sep_repr(sep_byte), segment_count=count,
                e2e_us=round(elapsed_us, 3), impl=IMPL_NAME, ffi_calls=1,
                note="preview=%d" % preview_n if preview_n else None,
            )
            self._send_json(200, {
                "ok": True, "run_id": run_id,
                "segment_count": count,
                "n_bytes": len(data),
                "sep": split_db.sep_repr(sep_byte),
                "elapsed_us": round(elapsed_us, 3),
                "impl": IMPL_NAME, "ffi_calls": 1,
                "preview": preview,
            })
        except MemoryError as exc:
            self._send_json(500, {"ok": False, "error": str(exc)})
        except Exception as exc:
            traceback.print_exc()
            self._send_json(500, {"ok": False, "error": str(exc)})


def create_server(host: str = "127.0.0.1", port: int = 0,
                  db_path: str | None = None) -> ThreadingHTTPServer:
    """测试/冒烟用：绑定端口（0 表示由内核分配），可指定临时 DB。"""
    global DB_PATH
    if db_path is not None:
        DB_PATH = db_path
    split_db.connect(DB_PATH)  # 提前建表，失败立即暴露
    httpd = ThreadingHTTPServer((host, port), SplitHandler)
    httpd.daemon_threads = True
    return httpd


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="splitfast 切分服务")
    parser.add_argument("--host", default=os.environ.get("SPLIT_HOST", "127.0.0.1"))
    parser.add_argument("--port", type=int,
                        default=int(os.environ.get("SPLIT_PORT", "18103")))
    parser.add_argument("--db", default=os.environ.get("SPLIT_DB"))
    args = parser.parse_args(argv)

    global DB_PATH
    if args.db:
        DB_PATH = os.path.abspath(args.db)
    split_db.connect(DB_PATH)

    httpd = create_server(args.host, args.port, DB_PATH)
    actual_port = httpd.server_address[1]
    sys.stderr.write(
        "[split_server] listening on http://%s:%d  db=%s impl=%s\n"
        % (args.host, actual_port, DB_PATH, IMPL_NAME))
    sys.stderr.flush()
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
