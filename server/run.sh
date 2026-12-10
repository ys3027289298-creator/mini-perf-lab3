#!/usr/bin/env bash
# 启动 tokx 检索分词服务（标准库 + ctypes 绑定，无需 pip 依赖）。
# 可选环境变量：TOKX_HOST TOKX_PORT TOKX_DB TOKX_STORE
set -euo pipefail
cd "$(dirname "$0")/.."
exec python3 -I server/retrieval_service.py
