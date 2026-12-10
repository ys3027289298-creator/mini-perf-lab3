# -*- coding: utf-8 -*-
"""server/app.py 的 HTTP 接口测试：随机端口起服务 + 临时路由库。

运行：python3 tests/test_server.py（或 make test-py）
覆盖：健康检查、前端页面（含“每批/路由”文案）、路由目录、
JSON 批次（自定义 items / 生成用例 / 四种路由）、线格式 wire 接口
（JSON 与 raw 结果流）、/api/batches 与批次明细、路由表与判定明细落库、
门禁接口结构、400/404 错误分支。
"""
import json
import os
import sys
import tempfile
import threading
import unittest
import urllib.error
import urllib.request

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(_HERE, "..", "python"))
sys.path.insert(0, os.path.join(_HERE, "..", "server"))
sys.path.insert(0, os.path.join(_HERE, "..", "bench"))

import routedb  # noqa: E402
import suffix_batch as sb  # noqa: E402
import app as server_app  # noqa: E402


class ServerApiTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._tmp = tempfile.TemporaryDirectory()
        routedb.DB_PATH = os.path.join(cls._tmp.name, "test-route.db")
        cls.httpd = server_app.make_server("127.0.0.1", 0)
        cls.port = cls.httpd.server_address[1]
        cls.thread = threading.Thread(target=cls.httpd.serve_forever, daemon=True)
        cls.thread.start()
        cls.base = "http://127.0.0.1:%d" % cls.port

    @classmethod
    def tearDownClass(cls):
        cls.httpd.shutdown()
        cls.httpd.server_close()
        cls.thread.join(timeout=5)
        cls._tmp.cleanup()

    def call(self, method, path, body=None, headers=None):
        if body is not None and not isinstance(body, (bytes, bytearray)):
            data = json.dumps(body, ensure_ascii=False).encode("utf-8")
            headers = dict(headers or {})
            headers.setdefault("Content-Type", "application/json")
        else:
            data = bytes(body) if body is not None else None
        req = urllib.request.Request(self.base + path, data=data, method=method,
                                     headers=headers or {})
        try:
            with urllib.request.urlopen(req, timeout=30) as resp:
                return resp.status, resp.read(), dict(resp.headers)
        except urllib.error.HTTPError as e:
            return e.code, e.read(), dict(e.headers)

    def json_call(self, method, path, body=None, headers=None):
        status, raw, _ = self.call(method, path, body, headers)
        return status, json.loads(raw.decode("utf-8"))

    def test_01_health_and_routes(self):
        status, obj = self.json_call("GET", "/api/health")
        self.assertEqual(status, 200)
        self.assertTrue(obj["ok"])
        self.assertEqual(obj["default_route"], "c-packed")
        self.assertIn("c-packed", obj["routes"])
        self.assertEqual(obj["thresholds"]["batch_n"], 10000)
        status, routes = self.json_call("GET", "/api/routes")
        self.assertEqual(status, 200)
        ids = [r["id"] for r in routes["routes"]]
        self.assertEqual(set(ids), {"c-packed", "c-scalar", "c-legacy", "py-char"})
        packed = next(r for r in routes["routes"] if r["id"] == "c-packed")
        # 前端路由卡片读取这两个字段
        self.assertEqual(packed["crossings"], 2)
        self.assertEqual(packed["c_calls"], 1)
        for r in routes["routes"]:
            self.assertIn("model", r)
            self.assertIn("complexity", r)

    def test_02_index_page(self):
        status, raw, headers = self.call("GET", "/")
        self.assertEqual(status, 200)
        self.assertIn("text/html", headers.get("Content-Type", ""))
        text = raw.decode("utf-8")
        self.assertIn("后缀判定路由台", text)
        self.assertIn("每批", text)
        self.assertIn("路由", text)
        self.assertIn("/api/batches", text)
        self.assertIn("/api/suffix/batch", text)

    def test_03_json_items_batch_packed(self):
        body = {"route": "c-packed", "items": [
            {"hay": "/api/routes/a.json", "suffix": ".json"},
            {"hay": "/api/routes/b.html", "suffix": ".json"},
            {"hay": "abc", "suffix": "abc"},
            {"hay": "ab", "suffix": "abcdef"},
            {"hay": "x", "suffix": ""},
        ]}
        status, obj = self.json_call("POST", "/api/suffix/batch", body)
        self.assertEqual(status, 200, obj)
        self.assertEqual(obj["n"], 5)
        self.assertEqual(obj["route"], "c-packed")
        self.assertEqual(obj["results"], [True, False, True, False, True])
        self.assertEqual(obj["true_count"], 3)
        self.assertTrue(obj["correct"])
        self.assertTrue(obj["ok"])
        self.assertEqual(obj["crossings"],
                         {"marshal_in": 1, "marshal_out": 1, "c_calls": 1})
        self.assertGreater(obj["elapsed_ms"], 0)
        self.assertIsNotNone(obj["id"])

    def test_04_generated_batch_and_route_selection(self):
        status, obj = self.json_call("POST", "/api/suffix/batch",
                                    {"n": 500, "pattern": "routes", "route": "auto"})
        self.assertEqual(status, 200, obj)
        self.assertEqual(obj["n"], 500)
        self.assertEqual(obj["route"], "c-packed")
        self.assertTrue(obj["correct"])
        self.assertEqual(obj["true_count"], 250)  # 偶数条拼真后缀

        for route in ("py-char", "c-scalar", "c-legacy"):
            status, o = self.json_call("POST", "/api/suffix/batch", {
                "route": route,
                "items": [["/a/x.json", ".json"], ["/a/x.html", ".json"],
                          ["short", "longer-suffix"]]})
            self.assertEqual(status, 200, o)
            self.assertEqual(o["route"], route)
            self.assertEqual(o["results"], [True, False, False])
            self.assertTrue(o["correct"], route)

    def test_05_wire_endpoint_json_and_raw(self):
        pairs = [(b"/api/routes/w.json", b".json"),
                 (b"/api/routes/w.html", b".json"),
                 (b"abc", b"abcd")]
        wire = sb._marshal_in(pairs)
        status, obj = self.json_call("POST", "/api/suffix/wire", wire,
                                     {"Content-Type": "application/octet-stream"})
        self.assertEqual(status, 200, obj)
        self.assertEqual(obj["n"], 3)
        self.assertEqual(obj["results"], [True, False, False])
        self.assertEqual(obj["crossings"]["c_calls"], 1)
        self.assertTrue(obj["correct"])
        wire_id = obj["id"]

        status, body, headers = self.call(
            "POST", "/api/suffix/wire?format=raw", wire,
            {"Content-Type": "application/octet-stream"})
        self.assertEqual(status, 200)
        self.assertEqual(headers.get("Content-Type"), "application/octet-stream")
        self.assertEqual(body, bytes([1, 0, 0]))
        self.assertEqual(headers.get("X-True-Count"), "1")
        self.assertEqual(headers.get("X-Route"), "c-packed")
        self.assertEqual(int(headers.get("X-Batch-Id")), wire_id + 1)

    def test_06_batches_api_detail_and_db_rows(self):
        status, obj = self.json_call("GET", "/api/batches?limit=50")
        self.assertEqual(status, 200)
        # test_03..test_05 至少 6 个 POST 批次（03 一个、04 四个、05 两个）
        self.assertGreaterEqual(len(obj["batches"]), 6)
        for b in obj["batches"]:
            self.assertIn("route", b)
            self.assertIn("ts", b)
            self.assertIn("n", b)
            self.assertIn("detail_obj", b)

        first_id = obj["batches"][-1]["id"]  # 最早的一批
        status, detail = self.json_call("GET", "/api/batches/%d?limit=10" % first_id)
        self.assertEqual(status, 200)
        self.assertEqual(detail["batch"]["id"], first_id)
        self.assertGreaterEqual(detail["total"], 3)
        self.assertLessEqual(len(detail["judgements"]), 10)
        j0 = detail["judgements"][0]
        self.assertIn("hay_len", j0)
        self.assertIn("suffix_len", j0)
        self.assertIn(j0["result"], (0, 1))

        conn = routedb.connect(routedb.DB_PATH)
        try:
            n_batch = conn.execute("SELECT COUNT(*) FROM route_batch").fetchone()[0]
            n_judg = conn.execute("SELECT COUNT(*) FROM route_judgement").fetchone()[0]
            routes = {r[0] for r in conn.execute("SELECT DISTINCT route FROM route_batch")}
            stats = routedb.route_stats(conn)
        finally:
            conn.close()
        self.assertGreaterEqual(n_batch, 6)
        self.assertGreater(n_judg, 0)
        self.assertIn("c-packed", routes)
        self.assertIn("py-char", routes)
        self.assertTrue(any(s["route"] == "c-packed" for s in stats))

    def test_07_gates_endpoint_shape(self):
        status, obj = self.json_call("GET", "/api/gates")
        self.assertEqual(status, 200)
        self.assertIn("available", obj)
        if obj["available"]:
            self.assertTrue(obj["all_ok"] in (True, False))
            self.assertIn("batch_two_marshals", obj["clauses"])

    def test_08_bad_requests_and_404(self):
        status, obj = self.json_call("POST", "/api/suffix/batch", b"{not json",
                                     {"Content-Type": "application/json"})
        self.assertEqual(status, 400)
        self.assertIn("error", obj)

        status, obj = self.json_call("POST", "/api/suffix/batch",
                                     {"route": "nope", "items": []})
        self.assertEqual(status, 400)

        status, obj = self.json_call("POST", "/api/suffix/batch", {"n": 999999})
        self.assertEqual(status, 400)

        status, obj = self.json_call("POST", "/api/suffix/wire", b"\x01\x00")
        self.assertEqual(status, 400)

        status, obj = self.json_call("GET", "/api/nope")
        self.assertEqual(status, 404)
        status, obj = self.json_call("GET", "/api/batches/abc")
        self.assertEqual(status, 400)
        status, obj = self.json_call("GET", "/api/batches/99999999")
        self.assertEqual(status, 404)


if __name__ == "__main__":
    unittest.main(verbosity=2)
