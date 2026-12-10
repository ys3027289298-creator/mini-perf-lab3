# -*- coding: utf-8 -*-
"""后缀判定服务端：路由路径 + SQLite 路由表 + 前端接口。

题面：“后缀判定跑在服务端的路由路径上，判定记录写进数据库的路由表，
结果记进库的路由表，前端按接口看每批走了哪条。”

HTTP 路由：
  GET  /                        前端页面 server/static/index.html
  GET  /api/health              服务 / C 内核 / 路由目录 / 阈值
  GET  /api/routes              四条判定路由的目录（封送模型、复杂度）
  GET  /api/gates               bench/last_run.json 的七条验收门禁状态
  GET  /api/batches?limit=N     路由表 route_batch 最近批次（前端表格）
  GET  /api/batches/<id>        某批的 route_batch 行 + route_judgement 明细
  GET  /api/stats               按路由汇总
  POST /api/suffix/batch        JSON：
                                  {"items":[{"hay":..,"suffix":..}, ...]}
                                  或 [["h","s"], ...]
                                  或 {"n":1000,"pattern":"routes","seed":..}
                                  可选 "route": "auto"|"c-packed"|"c-scalar"
                                                  |"c-legacy"|"py-char"
  POST /api/suffix/wire         请求体为 bench_suffix 线格式打包字节
                                （u32 count + 记录），?format=raw 直接回结果流

每批都写 bench/route.db：route_batch 一行（走了哪条路由、封送计数、
耗时、加速比、命中数、是否与逐字符 oracle 一致），route_judgement 每判定
一行（串长/后缀长/结果）。与 bench/bench_suffix.py、bench/report.py 同库。
仅用 Python 标准库。用法：python3 server/app.py [--port 8773]
"""
import argparse
import json
import os
import struct
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "python"))
sys.path.insert(0, os.path.join(ROOT, "bench"))

import suffix_batch as sb  # noqa: E402
import routedb  # noqa: E402
import report as bench_report  # noqa: E402
import bench_suffix as bs  # noqa: E402

STATIC_INDEX = os.path.join(HERE, "static", "index.html")
MAX_BODY = 256 * 1024 * 1024
MAX_GENERATED_N = 20_000
MAX_ITEMS = 50_000
RESULT_LIST_LIMIT = 5000
DETAIL_PAGE = 500


def json_bytes(obj):
    return json.dumps(obj, ensure_ascii=False).encode("utf-8")


def normalize_json_items(payload):
    """把多种 JSON 形态归一为 [(hay, suffix), ...]（保留 str）。"""
    if isinstance(payload, dict) and "items" in payload:
        raw_items = payload["items"]
    elif isinstance(payload, list):
        raw_items = payload
    elif isinstance(payload, dict) and ("n" in payload):
        n = int(payload.get("n", 0))
        if n <= 0 or n > MAX_GENERATED_N:
            raise ValueError("生成批次 n 需在 1..%d 之间" % MAX_GENERATED_N)
        seed = int(payload.get("seed", bs.SEED))
        return bs.gen_route_cases(n, seed=seed), "generated-routes"
    else:
        raise ValueError("请求体需为 {\"items\":[...] }、[...] 或 {\"n\":...}")

    if not isinstance(raw_items, list) or len(raw_items) > MAX_ITEMS:
        raise ValueError("items 必须是数组且长度 <= %d" % MAX_ITEMS)
    items = []
    for it in raw_items:
        if isinstance(it, (list, tuple)) and len(it) == 2:
            h, s = it
        elif isinstance(it, dict):
            h = it.get("hay", it.get("s", it.get("path")))
            s = it.get("suffix", it.get("ext"))
        else:
            raise ValueError("每条记录必须是 [hay, suffix] 或 {hay, suffix}")
        if not isinstance(h, str) or not isinstance(s, str):
            raise ValueError("hay/suffix 必须是字符串")
        items.append((h, s))
    pattern = "json-items"
    return items, pattern


def wire_meta(req):
    """解析线格式，返回 (count, [(hlen, slen), ...])；格式坏则抛 ValueError。"""
    if len(req) < 4:
        raise ValueError("线格式请求不足 4 字节计数头")
    count = struct.unpack_from("<I", req, 0)[0]
    p = 4
    metas = []
    for _ in range(count):
        if p + 8 > len(req):
            raise ValueError("线格式记录头截断")
        hlen, slen = struct.unpack_from("<II", req, p)
        p += 8
        if p + hlen + slen > len(req):
            raise ValueError("线格式记录体截断")
        metas.append((hlen, slen))
        p += hlen + slen
    return count, metas


def run_and_record(conn, items, route, source, pattern, seed_note=None):
    """执行一批路由判定、独立 oracle 核对、计时、落路由表与明细。

    返回 (api_result_dict, results_bool_list, raw_results_bytes_or_None)。
    """
    n = len(items)
    if route == "auto":
        route = sb.DEFAULT_ROUTE

    # 正式结果（一次真实执行）
    run = sb.run_route(items, route)
    results = run["results"]
    true_count = run["true_count"]
    crossings = run["crossings"]

    # 独立逐字符 oracle 全量核对（服务端不盲信 C）
    oracle_bad = 0
    for (h, s), got in zip(items, results):
        want = sb.ends_with_oracle(h, s)
        if bool(got) != want:
            oracle_bad += 1
    correct = oracle_bad == 0

    # 同口径重复计时取中位（小批少跑，大批多跑），与验收基准一致
    reps = 5 if n >= 1000 else 3
    timings = []
    for _ in range(reps):
        t0 = time.perf_counter()
        sb.run_route(items, route)
        timings.append(time.perf_counter() - t0)
    elapsed = sorted(timings)[len(timings) // 2]

    # 明细长度按 C ABI 的 UTF-8 字节口径
    judgements = []
    total_hc = total_sc = 0
    for i, (h, s) in enumerate(items):
        hb = h.encode("utf-8") if isinstance(h, str) else bytes(h)
        sb_ = s.encode("utf-8") if isinstance(s, str) else bytes(s)
        total_hc += len(hb)
        total_sc += len(sb_)
        judgements.append((i, len(hb), len(sb_), 1 if results[i] else 0))

    # c-packed 路由才有“两次封送 + 1 次 C 调用”的固定计数；其余路由按实际模型
    if route == "c-packed":
        ci, co, cc = 1, 1, 1
    else:
        ci = crossings.get("marshal_in")
        co = crossings.get("marshal_out")
        cc = crossings.get("c_calls")

    ok = bool(correct)  # 单请求不按性能阈值门禁（阈值在 make check 权威守门）
    detail = {"oracle_bad": oracle_bad, "timing_reps": reps,
              "crossings": crossings, "seed_note": seed_note}
    batch_id = routedb.insert_batch(conn, {
        "route": route, "source": source, "pattern": pattern,
        "kernel": sb.kernel_name(), "n": n,
        "total_hay_chars": total_hc, "total_suffix_chars": total_sc,
        "crossings_in": ci, "crossings_out": co, "c_calls": cc,
        "elapsed_seconds": elapsed,
        "ns_per_judgement": (elapsed / n * 1e9) if n else None,
        "true_count": true_count, "correct": int(correct), "ok": int(ok),
        "detail": json.dumps(detail, ensure_ascii=False),
    }, judgements)

    api = {
        "id": batch_id,
        "route": route,
        "route_name": sb.ROUTES[route]["name"],
        "source": source,
        "pattern": pattern,
        "n": n,
        "true_count": true_count,
        "false_count": n - true_count,
        "elapsed_ms": elapsed * 1e3,
        "ns_per_judgement": (elapsed / n * 1e9) if n else None,
        "crossings": {"marshal_in": ci, "marshal_out": co, "c_calls": cc},
        "correct": correct,
        "oracle_bad": oracle_bad,
        "ok": ok,
        "kernel": sb.kernel_name(),
        "results": [bool(x) for x in results[:RESULT_LIST_LIMIT]],
        "results_truncated": n > RESULT_LIST_LIMIT,
        "returned_results": min(n, RESULT_LIST_LIMIT),
    }
    return api, results


class SuffixHandler(BaseHTTPRequestHandler):
    server_version = "SuffixRoute/1.0"

    def _send_json(self, obj, status=200):
        body = json_bytes(obj)
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _send_bytes(self, body, content_type, status=200, headers=None):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        for k, v in (headers or {}).items():
            self.send_header(k, str(v))
        self.end_headers()
        self.wfile.write(body)

    def _read_body(self):
        length = int(self.headers.get("Content-Length", 0) or 0)
        if length > MAX_BODY:
            raise ValueError("请求体超过 %d 字节上限" % MAX_BODY)
        return self.rfile.read(length) if length else b""

    def log_message(self, fmt, *args):
        sys.stderr.write("[suffix-server] %s - %s\n"
                         % (self.address_string(), fmt % args))

    # ---------------- GET ----------------
    def do_GET(self):
        parsed = urlparse(self.path)
        path = parsed.path
        q = parse_qs(parsed.query)
        try:
            if path in ("/", "/index.html"):
                self._serve_index()
            elif path == "/api/health":
                self._send_json({
                    "ok": True, "service": "suffix-route",
                    "kernel": sb.kernel_name(),
                    "db": routedb.DB_PATH,
                    "default_route": sb.DEFAULT_ROUTE,
                    "routes": list(sb.ROUTES.keys()),
                    "thresholds": {"single_ns": bs.SINGLE_NS_BUDGET,
                                   "one_m_us": bs.ONE_M_US_BUDGET,
                                   "speedup_min": bs.SPEEDUP_MIN,
                                   "batch_n": bs.BATCH_N},
                })
            elif path == "/api/routes":
                self._send_json({"routes": list(sb.ROUTES.values()),
                                 "default": sb.DEFAULT_ROUTE})
            elif path == "/api/gates":
                lr = bench_report.gates_from_last_run()
                if lr is None:
                    self._send_json({"available": False,
                                     "hint": "先运行 make check 生成 bench/last_run.json"})
                else:
                    self._send_json({"available": True,
                                      "all_ok": lr.get("all_ok"),
                                      "clauses": lr.get("prompt_clauses"),
                                      "measurements": lr.get("python_measurements"),
                                      "c_gates": lr.get("c_gates")})
            elif path == "/api/batches":
                limit = max(1, min(int(q.get("limit", ["50"])[0]), 500))
                route = q.get("route", [None])[0]
                conn = routedb.connect()
                try:
                    rows = [bench_report.row_to_api(r)
                            for r in routedb.recent_batches(conn, limit=limit, route=route)]
                finally:
                    conn.close()
                self._send_json({"batches": rows})
            elif path.startswith("/api/batches/"):
                self._handle_batch_detail(path.rsplit("/", 1)[-1], q)
            elif path == "/api/stats":
                conn = routedb.connect()
                try:
                    self._send_json({"stats": routedb.route_stats(conn)})
                finally:
                    conn.close()
            elif path == "/favicon.ico":
                self._send_bytes(b"", "image/x-icon", status=204)
            else:
                self._send_json({"error": "not found", "path": path}, status=404)
        except Exception as e:  # 接口异常不打断连接
            self._send_json({"error": "%s: %s" % (type(e).__name__, e)}, status=500)

    def _handle_batch_detail(self, bid_raw, q):
        try:
            bid = int(bid_raw)
        except ValueError:
            self._send_json({"error": "batch id 必须是整数"}, status=400)
            return
        limit = max(1, min(int(q.get("limit", [str(DETAIL_PAGE)])[0]), 5000))
        offset = max(0, int(q.get("offset", ["0"])[0]))
        conn = routedb.connect()
        try:
            row = routedb.get_batch(conn, bid)
            if row is None:
                self._send_json({"error": "批次不存在", "id": bid}, status=404)
                return
            judgements, total = routedb.get_judgements(conn, bid, limit=limit, offset=offset)
        finally:
            conn.close()
        self._send_json({"batch": bench_report.row_to_api(row),
                         "judgements": judgements, "total": total,
                         "limit": limit, "offset": offset})

    # ---------------- POST ----------------
    def do_POST(self):
        parsed = urlparse(self.path)
        path = parsed.path
        q = parse_qs(parsed.query)
        try:
            body = self._read_body()
            if path == "/api/suffix/batch":
                self._handle_json_batch(body)
            elif path == "/api/suffix/wire":
                self._handle_wire_batch(body, q)
            else:
                self._send_json({"error": "not found", "path": path}, status=404)
        except ValueError as e:
            self._send_json({"error": str(e)}, status=400)
        except Exception as e:
            self._send_json({"error": "%s: %s" % (type(e).__name__, e)}, status=500)

    def _serve_index(self):
        if not os.path.exists(STATIC_INDEX):
            self._send_json({"error": "前端页面缺失: %s" % STATIC_INDEX}, status=500)
            return
        with open(STATIC_INDEX, "rb") as f:
            body = f.read()
        self._send_bytes(body, "text/html; charset=utf-8")

    def _handle_json_batch(self, body):
        try:
            payload = json.loads(body.decode("utf-8")) if body else {}
        except (ValueError, UnicodeDecodeError):
            raise ValueError("请求体必须是 UTF-8 JSON")
        if not isinstance(payload, dict):
            raise ValueError("JSON 顶层必须是对象")
        route = payload.get("route", "auto")
        if route != "auto" and route not in sb.ROUTES:
            raise ValueError("未知路由 %r，可选 auto/%s"
                             % (route, "/".join(sb.ROUTES)))
        items, pattern = normalize_json_items(payload)
        conn = routedb.connect()
        try:
            api, _results = run_and_record(conn, items, route,
                                           source="server", pattern=pattern)
        finally:
            conn.close()
        self._send_json(api, status=200)

    def _handle_wire_batch(self, body, q):
        if not body:
            raise ValueError("线格式请求体为空")
        count, metas = wire_meta(body)
        if count > MAX_ITEMS:
            raise ValueError("线格式批次 %d 条超过上限 %d" % (count, MAX_ITEMS))
        out, matched = sb.run_wire(body)
        results = [bool(x) for x in out]
        # 与逐字符 oracle 核对（按线格式切出的字节）
        p = 4
        bad = 0
        for i, (hlen, slen) in enumerate(metas):
            hb = body[p + 8:p + 8 + hlen]
            sb_ = body[p + 8 + hlen:p + 8 + hlen + slen]
            p += 8 + hlen + slen
            if sb.ends_with_oracle(hb, sb_) != results[i]:
                bad += 1
        fmt = q.get("format", ["json"])[0].lower()
        conn = routedb.connect()
        try:
            judgements = [(i, hl, sl, int(results[i]))
                          for i, (hl, sl) in enumerate(metas)]
            elapsed = None
            detail = {"wire_count": count, "oracle_bad": bad}
            bid = routedb.insert_batch(conn, {
                "route": "c-packed", "source": "wire", "pattern": "packed-wire",
                "kernel": sb.kernel_name(), "n": count,
                "total_hay_chars": sum(h for h, _ in metas),
                "total_suffix_chars": sum(s for _, s in metas),
                "crossings_in": 1, "crossings_out": 1, "c_calls": 1,
                "elapsed_seconds": elapsed, "ns_per_judgement": None,
                "true_count": matched, "correct": int(bad == 0),
                "ok": int(bad == 0),
                "detail": json.dumps(detail, ensure_ascii=False),
            }, judgements)
        finally:
            conn.close()

        if fmt == "raw":
            self._send_bytes(bytes(out), "application/octet-stream",
                             headers={"X-Batch-Id": str(bid),
                                      "X-True-Count": str(matched),
                                      "X-Route": "c-packed",
                                      "X-Correct": str(int(bad == 0))})
            return
        self._send_json({
            "id": bid, "route": "c-packed",
            "route_name": sb.ROUTES["c-packed"]["name"],
            "source": "wire", "pattern": "packed-wire", "n": count,
            "true_count": matched, "false_count": count - matched,
            "crossings": {"marshal_in": 1, "marshal_out": 1, "c_calls": 1},
            "correct": bad == 0, "oracle_bad": bad, "ok": bad == 0,
            "kernel": sb.kernel_name(),
            "results": results[:RESULT_LIST_LIMIT],
            "results_truncated": count > RESULT_LIST_LIMIT,
        }, status=200)


def make_server(host="127.0.0.1", port=8773):
    httpd = ThreadingHTTPServer((host, port), SuffixHandler)
    httpd.daemon_threads = True
    return httpd


def main(argv=None):
    ap = argparse.ArgumentParser(description="后缀判定路由服务")
    ap.add_argument("--host", default=os.environ.get("HOST", "127.0.0.1"))
    ap.add_argument("--port", type=int,
                    default=int(os.environ.get("PORT", "8773")))
    args = ap.parse_args(argv)
    httpd = make_server(args.host, args.port)
    print("后缀判定路由服务已启动: http://%s:%d/" % (args.host, args.port), flush=True)
    print("  前端页面   GET /", flush=True)
    print("  门禁状态   GET /api/gates | 路由目录 GET /api/routes", flush=True)
    print("  批次接口   POST /api/suffix/batch | POST /api/suffix/wire", flush=True)
    print("  路由表     GET /api/batches | GET /api/batches/<id> | GET /api/stats", flush=True)
    print("  数据库     %s（route_batch / route_judgement，kernel=%s）"
          % (routedb.DB_PATH, sb.kernel_name()), flush=True)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\n正在关闭…", flush=True)
    finally:
        httpd.server_close()


if __name__ == "__main__":
    main()
