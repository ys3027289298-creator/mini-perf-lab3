#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""确定性生成数字判定任务的上报文件（纯标准库，可重复）。

默认生成随仓库交付的 data/report_numbers.txt（10000 条，固定分类配额，
与题面“判一万条”同规模）及同名 .manifest.json（期望计数，供验收对账）。

重新生成：
    python3 scripts/gen_report.py
    python3 scripts/gen_report.py --n 1000000 --out data/report_numbers_1m.txt
"""
import argparse
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)
sys.path.insert(0, os.path.join(_ROOT, "python"))

import numdata  # noqa: E402


def main(argv=None):
    ap = argparse.ArgumentParser(description="生成 numcheck 上报文本与 manifest")
    ap.add_argument("--n", type=int, default=numdata.DEFAULT_N,
                    help="记录条数（默认 10000；n=10000 时使用固定分类配额）")
    ap.add_argument("--seed", type=int, default=numdata.DEFAULT_SEED)
    ap.add_argument("--out", default=os.path.join(_ROOT, "data",
                                                  "report_numbers.txt"))
    args = ap.parse_args(argv)

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    records, manifest, manifest_path = numdata.write_report(args.out, args.n,
                                                            args.seed)
    exp = manifest["expected"]
    print("已生成上报文件：%s" % args.out)
    print("  记录 %d 条；期望判真 %d / 判假 %d；空串 %d"
          % (exp["total"], exp["valid"], exp["invalid"], exp["empty"]))
    print("  manifest：%s" % manifest_path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
