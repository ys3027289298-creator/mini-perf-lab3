#!/usr/bin/env bash
# 大写转换看板服务启动脚本（零第三方依赖，stdlib + ctypes 快内核）。
# 用法：server/run.sh [--port 8766] [--db artifacts/upper_bench.db]
set -euo pipefail
cd "$(dirname "$0")/.."
exec python3 -I server/upper_server.py "$@"
