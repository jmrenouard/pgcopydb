#! /bin/bash

set -x
set -e

# Disable pager for psql to avoid hanging in non-interactive environments
export PAGER=cat

# This script expects the following environment variables to be set:
#
#  - PGCOPYDB_SOURCE_PGURI
#  - PGCOPYDB_TARGET_PGURI
#  - PGCOPYDB_TABLE_JOBS
#  - PGCOPYDB_INDEX_JOBS

# make sure source and target databases are ready
pgcopydb ping

# create a simple test table
psql -d ${PGCOPYDB_SOURCE_PGURI} -c "CREATE TABLE test_data (id serial primary key, val text)"

# create the replication slot that captures all the changes
coproc ( pgcopydb snapshot --follow )

sleep 1

# now setup the replication origin (target) and the pgcopydb.sentinel (source)
pgcopydb stream setup

# pgcopydb clone uses the environment variables
pgcopydb clone

kill -TERM ${COPROC_PID}
wait ${COPROC_PID} || true

# inject enough data to produce multiple rotated SQLite CDC file pairs,
# comfortably larger than the prune threshold used below
for i in $(seq 1 200); do
    psql -d ${PGCOPYDB_SOURCE_PGURI} -c \
        "INSERT INTO test_data (val) SELECT md5(random()::text) FROM generate_series(1, 200)"
done

# allow applying/replaying changes; the follow below streams live (no endpos)
pgcopydb stream sentinel set apply

CDCDIR="${XDG_DATA_HOME:-/var/lib/postgres/.local/share}/pgcopydb"
followlog=/tmp/prune-follow.log

# Run follow in the background with a small max-replaydb-size to rotate
# *-output.db / *-replay.db pairs, a small prune threshold, a short min-age,
# and a short prune cycle. As apply advances the replay LSN past the
# injected WAL, the watchdog (every 2s) should delete applied SQLite file
# pairs once their total exceeds the threshold.
PGCOPYDB_CDC_PRUNE_CYCLE_SECONDS=2 \
pgcopydb follow --resume --not-consistent \
    --max-replaydb-size 64kB \
    --prune-threshold 64kB \
    --prune-min-age 1s \
    -vv > "${followlog}" 2>&1 &
follow_pid=$!

# Poll (up to ~90s) for the watchdog to report deleting applied CDC files.
pruned=0
for i in $(seq 1 45); do
    if grep -qE "CDC prune: deleted [1-9][0-9]* files, freed [1-9]" "${followlog}"; then
        pruned=1
        break
    fi

    # stop early if the follow process exited on its own
    kill -0 ${follow_pid} 2>/dev/null || break

    sleep 2
done

# Stop the background follow (and its subprocesses) before asserting / tearing
# down.
kill -TERM ${follow_pid} 2>/dev/null || true
for i in $(seq 1 5); do
    kill -0 ${follow_pid} 2>/dev/null || break
    sleep 1
done
pkill -KILL -P ${follow_pid} 2>/dev/null || true
kill -KILL ${follow_pid} 2>/dev/null || true

# let the replication slot go inactive so stream cleanup can drop it
sleep 3

echo "=== prune watchdog log lines ==="
grep "CDC prune" "${followlog}" || true

remaining_out=$(find "${CDCDIR}" -maxdepth 1 -name '*-output.db' 2>/dev/null | wc -l | tr -d ' ')
remaining_rep=$(find "${CDCDIR}" -maxdepth 1 -name '*-replay.db' 2>/dev/null | wc -l | tr -d ' ')
echo "Remaining CDC files after pruning: output=${remaining_out} replay=${remaining_rep}"

# Assert the watchdog actually deleted applied CDC file pairs, freeing a
# non-zero number of files/bytes.
if [ "${pruned}" != "1" ]; then
    echo "ERROR: prune watchdog did not delete any applied CDC files"
    echo "--- follow log tail ---"
    tail -60 "${followlog}" || true
    exit 1
fi

# Verify target received the injected rows (200 * 200 = 40000)
tgt_count=$(psql -At -d ${PGCOPYDB_TARGET_PGURI} -c "SELECT count(*) FROM test_data;")
echo "Target test_data rows: ${tgt_count}"
if [ "${tgt_count}" -ne 40000 ]; then
    echo "ERROR: expected 40000 rows on target, got ${tgt_count}"
    exit 1
fi

echo "CDC prune integration test passed"

# verify the stream cleanup teardown command still works
pgcopydb stream cleanup
