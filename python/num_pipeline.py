# -*- coding: utf-8 -*-
"""上报串管道：上报文件 -> C 快核批量判定 -> 两条处理路径 + 报表统计。

路径约定（判定结果即分叉条件，两条路互斥且穷尽）：
  - 判真（数字串）-> 服务端路径 ServerRoute：写入服务端收件箱 TSV
    （line_no / shape / fnv32 / raw），并用仓库 C 库的 FNV 哈希做服务端
    侧指纹聚合；
  - 判假（空串/字母/多小数点/…）-> 入库路径 DatabaseRoute：写入 SQLite
    ingest_records 表（含原因标签），供入库与稽核；
  - 无论走哪条，报表 report.json 与 pipeline_report 表都统计总数、
    形态/原因分布、两路计数与各阶段耗时，并做三方对账
    （server_rows + db_rows == records）。

用法：
    python3 python/num_pipeline.py
    python3 python/num_pipeline.py --input data/report_numbers.txt \
        --db data/num_ingest.db \
        --server-out artifacts/pipeline/server_path.tsv \
        --report-out artifacts/pipeline/report.json

上报文件支持：
  - 纯文本（默认）：一行一条串，LF/CRLF 均可，空行即空串记录；
  - JSON：{"records": [...]} / {"strings": [...]} / {"items": [...]}
    或顶层字符串数组。
"""
import argparse
import hashlib
import json
import os
import sqlite3
import sys
import time
from datetime import datetime, timezone

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)
sys.path.insert(0, _HERE)

import numcheck  # noqa: E402
import numdata  # noqa: E402

DEFAULT_INPUT = os.path.join(_ROOT, "data", "report_numbers.txt")
DEFAULT_DB = os.path.join(_ROOT, "data", "num_ingest.db")
DEFAULT_SERVER_OUT = os.path.join(_ROOT, "artifacts", "pipeline", "server_path.tsv")
DEFAULT_REPORT = os.path.join(_ROOT, "artifacts", "pipeline", "report.json")

LABEL_NAMES = {
    1: "int", 2: "signed_int", 3: "decimal", 4: "signed_decimal",
    10: "empty", 11: "letter", 12: "multi_dot", 13: "bare_sign",
    14: "sign_position", 15: "whitespace", 16: "bad_char",
}
SHAPE_KEYS = {1: "int", 2: "signed_int", 3: "decimal", 4: "signed_decimal"}
REASON_KEYS = {10: "empty", 11: "letter", 12: "multi_dot", 13: "bare_sign",
               14: "sign_position", 15: "whitespace", 16: "bad_char"}


def _now():
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def load_report_bytes(path):
    """读上报文件为供 C 批量内核扫描的字节缓冲，返回 (buf, kind, sha256)。"""
    with open(path, "rb") as f:
        raw = f.read()
    if path.lower().endswith(".json"):
        doc = json.loads(raw.decode("utf-8"))
        if isinstance(doc, list):
            records = doc
        elif isinstance(doc, dict):
            records = next((doc[k] for k in ("records", "strings", "items", "data")
                            if isinstance(doc.get(k), list)), None)
            if records is None:
                raise ValueError("JSON 上报文件需含 records/strings/items 列表")
        else:
            raise ValueError("不支持的 JSON 上报格式")
        text = "\n".join(str(r) for r in records) + "\n"
        return text.encode("utf-8"), "json-lines", hashlib.sha256(raw).hexdigest()
    return raw, "text-lines", hashlib.sha256(raw).hexdigest()


def split_lines(buf):
    """与 C 内核同一套分行语义：按 LF 切，去掉结尾换行的幽灵空段，
    每行剥一个行尾 CR。返回 bytes 行列表。"""
    lines = buf.split(b"\n")
    if lines and lines[-1] == b"":
        lines.pop()
    out = []
    for ln in lines:
        if ln.endswith(b"\r"):
            ln = ln[:-1]
        out.append(ln)
    return out


class ServerRoute:
    """服务端路径：合法数字串 -> 收件箱 TSV + FNV 指纹聚合。"""

    def __init__(self, path):
        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
        self.f = open(path, "w", encoding="utf-8", newline="\n")
        self.f.write("line_no\tshape\tfnv32\traw\n")
        self.count = 0
        self.fnv_checksum = 0
        self.shape_counts = {v: 0 for v in SHAPE_KEYS.values()}

    def handle(self, line_no, raw, label):
        # 合法记录只含 ASCII 数字/点/符号
        s = raw.decode("ascii")
        fnv = numcheck._LIB.p3_hash_fnv(raw) & 0xFFFFFFFF
        self.f.write("%d\t%s\t%08x\t%s\n" % (line_no, LABEL_NAMES[label], fnv, s))
        self.count += 1
        self.fnv_checksum = (self.fnv_checksum + fnv) & 0xFFFFFFFF
        self.shape_counts[SHAPE_KEYS[label]] += 1

    def close(self):
        self.f.close()


class DatabaseRoute:
    """入库路径：非法串 -> SQLite ingest_records（按 input_path+line_no 幂等）。"""

    SCHEMA = """
    CREATE TABLE IF NOT EXISTS ingest_records (
        input_path  TEXT NOT NULL,
        line_no     INTEGER NOT NULL,
        raw         TEXT NOT NULL,
        label       INTEGER NOT NULL,
        reason      TEXT NOT NULL,
        received_at TEXT NOT NULL,
        PRIMARY KEY (input_path, line_no)
    ) WITHOUT ROWID;
    CREATE TABLE IF NOT EXISTS pipeline_report (
        key   TEXT PRIMARY KEY,
        value TEXT NOT NULL
    );
    """

    def __init__(self, db_path, input_path):
        os.makedirs(os.path.dirname(os.path.abspath(db_path)), exist_ok=True)
        self.conn = sqlite3.connect(db_path)
        self.conn.executescript(self.SCHEMA)
        self.input_path = os.path.abspath(input_path)
        self.rows = []
        self.count = 0

    def handle(self, line_no, raw, label):
        # latin-1 与字节 1:1，任意上报字节都能无损落库
        self.rows.append((self.input_path, line_no,
                          raw.decode("latin-1"), int(label),
                          REASON_KEYS.get(int(label), "unknown"), _now()))
        self.count += 1

    def flush(self):
        self.conn.executemany(
            "INSERT OR REPLACE INTO ingest_records"
            "(input_path,line_no,raw,label,reason,received_at) "
            "VALUES (?,?,?,?,?,?)", self.rows)
        self.conn.commit()

    def write_report(self, summary_json):
        self.conn.execute("INSERT OR REPLACE INTO pipeline_report(key,value) "
                          "VALUES ('report', ?)", (summary_json,))
        self.conn.execute("INSERT OR REPLACE INTO pipeline_report(key,value) "
                          "VALUES ('updated_at', ?)", (_now(),))
        self.conn.commit()

    def close(self):
        self.conn.close()


def run_pipeline(input_path=DEFAULT_INPUT, db_path=DEFAULT_DB,
                 server_out=DEFAULT_SERVER_OUT, report_out=DEFAULT_REPORT,
                 verbose=True):
    t_start = time.perf_counter()
    t0 = time.perf_counter()
    buf, kind, sha = load_report_bytes(input_path)
    t_read = time.perf_counter() - t0

    # 一次 ctypes 调用完成整份文件的分行+判定+标签+统计（无逐条封送）
    t0 = time.perf_counter()
    verdicts, labels, st, n = numcheck.classify_lines_ex(buf)
    t_classify = time.perf_counter() - t0

    lines = split_lines(buf)
    if len(lines) != n:
        raise RuntimeError("分行数 %d 与 C 内核记录数 %d 不一致" % (len(lines), n))

    server = ServerRoute(server_out)
    db = DatabaseRoute(db_path, input_path)
    t0 = time.perf_counter()
    server_lines = []
    db_lines = []
    for i in range(n):
        line_no = i + 1
        raw = lines[i]
        label = int(labels[i])
        if verdicts[i]:
            server.handle(line_no, raw, label)
            server_lines.append(line_no)
        else:
            db.handle(line_no, raw, label)
            db_lines.append(line_no)
    db.flush()
    t_route = time.perf_counter() - t0
    server.close()

    t_total = time.perf_counter() - t_start

    shape_counts = {SHAPE_KEYS[i]: int(st.shape[i]) for i in range(1, 5)}
    reason_counts = {REASON_KEYS[i + 10]: int(st.reason[i]) for i in range(7)}
    reconciled = (server.count + db.count == n and
                  st.valid == server.count and st.invalid == db.count and
                  len(server_lines) == st.valid and len(db_lines) == st.invalid)

    report = {
        "schema": "num-pipeline-report/v1",
        "generated_at": _now(),
        "input": {
            "path": os.path.abspath(input_path),
            "kind": kind,
            "bytes": len(buf),
            "sha256": sha,
        },
        "counts": {
            "records": int(st.records),
            "valid": int(st.valid),
            "invalid": int(st.invalid),
            "empty": int(st.empty),
            "signed_records": int(st.signed_cnt),
            "dot_records": int(st.dot_cnt),
            "letter_records": int(st.letter_records),
            "max_line_bytes": int(st.max_len),
        },
        "shapes": shape_counts,
        "reasons": reason_counts,
        "routes": {
            "server_path": {
                "desc": "判真数字串 -> 服务端收件箱",
                "count": server.count,
                "file": os.path.abspath(server_out),
                "shapes": server.shape_counts,
                "fnv_checksum": server.fnv_checksum,
            },
            "db_path": {
                "desc": "判假串 -> SQLite 入库",
                "count": db.count,
                "db": os.path.abspath(db_path),
                "table": "ingest_records",
            },
        },
        "timing_ms": {
            "read": round(t_read * 1e3, 4),
            "classify_c_batch": round(t_classify * 1e3, 4),
            "route_and_persist": round(t_route * 1e3, 4),
            "total": round(t_total * 1e3, 4),
            "classify_ns_per_record": round(t_classify / max(1, n) * 1e9, 2),
        },
        "throughput": {
            "records_per_second_total": round(n / max(t_total, 1e-9), 1),
            "records_per_second_classify": round(n / max(t_classify, 1e-9), 1),
        },
        "reconciliation": {
            "partition_ok": bool(reconciled),
            "server_plus_db": server.count + db.count,
            "records": n,
            "server_line_range_ok": server_lines == [i + 1 for i in range(n) if verdicts[i]],
            "db_line_range_ok": db_lines == [i + 1 for i in range(n) if not verdicts[i]],
        },
    }

    os.makedirs(os.path.dirname(os.path.abspath(report_out)), exist_ok=True)
    with open(report_out, "w", encoding="utf-8") as f:
        json.dump(report, f, ensure_ascii=False, indent=2)
        f.write("\n")
    db.write_report(json.dumps(report, ensure_ascii=False))
    db.close()

    if verbose:
        print_report(report, server_out, db_path, report_out)
    if not reconciled:
        raise RuntimeError("两路对账失败：server=%d db=%d records=%d"
                           % (server.count, db.count, n))
    return report


def print_report(r, server_out, db_path, report_out):
    c = r["counts"]
    print("上报管道完成：%s（%s，%d 字节，sha256 %s…）" % (
        r["input"]["path"], r["input"]["kind"], r["input"]["bytes"],
        r["input"]["sha256"][:16]))
    print("  判定：真 %d / 假 %d（空串 %d，含字母 %d，最长 %d 字节）" % (
        c["valid"], c["invalid"], c["empty"], c["letter_records"], c["max_line_bytes"]))
    print("  形态：%s" % " ".join("%s=%d" % kv for kv in r["shapes"].items()))
    print("  原因：%s" % " ".join("%s=%d" % kv for kv in r["reasons"].items() if kv[1]))
    print("  服务端路径 %d 条 -> %s（fnv_checksum=%08x）" % (
        r["routes"]["server_path"]["count"], server_out,
        r["routes"]["server_path"]["fnv_checksum"]))
    print("  入库路径   %d 条 -> %s / ingest_records" % (
        r["routes"]["db_path"]["count"], db_path))
    t = r["timing_ms"]
    print("  耗时 ms：读 %.3f / C 批量判定 %.3f（%.2f ns/条）/ 分流落库 %.3f / 总 %.3f" % (
        t["read"], t["classify_c_batch"], t["classify_ns_per_record"],
        t["route_and_persist"], t["total"]))
    print("  对账：server+db=%d == records=%d  partition_ok=%s" % (
        r["reconciliation"]["server_plus_db"], r["reconciliation"]["records"],
        r["reconciliation"]["partition_ok"]))
    print("  报表 -> %s" % report_out)


def main(argv=None):
    ap = argparse.ArgumentParser(description="上报串数字判定 -> 服务端/入库两路管道")
    ap.add_argument("--input", default=DEFAULT_INPUT)
    ap.add_argument("--db", default=DEFAULT_DB)
    ap.add_argument("--server-out", default=DEFAULT_SERVER_OUT)
    ap.add_argument("--report-out", default=DEFAULT_REPORT)
    args = ap.parse_args(argv)
    run_pipeline(args.input, args.db, args.server_out, args.report_out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
