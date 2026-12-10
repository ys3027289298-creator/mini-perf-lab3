# -*- coding: utf-8 -*-
"""空白压缩服务端切片冒烟测试：HTTP API + SQLite 双表 + 文件对象存储 + 前端页面。

直接运行：python3 -I tests/test_ws_server.py
也兼容 pytest（test_server_smoke）。

使用临时端口与临时目录，不碰 artifacts/ws_server.db，不起常驻进程。
"""
import json
import os
import sys
import tempfile
import threading
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PYDIR = os.path.join(ROOT, "python")
SERVERDIR = os.path.join(ROOT, "server")
for p in (PYDIR, SERVERDIR):
    if p not in sys.path:
        sys.path.insert(0, p)

import api as ws_api  # noqa: E402
import ws_baseline as wb  # noqa: E402


def _request(base, method="GET", path="/", payload=None):
    url = base + path
    data = None
    headers = {}
    if payload is not None:
        data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        headers["Content-Type"] = "application/json; charset=utf-8"
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    # 本机有 HTTP 代理（127.0.0.1:7897），访问临时本地服务必须显式绕过，
    # 否则请求会被代理转发到错误的网络命名空间而断连。
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    try:
        with opener.open(req, timeout=30) as resp:
            raw = resp.read()
            return resp.status, dict(resp.headers), raw
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers), e.read()


def test_server_smoke():
    tmp = tempfile.mkdtemp(prefix="ws_server_test_")
    db_path = os.path.join(tmp, "ws.db")
    store_dir = os.path.join(tmp, "objects")
    httpd = ws_api.create_server("127.0.0.1", 0, db_path, store_dir)
    port = httpd.server_address[1]
    base = f"http://127.0.0.1:{port}"
    thread = threading.Thread(target=httpd.serve_forever, daemon=True)
    thread.start()
    failures = []
    try:
        # 健康检查
        status, _, raw = _request(base, "GET", "/api/health")
        assert status == 200 and json.loads(raw)["ok"] is True, "health"
        print("health: PASS")

        # 前端页面
        status, headers, raw = _request(base, "GET", "/")
        html = raw.decode("utf-8")
        assert status == 200 and "text/html" in headers.get("Content-Type", "")
        assert "空白压缩" in html and "/api/compress" in html
        assert "/api/records" in html and "/api/bench/run" in html
        print("frontend index.html: PASS")

        # 压缩一条已知文本：服务端结果必须与逐字符参考一致，长度正确
        text = "  a   b\tc\n  "
        expect = wb.compress_ws_py(text)
        assert expect == "a b c" and len(expect) == 5
        status, _, raw = _request(base, "POST", "/api/compress", {"text": text})
        assert status == 200, raw
        j = json.loads(raw)
        assert j["output_len"] == len(expect) == 5, j
        assert j["input_len"] == len(text.encode("utf-8")), j
        assert j["marshal_calls"] == 1, j
        assert j["object_key"].startswith("ws/") and j["object_key"].endswith(".bin"), j
        # 对象存储里的字节就是压缩结果
        obj_path = os.path.join(store_dir, j["object_key"])
        assert os.path.isfile(obj_path), "object file missing"
        with open(obj_path, "rb") as f:
            assert f.read() == expect.encode("utf-8"), "object content mismatch"
        print(f"POST /api/compress known vector: PASS ({text!r} -> {expect!r}, key={j['object_key']})")

        # 全空白 -> 0 长度
        status, _, raw = _request(base, "POST", "/api/compress", {"text": " \t\n\r\v\f  "})
        j2 = json.loads(raw)
        assert status == 200 and j2["output_len"] == 0, j2
        assert os.path.isfile(os.path.join(store_dir, j2["object_key"]))
        with open(os.path.join(store_dir, j2["object_key"]), "rb") as f:
            assert f.read() == b""
        print("POST /api/compress all-whitespace -> empty object: PASS")

        # 压缩表落库且可经接口读回
        status, _, raw = _request(base, "GET", "/api/records?limit=10")
        recs = json.loads(raw)["records"]
        assert status == 200 and len(recs) == 2, recs
        assert recs[-1]["output_len"] == 5 and recs[0]["output_len"] == 0  # DESC
        assert recs[0]["object_key"] == j2["object_key"]
        assert httpd.ws_db.count_compressions() == 2
        print("SQLite compress_records (压缩表) + GET /api/records: PASS")

        # 迷你基准 -> 基准表
        status, _, raw = _request(base, "POST", "/api/bench/run",
                                  {"sizes": [1200, 10000], "reps": 20})
        bj = json.loads(raw)
        assert status == 200 and len(bj["rows"]) == 2 and all(r["best_us"] > 0 for r in bj["rows"])
        status, _, raw = _request(base, "GET", "/api/benchmarks")
        brows = json.loads(raw)["benchmarks"]
        assert len(brows) == 2 and all(b["passed"] in (0, 1) for b in brows)
        print(f"POST /api/bench/run + benchmark_results (基准表): PASS "
              f"(1200 best={bj['rows'][0]['best_us']:.3f}us)")

        # 错误路径
        status, _, raw = _request(base, "POST", "/api/compress", {})
        assert status == 400, (status, raw)
        status, _, raw = _request(base, "POST", "/api/compress", {"text": 123})
        assert status == 400, (status, raw)
        status, _, _ = _request(base, "GET", "/api/nope")
        assert status == 404
        print("error routes (400/404): PASS")
    except AssertionError as exc:
        failures.append(str(exc))
        raise
    finally:
        httpd.shutdown()
        httpd.server_close()
        httpd.ws_db.close()
        thread.join(timeout=5)

    if failures:
        raise AssertionError(f"{len(failures)} failures")
    print("test_ws_server: ALL PASS")


def main():
    try:
        test_server_smoke()
    except Exception as exc:  # noqa: BLE001
        print(f"test_ws_server: FAIL {type(exc).__name__}: {exc}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
