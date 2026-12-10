# -*- coding: utf-8 -*-
"""test_split_server.py —— 服务端链路集成测试。

在临时目录里起 RetrievalService（SQLite 检索表 + 文件对象存储）和
ThreadingHTTPServer（端口 0），验证题面最后一段的落地链路：
  切分 -> 词数写 retrieval_docs -> 词块进对象存储 -> HTTP 接口/前端页面
  -> 按 ID 看每条切了多少、取词表；并覆盖 CJK 分隔符兜底与 404/400。

用 `python3 -I tests/test_split_server.py` 运行。
"""
import json
import os
import sqlite3
import sys
import tempfile
import threading
import urllib.error
import urllib.request

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.abspath(os.path.join(_HERE, ".."))
sys.path.insert(0, os.path.join(_ROOT, "python"))
sys.path.insert(0, os.path.join(_ROOT, "server"))

import tokx  # noqa: E402
import retrieval_service as rs  # noqa: E402

CHECKS = 0
FAILS = 0


def check(cond, msg):
    global CHECKS, FAILS
    CHECKS += 1
    if not cond:
        FAILS += 1
        print("  FAIL:", msg)


def http_get(base, path):
    try:
        with urllib.request.urlopen(base + path, timeout=10) as r:
            return r.status, r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()


def http_post(base, path, obj):
    req = urllib.request.Request(
        base + path, data=json.dumps(obj).encode("utf-8"),
        headers={"Content-Type": "application/json"}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return r.status, json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode("utf-8"))


def main():
    with tempfile.TemporaryDirectory(prefix="tokx_srv_") as td:
        db_path = os.path.join(td, "retrieval.db")
        store_dir = os.path.join(td, "object_store")
        svc = rs.RetrievalService(db_path, store_dir)

        # ---- 服务层：ASCII 分隔符走 C blob 路径，CJK 文本按 UTF-8 正确切 ----
        text1 = "分词 检索,引擎;token 排序"
        delims1 = " ,;"
        want1 = tokx.tokenize_ref(text1, delims1)
        row1 = svc.ingest(text1, delims=delims1, doc_id="d1", title="样本一")
        check(row1["word_count"] == len(want1), "d1 词数=%d 参考=%d" % (row1["word_count"], len(want1)))
        check(want1 == ["分词", "检索", "引擎", "token", "排序"], "d1 词表内容: %r" % want1)
        check(row1["object_fmt"] == rs.BLOB_FORMAT, "d1 使用 tokx blob 格式")
        obj_path = os.path.join(store_dir, row1["object_key"])
        check(os.path.isfile(obj_path), "d1 词块已写入对象存储: %s" % row1["object_key"])
        doc, words = svc.get_words("d1")
        check(doc["id"] == "d1" and words == want1, "d1 从对象存储读回词表一致")

        con = sqlite3.connect(db_path)
        db_n = con.execute("SELECT word_count, char_len, delim_set FROM retrieval_docs WHERE id='d1'").fetchone()
        con.close()
        check(db_n is not None and db_n[0] == len(want1), "词数已写入 SQLite 检索表")
        check(db_n[1] == len(text1), "char_len 写入正确 (%s)" % (db_n,))
        check(db_n[2] == delims1, "分隔符集合落库")

        # ---- CJK 标点分隔符：逐码点兜底 + JSON 对象 ----
        row2 = svc.ingest("你好，世界；再见", delims="，；", doc_id="d2")
        check(row2["word_count"] == 3, "d2 CJK 标点切 3 词（实际 %d）" % row2["word_count"])
        check(row2["object_fmt"] == rs.JSON_FORMAT, "d2 使用 JSON 兜底格式")
        _, words2 = svc.get_words("d2")
        check(words2 == ["你好", "世界", "再见"], "d2 CJK 词表")

        ids = {d["id"] for d in svc.list_docs()}
        check(ids == {"d1", "d2"}, "列表包含两条文档: %r" % ids)

        # ---- HTTP 层 ----
        httpd = rs.build_server(svc, "127.0.0.1", 0)
        port = httpd.server_address[1]
        th = threading.Thread(target=httpd.serve_forever, daemon=True)
        th.start()
        base = "http://127.0.0.1:%d" % port
        try:
            st, body = http_get(base, "/api/health")
            check(st == 200 and json.loads(body)["ok"] is True, "health 200")
            check(json.loads(body)["impl"] in ("avx512", "avx2", "scalar"), "health 报告内核")

            st, body = http_get(base, "/")
            check(st == 200 and b"tokx" in body and "检索分词".encode() in body, "前端页面可访问")

            st, body = http_get(base, "/api/documents")
            check(st == 200, "文档列表接口 200")
            j = json.loads(body)
            check({d["id"] for d in j["documents"]} == {"d1", "d2"}, "接口列表一致")
            check(any(d["id"] == "d1" and d["word_count"] == len(want1) for d in j["documents"]),
                  "列表里每条带词数（前端表格数据源）")

            st, j = http_post(base, "/api/documents",
                              {"id": "d3", "title": "接口入库", "text": "a,,b c", "delimiters": ", "})
            check(st == 201 and j["document"]["word_count"] == 3, "POST 入库 d3 词数=3 (status=%s)" % st)

            st, body = http_get(base, "/api/documents/d3/words")
            check(st == 200, "词表接口 200")
            jw = json.loads(body)
            check(jw["words"] == ["a", "b", "c"] and jw["word_count"] == 3, "d3 词表正确: %r" % jw.get("words"))

            st, body = http_get(base, "/api/documents/d1")
            check(st == 200 and json.loads(body)["word_count"] == len(want1), "单文档接口")

            st, _ = http_get(base, "/api/documents/missing")
            check(st == 404, "缺失文档 404")

            st, j = http_post(base, "/api/documents", {"text": 12345})
            check(st == 400 and j.get("ok") is False, "非法文本 400")

            st, _ = http_get(base, "/no/such/route")
            check(st == 404, "未知路由 404")
        finally:
            httpd.shutdown()
            httpd.server_close()
            th.join(timeout=5)

    print("test_split_server: %d checks, %d failures" % (CHECKS, FAILS))
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
