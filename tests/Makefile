# Copyright (c) 2021 The PostgreSQL Global Development Group.
# Licensed under the PostgreSQL License.

PGVERSION ?= 16
export PGVERSION
BUILD_ARGS = --build-arg PGVERSION=$(PGVERSION)

all: pagila pagila-multi-steps blobs unit filtering extensions \
	 partitioned-target all-databases \
	 cdc-wal2json cdc-test-decoding cdc-endpos-mid-txn cdc-low-level \
	 cdc-replica-identity-index cdc-partitioned-target cdc-matview \
	 cdc-endpos-in-multi-wal-txn cdc-file-rotation \
	 cdc-pgoutput cdc-filtering-pgoutput \
	 follow-wal2json follow-9.6 follow-data-only \
	 follow-pgoutput follow-filtering \
	 exclude-extension defer-validate-fks follow-defer-validate-fks \
	 follow-defer-indexes fk-not-valid fk-partition-clone \
	 skip-row-security skip-publications skip-large-objects skip-vacuum \
	 resume-vacuum copy-source-reconnect index-target-terminate \
	 follow-target-reconnect follow-sequence-reset \
	 cdc-filtering cdc-message-handling cdc-prune \
	 blob-snapshot-release filtering-standby follow-standby \
	 pgoutput-privileges \
	 toc-coverage;

# Unlike every other test target, this needs no docker image and no
# live Postgres connection: it runs the already-built pgcopydb binary
# against the saved tests/toc-coverage/expected-pg-restore-list.txt
# fixture (see fixture.sql for how that was captured).
toc-coverage:
	$(MAKE) -C .. bin
	bash toc-coverage/check.sh

pagila: build
	$(MAKE) -C $@

pagila-multi-steps: build
	$(MAKE) -C $@

pagila-standby: build
	$(MAKE) -C $@

blobs: build
	$(MAKE) -C $@

unit: build
	$(MAKE) -C $@

filtering: build
	$(MAKE) -C $@

partitioned-target: build
	$(MAKE) -C $@

extensions: build
	$(MAKE) -C $@

cdc-wal2json: build
	$(MAKE) -C $@

cdc-test-decoding: build
	$(MAKE) -C $@

cdc-endpos-mid-txn: build
	$(MAKE) -C $@

cdc-low-level: build
	$(MAKE) -C $@

cdc-replica-identity-index: build
	$(MAKE) -C $@

cdc-partitioned-target: build
	$(MAKE) -C $@

cdc-matview: build
	$(MAKE) -C $@

follow-wal2json: build
	$(MAKE) -C $@

follow-9.6: build
	$(MAKE) -C $@

follow-data-only: build
	$(MAKE) -C $@

cdc-endpos-in-multi-wal-txn: build
	$(MAKE) -C $@

cdc-file-rotation: build
	$(MAKE) -C $@

cdc-pgoutput: build
	$(MAKE) -C $@

cdc-filtering-pgoutput: build
	$(MAKE) -C $@

follow-pgoutput: build
	$(MAKE) -C $@

follow-filtering: build
	$(MAKE) -C $@

follow-endpos-tail: build
	$(MAKE) -C $@

follow-endpos-quiet-tail: build
	$(MAKE) -C $@

follow-ddl-message-stall: build
	$(MAKE) -C $@

follow-restart: build
	$(MAKE) -C $@

exclude-extension: build
	$(MAKE) -C $@

defer-validate-fks: build
	$(MAKE) -C $@

follow-defer-validate-fks: build
	$(MAKE) -C $@

follow-defer-indexes: build
	$(MAKE) -C $@

fk-not-valid: build
	$(MAKE) -C $@

fk-partition-clone: build
	$(MAKE) -C $@

skip-row-security: build
	$(MAKE) -C $@

skip-publications: build
	$(MAKE) -C $@

skip-large-objects: build
	$(MAKE) -C $@

skip-vacuum: build
	$(MAKE) -C $@

resume-vacuum: build
	$(MAKE) -C $@

copy-source-reconnect: build
	$(MAKE) -C $@

index-target-terminate: build
	$(MAKE) -C $@

follow-target-reconnect: build
	$(MAKE) -C $@

follow-sequence-reset: build
	$(MAKE) -C $@

cdc-filtering: build
	$(MAKE) -C $@

cdc-message-handling: build
	$(MAKE) -C $@

cdc-prune: build
	$(MAKE) -C $@

blob-snapshot-release: build
	$(MAKE) -C $@

filtering-standby: build
	$(MAKE) -C $@

follow-standby: build
	$(MAKE) -C $@

pgoutput-privileges: build
	$(MAKE) -C $@

# Benchmark, not a pass/fail test -- not part of the CI matrix, run it
# locally to measure apply throughput under a burst of small transactions.
benchmark-apply: build
	$(MAKE) -C $@

timescaledb: build
	$(MAKE) -C $@

citus: build
	$(MAKE) -C $@

build:
	@docker image inspect pagila > /dev/null 2>&1 \
	  && echo "pagila image already present — skipping build (run 'make force-build' to rebuild)" \
	  || docker build $(BUILD_ARGS) -t pagila -f Dockerfile.pagila .

build-multi:
	@docker image inspect multi > /dev/null 2>&1 \
	  && echo "multi image already present — skipping build (run 'make force-build' to rebuild)" \
	  || docker build $(BUILD_ARGS) -t multi -f Dockerfile.multi .

# Force a full rebuild even when the images already exist locally
# (use after Dockerfile changes or when switching PGVERSION)
force-build:
	docker build $(BUILD_ARGS) -t pagila -f Dockerfile.pagila .
	docker build $(BUILD_ARGS) -t multi -f Dockerfile.multi .

all-databases: build-multi
	$(MAKE) -C $@

three-databases: build-multi
	$(MAKE) -C $@

# Remove the cached images so the next test starts from scratch
clean-images:
	-docker rmi pagila multi 2>/dev/null; true

.PHONY: all build build-pagila build-multi force-build clean-images
.PHONY: pagila pagila-multi-steps blobs unit filtering partitioned-target extensions
.PHONY: toc-coverage
.PHONY: all-databases three-databases
.PHONY: cdc-wal2json cdc-test-decoding cdc-endpos-mid-txn cdc-low-level cdc-replica-identity-index cdc-partitioned-target
.PHONY: cdc-endpos-in-multi-wal-txn cdc-file-rotation
.PHONY: cdc-pgoutput cdc-filtering-pgoutput follow-pgoutput follow-filtering
.PHONY: follow-wal2json follow-9.6
.PHONY: follow-endpos-tail follow-endpos-quiet-tail follow-ddl-message-stall
.PHONY: follow-restart
.PHONY: exclude-extension defer-validate-fks follow-defer-validate-fks
.PHONY: follow-defer-indexes fk-not-valid fk-partition-clone
.PHONY: skip-row-security skip-publications skip-large-objects skip-vacuum
.PHONY: resume-vacuum copy-source-reconnect index-target-terminate
.PHONY: follow-target-reconnect follow-sequence-reset
.PHONY: cdc-filtering cdc-message-handling cdc-prune
.PHONY: blob-snapshot-release filtering-standby follow-standby
.PHONY: pgoutput-privileges
.PHONY: benchmark-apply
.PHONY: timescaledb citus
