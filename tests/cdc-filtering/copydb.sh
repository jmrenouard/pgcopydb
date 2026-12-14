#!/bin/bash

set -x
set -e

# Disable pager for psql to avoid hanging in non-interactive environments
export PAGER=cat

# make sure source and target databases are ready
pgcopydb ping

# Setup source database with multiple schemas and data
psql -o /tmp/ddl.out -d ${PGCOPYDB_SOURCE_PGURI} -f /usr/src/pgcopydb/ddl.sql

# create the replication slot that captures all the changes
coproc ( pgcopydb snapshot --follow )

sleep 1

# now setup the replication origin (target) and the pgcopydb.sentinel (source)
pgcopydb stream setup

# pgcopydb clone uses the environment variables
pgcopydb clone --filters /usr/src/pgcopydb/filters.ini

kill -TERM ${COPROC_PID}
wait ${COPROC_PID}

# now that the copying is done, inject CDC changes to BOTH included and excluded schemas
psql -d ${PGCOPYDB_SOURCE_PGURI} -f /usr/src/pgcopydb/dml.sql

# grab the current LSN, it's going to be our streaming end position
lsn=$(psql -At -d ${PGCOPYDB_SOURCE_PGURI} -c 'select pg_current_wal_flush_lsn()')

# prefetch the changes captured in our replication slot (writes *-output.db)
pgcopydb stream prefetch --resume --endpos "${lsn}" -vv

# now allow for replaying/catching-up changes
pgcopydb stream sentinel set apply

# apply the CDC changes to the target database (inline transform writes *-replay.db)
pgcopydb stream catchup --resume --endpos "${lsn}" -vv

# --- Regression check: inline transform-time filtering ----------------------
# Excluded schemas/tables must never be materialized into *-replay.db SQL.
# With no --dir, pgcopydb writes CDC SQLite files to
# ${XDG_DATA_HOME:-/var/lib/postgres/.local/share}/pgcopydb.
CDCDIR="${XDG_DATA_HOME:-/var/lib/postgres/.local/share}/pgcopydb"
echo "Inspecting CDC SQLite stores under ${CDCDIR}"
ls -l "${CDCDIR}"/*.db

REPLAY_DBS=$(find "${CDCDIR}" -maxdepth 1 -name '*-replay.db' -type f | sort)
if [ -z "${REPLAY_DBS}" ]; then
    echo "FAIL: no *-replay.db files found under ${CDCDIR}"
    exit 1
fi

nbegin=0
ncommit=0
for db in ${REPLAY_DBS}; do
    if sqlite3 -init /dev/null -noheader -list "${db}" "SELECT sql FROM stmt;" \
        | grep -nE 'cron|excluded_schema|filtered_events'; then
        echo "FAIL: excluded schema/table reference found in ${db}"
        exit 1
    fi

    b=$(sqlite3 -init /dev/null -noheader -list "${db}" \
        "SELECT count(*) FROM replay r JOIN stmt s ON s.hash = r.stmt_hash WHERE s.sql LIKE 'BEGIN%';")
    c=$(sqlite3 -init /dev/null -noheader -list "${db}" \
        "SELECT count(*) FROM replay r JOIN stmt s ON s.hash = r.stmt_hash WHERE s.sql LIKE 'COMMIT%';")
    nbegin=$((nbegin + b))
    ncommit=$((ncommit + c))
done

echo "PASS: no excluded schema/table references in *-replay.db"
echo "BEGIN=${nbegin} COMMIT=${ncommit}"
if [ "${nbegin}" != "${ncommit}" ]; then
    echo "FAIL: BEGIN/COMMIT counts differ (${nbegin}/${ncommit})"
    exit 1
fi

# Verify that excluded schemas do not exist and included data is correct
psql -d ${PGCOPYDB_TARGET_PGURI} -f /usr/src/pgcopydb/verify.sql

user_count=$(psql -At -d ${PGCOPYDB_TARGET_PGURI} -c "SELECT count(*) FROM public.users;")
order_count=$(psql -At -d ${PGCOPYDB_TARGET_PGURI} -c "SELECT count(*) FROM public.orders;")
alice_email=$(psql -At -d ${PGCOPYDB_TARGET_PGURI} -c "SELECT email FROM public.users WHERE username = 'alice';")
robert_count=$(psql -At -d ${PGCOPYDB_TARGET_PGURI} -c "SELECT count(*) FROM public.users WHERE username = 'robert';")
excluded_objs=$(psql -At -d ${PGCOPYDB_TARGET_PGURI} -c "SELECT (SELECT count(*) FROM information_schema.schemata WHERE schema_name IN ('cron','excluded_schema')) + (SELECT count(*) FROM information_schema.tables WHERE table_schema = 'public' AND table_name = 'filtered_events');")

test "${user_count}" -eq 5
test "${order_count}" -eq 2
test "${alice_email}" = "alice.new@example.com"
test "${robert_count}" -eq 1
test "${excluded_objs}" -eq 0

# cleanup
pgcopydb stream cleanup
