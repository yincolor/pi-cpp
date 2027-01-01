#!/usr/bin/env bash
# 重置模拟服务：撤销全部 token、清空 session 与授权码。
# 前置：服务已在运行（读取 http_port.txt / http_ports.txt）。
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
HP="${ROOT}/http_port.txt"
HP2="${ROOT}/http_ports.txt"

if [ ! -f "${HP}" ]; then
  echo "未找到 ${HP}，服务可能还没启动过。"
  exit 1
fi

P="$(head -n1 "${HP}" | tr -d '[:space:]')"
BASE="http://127.0.0.1:${P}"
BASE2=""
if [ -f "${HP2}" ]; then
  P2="$(head -n1 "${HP2}" | tr ',' '\n' | sed -n '2p' | tr -d '[:space:]')"
  [ -n "${P2}" ] && BASE2="https://127.0.0.1:${P2}"
fi

echo "== reset =="
curl -sS -X POST "${BASE}/_test/reset" -H 'Content-Type: application/json' -d '{}'
echo
echo "HTTP  base : ${BASE}"
[ -n "${BASE2}" ] && echo "HTTPS base : ${BASE2} (需 --trust-cert 或 NODE_TLS_REJECT_UNAUTHORIZED=0)"
echo "完成：token / session / 授权码 已清空。"