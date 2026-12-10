#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""upper_db —— 跑大写档位矩阵并把耗时写进 SQLite 基准表。

用法：
    python3 -I bench/upper_db.py                 # 写 artifacts/upper_bench.db
    python3 -I bench/upper_db.py --db /tmp/x.db
    python3 -I bench/upper_db.py --print-batches
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import upper_store as us  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--db", default=us.DEFAULT_DB)
    ap.add_argument("--print-batches", action="store_true")
    args = ap.parse_args()

    run_id, rows = us.run_matrix(args.db, write=True)
    print(f"run_id={run_id}  db={args.db}  kernel={us.perf3.upper_core()}")
    print(f"{'n':>8} {'best us':>10} {'med us':>10} {'ns/char':>9} "
          f"{'GB/s':>7} {'limit us':>10} {'correct':>8} {'gate':>6}")
    all_ok = True
    for r in rows:
        ok = r["pass"]
        all_ok &= ok
        print(f"{r['n']:>8} {r['best_ns']/1e3:>10.3f} {r['median_ns']/1e3:>10.3f} "
              f"{r['ns_per_char']:>9.4f} {r['gbps']:>7.2f} {r['limit_ns']/1e3:>10.3f} "
              f"{str(r['correct']):>8} {'PASS' if ok else 'FAIL':>6}")
    if args.print_batches:
        print("\n最近批次：")
        for b in us.recent_batches(args.db, 20):
            print(f"  {b['batch_id']} {b['ts']} {b['mode']} "
                  f"strings={b['n_strings']} chars={b['n_chars']} "
                  f"{(b['elapsed_ns'] or 0)/1e3:.3f} us kernel={b['kernel']}")
    print("\nDB 矩阵:", "ALL PASS" if all_ok else "SOME FAILURE")
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
