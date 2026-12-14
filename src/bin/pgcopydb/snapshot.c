/*
 * src/bin/pgcopydb/snapshot.c
 *     Implementation of a CLI to copy a database between two Postgres instances
 */

#include <errno.h>
#include <inttypes.h>

#include "catalog.h"
#include "copydb.h"
#include "ld_stream.h"
#include "log.h"
#include "pgsql_timeline.h"

#define XID_WRAPAROUND_WARN_PCT 75
#define XID_WRAPAROUND_FAIL_PCT 95
#define XID_WRAPAROUND_LIMIT 2147483648ULL

static bool copydb_check_xid_wraparound(CopyDataSpec *copySpecs);
static bool snapshot_check_publication_privileges(PGSQL *src,
												  CopyDataSpec *copySpecs,
												  ReplicationSlot *slot);

/*
 * copydb_copy_snapshot initializes a new TransactionSnapshot from another
 * snapshot that's been exported already, copying the connection string and the
 * snapshot identifier.
 */
bool
copydb_copy_snapshot(CopyDataSpec *specs, TransactionSnapshot *snapshot)
{
	PGSQL pgsql = { 0 };
	TransactionSnapshot *source = &(specs->sourceSnapshot);

	/* copy our source snapshot data into the new snapshot instance */
	snapshot->pgsql = pgsql;
	snapshot->connectionType = source->connectionType;

	/* this is set at set/export/CREATE_REPLICATION_SLOT time */
	snapshot->kind = SNAPSHOT_KIND_UNKNOWN;

	/* remember if the replication slot has been created already */
	snapshot->exportedCreateSlotSnapshot = source->exportedCreateSlotSnapshot;
	snapshot->pguri = strdup(source->pguri);
	strlcpy(snapshot->snapshot, source->snapshot, sizeof(snapshot->snapshot));
	snapshot->isReadOnly = source->isReadOnly;

	return true;
}


/*
 * copydb_open_snapshot opens a snapshot on the given connection.
 *
 * This is needed in the main process, so that COPY processes can then re-use
 * the snapshot, and thus we get a consistent view of the database all along.
 */
bool
copydb_export_snapshot(TransactionSnapshot *snapshot)
{
	PGSQL *pgsql = &(snapshot->pgsql);

	log_debug("copydb_export_snapshot");

	snapshot->kind = SNAPSHOT_KIND_SQL;

	if (!pgsql_init(pgsql, snapshot->pguri, snapshot->connectionType))
	{
		/* errors have already been logged */
		return false;
	}

	/*
	 * As Postgres docs for SET TRANSACTION SNAPSHOT say:
	 *
	 * Furthermore, the transaction must already be set to SERIALIZABLE or
	 * REPEATABLE READ isolation level (otherwise, the snapshot would be
	 * discarded immediately, since READ COMMITTED mode takes a new snapshot
	 * for each command).
	 *
	 * When --filters are used, pgcopydb creates TEMP tables on the source
	 * database to then implement the filtering as JOINs with the Postgres
	 * catalogs. And even TEMP tables need read-write transaction.
	 */
	IsolationLevel level = ISOLATION_REPEATABLE_READ;
	bool deferrable = true;

	if (!pgsql_is_in_recovery(pgsql, &(snapshot->isReadOnly)))
	{
		/* errors have already been logged */
		(void) pgsql_finish(pgsql);
		return false;
	}

	if (!pgsql_begin(pgsql))
	{
		/* errors have already been logged */
		return false;
	}

	if (!pgsql_set_transaction(pgsql, level, snapshot->isReadOnly, deferrable))
	{
		/* errors have already been logged */
		(void) pgsql_finish(pgsql);
		return false;
	}

	if (!pgsql_export_snapshot(pgsql,
							   snapshot->snapshot,
							   sizeof(snapshot->snapshot)))
	{
		/* errors have already been logged */
		(void) pgsql_finish(pgsql);
		return false;
	}

	snapshot->state = SNAPSHOT_STATE_EXPORTED;

	log_info("Exported snapshot \"%s\" from the source database",
			 snapshot->snapshot);

	/* also set our GUC values for the source connection */
	if (!pgsql_server_version(pgsql))
	{
		/* errors have already been logged */
		return false;
	}

	GUC *settings =
		pgsql->pgversion_num < 90600 ? srcSettings95 : srcSettings;

	if (!pgsql_set_gucs(pgsql, settings))
	{
		log_fatal("Failed to set our GUC settings on the source connection, "
				  "see above for details");
		return false;
	}

	if (!pgsql_set_client_encoding_for_server(pgsql))
	{
		log_fatal("Failed to set client_encoding on the source connection, "
				  "see above for details");
		return false;
	}

	return true;
}


/*
 * copydb_set_snapshot opens a transaction and set it to re-use an existing
 * snapshot.
 */
bool
copydb_set_snapshot(CopyDataSpec *copySpecs)
{
	TransactionSnapshot *snapshot = &(copySpecs->sourceSnapshot);
	PGSQL *pgsql = &(snapshot->pgsql);

	snapshot->kind = SNAPSHOT_KIND_SQL;

	if (!pgsql_init(pgsql, snapshot->pguri, snapshot->connectionType))
	{
		/* errors have already been logged */
		return false;
	}

	if (!snapshot->isReadOnly)
	{
		if (!pgsql_is_in_recovery(pgsql, &(snapshot->isReadOnly)))
		{
			/* errors have already been logged */
			(void) pgsql_finish(pgsql);
			return false;
		}
	}

	if (!pgsql_begin(pgsql))
	{
		/* errors have already been logged */
		return false;
	}

	if (copySpecs->consistent)
	{
		/*
		 * As Postgres docs for SET TRANSACTION SNAPSHOT say:
		 *
		 * Furthermore, the transaction must already be set to SERIALIZABLE or
		 * REPEATABLE READ isolation level (otherwise, the snapshot would be
		 * discarded immediately, since READ COMMITTED mode takes a new
		 * snapshot for each command).
		 *
		 * When --filters are used, pgcopydb creates TEMP tables on the source
		 * database to then implement the filtering as JOINs with the Postgres
		 * catalogs. And even TEMP tables need read-write transaction.
		 */
		IsolationLevel level = ISOLATION_REPEATABLE_READ;
		bool deferrable = true;

		if (!pgsql_set_transaction(pgsql, level, snapshot->isReadOnly, deferrable))
		{
			/* errors have already been logged */
			(void) pgsql_finish(pgsql);
			return false;
		}

		if (!pgsql_set_snapshot(pgsql, snapshot->snapshot))
		{
			/* errors have already been logged */
			(void) pgsql_finish(pgsql);
			return false;
		}

		copySpecs->sourceSnapshot.state = SNAPSHOT_STATE_SET;
	}
	else
	{
		copySpecs->sourceSnapshot.state = SNAPSHOT_STATE_NOT_CONSISTENT;
	}

	/* also set our GUC values for the source connection */
	if (!pgsql_server_version(pgsql))
	{
		/* errors have already been logged */
		return false;
	}

	GUC *settings =
		pgsql->pgversion_num < 90600 ? srcSettings95 : srcSettings;

	if (!pgsql_set_gucs(pgsql, settings))
	{
		log_fatal("Failed to set our GUC settings on the source connection, "
				  "see above for details");
		return false;
	}

	if (!pgsql_set_client_encoding_for_server(pgsql))
	{
		log_fatal("Failed to set client_encoding on the source connection, "
				  "see above for details");
		return false;
	}

	return true;
}


/*
 * copydb_close_snapshot closes the snapshot on Postgres by committing the
 * transaction and finishing the connection.
 */
bool
copydb_close_snapshot(CopyDataSpec *copySpecs)
{
	TransactionSnapshot *snapshot = &(copySpecs->sourceSnapshot);
	PGSQL *pgsql = &(snapshot->pgsql);

	if (snapshot->state == SNAPSHOT_STATE_SET ||
		snapshot->state == SNAPSHOT_STATE_EXPORTED ||
		snapshot->state == SNAPSHOT_STATE_NOT_CONSISTENT)
	{
		/* we might need to close our logical stream connection, if any */
		if (snapshot->kind == SNAPSHOT_KIND_LOGICAL)
		{
			(void) pgsql_finish(&(snapshot->stream.pgsql));
		}
		else if (snapshot->kind == SNAPSHOT_KIND_SQL &&
				 pgsql->connection != NULL)
		{
			/* only COMMIT sql snapshot kinds, no need for logical rep ones */
			if (!pgsql_commit(pgsql))
			{
				log_fatal("Failed to close snapshot \"%s\" on \"%s\"",
						  snapshot->snapshot,
						  snapshot->safeURI.pguri);
				return false;
			}
		}

		(void) pgsql_finish(pgsql);
	}

	copySpecs->sourceSnapshot.state = SNAPSHOT_STATE_CLOSED;

	return true;
}


/*
 * copydb_prepare_snapshot connects to the source database and either export a
 * new Postgres snapshot, or set the transaction's snapshot to the given
 * already exported snapshot (see --snapshot and PGCOPYDB_SNAPSHOT).
 */
bool
copydb_prepare_snapshot(CopyDataSpec *copySpecs)
{
	/*
	 * Allow this function to be called within a context where a snapshot has
	 * already been prepared. Typically copydb_fetch_schema_and_prepare_specs
	 * needs to prepare the snapshot, but some higher-level functions already
	 * did.
	 */
	if (copySpecs->sourceSnapshot.state != SNAPSHOT_STATE_UNKNOWN &&
		copySpecs->sourceSnapshot.state != SNAPSHOT_STATE_CLOSED)
	{
		log_debug("copydb_prepare_snapshot: snapshot \"%s\" already prepared, "
				  "skipping",
				  copySpecs->sourceSnapshot.snapshot);
		return true;
	}

	/* when --not-consistent is used, we have nothing to do here */
	if (!copySpecs->consistent)
	{
		copySpecs->sourceSnapshot.state = SNAPSHOT_STATE_SKIPPED;
		log_debug("copydb_prepare_snapshot: --not-consistent, skipping");
		return true;
	}

	/*
	 * First, we need to open a snapshot that we're going to re-use in all our
	 * connections to the source database. When the --snapshot option has been
	 * used, instead of exporting a new snapshot, we can just re-use it.
	 */
	TransactionSnapshot *sourceSnapshot = &(copySpecs->sourceSnapshot);

	if (IS_EMPTY_STRING_BUFFER(sourceSnapshot->snapshot))
	{
		if (!copydb_check_xid_wraparound(copySpecs))
		{
			/* errors have already been logged */
			return false;
		}

		if (!copydb_export_snapshot(sourceSnapshot))
		{
			log_fatal("Failed to export a snapshot on \"%s\"",
					  sourceSnapshot->pguri);
			return false;
		}
	}
	else
	{
		if (!copydb_set_snapshot(copySpecs))
		{
			log_fatal("Failed to use given --snapshot \"%s\"",
					  sourceSnapshot->snapshot);
			return false;
		}

		log_info("[SNAPSHOT] Using snapshot \"%s\" on the source database",
				 sourceSnapshot->snapshot);
	}

	/* store the snapshot in a file, to support --resume --snapshot ... */
	if (!file_exists(copySpecs->cfPaths.snfile))
	{
		if (!write_file(sourceSnapshot->snapshot,
						strlen(sourceSnapshot->snapshot),
						copySpecs->cfPaths.snfile))
		{
			log_fatal("Failed to create the snapshot file \"%s\"",
					  copySpecs->cfPaths.snfile);
			return false;
		}

		log_notice("Wrote snapshot \"%s\" to file \"%s\"",
				   sourceSnapshot->snapshot,
				   copySpecs->cfPaths.snfile);
	}

	return true;
}


/*
 * copydb_should_export_snapshot returns true when a snapshot should be
 * exported to be able to implement the command.
 */
bool
copydb_should_export_snapshot(CopyDataSpec *copySpecs)
{
	/* when --not-consistent is used, we have nothing to do here */
	if (!copySpecs->consistent)
	{
		copySpecs->sourceSnapshot.state = SNAPSHOT_STATE_SKIPPED;
		log_debug("copydb_prepare_snapshot: --not-consistent, skipping");
		return false;
	}

	/*
	 * When the --snapshot option has been used, instead of exporting a new
	 * snapshot, we can just re-use it.
	 */
	TransactionSnapshot *sourceSnapshot = &(copySpecs->sourceSnapshot);

	return IS_EMPTY_STRING_BUFFER(sourceSnapshot->snapshot);
}


/*
 * copydb_create_logical_replication_slot uses Postgres logical replication
 * protocol command CREATE_REPLICATION_SLOT to create a replication slot on the
 * source database, and exports a snapshot while doing so.
 */
bool
copydb_create_logical_replication_slot(CopyDataSpec *copySpecs,
									   const char *logrep_pguri,
									   ReplicationSlot *slot,
									   char *cdcPathDir)
{
	TransactionSnapshot *sourceSnapshot = &(copySpecs->sourceSnapshot);

	/*
	 * Now is the time to check if a previous command such as
	 *
	 *   pgcopydb snapshot --follow --plugin ... --slot-name ...
	 *
	 * did create the replication slot for us while exporting the snapshot. we
	 * can then re-use the replication slot and the exported snapshot here.
	 *
	 * On the other hand, if a snapshot was exported without the --follow
	 * option then we can't re-use that snapshot.
	 */
	if (slot->lsn != InvalidXLogRecPtr &&
		!IS_EMPTY_STRING_BUFFER(slot->snapshot))
	{
		log_info("Re-using replication slot \"%s\" "
				 "created at %X/%X with snapshot \"%s\"",
				 slot->slotName,
				 LSN_FORMAT_ARGS(slot->lsn),
				 slot->snapshot);
		return true;
	}
	else if (!IS_EMPTY_STRING_BUFFER(sourceSnapshot->snapshot))
	{
		log_fatal("Failed to use --snapshot \"%s\" which was not created by "
				  "the replication protocol command CREATE_REPLICATION_SLOT",
				  sourceSnapshot->snapshot);
		log_info("Consider using pgcopydb snapshot --follow");
		return false;
	}

	/* check XID wraparound proximity before creating replication slot */
	if (!copydb_check_xid_wraparound(copySpecs))
	{
		/* errors have already been logged */
		return false;
	}

	sourceSnapshot->kind = SNAPSHOT_KIND_LOGICAL;

	StreamSpecs specs = { 0 };
	LogicalStreamClient *stream = &(sourceSnapshot->stream);

	if (!pgsql_init_stream(stream,
						   logrep_pguri,
						   cdcPathDir,
						   slot->plugin,
						   slot->slotName,
						   InvalidXLogRecPtr,
						   InvalidXLogRecPtr))
	{
		/* errors have already been logged */
		return false;
	}

	/*
	 * The pgoutput plugin only sends the tables of a publication. Create the
	 * publication before the slot, so that the slot starts to decode with the
	 * publication already in place.
	 */
	if (slot->plugin == STREAM_PLUGIN_PGOUTPUT)
	{
		if (!snapshot_prepare_publication(copySpecs, slot))
		{
			/* errors have already been logged */
			return false;
		}
	}

	/* now create the replication slot, exporting the snapshot */
	if (!pgsql_create_logical_replication_slot(stream, slot))
	{
		log_error("Failed to create a logical replication slot "
				  "and export a snapshot, see above for details");
		return false;
	}

	/* expose the replication slot snapshot as the main transaction snapshot */
	strlcpy(sourceSnapshot->snapshot,
			slot->snapshot,
			sizeof(sourceSnapshot->snapshot));

	sourceSnapshot->state = SNAPSHOT_STATE_EXPORTED;
	sourceSnapshot->exportedCreateSlotSnapshot = true;

	/*
	 * Detect if the source database is a read-only standby. This must be
	 * done here in the main process before forking workers, so that forked
	 * child processes inherit the isReadOnly flag via the copied
	 * sourceSnapshot structure.
	 *
	 * The replication protocol connection used above does not support
	 * pg_is_in_recovery(), so we open a temporary standard connection.
	 */
	{
		PGSQL tmpSrc = { 0 };

		if (!pgsql_init(&tmpSrc, sourceSnapshot->pguri,
						sourceSnapshot->connectionType))
		{
			log_error("Failed to init connection for recovery check");
			return false;
		}

		if (!pgsql_is_in_recovery(&tmpSrc, &(sourceSnapshot->isReadOnly)))
		{
			log_error("Failed to check if source is in recovery");
			pgsql_finish(&tmpSrc);
			return false;
		}

		pgsql_finish(&tmpSrc);
	}

	/* store the snapshot in a file, to support --resume --snapshot ... */
	if (!write_file(sourceSnapshot->snapshot,
					strlen(sourceSnapshot->snapshot),
					copySpecs->cfPaths.snfile))
	{
		log_fatal("Failed to create the snapshot file \"%s\"",
				  copySpecs->cfPaths.snfile);
		return false;
	}

	/* store the replication slot information in the SQLite source catalog */
	if (!catalog_write_replication_slot(&(copySpecs->catalogs.source), slot))
	{
		log_fatal("Failed to store replication slot in catalog \"%s\"",
				  copySpecs->catalogs.source.dbfile);
		return false;
	}

	/* initialize catalog timeline history and create the output.db SQLite file */
	specs.paths = copySpecs->cfPaths.cdc;
	specs.sourceDB = &(copySpecs->catalogs.source);
	specs.outputDB = &(copySpecs->catalogs.output);
	specs.replayDB = &(copySpecs->catalogs.replay);
	specs.private.startpos = slot->lsn;

	if (!stream_init_timeline(&specs, stream))
	{
		/* errors have already been logged */
		return false;
	}

	return true;
}


/*
 * copydb_check_xid_wraparound queries age(datfrozenxid) on the source
 * database and checks proximity to XID wraparound. Returns false only
 * when the XID age exceeds the fail threshold and --skip-xid-check was
 * not used.
 */
static bool
copydb_check_xid_wraparound(CopyDataSpec *copySpecs)
{
	if (copySpecs->skipXidCheck)
	{
		log_notice("Skipping XID wraparound check per --skip-xid-check");
		return true;
	}

	PGSQL pgsql = { 0 };
	char *pguri = copySpecs->connStrings.source_pguri;

	if (!pgsql_init(&pgsql, pguri, PGSQL_CONN_SOURCE))
	{
		log_warn("Failed to init connection for XID wraparound check, "
				 "skipping");
		return true;
	}

	SingleValueResultContext parseContext = {
		{ 0 }, PGSQL_RESULT_BIGINT, false
	};

	const char *sql =
		"SELECT age(datfrozenxid) FROM pg_database "
		"WHERE datname = current_database()";

	if (!pgsql_execute_with_params(&pgsql, sql,
								   0, NULL, NULL,
								   &parseContext,
								   &parseSingleValueResult))
	{
		log_warn("Failed to query age(datfrozenxid) on source database, "
				 "skipping wraparound check");
		(void) pgsql_finish(&pgsql);
		return true;
	}

	(void) pgsql_finish(&pgsql);

	if (!parseContext.parsedOk || parseContext.isNull)
	{
		log_warn("Could not determine XID age on source database, "
				 "skipping wraparound check");
		return true;
	}

	uint64_t xidAge = parseContext.bigint;
	uint64_t warnThreshold =
		(XID_WRAPAROUND_LIMIT * XID_WRAPAROUND_WARN_PCT) / 100;
	uint64_t failThreshold =
		(XID_WRAPAROUND_LIMIT * XID_WRAPAROUND_FAIL_PCT) / 100;

	double pctUsed =
		(double) xidAge / (double) XID_WRAPAROUND_LIMIT * 100.0;

	if (xidAge >= failThreshold)
	{
		log_error("Source database XID age is %" PRIu64
				  " (%.1f%% of 2^31 limit), "
				  "which is dangerously close to XID wraparound",
				  xidAge, pctUsed);
		log_error("Taking a REPEATABLE READ snapshot would pin xmin and "
				  "prevent vacuum from freezing tuples");
		log_error("Use --skip-xid-check to bypass this safety check");
		return false;
	}

	if (xidAge >= warnThreshold)
	{
		log_warn("Source database XID age is %" PRIu64
				 " (%.1f%% of 2^31 limit)",
				 xidAge, pctUsed);
		log_warn("The clone snapshot will pin xmin, preventing vacuum from "
				 "freezing tuples. Monitor for wraparound during the clone.");
	}
	else
	{
		log_info("Source database XID age is %" PRIu64
				 " (%.1f%% of 2^31 limit)",
				 xidAge, pctUsed);
	}

	return true;
}


/*
 * snapshot_check_publication_privileges explains why the source database
 * refused to let pgcopydb create its publication, and how to proceed. It
 * returns true when it finds no missing privilege to report.
 *
 * CREATE PUBLICATION needs the CREATE privilege on the database, and
 * CREATE PUBLICATION ... FOR TABLE needs ownership of every published table.
 * Many managed Postgres services never grant either one to a migration role,
 * so this is a common setup, not an edge case.
 */
static bool
snapshot_check_publication_privileges(PGSQL *src,
									  CopyDataSpec *copySpecs,
									  ReplicationSlot *slot)
{
	PublicationPrivileges privs = { 0 };

	if (!pgsql_check_publication_privileges(src,
											&(copySpecs->filters),
											&privs))
	{
		/* errors have already been logged */
		return false;
	}

	bool missingCreate = !privs.canCreateInDatabase;
	bool missingOwnership = privs.notOwnedCount > 0;

	if (!missingCreate && !missingOwnership)
	{
		return true;
	}

	log_error("Failed to create publication \"%s\": role \"%s\" is not "
			  "allowed to create a publication on database \"%s\"",
			  slot->publicationName,
			  privs.rolename,
			  privs.dbname);

	if (missingCreate)
	{
		log_error("Role \"%s\" has no CREATE privilege on database \"%s\"",
				  privs.rolename, privs.dbname);
	}

	if (missingOwnership)
	{
		log_error("Role \"%s\" does not own %lld of the %lld tables to "
				  "publish, such as %s",
				  privs.rolename,
				  (long long) privs.notOwnedCount,
				  (long long) privs.tableCount,
				  privs.notOwnedExample);
	}

	log_info("Use one of the following options to continue:");

	if (missingCreate)
	{
		log_info("1. grant the missing privilege, as the owner of "
				 "database \"%s\" or as a superuser:",
				 privs.dbname);
		log_info("     GRANT CREATE ON DATABASE \"%s\" TO \"%s\";",
				 privs.dbname, privs.rolename);
	}

	if (missingOwnership)
	{
		log_info("1. grant role \"%s\" membership in the role that owns the "
				 "tables, as a superuser:", privs.rolename);
		log_info("     GRANT \"<table owner>\" TO \"%s\";", privs.rolename);
	}

	log_info("2. create the publication once with a privileged role, then "
			 "pass --publication to use it:");
	log_info("     CREATE PUBLICATION \"%s\" FOR ALL TABLES;  "
			 "-- needs a superuser",
			 slot->publicationName);
	log_info("     pgcopydb ... --publication \"%s\"", slot->publicationName);
	log_info("   pgcopydb never drops a publication named with --publication, "
			 "and a publication wider than the copied tables is safe");

	log_info("3. use an output plugin that needs no publication:");
	log_info("     pgcopydb ... --plugin wal2json");

	return false;
}


/*
 * snapshot_prepare_publication makes sure that a publication exists for the
 * pgoutput plugin.
 *
 * When the user passed --publication, the named publication must already
 * exist and pgcopydb never changes or drops it. Otherwise pgcopydb creates a
 * publication named after the replication slot, applies the table filters to
 * it, and drops it again in "pgcopydb stream cleanup".
 */
bool
snapshot_prepare_publication(CopyDataSpec *copySpecs, ReplicationSlot *slot)
{
	PGSQL src = { 0 };

	if (IS_EMPTY_STRING_BUFFER(slot->publicationName))
	{
		log_error("BUG: the pgoutput plugin requires a publication name");
		return false;
	}

	if (!pgsql_init(&src, copySpecs->connStrings.source_pguri,
					PGSQL_CONN_SOURCE))
	{
		/* errors have already been logged */
		return false;
	}

	if (!slot->publicationAutoManaged)
	{
		bool exists = false;

		if (!pgsql_publication_exists(&src, slot->publicationName, &exists))
		{
			/* errors have already been logged */
			pgsql_finish(&src);
			return false;
		}

		if (!exists)
		{
			log_error("Publication \"%s\" does not exist on the source database",
					  slot->publicationName);
			log_info("Create the publication first, or omit --publication to "
					 "let pgcopydb create and drop one");
			pgsql_finish(&src);
			return false;
		}

		log_info("Using the existing publication \"%s\"",
				 slot->publicationName);

		pgsql_finish(&src);
		return true;
	}

	/*
	 * CREATE PUBLICATION is a DDL statement, so it cannot run on a read-only
	 * standby. Ask the user for a publication that already exists on the
	 * primary instead of failing later with a less clear error.
	 */
	bool sourceIsReadOnly = false;

	if (!pgsql_is_in_recovery(&src, &sourceIsReadOnly))
	{
		log_error("Failed to check if source is in recovery");
		pgsql_finish(&src);
		return false;
	}

	if (sourceIsReadOnly)
	{
		log_error("Failed to create publication \"%s\": "
				  "the source database is a read-only standby",
				  slot->publicationName);
		log_info("Create the publication on the primary, then pass "
				 "--publication to use it");
		pgsql_finish(&src);
		return false;
	}

	bool exists = false;

	if (!pgsql_publication_exists(&src, slot->publicationName, &exists))
	{
		/* errors have already been logged */
		pgsql_finish(&src);
		return false;
	}

	/* a --resume run finds the publication that a previous run created */
	if (exists)
	{
		log_info("Reusing the publication \"%s\" created by pgcopydb",
				 slot->publicationName);
		pgsql_finish(&src);
		return true;
	}

	/*
	 * Let the server decide, and check the privileges only to explain a
	 * refusal. Managed services such as Amazon RDS let their admin role
	 * (rds_superuser) publish tables it does not own, which a check made
	 * before the DDL would wrongly refuse.
	 */
	if (!pgsql_create_publication(&src, slot->publicationName,
								  &(copySpecs->filters)))
	{
		log_error("Failed to create publication \"%s\"",
				  slot->publicationName);

		if (pgsql_is_permissions_error(&src))
		{
			(void) snapshot_check_publication_privileges(&src, copySpecs, slot);
		}

		pgsql_finish(&src);
		return false;
	}

	pgsql_finish(&src);

	return true;
}
