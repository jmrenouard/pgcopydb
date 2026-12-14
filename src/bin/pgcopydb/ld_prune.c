/*
 * src/bin/pgcopydb/ld_prune.c
 *     CDC SQLite spool prune watchdog for pgcopydb.
 *
 *     Periodically queries cdc_files in sourceDB and removes completed
 *     output.db / replay.db file pairs that have already been applied
 *     (endpos < replay_lsn) once total applied spool bytes exceed the
 *     configured threshold.
 */

#include <errno.h>
#include <inttypes.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "postgres.h"
#include "postgres_fe.h"

#include "copydb.h"
#include "env_utils.h"
#include "file_utils.h"
#include "ld_prune.h"
#include "ld_store.h"
#include "ld_stream.h"
#include "lock_utils.h"
#include "log.h"
#include "parsing_utils.h"
#include "signals.h"
#include "string_utils.h"


#define CDC_PRUNE_CYCLE_SECONDS 30
#define CDC_PRUNE_INITIAL_CAP 64


typedef struct CDCPruneEntry
{
	int id;
	char outputPath[MAXPGPATH];
	char replayPath[MAXPGPATH];
	uint64_t lsn;
	uint64_t size;
	time_t mtime;
	int fileCount;
	bool deleted;
} CDCPruneEntry;


/*
 * cdc_file_is_eligible returns true when a CDC spool pair is eligible for
 * pruning: its endpos LSN is behind the replay position and it is at least
 * minAgeSeconds old.
 */
bool
cdc_file_is_eligible(uint64_t fileLSN,
					 uint64_t replayLSN,
					 time_t fileMtime,
					 time_t now,
					 int minAgeSeconds)
{
	return fileLSN < replayLSN &&
		   difftime(now, fileMtime) >= minAgeSeconds;
}


/*
 * stat_sqlite_file_with_sidecars adds the file sizes (and tracks the latest
 * mtime and file count) for path and its SQLite -wal / -shm sidecars.
 */
static void
stat_sqlite_file_with_sidecars(const char *path,
							   uint64_t *bytes,
							   time_t *mtime,
							   bool *hasMtime,
							   int *fileCount)
{
	if (IS_EMPTY_STRING_BUFFER(path))
	{
		return;
	}

	const char *suffixes[] = { "", "-wal", "-shm" };

	for (size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); i++)
	{
		char candidate[MAXPGPATH] = { 0 };
		struct stat st = { 0 };

		if (strlen(path) + strlen(suffixes[i]) >= sizeof(candidate))
		{
			continue;
		}

		sformat(candidate, sizeof(candidate), "%s%s", path, suffixes[i]);

		if (stat(candidate, &st) == 0)
		{
			*bytes += (uint64_t) st.st_size;

			if (!*hasMtime || st.st_mtime > *mtime)
			{
				*mtime = st.st_mtime;
				*hasMtime = true;
			}

			(*fileCount)++;
		}
	}
}


/*
 * unlink_sqlite_file_with_sidecars removes path and its SQLite -wal / -shm
 * sidecar files when present.
 */
static void
unlink_sqlite_file_with_sidecars(const char *path)
{
	if (IS_EMPTY_STRING_BUFFER(path))
	{
		return;
	}

	const char *suffixes[] = { "", "-wal", "-shm" };

	for (size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); i++)
	{
		char candidate[MAXPGPATH] = { 0 };

		if (strlen(path) + strlen(suffixes[i]) >= sizeof(candidate))
		{
			continue;
		}

		sformat(candidate, sizeof(candidate), "%s%s", path, suffixes[i]);

		if (file_exists(candidate) && !unlink_file(candidate))
		{
			log_warn("CDC prune: failed to delete %s: %m", candidate);
		}
	}
}


/*
 * find_oldest_entry scans entries[0..count) for the oldest non-deleted entry.
 * When eligibleOnly is true, only entries passing cdc_file_is_eligible are
 * considered.  Returns the index of the oldest match, or -1 if none.
 */
static int
find_oldest_entry(CDCPruneEntry *entries, int count,
				  bool eligibleOnly, uint64_t replayLSN,
				  time_t now, int minAgeSeconds)
{
	int oldest = -1;

	for (int i = 0; i < count; i++)
	{
		if (entries[i].deleted)
		{
			continue;
		}

		if (eligibleOnly &&
			!cdc_file_is_eligible(entries[i].lsn, replayLSN,
								  entries[i].mtime, now, minAgeSeconds))
		{
			continue;
		}

		if (oldest == -1 || entries[i].mtime < entries[oldest].mtime)
		{
			oldest = i;
		}
	}

	return oldest;
}


/*
 * prune_delete_pair removes both the output.db and replay.db files for entry
 * and deletes the corresponding row from cdc_files.
 */
static bool
prune_delete_pair(DatabaseCatalog *sourceDB, CDCPruneEntry *entry)
{
	unlink_sqlite_file_with_sidecars(entry->outputPath);
	unlink_sqlite_file_with_sidecars(entry->replayPath);

	if (!semaphore_lock(&(sourceDB->sema)))
	{
		log_warn("CDC prune: failed to lock catalog semaphore");
		return false;
	}

	sqlite3 *db = sourceDB->db;

	if (db == NULL)
	{
		(void) semaphore_unlock(&(sourceDB->sema));
		return false;
	}

	char *del = "delete from cdc_files where id = $1";
	sqlite3_stmt *delStmt = NULL;

	if (sqlite3_prepare_v2(db, del, -1, &delStmt, NULL) != SQLITE_OK)
	{
		log_error("CDC prune: failed to prepare cdc_files delete: %s",
				  sqlite3_errmsg(db));
		(void) semaphore_unlock(&(sourceDB->sema));
		return false;
	}

	sqlite3_bind_int(delStmt, 1, entry->id);

	bool ok = true;

	if (sqlite3_step(delStmt) != SQLITE_DONE)
	{
		log_error("CDC prune: failed to delete cdc_files row %d: %s",
				  entry->id, sqlite3_errmsg(db));
		ok = false;
	}

	sqlite3_finalize(delStmt);
	(void) semaphore_unlock(&(sourceDB->sema));

	return ok;
}


/*
 * cdc_prune_loop is the main watchdog loop that runs in a forked subprocess.
 * It periodically queries cdc_files and removes old applied SQLite spool
 * pairs (output.db + replay.db) when their total size exceeds the threshold.
 */
bool
cdc_prune_loop(struct StreamSpecs *specs)
{
	uint64_t thresholdBytes = specs->pruneThresholdBytes;
	int minAgeSeconds = specs->pruneMinAgeSeconds;
	DatabaseCatalog *sourceDB = specs->sourceDB;

	if (sourceDB == NULL)
	{
		log_error("BUG: cdc_prune_loop: sourceDB is NULL");
		return false;
	}

	int cycleSeconds = CDC_PRUNE_CYCLE_SECONDS;

	if (env_exists("PGCOPYDB_CDC_PRUNE_CYCLE_SECONDS"))
	{
		char envval[32] = { 0 };
		int parsed = 0;

		if (get_env_copy("PGCOPYDB_CDC_PRUNE_CYCLE_SECONDS",
						 envval, sizeof(envval)) &&
			stringToInt(envval, &parsed) && parsed >= 1)
		{
			cycleSeconds = parsed;
		}
	}

	log_info("CDC prune watchdog started: threshold %llu bytes, "
			 "min age %d seconds, cycle %d seconds",
			 (unsigned long long) thresholdBytes,
			 minAgeSeconds,
			 cycleSeconds);

	while (true)
	{
		for (int i = 0; i < cycleSeconds; i++)
		{
			if (asked_to_stop || asked_to_stop_fast || asked_to_quit)
			{
				log_info("CDC prune watchdog received shutdown signal");
				return true;
			}

			pg_usleep(1000000L);    /* 1 second */
		}

		if (asked_to_stop || asked_to_stop_fast || asked_to_quit)
		{
			log_info("CDC prune watchdog received shutdown signal");
			return true;
		}

		/* Read the current replay_lsn from the sentinel */
		CopyDBSentinel sentinel = { 0 };

		if (!sentinel_get(sourceDB, &sentinel))
		{
			log_warn("CDC prune: failed to read sentinel, "
					 "will retry next cycle");
			continue;
		}

		uint64_t replayLSN = sentinel.replay_lsn;

		if (replayLSN == InvalidXLogRecPtr)
		{
			log_debug("CDC prune: replay_lsn is 0, nothing to prune");
			continue;
		}

		int capacity = CDC_PRUNE_INITIAL_CAP;
		CDCPruneEntry *entries = (CDCPruneEntry *) calloc(capacity,
														  sizeof(CDCPruneEntry));

		if (entries == NULL)
		{
			log_error("CDC prune: failed to allocate file entry array");
			continue;
		}

		char safe_lsn[PG_LSN_MAXLENGTH] = { 0 };

		sformat(safe_lsn, sizeof(safe_lsn),
				"%08X/%08X", LSN_FORMAT_ARGS(replayLSN));

		if (!semaphore_lock(&(sourceDB->sema)))
		{
			free(entries);
			continue;
		}

		sqlite3 *db = sourceDB->db;

		if (db == NULL)
		{
			(void) semaphore_unlock(&(sourceDB->sema));
			free(entries);
			continue;
		}

		char *sql =
			"select id, filename, endpos, coalesce(done_time_epoch, 0) "
			"  from cdc_files "
			" where done_time_epoch is not null "
			"   and endpos < $1 "
			" order by id";

		sqlite3_stmt *ppStmt = NULL;

		if (sqlite3_prepare_v2(db, sql, -1, &ppStmt, NULL) != SQLITE_OK)
		{
			log_error("CDC prune: failed to prepare cdc_files query: %s",
					  sqlite3_errmsg(db));
			(void) semaphore_unlock(&(sourceDB->sema));
			free(entries);
			continue;
		}

		sqlite3_bind_text(ppStmt, 1, safe_lsn, -1, SQLITE_STATIC);

		int entryCount = 0;
		uint64_t totalAppliedBytes = 0;
		bool queryOk = true;
		int rc = SQLITE_OK;

		while ((rc = sqlite3_step(ppStmt)) == SQLITE_ROW)
		{
			int rowId = sqlite3_column_int(ppStmt, 0);
			const char *outputFile =
				(const char *) sqlite3_column_text(ppStmt, 1);
			const char *endposStr =
				(const char *) sqlite3_column_text(ppStmt, 2);
			time_t doneEpoch = (time_t) sqlite3_column_int64(ppStmt, 3);

			if (outputFile == NULL || endposStr == NULL)
			{
				continue;
			}

			uint64_t fileLSN = InvalidXLogRecPtr;

			if (!parseLSN(endposStr, &fileLSN) || fileLSN >= replayLSN)
			{
				continue;
			}

			if (entryCount >= capacity)
			{
				int newCapacity = capacity * 2;
				CDCPruneEntry *tmp = (CDCPruneEntry *)
									 realloc(entries,
											 newCapacity * sizeof(CDCPruneEntry));

				if (tmp == NULL)
				{
					log_error(ALLOCATION_FAILED_ERROR);
					queryOk = false;
					break;
				}

				entries = tmp;
				capacity = newCapacity;
			}

			char replayFile[MAXPGPATH] = { 0 };

			ld_store_replaydb_filename_from_outputdb(outputFile,
													 replayFile,
													 sizeof(replayFile));

			uint64_t pairBytes = 0;
			time_t pairMtime = doneEpoch;
			bool hasMtime = false;
			int fileCount = 0;

			stat_sqlite_file_with_sidecars(outputFile,
										   &pairBytes,
										   &pairMtime,
										   &hasMtime,
										   &fileCount);

			stat_sqlite_file_with_sidecars(replayFile,
										   &pairBytes,
										   &pairMtime,
										   &hasMtime,
										   &fileCount);

			CDCPruneEntry *entry = &entries[entryCount++];

			entry->id = rowId;
			strlcpy(entry->outputPath, outputFile, sizeof(entry->outputPath));
			strlcpy(entry->replayPath, replayFile, sizeof(entry->replayPath));
			entry->lsn = fileLSN;
			entry->size = pairBytes;
			entry->mtime = pairMtime;
			entry->fileCount = fileCount > 0 ? fileCount : 1;
			entry->deleted = false;

			totalAppliedBytes += pairBytes;
		}

		if (queryOk && rc != SQLITE_DONE)
		{
			log_error("CDC prune: failed to step cdc_files query: %s",
					  sqlite3_errmsg(db));
			queryOk = false;
		}

		sqlite3_finalize(ppStmt);
		(void) semaphore_unlock(&(sourceDB->sema));

		if (!queryOk)
		{
			free(entries);
			continue;
		}

		log_debug("CDC prune: found %d applied pairs, "
				  "total %llu bytes (threshold %llu)",
				  entryCount,
				  (unsigned long long) totalAppliedBytes,
				  (unsigned long long) thresholdBytes);

		if (totalAppliedBytes <= thresholdBytes)
		{
			free(entries);
			continue;
		}

		time_t now = time(NULL);
		uint64_t bytesToFree = totalAppliedBytes - thresholdBytes;
		uint64_t freedBytes = 0;
		int deletedFiles = 0;

		/*
		 * First pass: delete the oldest eligible pairs (age >= minAgeSeconds)
		 * until total retained bytes drop below thresholdBytes.
		 */
		for (;;)
		{
			if (freedBytes >= bytesToFree)
			{
				break;
			}

			int idx = find_oldest_entry(entries, entryCount,
										true, replayLSN,
										now, minAgeSeconds);

			if (idx == -1)
			{
				break;
			}

			CDCPruneEntry *entry = &entries[idx];

			(void) prune_delete_pair(sourceDB, entry);

			freedBytes += entry->size;
			deletedFiles += entry->fileCount;
			entry->deleted = true;

			log_debug("CDC prune: deleted %s + %s (%llu bytes, age %.0fs)",
					  entry->outputPath,
					  entry->replayPath,
					  (unsigned long long) entry->size,
					  difftime(now, entry->mtime));
		}

		/*
		 * Second pass: disk pressure override if eligible pairs alone could
		 * not bring total size under thresholdBytes.
		 */
		for (;;)
		{
			if (freedBytes >= bytesToFree)
			{
				break;
			}

			int idx = find_oldest_entry(entries, entryCount,
										false, replayLSN,
										now, minAgeSeconds);

			if (idx == -1)
			{
				break;
			}

			CDCPruneEntry *entry = &entries[idx];

			log_notice("CDC prune: disk pressure override, "
					   "deleting young pair %s (age %.0fs)",
					   entry->outputPath,
					   difftime(now, entry->mtime));

			(void) prune_delete_pair(sourceDB, entry);

			freedBytes += entry->size;
			deletedFiles += entry->fileCount;
			entry->deleted = true;
		}

		if (deletedFiles > 0)
		{
			log_info("CDC prune: deleted %d files, freed %llu bytes",
					 deletedFiles,
					 (unsigned long long) freedBytes);
		}

		free(entries);
	}

	return true;
}
