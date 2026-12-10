# -*- coding: utf-8 -*-
"""路由库命令行取数：python3 bench/report.py [--limit N]

server/app.py 的 /api/batches 也复用 row_to_api()，保证前端与命令行同口径。
"""
import argparse
import json
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)
sys.path.insert(0, os.path.join(_ROOT, "python"))

import routedb  # noqa: E402


def row_to_api(r):
    """把 route_batch 行转成前端/接口 JSON（detail 字符串解析为对象）。"""
    if r is None:
        return None
    out = dict(r)
    detail = out.pop("detail", None)
    try:
        out["detail_obj"] = json.loads(detail) if detail else None
    except (ValueError, TypeError):
        out["detail_obj"] = None
    return out


def gates_from_last_run():
    p = os.path.join(_HERE, "last_run.json")
    if not os.path.exists(p):
        return None
    with open(p, encoding="utf-8") as f:
        return json.load(f)


def main(argv=None):
    ap = argparse.ArgumentParser(description="后缀路由表取数")
    ap.add_argument("--limit", type=int, default=20)
    ap.add_argument("--db", default=None)
    args = ap.parse_args(argv)
    conn = routedb.connect(args.db)
    try:
        rows = routedb.recent_batches(conn, limit=args.limit)
        stats = routedb.route_stats(conn)
    finally:
        conn.close()
    print("路由库：%s" % (args.db or routedb.DB_PATH))
    print("按路由汇总：")
    for s in stats:
        print("  %(route)-14s 批次数=%(batches)4d 判定数=%(judgements)8d "
              "平均ns/条=%(avg_ns)s 平均加速=%(avg_speedup)s" %
              {**s, "avg_ns": ("%.2f" % s["avg_ns"]) if s["avg_ns"] else "-",
               "avg_speedup": ("%.1fx" % s["avg_speedup"]) if s["avg_speedup"] else "-"})
    print("\n最近 %d 批：" % args.limit)
    for r in rows:
        print("  #%-5d %s %-14s source=%-7s n=%-6d ok=%d  "
              "elapsed=%s ns/条=%s speedup=%s true=%d"
              % (r["id"], r["ts"], r["route"], r["source"], r["n"], r["ok"],
                 ("%.3fms" % (r["elapsed_seconds"] * 1e3)) if r["elapsed_seconds"] is not None else "-",
                 ("%.2f" % r["ns_per_judgement"]) if r["ns_per_judgement"] is not None else "-",
                 ("%.1fx" % r["speedup"]) if r["speedup"] is not None else "-",
                 r["true_count"]))
    lr = gates_from_last_run()
    if lr:
        print("\nlast_run all_ok=%s" % lr.get("all_ok"))
        for k, v in (lr.get("prompt_clauses") or {}).items():
            print("  %-38s %s" % (k, "PASS" if v else "FAIL"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
