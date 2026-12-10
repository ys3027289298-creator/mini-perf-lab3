#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""报文限段切分的演示服务（标准库 http.server，无外部依赖）。

接口：
  GET  /                       前端页面（看每条报文切了几段）
  GET  /api/health             健康检查
  POST /api/messages           切分一条报文并落库/入对象存储
        JSON: {"message_id"?: str, "payload": str, "sep"?: str,
               "max_segments"?: int}
        或 application/octet-stream：原始字节，参数走 query
               ?sep=%2C&max_segments=4&message_id=...
  GET  /api/messages           报文列表（含 segment_count）
  GET  /api/messages/<id>      单条报文（前端按接口看段数）
  GET  /api/messages/<id>/segments            段元数据列表
  GET  /api/messages/<id>/segments/<idx>       取某一段原始字节

数据目录默认 build/message_service（build/ 已在 .gitignore），
可用环境变量 FEEDBACK_SPLIT_DATA 覆盖；端口用 --port 或 FEEDBACK_SPLIT_PORT。
"""
import json
import os
import sys
import threading
import time
import urllib.parse
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)
sys.path.insert(0, os.path.join(_ROOT, "python"))

import message_service as ms  # noqa: E402

DEFAULT_DATA = os.path.join(_ROOT, "build", "message_service")
STATIC_INDEX = os.path.join(_HERE, "static", "index.html")


class ServiceContext(object):
    def __init__(self, data_dir):
        self.data_dir = data_dir
        os.makedirs(data_dir, exist_ok=True)
        self.store = ms.ObjectStore(os.path.join(data_dir, "objects"))
        self.db = ms.MessageDB(os.path.join(data_dir, "messages.db"))
        self.lock = threading.Lock()

    def close(self):
        self.db.close()


def make_handler(ctx):
    class Handler(BaseHTTPRequestHandler):
        server_version = "MessageSplit/1.0"

        def log_message(self, fmt, *args):
            sys.stderr.write('[message-split] "%s" %s\n' % (
                self.address_string(), fmt % args))

        # ---- 工具 ----
        def _send_json(self, obj, status=200):
            body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def _send_bytes(self, data, status=200, ctype="application/octet-stream"):
            self.send_response(status)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def _error(self, status, msg):
            self._send_json({"error": msg}, status=status)

        def _read_body(self):
            length = int(self.headers.get("Content-Length") or 0)
            return self.rfile.read(length) if length > 0 else b""

        # ---- 路由 ----
        def do_GET(self):
            parsed = urllib.parse.urlparse(self.path)
            path = urllib.parse.unquote(parsed.path)
            query = urllib.parse.parse_qs(parsed.query)
            try:
                if path == "/api/health":
                    self._send_json({"ok": True, "service": "message-split",
                                     "time": time.strftime("%Y-%m-%dT%H:%M:%S")})
                    return
                if path == "/" or path == "/index.html":
                    with open(STATIC_INDEX, "rb") as f:
                        body = f.read()
                    self.send_response(200)
                    self.send_header("Content-Type", "text/html; charset=utf-8")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                    return
                if path == "/api/messages":
                    limit = int(query.get("limit", ["50"])[0])
                    offset = int(query.get("offset", ["0"])[0])
                    self._send_json({"messages": ctx.db.list_messages(limit, offset)})
                    return
                parts = path.split("/")
                # /api/messages/<id>[/segments[/<idx>]]
                if len(parts) >= 4 and parts[1] == "api" and parts[2] == "messages":
                    mid = parts[3]
                    msg = ctx.db.get_message(mid)
                    if msg is None:
                        self._error(404, "报文不存在: %s" % mid)
                        return
                    if len(parts) == 4:
                        self._send_json(msg)
                        return
                    if parts[4] == "segments" and len(parts) == 5:
                        self._send_json({"message_id": mid,
                                         "segments": ctx.db.get_segments(mid)})
                        return
                    if parts[4] == "segments" and len(parts) == 6:
                        idx = int(parts[5])
                        segs = ctx.db.get_segments(mid)
                        if not (0 <= idx < len(segs)):
                            self._error(404, "段索引越界: %d" % idx)
                            return
                        self._send_bytes(ctx.store.get(segs[idx]["object_key"]))
                        return
                self._error(404, "未知路径: %s" % path)
            except (ValueError, KeyError) as e:
                self._error(400, "参数错误: %s" % e)
            except Exception as e:  # noqa: BLE001
                self._error(500, "服务器错误: %s" % e)

        def do_POST(self):
            parsed = urllib.parse.urlparse(self.path)
            path = urllib.parse.unquote(parsed.path)
            if path != "/api/messages":
                self._error(404, "未知路径: %s" % path)
                return
            try:
                ctype = (self.headers.get("Content-Type") or "").split(";")[0].strip()
                if ctype == "application/json":
                    payload_obj = json.loads(self._read_body().decode("utf-8") or "{}")
                    if not isinstance(payload_obj, dict):
                        raise ValueError("JSON 体必须是对象")
                    payload = payload_obj.get("payload", "")
                    if not isinstance(payload, str):
                        raise ValueError("payload 必须是字符串")
                    mid = payload_obj.get("message_id") or (
                        "M-" + uuid.uuid4().hex[:12])
                    sep = payload_obj.get("sep", ",")
                    max_segments = int(payload_obj.get("max_segments", 4))
                else:
                    payload = self._read_body()
                    q = urllib.parse.parse_qs(parsed.query)
                    mid = q.get("message_id", ["M-" + uuid.uuid4().hex[:12]])[0]
                    sep = q.get("sep", [","])[0]
                    max_segments = int(q.get("max_segments", ["4"])[0])

                with ctx.lock:
                    with ms.MarshalLedger() as ledger:
                        report = ms.split_message(
                            mid, payload, sep=sep, max_segments=max_segments,
                            store=ctx.store, db=ctx.db, ledger=ledger)
                self._send_json(report, status=201)
            except (ValueError, UnicodeDecodeError, json.JSONDecodeError) as e:
                self._error(400, "请求无效: %s" % e)
            except Exception as e:  # noqa: BLE001
                self._error(500, "服务器错误: %s" % e)

    return Handler


def create_server(data_dir=None, port=0):
    data_dir = data_dir or os.environ.get("FEEDBACK_SPLIT_DATA", DEFAULT_DATA)
    ctx = ServiceContext(data_dir)
    httpd = ThreadingHTTPServer(("127.0.0.1", port), make_handler(ctx))
    httpd.ctx = ctx
    return httpd


def main():
    port = int(os.environ.get("FEEDBACK_SPLIT_PORT", "8766"))
    for i, a in enumerate(sys.argv[1:]):
        if a == "--port" and i + 1 < len(sys.argv):
            port = int(sys.argv[i + 1])
    httpd = create_server(port=port)
    actual = httpd.server_address[1]
    sys.stderr.write("[message-split] listening on http://127.0.0.1:%d "
                     "data=%s\n" % (actual, httpd.ctx.data_dir))
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.ctx.close()
        httpd.server_close()


if __name__ == "__main__":
    main()
