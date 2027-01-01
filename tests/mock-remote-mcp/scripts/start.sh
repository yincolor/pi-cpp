#!/usr/bin/env bash
# 前台启动模拟服务（HTTP=P, HTTPS=P+1，端口被占用自动顺延）。
# 用法: ./scripts/start.sh [额外参数，如 --log-dir /tmp/mrc-logs --no-tls]
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "${ROOT}"

NODE_BIN="${NODE_BIN:-node}"
if ! "${NODE_BIN}" -e 'const [maj]=process.versions.node.split(".").map(Number); process.exit(maj>=24?0:1)' 2>/dev/null; then
  echo "需要 Node.js >= 24，当前为 $(${NODE_BIN} -v 2>/dev/null || echo '未找到 node')" >&2
  exit 1
fi

# 首次启动若无证书，提示生成方式（server.js 也会自动尝试 openssl）
if [ ! -f "${ROOT}/certs/cert.pem" ] && [ ! -f "${ROOT}/certs/key.pem" ]; then
  if command -v openssl >/dev/null 2>&1; then
    echo "[start] 未检测到证书，将由 src/server.js 自动用 openssl 生成自签证书。"
  else
    echo "[start] 警告：未安装 openssl，HTTPS 将不可用（服务仍以 HTTP 启动）。" >&2
  fi
fi

echo "[start] node $(${NODE_BIN} -v) | cwd=${ROOT}"
exec "${NODE_BIN}" "${ROOT}/src/server.js" "$@"