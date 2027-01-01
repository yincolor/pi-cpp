#!/usr/bin/env bash
# scripts/gen-cert.sh —— 生成 HTTPS 自签证书（HTTP=P / HTTPS=P+1 的 P+1 侧使用）
# 依赖：openssl（Node 内置 crypto 无法产出 X.509，这是唯一外部依赖）
# 用法：./scripts/gen-cert.sh [输出目录]   默认输出到 <项目根>/certs
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${1:-$ROOT/certs}"
CN="${CN:-127.0.0.1}"
DAYS="${DAYS:-3650}"          # 10 年，避免验收期间过期

command -v openssl >/dev/null 2>&1 || {
  echo "[gen-cert] ERROR: 未找到 openssl，请先安装（apt install openssl / brew install openssl）" >&2
  exit 127
}

mkdir -p "$OUT"
CRT="$OUT/cert.pem"
KEY="$OUT/key.pem"

if [[ -f "$CRT" && -f "$KEY" && "${FORCE:-0}" != "1" ]]; then
  echo "[gen-cert] 已存在，跳过生成：$CRT"
else
  openssl req -x509 -newkey rsa:2048 -sha256 -nodes \
    -keyout "$KEY" -out "$CRT" -days "$DAYS" \
    -subj "/CN=$CN/O=mock-remote-mcp/OU=local-test" \
    -addext "subjectAltName=IP:127.0.0.1,IP:::1,DNS:localhost" \
    -addext "basicConstraints=critical,CA:TRUE" \
    -addext "extendedKeyUsage=serverAuth" \
    2>/dev/null
  chmod 600 "$KEY"
  echo "[gen-cert] 已生成：$CRT"
  echo "[gen-cert] 私钥    ：$KEY"
fi

echo "[gen-cert] 指纹(SHA256)：$(openssl x509 -in "$CRT" -noout -fingerprint -sha256 | cut -d= -f2)"
echo "[gen-cert] 有效期至  ：$(openssl x509 -in "$CRT" -noout -enddate | cut -d= -f2)"
cat <<EOF
[gen-cert] pi-cpp 侧信任方式（三选一）：
  1) 环境变量：export NODE_EXTRA_CA_CERTS="$CRT"
  2) 系统信任：sudo cp "$CRT" /usr/local/share/ca-certificates/mock-remote-mcp.crt && sudo update-ca-certificates
  3) 单次放行：pi-cpp 若支持 --insecure / NODE_TLS_REJECT_UNAUTHORIZED=0，仅测试用
[gen-cert] 说明：证书 CN=127.0.0.1，SAN 含 127.0.0.1 / ::1 / localhost，
  因此 https://127.0.0.1:<P+1>/mcp 与 https://localhost:<P+1>/mcp 均可校验通过。
EOF