# -*- coding: utf-8 -*-
"""
test_upper_server.py —— upper_server 的端到端冒烟（临时 SQLite + 随机端口）。

启动 server/upper_server.py 的 make_server（线程内 serve_forever），
用 urllib 走真实 HTTP 验证：
  GET  /                返回看板 HTML
  POST /api/upper 单串 / 批量，结果正确且批次落库
  GET  /api/batches     能看到刚写入的批次（每批串数/字符数）
  POST /api/bench/run   矩阵跑通并写基准表
  GET  /api/bench       读到最新档位行
  GET  /api/health      内核与累计计数
退出码非 0 即失败。
"""
import json
import os
import sys
import tempfile
import threading
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "server"))
sys.path.insert(0, os.path.join(ROOT, "python"))

# 测试用临时库（在 import upper_server 前设置，模块默认值也会读到）
_TMP = tempfile.mkdtemp(prefix="upper_server_test_")
os.environ["UPPER_DB"] = os.path.join(_TMP, "test_upper.db")

import upper_server  # noqa: E402
import upper_store as us  # noqa: E402

fails = 0


def check(cond, msg):
    global fails
    print(("  PASS " if cond else "  FAIL ") + msg)
    if not cond:
        fails += 1


def req(base, path, payload=None):
    url = base + path
    if payload is None:
        with urllib.request.urlopen(url, timeout=60) as r:
            return r.status, json.loads(r.read().decode("utf-8"))
    data = json.dumps(payload).encode("utf-8")
    r = urllib.request.Request(url, data=data,
                               headers={"Content-Type": "application/json"},
                               method="POST")
    with urllib.request.urlopen(r, timeout=120) as resp:
        return resp.status, json.loads(resp.read().decode("utf-8"))


def main():
    db = os.environ["UPPER_DB"]
    us.init_db(db)
    httpd = upper_server.make_server(db, "127.0.0.1", 0)
    port = httpd.server_address[1]
    t = threading.Thread(target=httpd.serve_forever, daemon=True)
    t.start()
    base = f"http://127.0.0.1:{port}"
    try:
        # 首页
        with urllib.request.urlopen(base + "/", timeout=10) as r:
            html = r.read().decode("utf-8")
        check(r.status == 200 and "大写" in html and "/api/batches" in html,
              "GET / 返回前端看板")

        # 健康
        st, h = req(base, "/api/health")
        check(st == 200 and h["ok"] and h["kernel"] in ("scalar", "avx2", "avx512"),
              f"GET /api/health kernel={h.get('kernel')}")

        # 单串："hello World 123" = 5+1+5+1+3 = 15 字符
        st, d = req(base, "/api/upper", {"text": "hello World 123"})
        check(st == 200 and d["result"] == "HELLO WORLD 123" and
              d["n_chars"] == 15 and d["n_strings"] == 1 and d["batch_id"],
              f"POST 单串 -> {d.get('result')} chars={d.get('n_chars')}")

        # 批量
        strings = ["abc", "XYZ", "Mix_9", ""]
        st, d = req(base, "/api/upper", {"strings": strings})
        check(st == 200 and d["results"] == ["ABC", "XYZ", "MIX_9", ""] and
              d["n_strings"] == 4 and d["n_chars"] == 3 + 3 + 5 + 0,
              "POST 批量结果/串数/字符数")

        # 批次列表
        st, d = req(base, "/api/batches?limit=50")
        batches = d["batches"]
        check(st == 200 and len(batches) >= 2, f"GET /api/batches 有 {len(batches)} 批")
        top = batches[0]
        check(top["n_strings"] == 4 and top["n_chars"] == 11 and top["mode"] == "batch",
              f"最新批次计数正确（{top['n_strings']} 串 / {top['n_chars']} 字符）")

        # DB 直查
        import sqlite3
        con = sqlite3.connect(db)
        nb = con.execute("SELECT COUNT(*) FROM batch_log").fetchone()[0]
        nc = con.execute("SELECT COALESCE(SUM(n_chars),0) FROM batch_log").fetchone()[0]
        con.close()
        check(nb >= 2 and nc == 15 + 11, f"SQLite batch_log 落库 {nb} 行 / {nc} 字符")

        # 矩阵重跑（小机约 1-3 秒）
        st, d = req(base, "/api/bench/run", {})
        check(st == 200 and d["ok"] and len(d["rows"]) == len(us.SIZES) and
              d["all_pass"], f"POST /api/bench/run 完成 {len(d['rows'])} 档 all_pass={d.get('all_pass')}")

        st, d = req(base, "/api/bench")
        check(st == 200 and d["run"] is not None and len(d["rows"]) == len(us.SIZES),
              "GET /api/bench 读到最新基准行")

        # 404
        try:
            req(base, "/api/nope")
            check(False, "未知路由应 404")
        except urllib.error.HTTPError as e:
            check(e.code == 404, "未知路由 404")

    finally:
        httpd.shutdown()
        httpd.server_close()
        t.join(timeout=5)

    print()
    if fails:
        print(f"SERVER TEST SOME FAILURE ({fails})")
        return 1
    print("SERVER TEST ALL PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
