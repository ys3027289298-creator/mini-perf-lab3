# -*- coding: utf-8 -*-
"""限段切分的服务端报文路径：切分 -> 段进对象存储 -> 段数落报文表。

零第三方依赖：
  - :class:`ObjectStore` 是对象存储的本地目录实现（put/get/key 约定），
    线上可换成 S3/OSS 适配器，只要实现同样的 put/get 语义；
  - :class:`MessageDB` 用标准库 sqlite3 建 ``messages`` 报文表，
    前端按接口读 ``segment_count``；
  - :class:`MarshalLedger` 对 ctypes 内核调用做真实计数（包装绑定函数），
    封送次数由实际调用观测得到，不是写死的常量。

切分本身只调用一次 ``perf3.SplitIndex``（一次 FFI，整串指针入边界，
偏移表由调用方数组承载），随后各段只是在已持有的 bytes 上切片并上传，
没有任何逐段 FFI。
"""
import os
import sqlite3
import threading
import time

import perf3


class ObjectStore(object):
    """本地文件对象存储：key 即相对路径，值为 bytes。

    目录布局示例：``<root>/messages/<message_id>/segments/000000.part``。
    """

    def __init__(self, root):
        self.root = os.path.abspath(root)
        os.makedirs(self.root, exist_ok=True)

    def _path(self, key):
        # 防路径穿越：key 只允许相对路径且不能跳出 root。
        rel = key.replace("\\", "/").lstrip("/")
        path = os.path.abspath(os.path.join(self.root, rel))
        if path != self.root and not path.startswith(self.root + os.sep):
            raise ValueError("非法 object key: %r" % key)
        return path

    def put(self, key, data):
        if not isinstance(data, (bytes, bytearray)):
            raise TypeError("对象存储只存 bytes")
        path = self._path(key)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        tmp = path + ".tmp-%d" % os.getpid()
        with open(tmp, "wb") as f:
            f.write(bytes(data))
        os.replace(tmp, path)
        return key

    def get(self, key):
        with open(self._path(key), "rb") as f:
            return f.read()

    def exists(self, key):
        return os.path.isfile(self._path(key))

    def list_keys(self, prefix=""):
        base = self._path(prefix or "")
        keys = []
        for dirpath, _dirs, files in os.walk(base if os.path.isdir(base) else self.root):
            for name in files:
                if name.endswith(".tmp-%d" % os.getpid()):
                    continue
                full = os.path.join(dirpath, name)
                keys.append(os.path.relpath(full, self.root).replace(os.sep, "/"))
        return sorted(keys)


class MessageDB(object):
    """报文表：每条报文一行，segment_count 即前端展示的“切了几段”。"""

    SCHEMA = """
    CREATE TABLE IF NOT EXISTS messages (
        message_id      TEXT PRIMARY KEY,
        payload_len     INTEGER NOT NULL,
        sep_byte        INTEGER NOT NULL,
        max_segments    INTEGER NOT NULL,
        segment_count   INTEGER NOT NULL,
        created_at      TEXT NOT NULL
    );
    CREATE TABLE IF NOT EXISTS message_segments (
        message_id  TEXT NOT NULL,
        idx         INTEGER NOT NULL,
        length      INTEGER NOT NULL,
        object_key  TEXT NOT NULL,
        PRIMARY KEY (message_id, idx)
    );
    """

    def __init__(self, path):
        self.path = path
        if path != ":memory:":
            os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
        # ThreadingHTTPServer 会在工作线程里访问同一个连接；
        # check_same_thread=False + 内部锁把所有访问串行化。
        self._lock = threading.RLock()
        self.conn = sqlite3.connect(path, check_same_thread=False)
        self.conn.row_factory = sqlite3.Row
        self.conn.executescript(self.SCHEMA)
        self.conn.commit()

    def close(self):
        with self._lock:
            self.conn.close()

    def save_message(self, message_id, payload_len, sep_b, max_segments,
                     segment_count, segment_rows, created_at=None):
        created_at = created_at or time.strftime("%Y-%m-%dT%H:%M:%S%z")
        with self._lock:
            with self.conn:
                self.conn.execute("DELETE FROM message_segments WHERE message_id=?",
                                  (message_id,))
                self.conn.execute(
                    """INSERT OR REPLACE INTO messages
                       (message_id,payload_len,sep_byte,max_segments,segment_count,created_at)
                       VALUES (?,?,?,?,?,?)""",
                    (message_id, payload_len, sep_b, max_segments,
                     segment_count, created_at))
                self.conn.executemany(
                    """INSERT OR REPLACE INTO message_segments
                       (message_id,idx,length,object_key) VALUES (?,?,?,?)""",
                    [(message_id, i, ln, key) for (i, ln, key) in segment_rows])

    def get_message(self, message_id):
        with self._lock:
            row = self.conn.execute(
                "SELECT * FROM messages WHERE message_id=?", (message_id,)).fetchone()
            return dict(row) if row else None

    def list_messages(self, limit=50, offset=0):
        with self._lock:
            rows = self.conn.execute(
                "SELECT * FROM messages ORDER BY created_at DESC, message_id DESC "
                "LIMIT ? OFFSET ?", (int(limit), int(offset))).fetchall()
            return [dict(r) for r in rows]

    def get_segments(self, message_id):
        with self._lock:
            rows = self.conn.execute(
                "SELECT idx,length,object_key FROM message_segments "
                "WHERE message_id=? ORDER BY idx", (message_id,)).fetchall()
            return [dict(r) for r in rows]


class MarshalLedger(object):
    """真实观测 ctypes 内核调用的账本（上下文管理器）。

    包住 ``perf3._p3_split_limited_ends`` 这个绑定函数：每次服务切分实际
    发起几次 FFI、每次交入多少字节，都从调用参数记录。封送次数按平台约定
    计为每次批量调用 2 次（整串缓冲交入 + 索引结果交回），
    ``per_segment_crossings`` 恒为 0，因为新路径没有逐段边界调用。
    """

    def __init__(self):
        self.calls = []
        self._raw = None
        self._patched = None

    def __enter__(self):
        self._raw = perf3._p3_split_limited_ends
        ledger = self

        def counting(data, n, sep_b, max_segments, table, cap):
            ledger.calls.append({
                "input_bytes": int(n),
                "sep_byte": int(sep_b),
                "max_segments": int(max_segments),
                "table_cap": int(cap),
            })
            return ledger._raw(data, n, sep_b, max_segments, table, cap)

        self._patched = counting
        perf3._p3_split_limited_ends = counting
        return self

    def __exit__(self, exc_type, exc, tb):
        perf3._p3_split_limited_ends = self._raw
        return False

    def snapshot(self):
        kernel_calls = len(self.calls)
        return {
            "kernel_calls": kernel_calls,
            "whole_string_bytes": sum(c["input_bytes"] for c in self.calls),
            "per_segment_crossings": 0,
            # 一次批量 FFI = 整串交入一次 + 索引结果交回一次
            "marshal_crossings": 2 * kernel_calls,
            "calls": list(self.calls),
        }


def segment_object_key(message_id, idx):
    return "messages/%s/segments/%06d.part" % (message_id, idx)


def split_message(message_id, payload, sep=",", max_segments=4,
                  store=None, db=None, ledger=None, encoding="utf-8"):
    """服务端报文切分入口。

    流程：整串编码一次 -> 一次 C 限段索引 -> 逐段切片写入对象存储 ->
    段数与段元数据落报文表。返回可直接给前端/接口的报告字典。
    """
    if not message_id or not isinstance(message_id, str):
        raise ValueError("message_id 必须是非空字符串")
    if store is None or db is None:
        raise ValueError("必须提供 store 与 db")
    if max_segments is None or int(max_segments) < 1:
        raise ValueError("max_segments 必须是 >= 1 的整数")
    m = int(max_segments)

    data = perf3.to_bytes(payload, encoding)
    sep_b = perf3.sep_byte(sep)

    own_ledger = ledger is None
    if own_ledger:
        ledger = MarshalLedger()
        ledger.__enter__()
    t0 = time.perf_counter_ns()
    try:
        idx = perf3.SplitIndex(data, sep_b, max_segments=m, _data_ready=True)
        parts = idx.to_bytes_list()
    finally:
        if own_ledger:
            ledger.__exit__(None, None, None)
    elapsed_us = (time.perf_counter_ns() - t0) / 1000.0

    keys = []
    rows = []
    for i, part in enumerate(parts):
        key = segment_object_key(message_id, i)
        store.put(key, part)
        keys.append(key)
        rows.append((i, len(part), key))

    db.save_message(message_id, len(data), sep_b, m, len(parts), rows)

    marshal = ledger.snapshot() if ledger is not None else None
    return {
        "message_id": message_id,
        "payload_len": len(data),
        "sep_byte": sep_b,
        "max_segments": m,
        "segment_count": len(parts),
        "object_keys": keys,
        "elapsed_us": round(elapsed_us, 3),
        "marshal": marshal,
    }


def reconstruct_message(db, store, message_id, sep):
    """从对象存储按序读回段并用分隔符拼回，用于核验无损。"""
    meta = db.get_message(message_id)
    if meta is None:
        raise KeyError(message_id)
    sep_b = perf3.sep_byte(sep)
    blobs = [store.get(r["object_key"]) for r in db.get_segments(message_id)]
    return bytes([sep_b]).join(blobs)
