#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""retrieval_service —— 分词在检索链路上的服务端落地演示（标准库 only）。

把 tokx 高速切分接进题面描述的真实链路：

  请求文本
    -> tokx 切分（C SIMD 内核；ASCII/字节分隔符走两次封送的 blob 路径，
       含非 ASCII 分隔符时自动走逐码点参考路径保证 Unicode 语义）
    -> 词数写入 SQLite 检索表 retrieval_docs（前端按接口看每条切了多少）
    -> 切出来的词以自描述 tokx blob（或 JSON 兜底）写入对象存储目录
       ObjectStore（本地文件系统实现 S3 风格 put/get 接口，可平滑换成
       boto3/S3）
    -> HTTP JSON 接口 + server/static/index.html 前端展示每条词数与词表

运行：
  python3 -I server/retrieval_service.py
环境变量：TOKX_HOST(127.0.0.1) TOKX_PORT(18091)
          TOKX_DB(var/retrieval.db) TOKX_STORE(var/object_store)
"""
import json
import os
import sqlite3
import sys
import threading
import time
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)
sys.path.insert(0, os.path.abspath(os.path.join(_ROOT, "python")))

import tokx  # noqa: E402

STATIC_DIR = os.path.join(_HERE, "static")
DEFAULT_DB = os.path.join(_ROOT, "var", "retrieval.db")
DEFAULT_STORE = os.path.join(_ROOT, "var", "object_store")
DEFAULT_DELIMS = " ,;|:\t\n\r"
BLOB_FORMAT = "tokx-blob-v1"
JSON_FORMAT = "json-words-v1"


# ---------------------------------------------------------------------------
# 对象存储（文件系统实现，接口与 S3 客户端的 put_object/get_object 对齐）
# ---------------------------------------------------------------------------
class ObjectStore(object):
    """极简对象存储：key -> <root>/<key>（原子写 + .meta.json 旁车）。

    key 只允许安全字符，杜绝路径穿越；换真实对象存储时只需实现
    put/get/exists 三个方法。
    """

    def __init__(self, root):
        self.root = os.path.abspath(root)
        os.makedirs(self.root, exist_ok=True)
        self._lock = threading.Lock()

    @staticmethod
    def _safe_key(key):
        key = key.replace("\\", "/").lstrip("/")
        parts = []
        for part in key.split("/"):
            if part in ("", ".", ".."):
                continue
            parts.append(part)
        if not parts:
            raise ValueError("非法对象 key: %r" % key)
        return "/".join(parts)

    def _path(self, key):
        return os.path.join(self.root, self._safe_key(key))

    def put(self, key, data, content_type="application/octet-stream", meta=None):
        key = self._safe_key(key)
        path = self._path(key)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with self._lock:
            tmp = path + ".tmp-%d-%d" % (os.getpid(), id(threading.current_thread()))
            with open(tmp, "wb") as f:
                f.write(data)
                f.flush()
                os.fsync(f.fileno())
            os.replace(tmp, path)
            sidecar = path + ".meta.json"
            with open(sidecar, "w", encoding="utf-8") as f:
                json.dump({"key": key, "bytes": len(data),
                           "content_type": content_type,
                           "meta": meta or {},
                           "stored_at": time.time()}, f, ensure_ascii=False)
        return {"key": key, "bytes": len(data), "content_type": content_type}

    def get(self, key):
        with open(self._path(key), "rb") as f:
            return f.read()

    def exists(self, key):
        return os.path.isfile(self._path(key))


# ---------------------------------------------------------------------------
# 检索服务：切分 -> DB 词数 -> 对象存储词块
# ---------------------------------------------------------------------------
class RetrievalService(object):
    def __init__(self, db_path=DEFAULT_DB, store_dir=DEFAULT_STORE):
        self.db_path = os.path.abspath(db_path)
        os.makedirs(os.path.dirname(self.db_path), exist_ok=True)
        self.store = ObjectStore(store_dir)
        self._db_lock = threading.Lock()
        self._init_db()

    def _connect(self):
        con = sqlite3.connect(self.db_path, timeout=30)
        con.row_factory = sqlite3.Row
        return con

    def _init_db(self):
        with self._db_lock, self._connect() as con:
            con.execute(
                """CREATE TABLE IF NOT EXISTS retrieval_docs (
                       id           TEXT PRIMARY KEY,
                       title        TEXT,
                       char_len     INTEGER NOT NULL,
                       word_count   INTEGER NOT NULL,
                       delim_set    TEXT NOT NULL,
                       object_key   TEXT NOT NULL,
                       object_fmt   TEXT NOT NULL,
                       created_at   TEXT NOT NULL DEFAULT (datetime('now','localtime'))
                   )""")
            con.execute("CREATE INDEX IF NOT EXISTS idx_retrieval_created ON retrieval_docs(created_at)")

    @staticmethod
    def _ascii_delims(delims):
        return all(ord(c) < 128 for c in delims)

    def ingest(self, text, delims=DEFAULT_DELIMS, doc_id=None, title=None):
        if not isinstance(text, str):
            raise TypeError("text 必须是 str")
        if delims is None:
            delims = DEFAULT_DELIMS
        if not isinstance(delims, str):
            raise TypeError("delims 必须是 str")
        doc_id = (doc_id or uuid.uuid4().hex[:12]).strip()
        if not doc_id or any(c in doc_id for c in "/\\..\x00"):
            raise ValueError("非法 doc_id: %r" % doc_id)

        char_len = len(text)
        if self._ascii_delims(delims):
            # C SIMD 路径：一次 blob 整块产出，词数直接取头部。
            result = tokx.cut_blob(text, delims)
            word_count = result.w
            payload = result.blob
            fmt = BLOB_FORMAT
            object_key = "words/%s.tokx" % doc_id
            content_type = "application/x-tokx-blob"
        else:
            # 含非 ASCII 分隔符（如中文标点）：逐码点参考路径，存 JSON 词表。
            words = tokx.tokenize_ref(text, delims)
            word_count = len(words)
            payload = json.dumps(words, ensure_ascii=False).encode("utf-8")
            fmt = JSON_FORMAT
            object_key = "words/%s.json" % doc_id
            content_type = "application/json; charset=utf-8"

        stored = self.store.put(object_key, payload, content_type=content_type,
                               meta={"word_count": word_count, "delim_set": delims,
                                     "char_len": char_len, "fmt": fmt})
        row = {"id": doc_id, "title": title or "", "char_len": char_len,
               "word_count": word_count, "delim_set": delims,
               "object_key": object_key, "object_fmt": fmt,
               "created_at": time.strftime("%Y-%m-%d %H:%M:%S")}
        with self._db_lock, self._connect() as con:
            con.execute(
                """INSERT OR REPLACE INTO retrieval_docs
                   (id,title,char_len,word_count,delim_set,object_key,object_fmt,created_at)
                   VALUES (?,?,?,?,?,?,?,?)""",
                (row["id"], row["title"], row["char_len"], row["word_count"],
                 row["delim_set"], row["object_key"], row["object_fmt"], row["created_at"]))
        row["stored_bytes"] = stored["bytes"]
        return row

    def list_docs(self, limit=200):
        with self._db_lock, self._connect() as con:
            rows = con.execute(
                "SELECT id,title,char_len,word_count,delim_set,object_key,object_fmt,created_at "
                "FROM retrieval_docs ORDER BY rowid DESC LIMIT ?", (limit,)).fetchall()
        return [dict(r) for r in rows]

    def get_doc(self, doc_id):
        with self._db_lock, self._connect() as con:
            r = con.execute(
                "SELECT id,title,char_len,word_count,delim_set,object_key,object_fmt,created_at "
                "FROM retrieval_docs WHERE id=?", (doc_id,)).fetchone()
        return dict(r) if r else None

    def get_words(self, doc_id):
        doc = self.get_doc(doc_id)
        if doc is None:
            return None
        data = self.store.get(doc["object_key"])
        if doc["object_fmt"] == BLOB_FORMAT:
            words = tokx.BlobResult(data).words()
        else:
            words = json.loads(data.decode("utf-8"))
        return doc, words


# ---------------------------------------------------------------------------
# HTTP 接口（标准库）
# ---------------------------------------------------------------------------
def make_handler(service):
    class Handler(BaseHTTPRequestHandler):
        server_version = "TokxRetrieval/1.0"

        def log_message(self, fmt, *args):  # 简洁日志
            sys.stderr.write("[retrieval] %s - %s\n" % (self.address_string(), fmt % args))

        def _json(self, status, obj):
            body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def _file(self, path, ctype):
            with open(path, "rb") as f:
                body = f.read()
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            path = urlparse(self.path).path
            if path in ("/", "/index.html"):
                idx = os.path.join(STATIC_DIR, "index.html")
                if os.path.exists(idx):
                    self._file(idx, "text/html; charset=utf-8")
                else:
                    self._json(404, {"error": "index.html missing"})
                return
            if path == "/api/health":
                self._json(200, {"ok": True, "impl": tokx.native_impl().decode()})
                return
            if path == "/api/documents":
                self._json(200, {"documents": service.list_docs()})
                return
            if path.startswith("/api/documents/"):
                rest = path[len("/api/documents/"):]
                parts = rest.split("/")
                doc_id = parts[0]
                if len(parts) == 1:
                    doc = service.get_doc(doc_id)
                    self._json(200 if doc else 404, doc or {"error": "document not found", "id": doc_id})
                    return
                if len(parts) == 2 and parts[1] == "words":
                    got = service.get_words(doc_id)
                    if got is None:
                        self._json(404, {"error": "document not found", "id": doc_id})
                    else:
                        doc, words = got
                        self._json(200, {"id": doc["id"], "word_count": doc["word_count"],
                                         "object_fmt": doc["object_fmt"], "words": words})
                    return
            self._json(404, {"error": "unknown route", "path": path})

        def do_POST(self):
            path = urlparse(self.path).path
            if path != "/api/documents":
                self._json(404, {"error": "only POST /api/documents"})
                return
            try:
                length = int(self.headers.get("Content-Length", "0"))
                raw = self.rfile.read(length) if length else b"{}"
                payload = json.loads(raw.decode("utf-8"))
                text = payload["text"]
                delims = payload.get("delimiters", DEFAULT_DELIMS)
                doc_id = payload.get("id")
                title = payload.get("title")
                row = service.ingest(text, delims=delims, doc_id=doc_id, title=title)
                self._json(201, {"ok": True, "document": row})
            except (KeyError, TypeError, ValueError, json.JSONDecodeError) as e:
                self._json(400, {"ok": False, "error": str(e)})
            except Exception as e:  # 服务端不应把异常栈抛给前端
                self._json(500, {"ok": False, "error": "internal: %s" % e})

    return Handler


def build_server(service, host="127.0.0.1", port=18091):
    httpd = ThreadingHTTPServer((host, port), make_handler(service))
    httpd.daemon_threads = True
    return httpd


def main():
    db = os.environ.get("TOKX_DB", DEFAULT_DB)
    store = os.environ.get("TOKX_STORE", DEFAULT_STORE)
    host = os.environ.get("TOKX_HOST", "127.0.0.1")
    port = int(os.environ.get("TOKX_PORT", "18091"))
    service = RetrievalService(db, store)
    httpd = build_server(service, host, port)
    print("tokx retrieval service on http://%s:%d  (impl=%s)" %
          (host, port, tokx.native_impl().decode()))
    print("  db    : %s" % service.db_path)
    print("  store : %s" % service.store.root)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()


if __name__ == "__main__":
    main()
