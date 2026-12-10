#!/usr/bin/env bash
# numcheck 一键门禁：干净构建 -> C/Python 验收 -> 基准 SLA -> 上报管道。
# 退出码 0 即全过。用法：bash scripts/verify.sh
set -euo pipefail
cd "$(dirname "$0")/.."

echo "== [1/4] clean build =="
make clean
make all

echo "== [2/4] C 断言 + Python 验收（含 SLA 子进程门禁） =="
make test

echo "== [3/4] 基准（旧基线 + numcheck 专项，写 artifacts/numcheck_bench.json） =="
make bench

echo "== [4/4] 上报文件 -> 服务端/入库两路 + 报表 =="
make num-pipeline

echo
echo "VERIFY OK：正确性、20ns/次、1M<=20ms、>=50x、两路对账全部通过。"
