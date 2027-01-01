#!/usr/bin/env bash
# 一键冒烟：覆盖验收 7 条标准的关键链路（HTTP 侧）。
# 用法: ./scripts/smoke.sh [BASE_URL]
# 默认 BASE_URL 取自 http_port.txt。
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
HP="${ROOT}/http_port.txt"
BASE="${1:-}"
if [ -z "${BASE}" ]; then
  [ -f "${HP}" ] || { echo "缺少 ${HP}，请先启动服务"; exit 1; }
  P="$(head -n1 "${HP}" | tr -d '[:space:]')"
  BASE="http://127.0.0.1:${P}"
fi

C=/tmp/mrc-cookies-$$.txt
PASS=0; FAIL=0
ok(){ echo "  [PASS] $1"; PASS=$((PASS+1)); }
no(){ echo "  [FAIL] $1"; FAIL=$((FAIL+1)); }
chk(){ # chk <desc> <expected> <actual>
  if [ "$2" = "$3" ]; then ok "$1 ($3)"; else no "$1 (期望 $2, 实得 $3)"; fi
}

echo "== smoke: ${BASE} =="

# 0. healthz
chk "healthz" 200 "$(curl -s -o /dev/null -w '%{http_code}' "${BASE}/healthz")"

# 1. 未认证 -> 401 + resource_metadata
H=$(curl -s -D - -o /dev/null "${BASE}/mcp" -X POST \
  -H 'Content-Type: application/json' -H 'Accept: application/json, text/event-stream' \
  -d '{"jsonrpc":"2.0","id":1,"method":"tools/list","params":{}}')
chk "未认证状态码" 401 "$(printf '%s' "$H" | awk 'NR==1{print $2}')"
printf '%s' "$H" | grep -qi 'resource_metadata=' && ok "WWW-Authenticate 含 resource_metadata" || no "缺少 resource_metadata"

# 2. DCR
REG=$(curl -s -X POST "${BASE}/register" -H 'Content-Type: application/json' \
  -d '{"redirect_uris":["http://127.0.0.1:51234/callback"]}')
CID=$(printf '%s' "$REG" | sed -n 's/.*"client_id":"\([^"]*\)".*/\1/p')
[ -n "$CID" ] && ok "DCR client_id=${CID}" || no "DCR 失败: $REG"

# 3. authorize（auto-approve 模式直接 302；手动模式走 approve 子路径）
VER="$(printf 'v%.0s' {1..64})"
CH=$(printf '%s' "$VER" | openssl dgst -sha256 -binary | openssl base64 -A | tr '+/' '-_' | tr -d '=')
Q="response_type=code&client_id=${CID}&redirect_uri=http%3A%2F%2F127.0.0.1%3A51234%2Fcallback&scope=mcp%3Aread&state=st1&code_challenge=${CH}&code_challenge_method=S256"
LOC=$(curl -s -D - -o /dev/null "${BASE}/authorize?${Q}" | awk 'tolower($1)=="location:"{print $2}' | tr -d '\r')
case "$LOC" in
  "") LOC=$(curl -s -D - -o /dev/null "${BASE}/authorize/approve?${Q}" | awk 'tolower($1)=="location:"{print $2}' | tr -d '\r');;
esac
CODE=$(printf '%s' "$LOC" | sed -n 's/.*[?&]code=\([^&]*\).*/\1/p')
[ -n "$CODE" ] && ok "authorize 取得 code" || no "authorize 未取得 code (LOC=$LOC)"

# 4. token
TOK=$(curl -s -X POST "${BASE}/token" -H 'Content-Type: application/x-www-form-urlencoded' \
  -d "grant_type=authorization_code&code=${CODE}&redirect_uri=http%3A%2F%2F127.0.0.1%3A51234%2Fcallback&client_id=${CID}&code_verifier=${VER}")
AT=$(printf '%s' "$TOK" | sed -n 's/.*"access_token":"\([^"]*\)".*/\1/p')
SC=$(printf '%s' "$TOK" | sed -n 's/.*"scope":"\([^"]*\)".*/\1/p')
[ -n "$AT" ] && ok "token 取得 access_token" || no "token 失败: $TOK"
chk "默认 scope" "mcp:read" "$SC"

# 5. initialize + session
INIT=$(curl -s -D /tmp/mrc-h-$$ -o /tmp/mrc-b-$$ "${BASE}/mcp" -X POST \
  -H "Authorization: Bearer ${AT}" -H 'Content-Type: application/json' \
  -H 'Accept: application/json, text/event-stream' \
  -d '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}')
SID=$(awk 'BEGIN{IGNORECASE=1}/^Mcp-Session-Id:/{gsub(/\r/,"");print $2}' /tmp/mrc-h-$$)
PV=$(sed -n 's/.*"protocolVersion":"\([^"]*\)".*/\1/p' /tmp/mrc-b-$$)
[ -n "$SID" ] && ok "initialize 下发 session=${SID}" || no "未下发 Mcp-Session-Id"
chk "protocolVersion" "2025-11-25" "$PV"

# 6. 带 session 的 tools/list（分页）
TL=$(curl -s "${BASE}/mcp" -X POST -H "Authorization: Bearer ${AT}" \
  -H "Mcp-Session-Id: ${SID}" -H 'Content-Type: application/json' \
  -H 'Accept: application/json, text/event-stream' \
  -d '{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}')
printf '%s' "$TL" | grep -q 'nextCursor' && ok "tools/list 首页含 nextCursor" || no "缺少 nextCursor"

# 7. write_note -> 403 insufficient_scope
W=$(curl -s -D - -o /dev/null "${BASE}/mcp" -X POST -H "Authorization: Bearer ${AT}" \
  -H "Mcp-Session-Id: ${SID}" -H 'Content-Type: application/json' \
  -H 'Accept: application/json, text/event-stream' \
  -d '{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"write_note","arguments":{"text":"x"}}}')
chk "write_note 状态码" 403 "$(printf '%s' "$W" | awk 'NR==1{print $2}')"
printf '%s' "$W" | grep -q 'insufficient_scope' && ok "含 insufficient_scope" || no "缺少 insufficient_scope"

# 8. revoke_access + refresh 重试
curl -s -o /dev/null -X POST "${BASE}/_test/revoke_access" -H 'Content-Type: application/json' -d '{}'
R1=$(curl -s -o /dev/null -w '%{http_code}' "${BASE}/mcp" -X POST -H "Authorization: Bearer ${AT}" \
  -H "Mcp-Session-Id: ${SID}" -H 'Content-Type: application/json' \
  -H 'Accept: application/json' -d '{"jsonrpc":"2.0","id":4,"method":"ping","params":{}}')
chk "撤销后请求" 401 "$R1"

# 9. 静态 Bearer
S=$(curl -s "${BASE}/mcp" -X POST -H 'Authorization: Bearer static-test-token' \
  -H 'Content-Type: application/json' -H 'Accept: application/json' \
  -H 'Mcp-Protocol-Version: 2026-07-28' \
  -d '{"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"whoami","arguments":{}}}')
printf '%s' "$S" | grep -qi 'static' && ok "静态 Bearer whoami" || no "静态 Bearer 失败: $S"

# 10. 2026-07-28 免 session
V26=$(curl -s -o /dev/null -w '%{http_code}' "${BASE}/mcp" -X POST \
  -H 'Authorization: Bearer static-test-token' -H 'Content-Type: application/json' \
  -H 'Accept: application/json' -H 'Mcp-Protocol-Version: 2026-07-28' \
  -d '{"jsonrpc":"2.0","id":6,"method":"tools/list","params":{}}')
chk "2026-07-28 tools/list" 200 "$V26"

rm -f "$C" /tmp/mrc-h-$$ /tmp/mrc-b-$$
echo "== 结果: PASS=${PASS} FAIL=${FAIL} =="
[ "${FAIL}" -eq 0 ]