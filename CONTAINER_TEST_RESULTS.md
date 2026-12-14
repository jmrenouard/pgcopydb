# Container Test & Binary Verification Results

**Branch:** `advanced-features`  
**Verified Code & Binary Commit:** `016bc1eeaf7095c35a3cb1c30f92398f32a12479` (`0.18.40.g016bc1e`)  
**Base Commit (`fix/version-parsing-3-digits`):** `ea66a182f7e65b59d23bb5b780157fa6b3da18b3`  
**Date:** `2026-12-14`  
**Target PostgreSQL Version:** `PGVERSION=16`  
**Overall Verdict:** `PASS` (`47 / 47` suites exited `0`)

---

## 1. Code Hygiene & Docker Image Builds

| Check | Command | Exit Code | Output / Evidence |
| --- | --- | --- | --- |
| Banned APIs | `sh ./ci/banned.h.sh` | `0` | Passed cleanly |
| Style Check | `docker run --rm -v "$(pwd):/work" -w /work citus/stylechecker:no-py bash -c "git config --global --add safe.directory /work && citus_indent --check"` | `0` | Every C and header file under `src/bin/pgcopydb/` and `tests/toc-coverage/` reported `PASS` |
| Version Generation | `make version` | `0` | `0.18.40.g016bc1e` |
| Core Image Build | `PGVERSION=16 make force-build` | `0` | Built `pgcopydb:latest`; `docker run --rm pgcopydb pgcopydb --version` reported `0.18.40.g016bc1e` (zero `-dirty` suffix) |
| Test Images Build | `PGVERSION=16 make -C tests force-build` | `0` | Built `pagila:latest` and `multi:latest` |

---

## 2. Full Containerized Test Suite (`47 / 47` Passed, Exit Code `0`)

Executed inside Docker containers (`PGVERSION=16`) against commit `016bc1eeaf7095c35a3cb1c30f92398f32a12479`.

### 2.1 TOC Lexer/Parser Regression (`tests/toc-coverage/check.sh`)

```text
docker run --rm -v "$(pwd):/work:ro" pgcopydb bash -c 'cp -a /work/tests/toc-coverage /tmp/toc && PGCOPYDB=/usr/local/bin/pgcopydb bash /tmp/toc/check.sh'
All toc-coverage checks passed.
toc-coverage exit=0
```

### 2.2 `tests/Makefile` `all:` Docker Compose Suites (`46 / 46` Passed)

| # | Suite | Exit Code | Key Coverage Verified |
| --- | --- | --- | --- |
| 1 | `pagila` | `0` | Canonical schema/data/index/sequence/extension E2E baseline |
| 2 | `pagila-multi-steps` | `0` | Multi-step resume + `ydixken` `pgcopydb list progress --json` (`jq --exit-status '.bytes.total > 0'`) |
| 3 | `blobs` | `0` | Large object ownership, ACLs, comments, resume |
| 4 | `unit` | `0` | `Running pgcopydb version 0.18.40.g016bc1e`; all SQL & script tests including `12-version-parsing`, `13-split-resume`, `14-cli-bytes-parsing` (all 5 invalid byte args rejected with exit `1`), `15-split-summary-bytes` (`table_1` 4 parts: `summary.json` `network.bytes=58392`, `duration=29`; unsplit `tsv` 0 parts: `network.bytes=80`, `duration=16`), `4-list-table-split`, `5-exclusion-constraint-index-jobs`, `10-acl-comment-filtering`, `10-list-progress-bytes`, `11-list-progress-readonly`, `#894` binary tsvector |
| 5 | `filtering` | `0` | Include/exclude schemas, tables, regex filters, `[exclude-event-trigger]`, cross-schema deps, partitioned identity sequences |
| 6 | `extensions` | `0` | Extension copy & requirements handling |
| 7 | `partitioned-target` | `0` | Clone into pre-partitioned target |
| 8 | `all-databases` | `0` | Multi-database clone |
| 9 | `cdc-wal2json` | `0` | `wal2json` CDC pipeline |
| 10 | `cdc-test-decoding` | `0` | `test_decoding` CDC pipeline |
| 11 | `cdc-endpos-mid-txn` | `0` | `--endpos` mid-transaction boundary |
| 12 | `cdc-low-level` | `0` | Low-level SQLite `output.db` / `replay.db` + `stream replay` |
| 13 | `cdc-replica-identity-index` | `0` | `REPLICA IDENTITY USING INDEX` CDC |
| 14 | `cdc-partitioned-target` | `0` | CDC to partitioned target |
| 15 | `cdc-matview` | `0` | Materialized view CDC handling |
| 16 | `cdc-endpos-in-multi-wal-txn` | `0` | `--endpos` across multi-WAL transaction |
| 17 | `cdc-file-rotation` | `0` | `--max-replaydb-size` rotation & `stream prune` |
| 18 | `cdc-pgoutput` | `0` | `pgoutput` binary CDC pipeline |
| 19 | `cdc-filtering-pgoutput` | `0` | `pgoutput` CDC filtering |
| 20 | `follow-wal2json` | `0` | Live `--follow` with `wal2json` + DDL message trigger |
| 21 | `follow-9.6` | `0` | Live `--follow` compatibility |
| 22 | `follow-data-only` | `0` | Live `--follow` data-only |
| 23 | `follow-pgoutput` | `0` | Live `--follow` with `pgoutput`, including `full_identity_json_test` (`UPDATE` + `DELETE` on PK-less `REPLICA IDENTITY FULL` table with `json`/`jsonb` columns) |
| 24 | `follow-filtering` | `0` | Live `--follow` with filters |
| 25 | `exclude-extension` | `0` | PlanetScale `[exclude-extension]` + extension-owned object filtering |
| 26 | `defer-validate-fks` | `0` | PlanetScale `--defer-validate-fks` |
| 27 | `follow-defer-validate-fks` | `0` | PlanetScale `--follow --defer-indexes --defer-validate-fks --split-tables-larger-than` (numeric `lsn_lt()`) |
| 28 | `follow-defer-indexes` | `0` | PlanetScale `--follow --defer-indexes` + early snapshot release (numeric `lsn_lt()`) |
| 29 | `fk-not-valid` | `0` | PlanetScale automatic `NOT VALID` FK retry |
| 30 | `fk-partition-clone` | `0` | PlanetScale partitioned-table FK handling |
| 31 | `skip-row-security` | `0` | PlanetScale `--skip-row-security` |
| 32 | `skip-publications` | `0` | PlanetScale `--skip-publications` |
| 33 | `skip-large-objects` | `0` | PlanetScale `--skip-large-objects` pre-data |
| 34 | `skip-vacuum` | `0` | PlanetScale `--skip-vacuum` |
| 35 | `resume-vacuum` | `0` | PlanetScale `VACUUM` `--resume` |
| 36 | `copy-source-reconnect` | `0` | PlanetScale source disconnect COPY worker retry |
| 37 | `index-target-terminate` | `0` | PlanetScale target diagnostics on termination |
| 38 | `follow-target-reconnect` | `0` | PlanetScale target disconnect follow reconnect (`iptables` sidecar, numeric `lsn_lt()`) |
| 39 | `follow-sequence-reset` | `0` | PlanetScale standalone `follow` sequence reset at `endpos` |
| 40 | `cdc-filtering` | `0` | PlanetScale inline CDC filtering (`*-replay.db`) |
| 41 | `cdc-message-handling` | `0` | PlanetScale heartbeat message filtering (`*-output.db`) |
| 42 | `cdc-prune` | `0` | PlanetScale `--prune-threshold` / `--prune-min-age` watchdog |
| 43 | `blob-snapshot-release` | `0` | PlanetScale early snapshot connection release on blob check |
| 44 | `filtering-standby` | `0` | PlanetScale filtering from standby |
| 45 | `follow-standby` | `0` | PlanetScale `--follow` from standby (numeric `lsn_lt()`) |
| 46 | `pgoutput-privileges` | `0` | PlanetScale `pgoutput` privilege preflight + `--publication` |

---

## 3. RHEL 8 (`rockylinux:8`) & RHEL 9 (`rockylinux:9`) Container Binary Verification

### 3.1 `./pgcopydb-rhel8` (inside `pgcopydb:rhel8`, `rockylinux:8`)

- **`file ./pgcopydb-rhel8`:**
  `./pgcopydb-rhel8: ELF 64-bit LSB pie executable, x86-64, version 1 (SYSV), dynamically linked, interpreter /lib64/ld-linux-x86-64.so.2, for GNU/Linux 3.2.0, BuildID[sha1]=dc00564c98df51570fc34161a0f69d086d65dbaf, with debug_info, not stripped, too many notes (256)`
- **`ldd` runtime dependencies:** Zero `not found` entries (`libpq.so.5 => /usr/pgsql-16/lib/libpq.so.5`, `libgc.so.1 => /lib64/libgc.so.1`, `libpthread.so.0`, `libm.so.6`, `libc.so.6`, etc.).
- **`pgcopydb-rhel8 --version`:**
  ```text
  Running pgcopydb version 0.18.39.g474d8660 from "/mnt/pgcopydb-rhel8"
  pgcopydb version 0.18.39.g474d8660
  compiled with PostgreSQL 16.16 on x86_64-pc-linux-gnu, compiled by gcc (GCC) 8.5.0 20210514 (Red Hat 8.5.0-31), 64-bit
  compatible with Postgres 14, 15, 16, 17, and 18
  ```
  *(Built cleanly from final C/test source commit `474d866` immediately preceding the binary-packaging commit `016bc1e`, zero `-dirty` suffix.)*
- **`pgcopydb-rhel8 --help`:** Exited `0`.
- **`tests/toc-coverage/check.sh`:** Exited `0`.

### 3.2 `./pgcopydb-rhel9` (inside `pgcopydb:rhel9`, `rockylinux:9`)

- **`file ./pgcopydb-rhel9`:**
  `./pgcopydb-rhel9: ELF 64-bit LSB pie executable, x86-64, version 1 (SYSV), dynamically linked, interpreter /lib64/ld-linux-x86-64.so.2, BuildID[sha1]=3362c8886ad82c3d56d17d92340af9ae4484cf59, for GNU/Linux 3.2.0, with debug_info, not stripped`
- **`ldd` runtime dependencies:** Zero `not found` entries (`libpq.so.5 => /usr/pgsql-16/lib/libpq.so.5`, `libgc.so.1 => /lib64/libgc.so.1`, `libm.so.6`, `libc.so.6`, etc.).
- **`pgcopydb-rhel9 --version`:**
  ```text
  Running pgcopydb version 0.18.39.g474d8660 from "/mnt/pgcopydb-rhel9"
  pgcopydb version 0.18.39.g474d8660
  compiled with PostgreSQL 16.16 on x86_64-pc-linux-gnu, compiled by gcc (GCC) 11.5.0 20240719 (Red Hat 11.5.0-17), 64-bit
  compatible with Postgres 14, 15, 16, 17, and 18
  ```
  *(Built cleanly from final C/test source commit `474d866` immediately preceding the binary-packaging commit `016bc1e`, zero `-dirty` suffix.)*
- **`pgcopydb-rhel9 --help`:** Exited `0`.
- **`tests/toc-coverage/check.sh`:** Exited `0`.
