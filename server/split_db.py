# -*- coding: utf-8 -*-
"""split_bench —— 切分服务的 SQLite 基准表。

题面要求“段数落数据库的基准表”：服务端每处理一次切分，就把这次的
段数、串长、分隔符、耗时、内核实现写进 ``split_bench`` 表；验收的
逐档放大扫描（acceptance/accept.py）也通过同一套 record_run 落表，
前端页面按 ``GET /api/runs`` 读这张表展示每次切了多少段。

只用 Python 标准库 sqlite3，无需任何第三方依赖。
"""
from __future__ import annotations

import os
import sqlite3
from typing import Any, Iterable

SCHEMA = """
CREATE TABLE IF NOT EXISTS split_bench (
    id             INTEGER PRIMARY KEY AUTOINCREMENT,
    created_at     TEXT    NOT NULL DEFAULT (datetime('now','localtime')),
    source         TEXT    NOT NULL,           -- api / sweep / smoke
    n_bytes        INTEGER NOT NULL,           -- 本次输入串字节数
    sep            TEXT    NOT NULL,           -- 分隔符的可读表示
    segment_count  INTEGER NOT NULL,           -- 本次切出的段数（题面核心指标）
    kernel_us      REAL,                       -- C 扫描内核最佳/单次耗时(µs)
    e2e_us         REAL,                       -- 绑定+FFI+包装的端到端耗时(µs)
    impl           TEXT,                       -- avx2 / scalar
    ffi_calls      INTEGER NOT NULL DEFAULT 1, -- 本次整串 FFI 调用次数
    note           TEXT
);
CREATE INDEX IF NOT EXISTS idx_split_bench_seg     ON split_bench(segment_count);
CREATE INDEX IF NOT EXISTS idx_split_bench_created ON split_bench(created_at);
"""


def default_db_path() -> str:
    """数据库路径：$SPLIT_DB 优先，否则仓库内 server/data/split_bench.db。"""
    env = os.environ.get("SPLIT_DB", "").strip()
    if env:
        return os.path.abspath(env)
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    return os.path.join(root, "server", "data", "split_bench.db")


def sep_repr(sep_byte: int) -> str:
    """把单个分隔符字节转成可入库/展示的字符串。"""
    if 0x20 <= sep_byte < 0x7F and sep_byte != 0x27:
        return chr(sep_byte)
    names = {9: "\\t", 10: "\\n", 13: "\\r", 0: "\\0"}
    return names.get(sep_byte, "0x%02x" % sep_byte)


def connect(db_path: str | None = None) -> sqlite3.Connection:
    path = db_path or default_db_path()
    directory = os.path.dirname(os.path.abspath(path))
    os.makedirs(directory, exist_ok=True)
    conn = sqlite3.connect(path, timeout=10)
    conn.row_factory = sqlite3.Row
    conn.executescript(SCHEMA)
    return conn


def record_run(db_path: str | None, *, source: str, n_bytes: int, sep: str,
                segment_count: int, kernel_us: float | None = None,
                e2e_us: float | None = None, impl: str | None = None,
                ffi_calls: int = 1, note: str | None = None) -> int:
    """写入一次切分基准记录，返回新行 id。"""
    conn = connect(db_path)
    try:
        cur = conn.execute(
            """INSERT INTO split_bench
               (source, n_bytes, sep, segment_count, kernel_us, e2e_us,
                impl, ffi_calls, note)
               VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)""",
            (source, int(n_bytes), sep, int(segment_count),
             None if kernel_us is None else float(kernel_us),
             None if e2e_us is None else float(e2e_us),
             impl, int(ffi_calls), note),
        )
        conn.commit()
        return int(cur.lastrowid)
    finally:
        conn.close()


def row_to_dict(row: sqlite3.Row) -> dict[str, Any]:
    return {k: row[k] for k in row.keys()}


def recent_runs(db_path: str | None = None, limit: int = 50) -> list[dict[str, Any]]:
    limit = max(1, min(int(limit), 500))
    conn = connect(db_path)
    try:
        rows = conn.execute(
            """SELECT id, created_at, source, n_bytes, sep, segment_count,
                      kernel_us, e2e_us, impl, ffi_calls, note
               FROM split_bench ORDER BY id DESC LIMIT ?""",
            (limit,),
        ).fetchall()
        return [row_to_dict(r) for r in rows]
    finally:
        conn.close()


def stats(db_path: str | None = None) -> dict[str, Any]:
    conn = connect(db_path)
    try:
        total = conn.execute("SELECT COUNT(*) c, COALESCE(SUM(segment_count),0) s, "
                             "COALESCE(MAX(segment_count),0) m FROM split_bench").fetchone()
        by_source = {r[0]: r[1] for r in conn.execute(
            "SELECT source, COUNT(*) FROM split_bench GROUP BY source")}
        tiers = [row_to_dict(r) for r in conn.execute(
            """SELECT segment_count, COUNT(*) runs,
                      ROUND(MIN(e2e_us),3) min_e2e_us,
                      ROUND(AVG(e2e_us),3) avg_e2e_us
               FROM split_bench WHERE e2e_us IS NOT NULL
               GROUP BY segment_count ORDER BY segment_count""")]
        return {"total_runs": total["c"],
                "sum_segment_count": total["s"],
                "max_segment_count": total["m"],
                "by_source": by_source,
                "tiers": tiers}
    finally:
        conn.close()


def all_rows(db_path: str | None = None) -> list[dict[str, Any]]:
    """验收/导出用：按 id 升序取全部记录。"""
    conn = connect(db_path)
    try:
        rows = conn.execute(
            """SELECT id, created_at, source, n_bytes, sep, segment_count,
                      kernel_us, e2e_us, impl, ffi_calls, note
               FROM split_bench ORDER BY id ASC""").fetchall()
        return [row_to_dict(r) for r in rows]
    finally:
        conn.close()
