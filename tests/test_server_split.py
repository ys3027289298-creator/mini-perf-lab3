# -*- coding: utf-8 -*-
"""split_server 的端到端集成测试：真实 HTTP 端口 + 临时 SQLite 基准表。

覆盖题面最后一句的落地链路：
  接口切分 -> 返回段数 -> 段数写入 split_bench 表 -> /api/runs 可读 ->
  前端页面 / 含接口与基准表元素。
另含参数错误分支与健康检查。
"""
import json
import os
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "python"))
sys.path.insert(0, os.path.join(ROOT, "server"))

import split_server  # noqa: E402
import split_db  # noqa: E402


def http_json(method, url, obj=None, raw=None, ctype="application/json", attempts=5):
    # 共享评测机在并行波次下偶发环回 connect 超时；对连接级错误短重试，
    # 收到 HTTP 响应（含 4xx/5xx）则立即返回，不掩盖真实接口行为。
    last_exc = None
    for attempt in range(attempts):
        data = None
        headers = {}
        if raw is not None:
            data = raw if isinstance(raw, bytes) else raw.encode("utf-8")
            headers["Content-Type"] = ctype
        elif obj is not None:
            data = json.dumps(obj, ensure_ascii=False).encode("utf-8")
            headers["Content-Type"] = "application/json"
        req = urllib.request.Request(url, data=data, headers=headers, method=method)
        try:
            with urllib.request.urlopen(req, timeout=10) as r:
                return r.status, json.loads(r.read().decode("utf-8"))
        except urllib.error.HTTPError as e:
            body = e.read().decode("utf-8", "replace")
            try:
                return e.code, json.loads(body)
            except json.JSONDecodeError:
                return e.code, {"_raw": body}
        except (urllib.error.URLError, TimeoutError, ConnectionError, OSError) as e:
            last_exc = e
            time.sleep(0.4 * (attempt + 1))
    raise last_exc


class ServerIntegration(unittest.TestCase):
    tmpdir = None
    db_path = None
    httpd = None
    thread = None
    base = None

    @classmethod
    def setUpClass(cls):
        cls.tmpdir = tempfile.TemporaryDirectory(prefix="split_server_test_")
        cls.db_path = os.path.join(cls.tmpdir.name, "test_bench.db")
        cls.httpd = split_server.create_server("127.0.0.1", 0, cls.db_path)
        cls.port = cls.httpd.server_address[1]
        cls.base = "http://127.0.0.1:%d" % cls.port
        cls.thread = threading.Thread(target=cls.httpd.serve_forever, daemon=True)
        cls.thread.start()

    @classmethod
    def tearDownClass(cls):
        if cls.httpd:
            cls.httpd.shutdown()
            cls.httpd.server_close()
        if cls.thread:
            cls.thread.join(timeout=5)
        if cls.tmpdir:
            cls.tmpdir.cleanup()

    def test_01_health(self):
        st, h = http_json("GET", self.base + "/api/health")
        self.assertEqual(st, 200, h)
        self.assertTrue(h["ok"])
        self.assertIn(h["impl"], ("avx2", "scalar"))
        self.assertEqual(h["db"], os.path.abspath(self.db_path))

    def test_02_split_canonical_empty_segments(self):
        st, d = http_json("POST", self.base + "/api/split",
                          {"text": "a,b,,c,", "sep": ",", "preview": 10})
        self.assertEqual(st, 200, d)
        self.assertTrue(d["ok"])
        self.assertEqual(d["segment_count"], 5)  # a b "" c ""
        self.assertEqual(d["preview"], ["a", "b", "", "c", ""])
        self.assertEqual(d["ffi_calls"], 1)
        self.assertGreater(d["elapsed_us"], 0)
        self.assertIsInstance(d["run_id"], int)

    def test_03_split_2000_persists_count(self):
        text = ",".join("seg%017d" % i for i in range(2000))
        st, d = http_json("POST", self.base + "/api/split",
                          {"text": text, "sep": ","})
        self.assertEqual(st, 200, d)
        self.assertEqual(d["segment_count"], 2000)
        self.assertEqual(d["n_bytes"], len(text.encode("utf-8")))

        # 直接查 SQLite 基准表，段数确实落库
        rows = split_db.recent_runs(self.db_path, 100)
        counts = {r["segment_count"] for r in rows}
        self.assertIn(5, counts)
        self.assertIn(2000, counts)
        api_rows = [r for r in rows if r["source"] == "api"]
        self.assertGreaterEqual(len(api_rows), 2)
        for r in api_rows:
            self.assertEqual(r["ffi_calls"], 1)
            self.assertIsNotNone(r["e2e_us"])

        # 接口可读回基准表
        st, runs = http_json("GET", self.base + "/api/runs?limit=10")
        self.assertEqual(st, 200)
        self.assertGreaterEqual(len(runs["runs"]), 2)
        self.assertEqual(runs["runs"][0]["segment_count"], 2000)  # 最新在前

        st, stats = http_json("GET", self.base + "/api/stats")
        self.assertEqual(st, 200)
        self.assertGreaterEqual(stats["stats"]["max_segment_count"], 2000)

    def test_04_frontend_page(self):
        with urllib.request.urlopen(self.base + "/", timeout=10) as r:
            self.assertEqual(r.status, 200)
            html = r.read().decode("utf-8")
        for marker in ("切分并入库", "split_bench", "/api/runs", "segment_count",
                        "生成 200,000 段", "空段"):
            self.assertIn(marker, html, "前端缺少标记 %r" % marker)

    def test_05_error_branches(self):
        st, d = http_json("POST", self.base + "/api/split", raw="not-json",
                          ctype="application/json")
        self.assertEqual(st, 400)
        self.assertFalse(d["ok"])

        st, d = http_json("POST", self.base + "/api/split", {"sep": ","})
        self.assertEqual(st, 400)
        self.assertIn("text", d["error"])

        st, d = http_json("POST", self.base + "/api/split",
                          {"text": "abc", "sep": "，"})  # 多字节分隔符
        self.assertEqual(st, 400)

        st, d = http_json("GET", self.base + "/api/nope")
        self.assertEqual(st, 404)

    def test_06_sep_variants_and_preview_cap(self):
        st, d = http_json("POST", self.base + "/api/split",
                          {"text": "x;y;z", "sep": ";", "preview": 500})
        self.assertEqual(st, 200, d)
        self.assertEqual(d["segment_count"], 3)
        self.assertEqual(d["preview"], ["x", "y", "z"])
        # preview 被上限钳制，不影响段数
        self.assertLessEqual(len(d["preview"]), split_server.MAX_PREVIEW)


if __name__ == "__main__":
    unittest.main(verbosity=2)
