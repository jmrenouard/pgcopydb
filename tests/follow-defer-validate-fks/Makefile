# Copyright (c) 2021 The PostgreSQL Global Development Group.
# Licensed under the PostgreSQL License.

COMPOSE_EXIT = --exit-code-from=test --abort-on-container-exit

test: down run down ;

up: down build
	docker compose up --remove-orphans $(COMPOSE_EXIT)

run: build fix-volumes
	docker compose run --rm --remove-orphans test

down:
	docker compose down -v --remove-orphans

build:
	docker compose build --quiet

VPATH   = /var/run/pgcopydb
CNAME   = follow-defer-validate-fks
VNAME   = follow-defer-validate-fks
VOLUMES = -v $(VNAME):$(VPATH)
OPTS    = --env-file=../paths.env $(VOLUMES)
CLEANUP = make -f /var/lib/postgres/cleanup.mk

fix-volumes:
	docker run --rm $(OPTS) $(CNAME) $(CLEANUP)

attach:
	docker run --rm -it $(OPTS) $(CNAME) bash

.PHONY: run down build test fix-volumes
