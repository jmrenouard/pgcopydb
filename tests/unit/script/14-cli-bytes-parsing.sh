#! /bin/bash

set -x
set -e

# This script expects the following environment variables to be set:
#
#  - PGCOPYDB_SOURCE_PGURI
#  - PGCOPYDB_TARGET_PGURI

# Regression test for CLI pretty byte parsing bounds and validation:
# --prune-threshold and --max-replaydb-size must reject malformed units,
# case-mismatched suffixes (KB vs kB), trailing garbage, and uint64 overflow
# with EXIT_CODE_BAD_ARGS (1) instead of silently parsing as 0 B or wrapping.

LOG=/tmp/cli-bytes-parsing.log

cleanup()
{
    rm -f "${LOG}"
}
trap cleanup EXIT

check_reject_flag()
{
    local flag="$1"
    local val="$2"
    local rc=0

    set +e
    pgcopydb follow \
        --source "${PGCOPYDB_SOURCE_PGURI}" \
        --target "${PGCOPYDB_TARGET_PGURI}" \
        "${flag}" "${val}" > "${LOG}" 2>&1
    rc=$?
    set -e

    if [ "${rc}" -ne 1 ]; then
        echo "Unexpected exit code ${rc} for ${flag} ${val} (expected 1)" >&2
        cat "${LOG}" >&2
        return 1
    fi

    echo "${flag} ${val}: rejected (exit ${rc})"
}

check_reject_flag --prune-threshold 10KB
check_reject_flag --prune-threshold 10XZ
check_reject_flag --prune-threshold 100000EB
check_reject_flag --prune-threshold 18446744073709551615GB
check_reject_flag --max-replaydb-size 10XZ
