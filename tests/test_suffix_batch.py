# -*- coding: utf-8 -*-
"""后缀批量路径的 Python 契约测试（make test-py）。

运行：python3 tests/test_suffix_batch.py
覆盖：标量内核语义（含后缀长于串/空后缀/Unicode 字节口径）、
打包批量与逐字符 oracle 的随机一致性、一万批的封送钩子计数
（恰好 1 进 1 出 1 次 C 调用）、四条路由对齐、路由库落库。
性能阈值的硬门禁在 C 测试 tests/test_suffix_batch.c 与
bench/bench_suffix.py，不在本文件重复计时。
"""
import os
import random
import sys
import tempfile
import unittest

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(_HERE, "..", "python"))

import suffix_batch as sb  # noqa: E402
import routedb  # noqa: E402


class ScalarSemanticsTest(unittest.TestCase):
    def test_kernel_loaded(self):
        self.assertTrue(sb.kernel_name())

    def test_fixed_cases(self):
        cases = [
            ("hello world", "world", 1),
            ("hello world", "hello", 0),
            ("hello", "hello", 1),
            ("hello", "ello", 1),
            ("abc", "abcdefgh", 0),   # 后缀比串长
            ("x", "xy", 0),
            ("anything", "", 1),       # 空后缀
            ("", "", 1),
            ("", "a", 0),
            ("/api/routes/list.json", ".json", 1),
            ("/api/routes/list.html", ".json", 0),
        ]
        for h, s, want in cases:
            with self.subTest(h=h, s=s):
                self.assertEqual(sb.ends_with_len(h, s), want)
                self.assertEqual(sb.ends_with_oracle(h, s), bool(want))

    def test_unicode_byte_semantics(self):
        # C ABI 按 UTF-8 字节 + 显式长度，与 bytes.endswith 同口径
        for h, s, want in [("路由/首页.html", ".html", True),
                           ("路由/首页.json", ".html", False),
                           ("café", "é", True)]:
            hb, sb_ = h.encode("utf-8"), s.encode("utf-8")
            got = sb._LIB.p3_ends_with_len(hb, len(hb), sb_, len(sb_))
            self.assertEqual(bool(got), want)
            self.assertEqual(hb.endswith(sb_), want)


class BatchCorrectnessTest(unittest.TestCase):
    def test_known_batch(self):
        items = [("a.json", ".json"), ("b.html", ".json"),
                 ("abc", "abc"), ("abc", "abcd"), ("", ""), ("x", "x")]
        out, matched = sb.run_batch(items)
        self.assertEqual(list(out), [1, 0, 1, 0, 1, 1])
        self.assertEqual(matched, 4)

    def test_empty_batch(self):
        out, matched = sb.run_batch([])
        self.assertEqual(len(out), 0)
        self.assertEqual(matched, 0)

    def test_output_buffer_reuse_and_size_check(self):
        out = bytearray(3)
        res, m = sb.run_batch([("a", "a"), ("b", "a"), ("c", "c")], out)
        self.assertIs(res, out)
        self.assertEqual(list(out), [1, 0, 1])
        with self.assertRaises(ValueError):
            sb.run_batch([("a", "a"), ("b", "b")], bytearray(1))

    def test_random_matches_oracle(self):
        rng = random.Random(20261211)
        alphabet = "abcdefghijklmnopqrstuvwxyz0123456789/._-"
        items = []
        for _ in range(4000):
            hlen = rng.randint(0, 300)
            slen = rng.randint(0, 40)
            h = "".join(rng.choice(alphabet) for _ in range(hlen))
            s = "".join(rng.choice(alphabet) for _ in range(slen))
            if hlen >= slen and rng.randrange(4) == 0:
                h = h[:hlen - slen] + s  # 注入真后缀
            items.append((h, s))
        out, matched = sb.run_batch(items)
        for i, (h, s) in enumerate(items):
            want = sb.ends_with_oracle(h, s)
            self.assertEqual(bool(out[i]), want, msg=(i, h, s))
        self.assertEqual(matched, sum(sb.ends_with_oracle(h, s) for h, s in items))

    def test_hook_counts_two_marshals_one_call(self):
        """一万批：钩子必须观察到恰好 1 进封送、1 出封送、1 次 C 调用。"""
        n = 10000
        suffixes = [".json", ".html", ".png", "/health", ".docx"]
        items = []
        for i in range(n):
            s = suffixes[i % len(suffixes)]
            h = "/api/v1/routes/%d/" % i + "a" * (20 + i % 80)
            if i % 2 == 0:
                h += s
            items.append((h, s))
        stat = {"in": 0, "out": 0, "c": 0}
        oi, oo, oc = sb._marshal_in, sb._marshal_out, sb._batch_call

        def cin(v):
            stat["in"] += 1
            return oi(v)

        def cout(v):
            stat["out"] += 1
            return oo(v)

        def ccall(*a, **k):
            stat["c"] += 1
            return oc(*a, **k)

        sb._marshal_in, sb._marshal_out, sb._batch_call = cin, cout, ccall
        try:
            out, _ = sb.run_batch(items)
        finally:
            sb._marshal_in, sb._marshal_out, sb._batch_call = oi, oo, oc
        self.assertEqual(stat, {"in": 1, "out": 1, "c": 1})
        # 钩子运行的结果仍需全对
        for i, (h, s) in enumerate(items):
            self.assertEqual(bool(out[i]), sb.ends_with_oracle(h, s), msg=i)

    def test_all_routes_agree(self):
        items = [("/a/%d.json" % i, ".json" if i % 2 == 0 else ".html")
                 for i in range(500)]
        ref = [sb.ends_with_oracle(h, s) for h, s in items]
        for route in sb.ROUTES:
            rr = sb.run_route(items, route)
            self.assertEqual(rr["results"], ref, msg=route)
        with self.assertRaises(ValueError):
            sb.run_route(items, "nope")


class RouteDbTest(unittest.TestCase):
    def test_insert_batch_and_judgements(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "route.db")
            conn = routedb.connect(path)
            bid = routedb.insert_batch(
                conn,
                {"route": "c-packed", "source": "test", "pattern": "unit",
                 "n": 3, "true_count": 2, "correct": 1, "ok": 1,
                 "crossings_in": 1, "crossings_out": 1, "c_calls": 1},
                [(0, 10, 5, 1), (1, 10, 5, 0), (2, 10, 5, 1)])
            self.assertGreater(bid, 0)
            row = routedb.get_batch(conn, bid)
            self.assertEqual(row["route"], "c-packed")
            self.assertEqual(row["n"], 3)
            rows, total = routedb.get_judgements(conn, bid)
            self.assertEqual(total, 3)
            self.assertEqual([r["result"] for r in rows], [1, 0, 1])
            recent = routedb.recent_batches(conn, route="c-packed")
            self.assertEqual(len(recent), 1)
            stats = routedb.route_stats(conn)
            self.assertEqual(stats[0]["judgements"], 3)
            conn.close()


if __name__ == "__main__":
    unittest.main(verbosity=2)
