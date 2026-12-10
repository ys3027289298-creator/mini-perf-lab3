# -*- coding: utf-8 -*-
"""message_service + server/app 的端到端测试：

  切分 -> 段进本地对象存储 -> 段数落 sqlite 报文表 -> HTTP 接口/前端页面可读。
服务用端口 0 起在后台线程，数据目录用临时目录，不依赖外部服务。
"""
import json
import os
import shutil
import sys
import tempfile
import threading
import unittest
import urllib.request
import urllib.error

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "python"))
sys.path.insert(0, os.path.join(ROOT, "server"))

import message_service as ms  # noqa: E402
import app as server_app  # noqa: E402


def http_get(url, raw=False):
    try:
        with urllib.request.urlopen(url, timeout=10) as r:
            body = r.read()
            return (r.status, body) if raw else (r.status, json.loads(body.decode("utf-8")))
    except urllib.error.HTTPError as e:
        body = e.read()
        return (e.code, body) if raw else (e.code, json.loads(body.decode("utf-8")))


def http_post_json(url, obj):
    data = json.dumps(obj).encode("utf-8")
    req = urllib.request.Request(url, data=data, method="POST",
                                 headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return r.status, json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode("utf-8"))


class TestServiceLayer(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="split-svc-")
        self.store = ms.ObjectStore(os.path.join(self.tmp, "objects"))
        self.db = ms.MessageDB(os.path.join(self.tmp, "messages.db"))

    def tearDown(self):
        self.db.close()
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_split_persists_count_and_objects_and_reconstructs(self):
        payload = ",".join("字段%d" % i for i in range(20))  # 中文 + 逗号
        with ms.MarshalLedger() as ledger:
            report = ms.split_message("msg-1", payload, sep=",", max_segments=4,
                                      store=self.store, db=self.db, ledger=ledger)
        self.assertEqual(report["segment_count"], 4)
        self.assertEqual(report["max_segments"], 4)
        self.assertEqual(len(report["object_keys"]), 4)
        # 账本来自真实 ctypes 调用观测
        m = report["marshal"]
        self.assertEqual(m["kernel_calls"], 1)
        self.assertEqual(m["whole_string_bytes"], len(payload.encode("utf-8")))
        self.assertEqual(m["per_segment_crossings"], 0)
        self.assertEqual(m["marshal_crossings"], 2)
        # 报文表：前端按接口看的段数
        row = self.db.get_message("msg-1")
        self.assertIsNotNone(row)
        self.assertEqual(row["segment_count"], 4)
        self.assertEqual(row["payload_len"], len(payload.encode("utf-8")))
        self.assertEqual(row["sep_byte"], 44)
        # 段元数据与对象文件
        segs = self.db.get_segments("msg-1")
        self.assertEqual([s["idx"] for s in segs], [0, 1, 2, 3])
        for s in segs:
            self.assertTrue(self.store.exists(s["object_key"]))
            self.assertEqual(s["length"], len(self.store.get(s["object_key"])))
        # 尾段收底 + 无损拼回
        restored = ms.reconstruct_message(self.db, self.store, "msg-1", ",")
        self.assertEqual(restored.decode("utf-8"), payload)
        tail = self.store.get(segs[3]["object_key"]).decode("utf-8")
        self.assertEqual(tail, ",".join("字段%d" % i for i in range(3, 20)))
        # 列表接口数据源
        listing = self.db.list_messages()
        self.assertEqual([r["message_id"] for r in listing], ["msg-1"])

    def test_cap_larger_than_natural(self):
        report = ms.split_message("msg-2", "a,b", ",", 40,
                                  store=self.store, db=self.db)
        self.assertEqual(report["segment_count"], 2)
        self.assertEqual(ms.reconstruct_message(
            self.db, self.store, "msg-2", ","), b"a,b")

    def test_object_store_rejects_traversal(self):
        with self.assertRaises(ValueError):
            self.store.put("../escape", b"x")


class TestHttpApi(unittest.TestCase):
    httpd = None
    thread = None
    tmp = None
    port = None

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp(prefix="split-http-")
        cls.httpd = server_app.create_server(data_dir=cls.tmp, port=0)
        cls.port = cls.httpd.server_address[1]
        cls.thread = threading.Thread(target=cls.httpd.serve_forever, daemon=True)
        cls.thread.start()

    @classmethod
    def tearDownClass(cls):
        cls.httpd.shutdown()
        cls.httpd.ctx.close()
        cls.httpd.server_close()
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def url(self, path):
        return "http://127.0.0.1:%d%s" % (self.port, path)

    def test_health_and_frontend(self):
        st, body = http_get(self.url("/api/health"))
        self.assertEqual(st, 200)
        self.assertTrue(body["ok"])
        st, html = http_get(self.url("/"), raw=True)
        self.assertEqual(st, 200)
        self.assertIn("报文限段切分", html.decode("utf-8"))

    def test_post_json_then_query_api(self):
        payload = "a,b,c,d,e,f"
        st, rep = http_post_json(self.url("/api/messages"),
                                  {"message_id": "http-1", "payload": payload,
                                   "sep": ",", "max_segments": 4})
        self.assertEqual(st, 201, rep)
        self.assertEqual(rep["segment_count"], 4)
        self.assertEqual(rep["marshal"]["kernel_calls"], 1)
        # 前端按接口看每条报文切了几段
        st, msg = http_get(self.url("/api/messages/http-1"))
        self.assertEqual(st, 200)
        self.assertEqual(msg["segment_count"], 4)
        st, listing = http_get(self.url("/api/messages?limit=10"))
        self.assertTrue(any(m["message_id"] == "http-1" for m in listing["messages"]))
        # 段元数据 + 原始段字节
        st, segs = http_get(self.url("/api/messages/http-1/segments"))
        self.assertEqual(st, 200)
        self.assertEqual(len(segs["segments"]), 4)
        st, raw = http_get(self.url("/api/messages/http-1/segments/3"), raw=True)
        self.assertEqual(st, 200)
        self.assertEqual(raw, b"d,e,f")
        # 拼回无损
        joined = b",".join(
            http_get(self.url("/api/messages/http-1/segments/%d" % i), raw=True)[1]
            for i in range(4))
        self.assertEqual(joined, payload.encode())

    def test_post_octet_stream(self):
        body = b"x;y;z;w"
        req = urllib.request.Request(
            self.url("/api/messages?sep=%3B&max_segments=2&message_id=http-bin"),
            data=body, method="POST",
            headers={"Content-Type": "application/octet-stream"})
        with urllib.request.urlopen(req, timeout=10) as r:
            rep = json.loads(r.read().decode("utf-8"))
        self.assertEqual(rep["segment_count"], 2)
        st, raw0 = http_get(self.url("/api/messages/http-bin/segments/0"), raw=True)
        self.assertEqual(raw0, b"x")
        st, raw = http_get(self.url("/api/messages/http-bin/segments/1"), raw=True)
        self.assertEqual(raw, b"y;z;w")

    def test_errors(self):
        st, _ = http_get(self.url("/api/messages/missing"))
        self.assertEqual(st, 404)
        st, body = http_post_json(self.url("/api/messages"), {"payload": 123})
        self.assertEqual(st, 400)
        req = urllib.request.Request(self.url("/api/nope"))
        try:
            urllib.request.urlopen(req, timeout=10)
            self.fail("expected 404")
        except urllib.error.HTTPError as e:
            self.assertEqual(e.code, 404)


if __name__ == "__main__":
    unittest.main(verbosity=2)
