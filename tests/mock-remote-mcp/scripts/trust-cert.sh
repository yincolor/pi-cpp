#!/usr/bin/env bash
# 让本机信任自签证书（Linux）。
# 优先把 certs/cert.pem 复制到系统 CA 目录并 update-ca-certificates；
# 无权限时退化为打印 NODE_EXTRA_CA_CERTS 用法（无需 root）。
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CERT="${ROOT}/certs/cert.pem"

if [ ! -f "${CERT}" ]; then
  echo "未找到 ${CERT}，请先启动一次服务生成证书。" >&2
  exit 1
fi

echo "证书: ${CERT}"
if command -v openssl >/dev/null 2>&1; then
  echo "指纹: $(openssl x509 -in "${CERT}" -noout -fingerprint -sha256 2>/dev/null)"
fi

if [ "$(id -u)" = "0" ] && [ -d /usr/local/share/ca-certificates ]; then
  cp "${CERT}" /usr/local/share/ca-certificates/mock-remote-mcp.crt
  update-ca-certificates && echo "已加入系统信任库。"
else
  cat <<EOF
无 root 权限或未找到 CA 目录，改用环境变量方式（推荐，仅影响当前进程）:
  export NODE_EXTRA_CA_CERTS="${CERT}"
  # 或单次运行:
  NODE_EXTRA_CA_CERTS="${CERT}" node src/server.js
EOF
fi