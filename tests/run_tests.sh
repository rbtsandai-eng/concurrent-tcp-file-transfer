#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PORT=9191
TMP_DIR="$ROOT_DIR/test_runtime"
SERVER_DIR="$TMP_DIR/server_files"
DOWNLOAD_DIR="$TMP_DIR/downloads"
LOG_FILE="$TMP_DIR/server.log"
SERVER_PID=""

cleanup() {
    if [[ -n "$SERVER_PID" ]] && kill -0 "$SERVER_PID" 2>/dev/null; then
        kill "$SERVER_PID" 2>/dev/null || true
        wait "$SERVER_PID" 2>/dev/null || true
    fi
}
trap cleanup EXIT

rm -rf "$TMP_DIR"
mkdir -p "$SERVER_DIR" "$DOWNLOAD_DIR"

printf 'small test file\nline two\n' > "$SERVER_DIR/small.txt"
printf 'second file requested on the same connection\n' > "$SERVER_DIR/second.txt"
dd if=/dev/zero of="$SERVER_DIR/big.bin" bs=1024 count=512 status=none

"$ROOT_DIR/bin/server" "$PORT" "$SERVER_DIR" "$LOG_FILE" > "$TMP_DIR/server.out" 2>&1 &
SERVER_PID=$!
sleep 1

echo "[1] multiple files over one connection"
"$ROOT_DIR/bin/client" -p "$PORT" -o "$DOWNLOAD_DIR" small.txt second.txt
cmp "$SERVER_DIR/small.txt" "$DOWNLOAD_DIR/small.txt"
cmp "$SERVER_DIR/second.txt" "$DOWNLOAD_DIR/second.txt"

echo "[2] invalid request"
if "$ROOT_DIR/bin/client" -p "$PORT" -o "$DOWNLOAD_DIR" missing.txt; then
    echo "missing file request unexpectedly succeeded" >&2
    exit 1
fi

echo "[3] explicit byte range request"
exec 3<>"/dev/tcp/127.0.0.1/$PORT"
printf 'GETRANGE small.txt 0 4\n' >&3
IFS= read -r RANGE_HEADER <&3
RANGE_PAYLOAD="$(dd bs=1 count=5 <&3 2>/dev/null)"
printf 'QUIT\n' >&3 || true
exec 3>&-
[[ "$RANGE_HEADER" == OK* ]]
[[ "$RANGE_PAYLOAD" == "small" ]]

echo "[4] concurrent clients"
"$ROOT_DIR/bin/client" -p "$PORT" -o "$DOWNLOAD_DIR/client_a" big.bin &
PID_A=$!
"$ROOT_DIR/bin/client" -p "$PORT" -o "$DOWNLOAD_DIR/client_b" small.txt big.bin &
PID_B=$!
wait "$PID_A"
wait "$PID_B"
cmp "$SERVER_DIR/big.bin" "$DOWNLOAD_DIR/client_a/big.bin"
cmp "$SERVER_DIR/big.bin" "$DOWNLOAD_DIR/client_b/big.bin"
cmp "$SERVER_DIR/small.txt" "$DOWNLOAD_DIR/client_b/small.txt"

echo "[5] interrupted transfer and resume"
rm -f "$DOWNLOAD_DIR/big.bin"
set +e
"$ROOT_DIR/bin/client" -p "$PORT" -o "$DOWNLOAD_DIR" --limit-bytes 100000 big.bin
LIMIT_RC=$?
set -e
if [[ "$LIMIT_RC" -ne 2 ]]; then
    echo "limited client should exit with code 2" >&2
    exit 1
fi
"$ROOT_DIR/bin/client" -p "$PORT" -o "$DOWNLOAD_DIR" big.bin
cmp "$SERVER_DIR/big.bin" "$DOWNLOAD_DIR/big.bin"

echo "[6] log file"
test -s "$LOG_FILE"
grep -q "status=SUCCESS" "$LOG_FILE"
grep -q "ERROR_NOT_FOUND" "$LOG_FILE"
grep -q "file=small.txt | offset=0 | bytes=5/5" "$LOG_FILE"
grep -q "file=big.bin | offset=100000" "$LOG_FILE"

echo "All tests passed."
