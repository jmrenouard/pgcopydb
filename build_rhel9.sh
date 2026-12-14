#!/usr/bin/env bash
set -euo pipefail

if [ "${1:-}" = "-h" ] || [ "${1:-}" = "--help" ]; then
    echo "Usage: $(basename "$0") [--help]"
    echo "Build pgcopydb inside Rocky Linux 9 using Dockerfile.rhel9 and extract ./pgcopydb-rhel9."
    exit 0
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

IMAGE_NAME="pgcopydb:rhel9"
OUTPUT_BINARY="${SCRIPT_DIR}/pgcopydb-rhel9"
DOCKERFILE="${SCRIPT_DIR}/Dockerfile.rhel9"

echo "=========================================================="
echo " Building pgcopydb for Red Hat 9 / Rocky Linux 9 "
echo "=========================================================="

if ! command -v docker &> /dev/null; then
    echo "[ERROR] Docker is not installed or not accessible."
    exit 1
fi

if [ ! -f "${DOCKERFILE}" ]; then
    echo "[ERROR] File ${DOCKERFILE} was not found."
    exit 1
fi

echo "[1/3] Building Red Hat 9 container image and compiling..."
docker build --progress=plain -f "${DOCKERFILE}" -t "${IMAGE_NAME}" "${SCRIPT_DIR}"

echo "[2/3] Extracting compiled binary 'pgcopydb-rhel9'..."
docker run --rm -v "${SCRIPT_DIR}:/mnt" "${IMAGE_NAME}" bash -c "cp /pgcopydb/src/bin/pgcopydb/pgcopydb /mnt/pgcopydb-rhel9 && chmod 755 /mnt/pgcopydb-rhel9"

echo "[3/3] Verifying generated binary..."
if [ -f "${OUTPUT_BINARY}" ]; then
    echo "[SUCCESS] Red Hat 9 binary generated successfully:"
    ls -lh "${OUTPUT_BINARY}"
    echo ""
    file "${OUTPUT_BINARY}"
    echo ""
    docker run --rm -v "${SCRIPT_DIR}:/mnt:ro" "${IMAGE_NAME}" bash -c '
        set -e
        ldd /mnt/pgcopydb-rhel9
        ! ldd /mnt/pgcopydb-rhel9 | grep -q "not found"
        /mnt/pgcopydb-rhel9 --version
        /mnt/pgcopydb-rhel9 --help >/dev/null
    '
    echo "=========================================================="
else
    echo "[ERROR] Failed to extract compiled binary."
    exit 1
fi
