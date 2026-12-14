#! /bin/bash

set -x
set -e

# Regression test for upstream PR #1095:
# catalog_iter_s_table_init() must join summary on both tableoid and
# partnum = coalesce(p.partnum, 0). Without the partnum predicate, an N-part
# split table cross-joins s_table_part and summary, multiplying summary.json
# network.bytes and duration by N.

DIR=/tmp/unit/split-summary-bytes
FILTERS="${DIR}/filters.ini"
TARGET_DB="split_summary_test"
PGCOPYDB_TARGET_SPLIT="${PGCOPYDB_TARGET_PGURI%/*}/${TARGET_DB}"

cleanup()
{
    psql -q -d "${PGCOPYDB_TARGET_PGURI}" \
        -c "DROP DATABASE IF EXISTS ${TARGET_DB} WITH (FORCE)" >/dev/null 2>&1 || true
    rm -rf "${DIR}"
}
trap cleanup EXIT

rm -rf "${DIR}"
mkdir -p "${DIR}"

psql -q -d "${PGCOPYDB_TARGET_PGURI}" \
    -c "DROP DATABASE IF EXISTS ${TARGET_DB} WITH (FORCE)" >/dev/null
psql -q -d "${PGCOPYDB_TARGET_PGURI}" \
    -c "CREATE DATABASE ${TARGET_DB}" >/dev/null

# Source fixture 19-pg-stat-statements-acl.sql contains an ACL on pg_stat_statements.
psql -q -d "${PGCOPYDB_TARGET_SPLIT}" \
    -c "CREATE EXTENSION pg_stat_statements" >/dev/null

cat > "${FILTERS}" <<'EOF'
[include-only-table]
public.table_1
public.tsv
EOF

if ! PGCOPYDB_SPLIT_TABLES_LARGER_THAN=32kB \
    pgcopydb clone \
        --source "${PGCOPYDB_SOURCE_PGURI}" \
        --target "${PGCOPYDB_TARGET_SPLIT}" \
        --filters "${FILTERS}" \
        --split-tables-larger-than 32kB \
        --skip-collations \
        --skip-extensions \
        --skip-large-objects \
        --skip-db-properties \
        --table-jobs 2 \
        --index-jobs 1 \
        --dir "${DIR}" \
        --fail-fast > "${DIR}/clone.log" 2>&1; then
    cat "${DIR}/clone.log" >&2
    exit 1
fi

DB="${DIR}/schema/source.db"
SUMMARY="${DIR}/summary.json"

test -f "${DB}"
test -f "${SUMMARY}"

# 1. Verify split table (public.table_1) has partcount > 1 and uninflated summary metrics
TABLE1_OID=$(sqlite3 -init /dev/null "${DB}" "SELECT oid FROM s_table WHERE nspname = 'public' AND relname = 'table_1';")
TABLE1_PARTS=$(sqlite3 -init /dev/null "${DB}" "SELECT count(*) FROM s_table_part WHERE oid = ${TABLE1_OID};")
TABLE1_DB_BYTES=$(sqlite3 -init /dev/null "${DB}" "SELECT coalesce(sum(bytes), 0) FROM summary WHERE tableoid = ${TABLE1_OID};")
TABLE1_DB_DURATION=$(sqlite3 -init /dev/null "${DB}" "SELECT coalesce(sum(duration), 0) FROM summary WHERE tableoid = ${TABLE1_OID};")

TABLE1_JSON_BYTES=$(jq -e '.tables[] | select(.schema == "public" and .name == "table_1") | .network.bytes' "${SUMMARY}")
TABLE1_JSON_DURATION=$(jq -e '.tables[] | select(.schema == "public" and .name == "table_1") | .duration' "${SUMMARY}")

if [ "${TABLE1_PARTS}" -le 1 ]; then
    echo "Expected public.table_1 to split into >1 parts, got ${TABLE1_PARTS}" >&2
    exit 1
fi
echo "table_1 split partcount > 1: ok"

if [ "${TABLE1_DB_BYTES}" -le 0 ] || [ "${TABLE1_JSON_BYTES}" -ne "${TABLE1_DB_BYTES}" ]; then
    echo "table_1 bytes mismatch: summary.json=${TABLE1_JSON_BYTES} sqlite=${TABLE1_DB_BYTES} parts=${TABLE1_PARTS}" >&2
    exit 1
fi
echo "table_1 summary.json network.bytes matches sqlite summary sum: ok"

if [ "${TABLE1_JSON_DURATION}" -ne "${TABLE1_DB_DURATION}" ]; then
    echo "table_1 duration mismatch: summary.json=${TABLE1_JSON_DURATION} sqlite=${TABLE1_DB_DURATION} parts=${TABLE1_PARTS}" >&2
    exit 1
fi
echo "table_1 summary.json duration matches sqlite summary sum: ok"

# 2. Verify unsplit table (public.tsv) has <= 1 part and exact summary metrics
TSV_OID=$(sqlite3 -init /dev/null "${DB}" "SELECT oid FROM s_table WHERE nspname = 'public' AND relname = 'tsv';")
TSV_PARTS=$(sqlite3 -init /dev/null "${DB}" "SELECT count(*) FROM s_table_part WHERE oid = ${TSV_OID};")
TSV_DB_BYTES=$(sqlite3 -init /dev/null "${DB}" "SELECT coalesce(sum(bytes), 0) FROM summary WHERE tableoid = ${TSV_OID};")
TSV_DB_DURATION=$(sqlite3 -init /dev/null "${DB}" "SELECT coalesce(sum(duration), 0) FROM summary WHERE tableoid = ${TSV_OID};")

TSV_JSON_BYTES=$(jq -e '.tables[] | select(.schema == "public" and .name == "tsv") | .network.bytes' "${SUMMARY}")
TSV_JSON_DURATION=$(jq -e '.tables[] | select(.schema == "public" and .name == "tsv") | .duration' "${SUMMARY}")

if [ "${TSV_PARTS}" -ne 0 ]; then
    echo "Expected public.tsv to remain unsplit (0 s_table_part rows), got ${TSV_PARTS}" >&2
    exit 1
fi
echo "tsv unsplit partcount <= 1: ok"

if [ "${TSV_DB_BYTES}" -le 0 ] || [ "${TSV_JSON_BYTES}" -ne "${TSV_DB_BYTES}" ]; then
    echo "tsv bytes mismatch: summary.json=${TSV_JSON_BYTES} sqlite=${TSV_DB_BYTES}" >&2
    exit 1
fi
echo "tsv summary.json network.bytes matches sqlite summary sum: ok"

if [ "${TSV_JSON_DURATION}" -ne "${TSV_DB_DURATION}" ]; then
    echo "tsv duration mismatch: summary.json=${TSV_JSON_DURATION} sqlite=${TSV_DB_DURATION}" >&2
    exit 1
fi
echo "tsv summary.json duration matches sqlite summary sum: ok"
