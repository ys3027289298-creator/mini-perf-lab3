# -*- coding: utf-8 -*-
"""SQLite 持久化层：压缩表 + 基准表（标准库 sqlite3，无外部依赖）。

* ``compress_records`` —— 题面“压缩记录写进数据库的压缩表”：每次压缩
  落一行（输入/输出长度、耗时、封送次数、对象 key、结果指纹）；
* ``benchmark_results`` —— 题面“结果写库的基准表”：每档基准/验收结果
  落一行（规模、实现、最佳耗时、预算、是否达标）。

连接 ``check_same_thread=False`` 并加锁，供 ThreadingHTTPServer 并发使用。
"""
from __future__ import annotations

import os
import sqlite3
import threading

SCHEMA = """
CREATE TABLE IF NOT EXISTS compress_records (
    id              INTEGER PRIMARY KEY AUTOINCREMENT,
    object_key      TEXT    NOT NULL,
    input_len       INTEGER NOT NULL,
    output_len      INTEGER NOT NULL,
    elapsed_us      REAL    NOT NULL,
    marshal_calls   INTEGER NOT NULL DEFAULT 1,
    sha256          TEXT,
    created_at      TEXT    NOT NULL DEFAULT (datetime('now','localtime'))
);
CREATE INDEX IF NOT EXISTS idx_compress_records_created
    ON compress_records(created_at);

CREATE TABLE IF NOT EXISTS benchmark_results (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    n           INTEGER NOT NULL,
    impl        TEXT    NOT NULL DEFAULT 'ctypes-p3_ws_compress',
    best_us     REAL    NOT NULL,
    limit_us    REAL,
    passed      INTEGER,
    note        TEXT,
    created_at  TEXT    NOT NULL DEFAULT (datetime('now','localtime'))
);
CREATE INDEX IF NOT EXISTS idx_benchmark_results_created
    ON benchmark_results(created_at);
"""


class WsDatabase:
    def __init__(self, path: str):
        self.path = path
        if path != ":memory:":
            directory = os.path.dirname(os.path.abspath(path))
            os.makedirs(directory, exist_ok=True)
        self._lock = threading.Lock()
        self._conn = sqlite3.connect(path, check_same_thread=False)
        self._conn.row_factory = sqlite3.Row
        self._conn.executescript(SCHEMA)
        self._conn.commit()

    def close(self):
        with self._lock:
            self._conn.close()

    # ---- 压缩表 ----
    def insert_compression(self, *, input_len, output_len, elapsed_us,
                           object_key, marshal_calls=1, sha256=None):
        with self._lock:
            cur = self._conn.execute(
                "INSERT INTO compress_records"
                "(object_key, input_len, output_len, elapsed_us, marshal_calls, sha256)"
                " VALUES (?,?,?,?,?,?)",
                (object_key, int(input_len), int(output_len), float(elapsed_us),
                 int(marshal_calls), sha256))
            self._conn.commit()
            return cur.lastrowid

    def list_compressions(self, limit=50):
        with self._lock:
            rows = self._conn.execute(
                "SELECT * FROM compress_records ORDER BY id DESC LIMIT ?",
                (int(limit),)).fetchall()
            return [dict(r) for r in rows]

    def count_compressions(self):
        with self._lock:
            return self._conn.execute("SELECT COUNT(*) FROM compress_records").fetchone()[0]

    # ---- 基准表 ----
    def insert_benchmark(self, *, n, best_us, impl="ctypes-p3_ws_compress",
                        limit_us=None, passed=None, note=""):
        with self._lock:
            cur = self._conn.execute(
                "INSERT INTO benchmark_results(n, impl, best_us, limit_us, passed, note)"
                " VALUES (?,?,?,?,?,?)",
                (int(n), impl, float(best_us),
                 None if limit_us is None else float(limit_us),
                 None if passed is None else (1 if passed else 0), note))
            self._conn.commit()
            return cur.lastrowid

    def list_benchmarks(self, limit=100):
        with self._lock:
            rows = self._conn.execute(
                "SELECT * FROM benchmark_results ORDER BY id DESC LIMIT ?",
                (int(limit),)).fetchall()
            return [dict(r) for r in rows]
