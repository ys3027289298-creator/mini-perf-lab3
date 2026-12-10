# -*- coding: utf-8 -*-
"""路由表 bench/route.db 的统一读写。

题面要求：“后缀判定跑在服务端的路由路径上，判定记录写进数据库的路由表，
结果记进库的路由表，前端按接口看每批走了哪条。”

两张表：
  route_batch      路由表：每批一行——走了哪条路由(route)、多少条(n)、
                   两次封送计数、耗时、每条纳秒、相对旧路径加速比、
                   命中数、与逐字符 oracle 是否一致、总判定是否达标；
  route_judgement  判定明细表：批内每条记录的串长/后缀长/结果 0|1
                   （判定记录与结果同库）。

bench/bench_suffix.py（验收基准）、server/app.py（HTTP + 前端）、
tests/test_server.py 共用本模块。数据库路径可用环境变量 P3_ROUTE_DB
覆盖（测试用临时库）。仅用 Python 标准库 sqlite3。
"""
import os
import sqlite3
from datetime import datetime

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DB_PATH = os.environ.get("P3_ROUTE_DB") or os.path.join(ROOT, "bench", "route.db")

SCHEMA = """
CREATE TABLE IF NOT EXISTS route_batch (
    id                  INTEGER PRIMARY KEY AUTOINCREMENT,
    ts                  TEXT    NOT NULL,
    route               TEXT    NOT NULL,
    source              TEXT    NOT NULL DEFAULT 'bench',
    pattern             TEXT,
    kernel              TEXT,
    n                   INTEGER NOT NULL,
    total_hay_chars     INTEGER NOT NULL DEFAULT 0,
    total_suffix_chars  INTEGER NOT NULL DEFAULT 0,
    crossings_in        INTEGER,
    crossings_out       INTEGER,
    c_calls             INTEGER,
    elapsed_seconds     REAL,
    ns_per_judgement    REAL,
    baseline_seconds    REAL,
    speedup             REAL,
    true_count          INTEGER NOT NULL DEFAULT 0,
    correct             INTEGER NOT NULL DEFAULT 0,
    ok                  INTEGER NOT NULL DEFAULT 0,
    detail              TEXT
);
CREATE INDEX IF NOT EXISTS idx_route_batch_ts ON route_batch(ts);
CREATE INDEX IF NOT EXISTS idx_route_batch_route ON route_batch(route, id);

CREATE TABLE IF NOT EXISTS route_judgement (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    batch_id    INTEGER NOT NULL REFERENCES route_batch(id),
    seq         INTEGER NOT NULL,
    hay_len     INTEGER NOT NULL,
    suffix_len  INTEGER NOT NULL,
    result      INTEGER NOT NULL,
    route       TEXT    NOT NULL
);
CREATE INDEX IF NOT EXISTS idx_route_judgement_batch ON route_judgement(batch_id, seq);
"""

BATCH_COLUMNS = [
    "ts", "route", "source", "pattern", "kernel", "n",
    "total_hay_chars", "total_suffix_chars",
    "crossings_in", "crossings_out", "c_calls",
    "elapsed_seconds", "ns_per_judgement", "baseline_seconds", "speedup",
    "true_count", "correct", "ok", "detail",
]


def connect(path=None):
    """打开（必要时建表）路由库，返回 Row 工厂连接。"""
    path = path or DB_PATH
    directory = os.path.dirname(path)
    if directory:
        os.makedirs(directory, exist_ok=True)
    conn = sqlite3.connect(path)
    conn.row_factory = sqlite3.Row
    conn.executescript(SCHEMA)
    return conn


def insert_batch(conn, record, judgements=None):
    """插入一个批次行及其逐条判定明细（同一事务），返回 batch id。

    record 的键对应 route_batch 列（缺省 ts 取本地时间）。
    judgements 为可迭代的 (seq, hay_len, suffix_len, result) 四元组。
    """
    record = dict(record)
    record.setdefault("ts", datetime.now().strftime("%Y-%m-%d %H:%M:%S"))
    cols = [c for c in BATCH_COLUMNS if c in record or c == "ts"]
    placeholders = ",".join("?" for _ in cols)
    cur = conn.execute(
        "INSERT INTO route_batch (%s) VALUES (%s)"
        % (",".join(cols), placeholders),
        [record.get(c) for c in cols],
    )
    batch_id = cur.lastrowid
    if judgements:
        route = record.get("route", "c-packed")
        conn.executemany(
            "INSERT INTO route_judgement (batch_id, seq, hay_len, suffix_len, result, route)"
            " VALUES (?, ?, ?, ?, ?, ?)",
            [(batch_id, seq, hl, sl, int(res), route)
             for seq, hl, sl, res in judgements],
        )
    conn.commit()
    return batch_id


def recent_batches(conn, limit=50, route=None, source=None):
    """最近批次（新的在前）。"""
    sql = "SELECT * FROM route_batch WHERE 1=1"
    args = []
    if route:
        sql += " AND route = ?"
        args.append(route)
    if source:
        sql += " AND source = ?"
        args.append(source)
    sql += " ORDER BY id DESC LIMIT ?"
    args.append(int(limit))
    return [dict(r) for r in conn.execute(sql, args).fetchall()]


def get_batch(conn, batch_id):
    row = conn.execute("SELECT * FROM route_batch WHERE id = ?", (batch_id,)).fetchone()
    return dict(row) if row else None


def get_judgements(conn, batch_id, limit=500, offset=0):
    rows = conn.execute(
        "SELECT seq, hay_len, suffix_len, result FROM route_judgement"
        " WHERE batch_id = ? ORDER BY seq LIMIT ? OFFSET ?",
        (batch_id, int(limit), int(offset)),
    ).fetchall()
    total = conn.execute(
        "SELECT COUNT(*) FROM route_judgement WHERE batch_id = ?", (batch_id,)
    ).fetchone()[0]
    return [dict(r) for r in rows], total


def route_stats(conn):
    """按路由汇总批次数、总判定数、平均每条纳秒与平均加速比。"""
    rows = conn.execute(
        "SELECT route, COUNT(*) AS batches, COALESCE(SUM(n),0) AS judgements,"
        " AVG(ns_per_judgement) AS avg_ns, AVG(speedup) AS avg_speedup,"
        " SUM(ok) AS ok_batches FROM route_batch GROUP BY route ORDER BY route"
    ).fetchall()
    return [dict(r) for r in rows]
