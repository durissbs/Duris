/*
 * copyover.c - true copyover (hotboot) support
 * keeps player connections alive across process replacement
 */

#include "guild/artifact_admission.h"
#include "account/pwipe_launch.h"
#include "account/account.h"
#include "persistence/persistence_log.h"
#include "core/prototypes.h"
#include "world/world_singletons.h"
#include "core/structs.h"
#include "net/comm.h"
#include "world/db.h"
#include "core/utils.h"
#include "persistence/copyover.h"
#include "guild/artifact_guild_transaction.h"
#include "kingdom/kingdom.h"
#include "combat/training_dummy.h"
#include "world/generated_npc_state.h"
#include "item/item_movement_transaction.h"
#include "sql/sql_player.h"
#include "player/pet_restore_state.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "core/defines.h"
#include "core/files.h"
#include "net/gmcp.h"
#include "net/mxp.h"
#include "net/mccp.h"
#include "core/mm.h"
#include "ships/ships.h"
#include "net/ttype.h"
#include "net/websocket.h"
#include "persistence/locker_async.h"
#include "persistence/maintenance_scheduler.h"
#include "persistence/critical_command_coordinator.h"
#include "persistence/critical_outbox.h"
#include "player/player_save_pipeline.h"
#include "player/player_save_worker.h"
#include "player/player_snapshot_capture.h"
#include "player/player_load_items.h"
#include "player/player_load_materialize.h"
#include "player/player_load_pets.h"
#include "player/player_load_pipeline.h"
#include "persistence/persistence_observability.h"
#include "redis/redis_world_runtime.h"
#include "world/world_recovery_pipeline.h"
#include "world/epic_bonus.h"
#include "telemetry/telemetry_runtime.h"
#include <chrono>
#include <new>
#include <memory>
#include <map>
#include <unordered_set>
#include <unordered_map>
#include <type_traits>
#include <vector>

#define DMS_STAGED_BINARY "bin/server/dms_new"
#define DMS_RUNTIME_BINARY "bin/server/dms"
#define DMS_SERVER_DIR "bin/server"
#define DMS_HISTORY_DIR "bin/server/history"
#define DMS_COPYOVER_BACKUP "bin/server/history/dms.copyover"

extern const int top_of_world;
extern int top_of_zone_table;
extern struct zone_data *zone_table;
extern P_room world;
extern P_desc descriptor_list;
extern P_char character_list;
extern P_index mob_index;
extern P_index obj_index;
extern P_obj object_list;
extern int RUNNING_PORT;
extern int mini_mode;
extern struct mm_ds *dead_mob_pool;
extern struct mm_ds *dead_pconly_pool;
extern struct mm_ds *dead_desc_pool;
extern int _copyover;
extern int used_descs;

extern void nonblock(int s);

extern void clear_char(P_char ch);

static int copyover_in_progress = 0;
bool copyover_preserve_world = true;

static bool copyover_version_supported(int version)
{
	return version >= 12 && version <= COPYOVER_VERSION;
}

static size_t copyover_desc_bytes_for_version(int version)
{
	if (version < 18)
		return offsetof(copyover_desc, gmcp_supports);
	if (version < 20)
		return offsetof(copyover_desc, account_name);
	if (version < 22)
		return offsetof(copyover_desc, mxp_enabled);
	if (version < 23)
		return offsetof(copyover_desc, msp_group_manual);
	return sizeof(copyover_desc);
}

static size_t copyover_mob_bytes_for_version(int version)
{
	if (version == 12)
		return offsetof(copyover_mob, transport);
	if (version < 16)
		return offsetof(copyover_mob, shopkeeper_shop_id);
	return sizeof(copyover_mob);
}

const char *copyover_state_file()
{
	const char *path = getenv("COPYOVER_STATE_FILE");
	return path && *path ? path : "copyover.dat";
}

namespace
{
/* Copyover is also compiled by small persistence-only fixtures that do not
 * link the gameplay training-dummy module.  The marker is the persistence
 * boundary we need here, so keep this predicate local instead of introducing
 * a gameplay-link dependency into the serializer. */
bool copyover_training_dummy_is(P_char ch)
{
	return ch && IS_NPC(ch) && ch->only.npc && ch->only.npc->training_dummy;
}

struct copyover_worker_resume_guard
{
	bool armed = true;
	~copyover_worker_resume_guard()
	{
		if (!armed)
			return;
		maintenance_scheduler_resume();
		critical_command_coordinator_resume();
		critical_outbox_resume();
		player_save_pipeline_resume();
	}
};

copyover_boot_snapshot pinned_copyover;
copyover_boot_result pinned_copyover_state = copyover_boot_result::unprepared;
std::string pinned_copyover_path;
bool pinned_copyover_loaded = false;

bool same_copyover_file(const struct stat &a, const struct stat &b)
{
	return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
	       a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
	       a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}

constexpr char TELEMETRY_COPYOVER_MAGIC[4] = { 'T', 'L', 'M', 'Y' };
constexpr std::uint32_t TELEMETRY_COPYOVER_VERSION = 1U;
struct telemetry_copyover_header
{
	char magic[4];
	std::uint32_t version;
	std::uint32_t count;
};

struct telemetry_copyover_entry
{
	int fd;
	char player_name[50];
	std::uint8_t handoff_valid;
	std::uint8_t reserved[3];
	telemetry_session_handoff handoff;
};

static_assert(std::is_trivially_copyable_v<telemetry_copyover_header>);
static_assert(std::is_trivially_copyable_v<telemetry_copyover_entry>);
} // namespace

bool copyover_has_durable_shopkeepers()
{
	if (copyover_boot_state() != copyover_boot_result::unprepared)
	{
		const auto *snapshot = copyover_boot_evidence();
		return snapshot && snapshot->header.version >= 13 &&
		       copyover_version_supported(snapshot->header.version);
	}
	FILE *file = fopen(COPYOVER_FILE, "rb");
	if (!file)
		return false;
	copyover_header header = {};
	const bool current = fread(&header, sizeof(header), 1, file) == 1 &&
			     memcmp(header.magic, COPYOVER_MAGIC, 4) == 0 && header.version >= 13 &&
			     copyover_version_supported(header.version);
	fclose(file);
	return current;
}

bool copyover_restores_world()
{
	const auto *image = copyover_boot_evidence();
	return copyover_boot && image && !memcmp(image->header.magic, COPYOVER_MAGIC, 4);
}

int is_copyover_boot(void)
{
	return copyover_in_progress;
}

void copyover_clear_boot(void)
{
	copyover_in_progress = 0;
	pinned_copyover = {};
	pinned_copyover_state = copyover_boot_result::failed;
}

namespace
{
struct copyover_fd_flags
{
	std::array<int, FD_SETSIZE> saved;
	copyover_fd_flags() { saved.fill(-1); }
	~copyover_fd_flags()
	{
		for (size_t fd = 0; fd < saved.size(); ++fd)
			if (saved[fd] >= 0)
				fcntl(fd, F_SETFD, saved[fd]);
	}

	bool prepare(int fd, bool inherit)
	{
		if (fd < 0 || static_cast<size_t>(fd) >= saved.size())
			return false;
		const int old = fcntl(fd, F_GETFD);
		if (old < 0)
			return false;
		const int next = inherit ? old & ~FD_CLOEXEC : old | FD_CLOEXEC;
		if (next == old)
			return true;
		if (fcntl(fd, F_SETFD, next) < 0)
			return false;
		saved[fd] = old;
		return true;
	}
};

// The directory lock is shared with the binary build and launcher. Move the
// candidate out of the public staging name before exchanging it with the live
// binary, so a new staged build can never replace the rollback inode.
struct copyover_binary_promotion
{
	int lock_fd = -1;
	int candidate_fd = -1;
	std::string candidate_directory;
	bool promoted = false;

	~copyover_binary_promotion()
	{
		if (candidate_fd >= 0)
			close(candidate_fd);
		if (!candidate_directory.empty())
			rmdir(candidate_directory.c_str());
		if (lock_fd >= 0)
			close(lock_fd);
	}

	bool prepare()
	{
		lock_fd = open(DMS_SERVER_DIR, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (lock_fd < 0 || flock(lock_fd, LOCK_EX | LOCK_NB) != 0)
			return false;

		struct stat staged = {}, runtime = {}, candidate = {};
		if (lstat(DMS_STAGED_BINARY, &staged) != 0)
			return errno == ENOENT;
		if (lstat(DMS_RUNTIME_BINARY, &runtime) != 0)
			return false;
		if (!S_ISREG(staged.st_mode) || !S_ISREG(runtime.st_mode))
		{
			errno = EINVAL;
			return false;
		}
		if (access(DMS_STAGED_BINARY, X_OK) != 0 ||
		    (mkdir(DMS_HISTORY_DIR, 0755) != 0 && errno != EEXIST))
			return false;

		char path[] = DMS_HISTORY_DIR "/.copyover.XXXXXX";
		if (!mkdtemp(path))
			return false;
		candidate_directory = path;
		candidate_fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (candidate_fd < 0)
			return false;
		struct stat directory = {};
		if (fstat(candidate_fd, &directory) != 0 || directory.st_uid != geteuid() ||
		    (directory.st_mode & 0077))
		{
			// The name may have been replaced after mkdtemp. Do not claim a binary
			// through, or remove, a directory that another user can control.
			candidate_directory.clear();
			errno = ESTALE;
			return false;
		}
		// Keep the checked entry private and resolve it through the same directory
		// descriptor even if an ancestor pathname is replaced before publication.
		if (renameat(AT_FDCWD, DMS_STAGED_BINARY, candidate_fd, "binary") != 0)
			return false;
		if (fstatat(candidate_fd, "binary", &candidate, AT_SYMLINK_NOFOLLOW) != 0 ||
		    candidate.st_dev != staged.st_dev || candidate.st_ino != staged.st_ino)
			return reject_candidate(ESTALE);
		if (renameat2(candidate_fd, "binary", AT_FDCWD, DMS_RUNTIME_BINARY,
			      RENAME_EXCHANGE) != 0)
			return reject_candidate(errno);

		struct stat backup = {}, active = {};
		int error = ESTALE;
		if (fstatat(candidate_fd, "binary", &backup, AT_SYMLINK_NOFOLLOW) == 0 &&
		    backup.st_dev == runtime.st_dev && backup.st_ino == runtime.st_ino &&
		    lstat(DMS_RUNTIME_BINARY, &active) == 0 && active.st_dev == staged.st_dev &&
		    active.st_ino == staged.st_ino)
		{
			if (renameat(candidate_fd, "binary", AT_FDCWD, DMS_COPYOVER_BACKUP) == 0)
			{
				// A successful exec skips the destructor, so retire the empty directory now.
				if (rmdir(candidate_directory.c_str()) == 0)
					candidate_directory.clear();
				promoted = true;
				return true;
			}
			error = errno;
		}
		if (renameat2(candidate_fd, "binary", AT_FDCWD, DMS_RUNTIME_BINARY,
			      RENAME_EXCHANGE) != 0)
		{
			logit(LOG_STATUS, "copyover: executable exchange rollback failed: %s",
			      strerror(errno));
			return false;
		}
		return reject_candidate(error);
	}

	bool reject_candidate(int error) const
	{
		// Preserve a concurrent publication and leave our candidate in history
		// if its staging name has already been taken.
		if (renameat2(candidate_fd, "binary", AT_FDCWD, DMS_STAGED_BINARY,
			      RENAME_NOREPLACE) != 0)
			logit(LOG_STATUS, "copyover: executable candidate retained at %s/binary",
			      candidate_directory.c_str());
		errno = error;
		return false;
	}

	void rollback() const
	{
		if (promoted && rename(DMS_COPYOVER_BACKUP, DMS_RUNTIME_BINARY) != 0)
			logit(LOG_STATUS, "copyover: executable rollback failed: %s",
			      strerror(errno));
	}
};

bool flush_copyover_telnet(P_desc d, std::chrono::steady_clock::time_point deadline)
{
	for (;;)
	{
		if (telnet_flush_output(d) < 0)
			return false;
		if (!d->telnet_output_len)
			return true;
		const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
					       deadline - std::chrono::steady_clock::now())
					       .count();
		if (remaining <= 0)
			return false;
		pollfd ready = { d->descriptor, POLLOUT, 0 };
		const int result = poll(&ready, 1, remaining);
		if ((result <= 0 && (result == 0 || errno != EINTR)) ||
		    (ready.revents & (POLLERR | POLLHUP | POLLNVAL)))
			return false;
	}
}
} // namespace

static bool consume_copyover_image(const std::string &path, const copyover_boot_snapshot &expected);

static void notify_copyover_failure(const char *message, bool include_login = false)
{
	P_desc d;
	critical_command_coordinator_resume();
	critical_outbox_resume();
	player_save_pipeline_resume();

	for (d = descriptor_list; d; d = d->next)
	{
		if (d->descriptor >= 0 && ((d->connected == CON_PLAYING && d->character) ||
					   (include_login && d->connected != CON_SSLNEGO &&
					    (!d->websocket || d->ws_handshake_done))))
		{
			SEND_TO_Q(message, d);
		}
	}
}

static int write_desc_entry(FILE *fp, P_desc d)
{
	struct copyover_desc entry;
	P_char ch = d->character;
	struct follow_type *f;

	memset(&entry, 0, sizeof(entry));
	entry.fd = d->descriptor;

	if (ch && GET_NAME(ch))
	{
		strlcpy(entry.player_name, GET_NAME(ch), sizeof(entry.player_name));
		entry.room = NOWHERE;
		if (ch->in_room >= 0 && ch->in_room <= top_of_world)
		{
			entry.room = player_save_room_vnum(ch, world[ch->in_room].number);
			if (IS_SHIP_ROOM(ch->in_room))
			{
				const int cabin = entry.room;
				entry.room = NOWHERE;
				if (const auto *ship = get_ship_from_char(ch))
				{
					entry.room = ship->anchor;
					if (ship->db_id > 0)
						for (int slot = 0; slot < ship->room_count; ++slot)
							if (SHIP_ROOM_NUM(ship, slot) == cabin)
							{
								entry.ship_id = ship->db_id;
								entry.ship_room_slot = slot;
								break;
							}
				}
			}
		}
#ifdef USE_ACCOUNT
		if (!d->account || !d->account->acct_name || !*d->account->acct_name ||
		    strlcpy(entry.account_name, d->account->acct_name, sizeof entry.account_name) >=
			    sizeof entry.account_name)
			return false;
#endif

		// save combat state
		if (copyover_preserve_world && ch->specials.fighting)
		{
			P_char target = ch->specials.fighting;
			if (IS_NPC(target))
			{
				entry.fighting_type = 1;
				entry.fighting_id = GET_IDNUM(target);
			}
			else
			{
				entry.fighting_type = 2;
				if (GET_NAME(target))
					strlcpy(entry.fighting_name, GET_NAME(target),
						sizeof(entry.fighting_name));
			}
		}

		// save pet/follower vnums and hp
		entry.num_pets = 0;
		for (f = ch->followers; f && entry.num_pets < 10; f = f->next)
		{
			if (IS_NPC(f->follower) && f->follower->in_room == ch->in_room &&
			    GET_MASTER(f->follower) == ch)
			{
				int idx = entry.num_pets++;
				entry.pet_vnums[idx] =
					mob_index[GET_RNUM(f->follower)].virtual_number;
				entry.pet_hit[idx] = GET_HIT(f->follower);
				entry.pet_max_hit[idx] = GET_MAX_HIT(f->follower);
			}
		}
	}
	strlcpy(entry.host, d->host, sizeof(entry.host));
	strlcpy(entry.host2, d->host2, sizeof(entry.host2));
	entry.term_type = d->term_type;
	entry.gmcp_enabled = d->gmcp_enabled;
	entry.mxp_enabled = d->mxp_state == MXP_ENABLED;
	entry.msp_group_manual = d->msp_group_manual;
	entry.gmcp_supports = d->gmcp_supports;
	entry.gmcp_interests = d->gmcp_interests;
	entry.gmcp_session_generation = d->gmcp_session_generation;
	entry.gmcp_session_body_revision = d->gmcp_session_body_revision;
	entry.gmcp_input_sequence = d->gmcp_input_sequence;
	entry.gmcp_command_receipts = d->gmcp_command_receipts;
	strlcpy(entry.gmcp_session_context, d->gmcp_session_context,
		sizeof(entry.gmcp_session_context));

	entry.out_compress = d->out_compress;
	entry.mtts_flags = d->mtts_flags;
	entry.charset_detected = 0; // removed
	strlcpy(entry.ttype_client, d->client_name, sizeof(entry.ttype_client));
	entry.ttype_terminal[0] = '\0'; // removed

	return fwrite(&entry, sizeof(entry), 1, fp) == 1;
}

static bool copyover_descriptor_is_eligible(P_desc d)
{
	return d != nullptr && d->descriptor > 0 && d->connected == CON_PLAYING &&
	       d->character != nullptr && !d->websocket && !d->sslses;
}

static bool write_telemetry_copyover_state(FILE *fp, int expected_count)
{
	if (fp == nullptr || expected_count < 0 || expected_count > FD_SETSIZE)
		return false;
	// Capture the complete batch before a single worker durability barrier.
	// Allocation/DB failure affects only telemetry, never the world snapshot.
	std::vector<telemetry_copyover_entry> entries;
	try
	{
		entries.resize(static_cast<std::size_t>(expected_count));
	}
	catch (const std::bad_alloc &)
	{
		entries.clear();
	}
	bool any_handoff = false;
	int captured = 0;
	for (P_desc d = descriptor_list; d; d = d->next)
	{
		if (!copyover_descriptor_is_eligible(d))
			continue;
		if (captured >= expected_count)
			return false;
		if (!entries.empty())
		{
			auto &entry = entries[static_cast<std::size_t>(captured)];
			const auto handoff = telemetry_runtime_game_handoff_copy(d->character);
			if (handoff.outcome == telemetry_runtime_outcome::accepted)
			{
				entry.handoff_valid = 1U;
				entry.handoff = handoff.handoff;
				any_handoff = true;
			}
		}
		++captured;
	}
	if (captured != expected_count)
		return false;
	bool durable = false;
	if (any_handoff)
	{
		telemetry_monotonic_usec now = 0U;
		telemetry_utc_usec utc = 0;
		if (telemetry_runtime_now(&now, &utc) && now <= UINT64_MAX - 250'000U)
			durable = telemetry_runtime_flush_for_copyover(now + 250'000U) ==
				  telemetry_runtime_outcome::accepted;
		if (!durable)
			logit(LOG_STATUS,
			      "copyover: telemetry flush incomplete; preserving logical session");
	}
	telemetry_copyover_header header{};
	memcpy(header.magic, TELEMETRY_COPYOVER_MAGIC, sizeof(header.magic));
	header.version = TELEMETRY_COPYOVER_VERSION;
	header.count = static_cast<std::uint32_t>(expected_count);
	if (fwrite(&header, sizeof(header), 1, fp) != 1)
		return false;
	int written = 0;
	for (P_desc d = descriptor_list; d; d = d->next)
	{
		if (!copyover_descriptor_is_eligible(d))
			continue;
		if (written >= expected_count)
			return false;
		telemetry_copyover_entry entry{};
		if (!entries.empty())
		{
			entry = entries[static_cast<std::size_t>(written)];
			if (!durable && entry.handoff_valid != 0U)
				entry.handoff.quality_flags |= TELEMETRY_QUALITY_UNCLOSED_TAIL;
		}
		entry.fd = d->descriptor;
		if (GET_NAME(d->character) != nullptr)
			strlcpy(entry.player_name, GET_NAME(d->character),
				sizeof(entry.player_name));
		if (fwrite(&entry, sizeof(entry), 1, fp) != 1)
			return false;
		++written;
	}
	return written == expected_count;
}

static bool read_telemetry_copyover_state(FILE *fp, int expected_count,
					  std::vector<telemetry_copyover_entry> *entries)
{
	if (entries != nullptr)
		entries->clear();
	// Accepted game sockets are below FD_SETSIZE. Never allocate from an
	// unchecked on-disk count, even when both headers contain the same value.
	if (fp == nullptr || entries == nullptr || expected_count < 0 ||
	    expected_count > FD_SETSIZE)
		return false;
	telemetry_copyover_header header{};
	if (fread(&header, sizeof(header), 1, fp) != 1 ||
	    memcmp(header.magic, TELEMETRY_COPYOVER_MAGIC, sizeof(header.magic)) != 0 ||
	    header.version != TELEMETRY_COPYOVER_VERSION ||
	    header.count != static_cast<std::uint32_t>(expected_count))
		return false;
	bool retain_entries = true;
	try
	{
		entries->reserve(header.count);
	}
	catch (const std::bad_alloc &)
	{
		// Telemetry memory pressure must not prevent world recovery. Consume
		// the known framing but resume every recovered session as absent.
		retain_entries = false;
	}
	for (std::uint32_t index = 0; index < header.count; ++index)
	{
		telemetry_copyover_entry entry{};
		if (fread(&entry, sizeof(entry), 1, fp) != 1)
		{
			entries->clear();
			return false; // truncated file: the following world section is unavailable
		}
		if (entry.fd <= 0 || entry.fd >= FD_SETSIZE ||
		    entry.player_name[sizeof(entry.player_name) - 1U] != '\0' ||
		    entry.handoff_valid > 1U || entry.reserved[0] != 0U ||
		    entry.reserved[1] != 0U || entry.reserved[2] != 0U)
			continue; // consume the whole frame; this session resumes as absent
		if (entry.handoff_valid == 0U)
		{
			const telemetry_session_handoff empty{};
			if (memcmp(&entry.handoff, &empty, sizeof(empty)) != 0)
				continue;
		}
		if (retain_entries)
			entries->push_back(entry);
	}
	return true;
}

static void
restore_telemetry_copyover_sessions(const std::vector<telemetry_copyover_entry> *entries)
{
	// Recovered descriptors, not optional metadata, own the player population.
	// Restore each once; missing or ambiguous metadata gets a fresh uncertain
	// session instead of disappearing from telemetry or borrowing an identity.
	for (P_desc d = descriptor_list; d; d = d->next)
	{
		if (!copyover_descriptor_is_eligible(d))
			continue;
		const telemetry_copyover_entry *match = nullptr;
		bool ambiguous = false;
		if (entries != nullptr && GET_NAME(d->character) != nullptr)
		{
			for (const telemetry_copyover_entry &entry : *entries)
			{
				if (entry.fd != d->descriptor ||
				    strcmp(GET_NAME(d->character), entry.player_name) != 0)
					continue;
				if (match != nullptr)
				{
					ambiguous = true;
					break;
				}
				match = &entry;
			}
		}
		const telemetry_session_handoff *handoff =
			!ambiguous && match != nullptr && match->handoff_valid != 0U ?
				&match->handoff :
				nullptr;
		telemetry_capture_result result =
			telemetry_runtime_game_session_resume(d->character, d, handoff);
		if (handoff != nullptr && result.outcome == telemetry_runtime_outcome::invalid)
		{
			// Invalid continuity falls back to an absent handoff. Temporary
			// qualification/capacity failure retains the supplied value for
			// the descriptor sweep; queue loss after admission retains IDs.
			result = telemetry_runtime_game_session_resume(d->character, d, nullptr);
		}
		if (result.outcome != telemetry_runtime_outcome::accepted &&
		    result.outcome != telemetry_runtime_outcome::disabled &&
		    result.outcome != telemetry_runtime_outcome::flatfile_disabled &&
		    result.outcome != telemetry_runtime_outcome::not_initialized)
			logit(LOG_STATUS,
			      "copyover: telemetry resume failed for fd=%d "
			      "(outcome=%u)",
			      d->descriptor, static_cast<unsigned int>(result.outcome));
	}
}

static int write_mob_entry(FILE *fp, P_char mob)
{
	updateShortAffects(mob);
	struct copyover_mob entry;

	memset(&entry, 0, sizeof(entry));
	entry.vnum = mob_index[GET_RNUM(mob)].virtual_number;
	entry.idnum = GET_IDNUM(mob);
	entry.room = world[mob->in_room].number; // save vnum not rnum
	entry.hit = GET_HIT(mob);
	entry.max_hit = GET_MAX_HIT(mob);
	entry.mana = GET_MANA(mob);
	entry.max_mana = GET_MAX_MANA(mob);
	entry.vitality = GET_VITALITY(mob);
	entry.max_vitality = GET_MAX_VITALITY(mob);
	entry.position = GET_POS(mob);

	if (mob->specials.fighting)
	{
		P_char target = mob->specials.fighting;
		if (!target)
		{
			// stale pointer, skip
		}
		else if (IS_NPC(target))
		{
			entry.fighting_type = 2;
			entry.fighting_id = GET_IDNUM(target);
		}
		else
		{
			entry.fighting_type = 1;
			if (GET_NAME(target))
				strlcpy(entry.fighting_name, GET_NAME(target),
					sizeof(entry.fighting_name));
		}
	}

	struct affected_type *af;
	entry.num_affects = 0;
	for (af = mob->affected; af; af = af->next)
	{
		entry.num_affects++;
	}

	// save equipment
	for (int w = 0; w < MAX_WEAR; w++)
	{
		if (mob->equipment[w])
			entry.equipment_vnums[w] = OBJ_VNUM(mob->equipment[w]);
		else
			entry.equipment_vnums[w] = -1;
	}

	// count carried items
	entry.num_carrying = 0;
	for (P_obj obj = mob->carrying; obj; obj = obj->next_content)
		entry.num_carrying++;

	entry.gold = GET_GOLD(mob);
	entry.birthplace = GET_BIRTHPLACE(mob);
	entry.shopkeeper_shop_id = mob->only.npc ? mob->only.npc->shopkeeper_shop_id : -1;
	transport_capture(mob, &entry.transport);

	return fwrite(&entry, sizeof(entry), 1, fp) == 1;
}

static bool write_generated_npc_state(FILE *fp, P_char mob)
{
	std::string generated, extension;
	if (!generated_npc_capture(mob, &generated) ||
	    !generated_npc_extension_encode(mob_index[GET_RNUM(mob)].virtual_number, generated,
					    &extension) ||
	    fwrite(extension.data(), extension.size(), 1, fp) != 1)
		return false;
	std::array<uint64_t, 43> equipment = {};
	for (int slot = 0; slot < MAX_WEAR; ++slot)
		if (mob->equipment[slot])
			equipment[slot] = mob->equipment[slot]->obj_uid;
	return fwrite(equipment.data(), sizeof(equipment), 1, fp) == 1;
}

bool copyover_decode_mob(const char *data, size_t size, int version, copyover_mob_record *record,
			 size_t *consumed)
{
	if (consumed)
		*consumed = 0;
	if (!data || !record || !consumed || !copyover_version_supported(version))
		return false;
	const auto mob_bytes = copyover_mob_bytes_for_version(version);
	if (size < mob_bytes)
		return false;
	try
	{
		copyover_mob_record staged;
		memcpy(&staged.mob, data, mob_bytes);
		if (version < 16)
			staged.mob.shopkeeper_shop_id = -1;
		size_t offset = mob_bytes;
		// Apply the existing per-tree restoration budget to both NPC vectors
		// before allocating them; file bytes alone do not bound live objects.
		if (staged.mob.num_affects < 0 || staged.mob.num_carrying < 0 ||
		    static_cast<size_t>(staged.mob.num_affects) > WORLD_RECOVERY_MAX_ITEM_TREE ||
		    static_cast<size_t>(staged.mob.num_carrying) > WORLD_RECOVERY_MAX_ITEM_TREE ||
		    static_cast<size_t>(staged.mob.num_affects) >
			    (size - offset) / sizeof(copyover_affect))
			return false;
		staged.affects.resize(staged.mob.num_affects);
		const size_t affect_bytes = staged.affects.size() * sizeof(copyover_affect);
		if (affect_bytes)
			memcpy(staged.affects.data(), data + offset, affect_bytes);
		if (version < 19)
			for (auto &affect : staged.affects)
				affect.loc2_high = 0;
		offset += affect_bytes;
		if (static_cast<size_t>(staged.mob.num_carrying) >
		    (size - offset) / sizeof(copyover_carried_item))
			return false;
		staged.inventory.resize(staged.mob.num_carrying);
		const size_t inventory_bytes =
			staged.inventory.size() * sizeof(copyover_carried_item);
		if (inventory_bytes)
			memcpy(staged.inventory.data(), data + offset, inventory_bytes);
		offset += inventory_bytes;
		if (version >= 14)
		{
			if (size - offset < GENERATED_NPC_EXTENSION_HEADER_BYTES ||
			    memcmp(data + offset, "GNP1", 4))
				return false;
			uint32_t length = 0;
			for (size_t index = 0; index < 4; ++index)
				length |= static_cast<uint32_t>(static_cast<unsigned char>(
						  data[offset + 4 + index]))
					  << (index * 8);
			if (length > GENERATED_NPC_STATE_WALLET_BYTES +
					     PET_RESTORE_STATE_MAX_BYTES ||
			    length > size - offset - GENERATED_NPC_EXTENSION_HEADER_BYTES)
				return false;
			const size_t extension = GENERATED_NPC_EXTENSION_HEADER_BYTES + length;
			if (!generated_npc_extension_decode(staged.mob.vnum, data + offset,
							    extension, &staged.generated))
				return false;
			offset += extension;
		}
		if (version >= 17)
		{
			if (sizeof(staged.equipment_uids) > size - offset)
				return false;
			memcpy(staged.equipment_uids.data(), data + offset,
			       sizeof(staged.equipment_uids));
			offset += sizeof(staged.equipment_uids);
			for (size_t slot = 0; slot < staged.equipment_uids.size(); ++slot)
				if ((staged.mob.equipment_vnums[slot] > 0) !=
				    (staged.equipment_uids[slot] != 0))
					return false;
			for (const auto &item : staged.inventory)
				if (item.vnum <= 0 || !item.obj_uid)
					return false;
		}

		*record = std::move(staged);
		*consumed = offset;
		return true;
	}
	catch (const std::bad_alloc &)
	{
		return false;
	}
}

namespace
{
bool inspect_copyover(copyover_boot_snapshot *snapshot)
{
	if (snapshot->bytes.size() < sizeof(copyover_header) + 3 * sizeof(int))
		return false;
	memcpy(&snapshot->header, snapshot->bytes.data(), sizeof(snapshot->header));
	const auto &header = snapshot->header;
	const bool players_only = !memcmp(header.magic, COPYOVER_PLAYERS_MAGIC, 4);
	if ((memcmp(header.magic, COPYOVER_MAGIC, 4) && !players_only) ||
	    (players_only &&
	     (header.version < 19 || header.num_mobs || header.num_objects || header.num_rooms)) ||
	    !copyover_version_supported(header.version) || header.num_descriptors < 0 ||
	    header.num_mobs < 0 || header.num_objects < 0 || header.num_rooms < 0 ||
	    header.num_combat || header.num_zones ||
	    static_cast<size_t>(header.num_descriptors) >
		    snapshot->bytes.size() / copyover_desc_bytes_for_version(header.version) ||
	    static_cast<size_t>(header.num_mobs) >
		    snapshot->bytes.size() / copyover_mob_bytes_for_version(header.version) ||
	    static_cast<size_t>(header.num_objects) >
		    snapshot->bytes.size() / sizeof(world_recovery_object_record) ||
	    static_cast<size_t>(header.num_rooms) > snapshot->bytes.size() / sizeof(copyover_room))
		return false;
	size_t offset = sizeof(header) + 3 * sizeof(int);
	if (players_only && header.version >= 20)
	{
		auto &checkpoint = snapshot->redis_checkpoint;
		if (sizeof checkpoint > snapshot->bytes.size() - offset)
			return false;
		memcpy(&checkpoint, snapshot->bytes.data() + offset, sizeof checkpoint);
		offset += sizeof checkpoint;
		if ((header.version < 21 && checkpoint.sequence) ||
		    !memchr(checkpoint.key_namespace, 0, sizeof checkpoint.key_namespace) ||
		    (checkpoint.sequence && (!checkpoint.epoch || !checkpoint.key_namespace[0])) ||
		    (!checkpoint.sequence && (checkpoint.epoch || checkpoint.key_namespace[0])))
			return false;
	}
	for (int index = 0; index < header.num_descriptors; ++index)
	{
		if (copyover_desc_bytes_for_version(header.version) >
		    snapshot->bytes.size() - offset)
			return false;
		copyover_desc desc = {};
		memcpy(&desc, snapshot->bytes.data() + offset,
		       copyover_desc_bytes_for_version(header.version));
		if (!memchr(desc.player_name, 0, sizeof(desc.player_name)) ||
		    !memchr(desc.host, 0, sizeof(desc.host)) ||
		    !memchr(desc.host2, 0, sizeof(desc.host2)) ||
		    !memchr(desc.ttype_client, 0, sizeof(desc.ttype_client)) ||
		    !memchr(desc.ttype_terminal, 0, sizeof(desc.ttype_terminal)) ||
		    desc.num_pets < 0 || desc.num_pets > 10)
			return false;
		if (header.version >= 20 &&
		    (!memchr(desc.account_name, 0, sizeof desc.account_name) ||
		     (desc.ship_id &&
		      (desc.ship_room_slot < 0 || desc.ship_room_slot >= MAX_SHIP_ROOM))))
			return false;
		if (desc.mxp_enabled > 1 || desc.msp_group_manual > 1)
			return false;
		if (header.version >= 18)
		{
			const size_t context_size = strnlen(desc.gmcp_session_context,
							    sizeof(desc.gmcp_session_context));
			if (desc.gmcp_command_receipts > 1 || (context_size && context_size != 32))
				return false;
			for (size_t context_index = 0; context_index < context_size;
			     ++context_index)
			{
				const char value = desc.gmcp_session_context[context_index];
				if (!((value >= '0' && value <= '9') ||
				      (value >= 'a' && value <= 'f')))
					return false;
			}
		}
		offset += copyover_desc_bytes_for_version(header.version);
	}
	if (header.version >= 15)
	{
		std::unique_ptr<FILE, int (*)(FILE *)> stream(
			fmemopen(snapshot->bytes.data(), snapshot->bytes.size(), "rb"), fclose);
		std::vector<telemetry_copyover_entry> entries;
		if (!stream || fseek(stream.get(), static_cast<long>(offset), SEEK_SET) ||
		    !read_telemetry_copyover_state(stream.get(), header.num_descriptors, &entries))
			return false;
		const long position = ftell(stream.get());
		if (position < 0)
			return false;
		offset = position;
	}
	std::map<uint64_t, std::pair<int, int>> npc_roots;
	snapshot->mobs.reserve(header.num_mobs);
	for (int index = 0; index < header.num_mobs; ++index)
	{
		copyover_mob_record mob;
		size_t consumed = 0;
		if (!copyover_decode_mob(snapshot->bytes.data() + offset,
					 snapshot->bytes.size() - offset, header.version, &mob,
					 &consumed))
			return false;
		if (header.version >= 17)
		{
			const auto retain = [&](uint64_t uid, int vnum)
			{ return npc_roots.emplace(uid, std::pair{ vnum, mob.mob.room }).second; };
			for (size_t slot = 0; slot < mob.equipment_uids.size(); ++slot)
				if (mob.equipment_uids[slot] &&
				    !retain(mob.equipment_uids[slot],
					    mob.mob.equipment_vnums[slot]))
					return false;
			for (const auto &item : mob.inventory)
				if (!retain(item.obj_uid, item.vnum))
					return false;
		}

		snapshot->mobs.push_back({ offset, consumed });
		offset += consumed;
	}
	snapshot->objects.reserve(header.num_objects);
	std::unordered_set<uint64_t> seen;
	for (int index = 0; index < header.num_objects; ++index)
	{
		uint32_t size = 0;
		if (sizeof(size) > snapshot->bytes.size() - offset)
			return false;
		memcpy(&size, snapshot->bytes.data() + offset, sizeof(size));
		offset += sizeof(size);
		world_recovery_copyover_tree tree;
		if (size > snapshot->bytes.size() - offset ||
		    !world_recovery_read_copyover_object_record(snapshot->bytes.data() + offset,
								size, &tree))
			return false;
		const auto npc_root = npc_roots.find(tree.items.front().item_uid);
		if (npc_root != npc_roots.end())
		{
			if (npc_root->second !=
			    std::pair{ tree.items.front().vnum, tree.record.room_vnum })
				return false;
			npc_roots.erase(npc_root);
		}

		for (const auto &item : tree.items)
			if (!seen.insert(item.item_uid).second)
				return false;
		snapshot->objects.push_back({ offset, size });
		offset += size;
	}
	if (static_cast<size_t>(header.num_rooms) >
	    (snapshot->bytes.size() - offset) / sizeof(copyover_room))
		return false;
	offset += static_cast<size_t>(header.num_rooms) * sizeof(copyover_room);
	return npc_roots.empty() && offset == snapshot->bytes.size();
}
} // namespace

copyover_boot_result copyover_read_file(const std::string &path, copyover_boot_snapshot *snapshot)
{
	if (path.empty() || !snapshot)
		return copyover_boot_result::failed;
	try
	{
		struct stat consuming = {};
		if (!lstat((path + ".consuming").c_str(), &consuming) || errno != ENOENT)
			return copyover_boot_result::failed;
		const int descriptor =
			open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
		if (descriptor < 0)
		{
			if (errno != ENOENT)
				return copyover_boot_result::failed;
			const auto separator = path.find_last_of('/');
			const auto parent = separator == std::string::npos ? "." :
					    separator == 0		   ? "/" :
							     path.substr(0, separator);
			struct stat directory = {};
			if (stat(parent.c_str(), &directory) || !S_ISDIR(directory.st_mode))
				return copyover_boot_result::failed;
			*snapshot = {};
			return copyover_boot_result::absent;
		}
		std::unique_ptr<FILE, int (*)(FILE *)> stream(fdopen(descriptor, "rb"), fclose);
		if (!stream)
		{
			close(descriptor);
			return copyover_boot_result::failed;
		}
		copyover_boot_snapshot staged;
		if (fstat(fileno(stream.get()), &staged.identity) ||
		    !S_ISREG(staged.identity.st_mode) || staged.identity.st_size <= 0 ||
		    static_cast<uint64_t>(staged.identity.st_size) > WORLD_RECOVERY_MAX_BYTES)
			return copyover_boot_result::failed;
		staged.bytes.resize(staged.identity.st_size);
		if (fread(staged.bytes.data(), staged.bytes.size(), 1, stream.get()) != 1 ||
		    fgetc(stream.get()) != EOF || ferror(stream.get()))
			return copyover_boot_result::failed;
		struct stat after = {};
		if (fstat(fileno(stream.get()), &after) ||
		    !same_copyover_file(staged.identity, after) || !inspect_copyover(&staged))
			return copyover_boot_result::failed;
		*snapshot = std::move(staged);
		return copyover_boot_result::ready;
	}
	catch (const std::bad_alloc &)
	{
		return copyover_boot_result::failed;
	}
}

copyover_boot_result copyover_prepare_boot()
{
	if (pinned_copyover_state != copyover_boot_result::unprepared)
		return pinned_copyover_state;
	pinned_copyover_state = copyover_boot_result::failed;
	try
	{
		const std::string source = copyover_state_file();
		pinned_copyover_path = source + ".recovering";
		struct stat original = {}, retained = {};
		if (!lstat((source + ".consuming").c_str(), &retained) || errno != ENOENT ||
		    !lstat((pinned_copyover_path + ".consuming").c_str(), &retained) ||
		    errno != ENOENT)
			return pinned_copyover_state;
		if (lstat(source.c_str(), &original) == 0)
		{
			if (!S_ISREG(original.st_mode))
				return pinned_copyover_state;
		}
		else if (errno != ENOENT)
			return pinned_copyover_state;
		if (!lstat(pinned_copyover_path.c_str(), &retained) || errno != ENOENT)
			return pinned_copyover_state;
		// Confirm this is actually a complete native image before moving an
		// owner-selected path. Invalid originals stay exactly where they were.
		copyover_boot_result inspected;
		{
			copyover_boot_snapshot candidate;
			inspected = copyover_read_file(source, &candidate);
			if (inspected == copyover_boot_result::ready &&
			    !same_copyover_file(original, candidate.identity))
				return pinned_copyover_state;
		}
		if (inspected != copyover_boot_result::ready)
		{
			if (inspected == copyover_boot_result::absent &&
			    lstat(pinned_copyover_path.c_str(), &retained) && errno == ENOENT)
				pinned_copyover_state = copyover_boot_result::absent;
			return pinned_copyover_state;
		}
		if (renameat2(AT_FDCWD, source.c_str(), AT_FDCWD, pinned_copyover_path.c_str(),
			      RENAME_NOREPLACE))
			return pinned_copyover_state;
		// The claimed name is exclusive. Re-read it before publishing the cut,
		// so a replacement during the earlier inspection cannot be consumed as
		// though it contained the earlier bytes.
		pinned_copyover_state = copyover_read_file(pinned_copyover_path, &pinned_copyover);
		if (pinned_copyover_state != copyover_boot_result::ready ||
		    pinned_copyover.identity.st_dev != original.st_dev ||
		    pinned_copyover.identity.st_ino != original.st_ino)
			pinned_copyover_state = copyover_boot_result::failed;
		return pinned_copyover_state;
	}
	catch (const std::bad_alloc &)
	{
		return pinned_copyover_state;
	}
}

copyover_boot_result copyover_boot_state()
{
	return pinned_copyover_state;
}
const copyover_boot_snapshot *copyover_boot_evidence()
{
	return pinned_copyover_state == copyover_boot_result::ready ? &pinned_copyover : nullptr;
}

static int write_mob_affects(FILE *fp, P_char mob)
{
	struct copyover_affect entry;
	struct affected_type *af;

	for (af = mob->affected; af; af = af->next)
	{
		memset(&entry, 0, sizeof(entry));
		entry.type = af->type;
		entry.wear_off_message_index = af->wear_off_message_index;
		entry.duration = af->duration;
		entry.flags = af->flags;
		entry.modifier = af->modifier;
		entry.location = af->location;
		entry.set_skill_selector(af->loc2);
		entry.level = af->level;
		entry.bitvector = af->bitvector;
		entry.bitvector2 = af->bitvector2;
		entry.bitvector3 = af->bitvector3;
		entry.bitvector4 = af->bitvector4;
		entry.bitvector5 = af->bitvector5;

		if (fwrite(&entry, sizeof(entry), 1, fp) != 1)
		{
			return 0;
		}
	}
	return 1;
}

static int write_mob_inventory(FILE *fp, P_char mob)
{
	copyover_carried_item entry;
	memset(&entry, 0, sizeof(entry));
	P_obj obj;

	for (obj = mob->carrying; obj; obj = obj->next_content)
	{
		entry.vnum = OBJ_VNUM(obj);
		entry.obj_uid = obj->obj_uid;
		if (fwrite(&entry, sizeof(entry), 1, fp) != 1)
		{
			return 0;
		}
	}
	return 1;
}

static int write_room_door(FILE *fp, int room_rnum, int dir)
{
	struct copyover_room entry;

	memset(&entry, 0, sizeof(entry));
	entry.vnum = world[room_rnum].number;
	entry.dir = dir;
	entry.state = world[room_rnum].dir_option[dir]->exit_info;

	return fwrite(&entry, sizeof(entry), 1, fp) == 1;
}

static bool copyover_world_mob(P_char mob)
{
	return mob && IS_NPC(mob) && mob->only.npc && mob->in_room >= 0 &&
	       mob->in_room <= top_of_world && !GET_MASTER(mob) &&
	       !mob->only.npc->summoned_instance && !copyover_training_dummy_is(mob);
}

static int copyover_root_room(P_obj object)
{
	if (OBJ_ROOM(object))
	{
		const int vnum = OBJ_VNUM(object);
		return object->loc.room >= 0 && object->loc.room <= top_of_world &&
				       vnum != VOBJ_PANEL && vnum != VOBJ_ALL_SHIPS &&
				       vnum != VOBJ_CARGO_CRATE && !IS_SHIP_ROOM(object->loc.room) ?
			       object->loc.room :
			       -1;
	}
	P_char owner = OBJ_WORN(object)	   ? object->loc.wearing :
		       OBJ_CARRIED(object) ? object->loc.carrying :
					     nullptr;
	return copyover_world_mob(owner) ? owner->in_room : -1;
}

using copyover_npc_roots = std::unordered_map<uint64_t, std::pair<int, P_obj>>;

static bool copyover_shop_stock(P_obj object, int shop)
{
	P_char owner = OBJ_CARRIED(object) ? object->loc.carrying :
		       OBJ_WORN(object)	   ? object->loc.wearing :
					     nullptr;
	return shop >= 0 && owner && singleton_shop_id(owner) == shop;
}

static int write_obj_entry(FILE *fp, P_obj obj, std::vector<char> &buffer)
{
	const int room = copyover_root_room(obj);
	const int size = room < 0 ? -1 :
				    world_recovery_write_copyover_object_to_buffer(
					    obj, world[room].number, buffer.data(), buffer.size());
	if (size <= 0)
		return 0;
	const uint32_t record_size = size;
	return fwrite(&record_size, sizeof(record_size), 1, fp) == 1 &&
	       fwrite(buffer.data(), record_size, 1, fp) == 1;
}

static P_obj read_obj_entry(FILE *fp, copyover_npc_roots *npc_roots = nullptr)
{
	uint32_t record_size = 0;
	if (fread(&record_size, sizeof(record_size), 1, fp) != 1 ||
	    record_size > WORLD_RECOVERY_MAX_RECORD_BYTES ||
	    record_size < sizeof(world_recovery_object_record))
	{
		logit(LOG_STATUS, "copyover_recover: invalid or truncated ground object length=%u",
		      record_size);
		return nullptr;
	}
	std::vector<char> buffer(record_size);
	if (fread(buffer.data(), record_size, 1, fp) != 1)
	{
		logit(LOG_STATUS, "copyover_recover: truncated ground object payload bytes=%u",
		      record_size);
		return nullptr;
	}
	uint64_t root_uid = 0;
	if (buffer.size() >=
	    sizeof(world_recovery_object_record) + sizeof(world_recovery_item_snapshot))
		memcpy(&root_uid, buffer.data() + sizeof(world_recovery_object_record),
		       sizeof(root_uid));
	const bool detached = npc_roots && npc_roots->count(root_uid);
	size_t consumed = 0;
	P_obj object = nullptr;
	if (detached && npc_roots->at(root_uid).first >= 0)
	{
		world_recovery_copyover_tree tree;
		if (!world_recovery_read_copyover_object_record(buffer.data(), buffer.size(),
								&tree))
			return nullptr;
		for (P_obj existing = object_list; existing; existing = existing->next)
			if (existing->obj_uid == root_uid && existing->R_num >= 0 &&
			    OBJ_VNUM(existing) == tree.items.front().vnum &&
			    copyover_shop_stock(existing, npc_roots->at(root_uid).first))
			{
				// The durable catalog retains properties outside the native record.
				object = existing;
				consumed = buffer.size();
				break;
			}
	}
	if (!object)
		object = copyover_restore_obj_from_buffer(buffer.data(), buffer.size(), &consumed,
							  detached);
	if (object && detached)
		npc_roots->at(root_uid).second = object;
	if (!object || consumed != buffer.size())
	{
		world_recovery_object_record record = {};
		memcpy(&record, buffer.data(), sizeof(record));
		logit(LOG_STATUS,
		      "copyover_recover: ground object validation/materialization failed room=%d root_uid=%llu items=%u bytes=%u",
		      record.room_vnum, (unsigned long long)root_uid, record.item_count,
		      record_size);
		return nullptr;
	}
	return object;
}

// notify websocket users before disconnect
static void notify_ws_copyover(P_desc d)
{
	if (!d->websocket || d->descriptor < 0)
		return;

	// send json message so web client knows whats happening
	const char *msg =
		"{\"type\":\"system\",\"data\":{\"status\":\"copyover\",\"message\":\"The MUD is copying over. If disconnected, please reconnect in about 20 seconds.\"}}";

	// wrap in websocket frame
	websocket_send_text(d, msg);
}

// count how many of each thing we need to save
static void count_copyover_items(int *num_descs, int *num_mobs, int *num_objs, int *num_rooms)
{
	P_desc d;
	P_char ch;
	P_obj obj;
	int room, dir;

	*num_descs = 0;
	*num_mobs = 0;
	*num_objs = 0;
	*num_rooms = 0;

	// count valid descriptors (telnet only, playing state)
	for (d = descriptor_list; d; d = d->next)
	{
		if (d->descriptor > 0 && d->connected == CON_PLAYING && d->character &&
		    !d->websocket && !d->sslses)
		{
			(*num_descs)++;
		}
	}

	if (!copyover_preserve_world)
		return;

	// Count living mobs (skip linked pets; player-owned pets are saved per descriptor).
	// Training dummies are bootstrapped from the current creation-room table;
	// replaying their prototype would lose the dummy marker and make them
	// ordinary attackable NPCs after copyover.
	for (ch = character_list; ch; ch = ch->next)
	{
		if (copyover_world_mob(ch))
		{
			(*num_mobs)++;
		}
	}

	// count objects on ground, but skip ship stuff - already loaded
	// also skip objects in ship rooms (dynamic vnums 60000-64999)
	for (obj = object_list; obj; obj = obj->next)
	{
		if (copyover_root_room(obj) >= 0)
		{
			(*num_objs)++;
		}
	}

	// count doors
	for (room = 0; room <= top_of_world; room++)
	{
		for (dir = 0; dir < NUM_EXITS; dir++)
		{
			if (world[room].dir_option[dir] &&
			    IS_SET(world[room].dir_option[dir]->exit_info, EX_ISDOOR))
			{
				(*num_rooms)++;
			}
		}
	}
}

bool copyover_save(int mother_desc, int mother_desc_ssl, int ws_desc)
{
	FILE *fp = NULL;
	struct copyover_header header;
	P_desc d, d_next;
	P_char ch;
	P_obj obj;
	int room, dir;
	int num_descs, num_mobs, num_objs, num_rooms;
	char exec_buf[256];
	std::string copyover_tmp_path = std::string(COPYOVER_FILE) + ".tmp.XXXXXX";
	char *copyover_tmp = copyover_tmp_path.data();

	const std::string published_path = COPYOVER_FILE;
	const std::string recovering_path = published_path + ".recovering";
	for (const auto &pending : { published_path, published_path + ".consuming", recovering_path,
				     recovering_path + ".consuming" })
	{
		struct stat retained = {};
		if (!lstat(pending.c_str(), &retained))
		{
			logit(LOG_STATUS,
			      "copyover: refusing to overwrite prior recovery state at %s",
			      pending.c_str());
			notify_copyover_failure(
				"\r\n*** Copyover cancelled: prior recovery state needs review; server remains live. ***\r\n");
			return false;
		}
		if (errno != ENOENT)
		{
			logit(LOG_STATUS,
			      "copyover: recovery path could not be inspected at %s: %s",
			      pending.c_str(), strerror(errno));
			notify_copyover_failure(
				"\r\n*** Copyover cancelled: recovery paths could not be inspected; server remains live. ***\r\n");
			return false;
		}
	}

	if (item_creation_grant_batches_pending())
	{
		notify_copyover_failure(
			"\r\n*** Copyover cancelled: starter equipment is still being granted; retry after completion. ***\r\n");
		return false;
	}
	// Hotboot protects in-game sessions that would lose their live state.
	for (d = descriptor_list; d; d = d->next)
		if (copyover_preserve_world && d->descriptor >= 0 &&
		    !copyover_descriptor_is_eligible(d) && d->connected == CON_PLAYING &&
		    d->character)
		{
			logit(LOG_STATUS,
			      "copyover: non-preservable connection fd=%d state=%d ws=%d ssl=%d; aborting",
			      d->descriptor, d->connected, d->websocket, d->sslses ? 1 : 0);
			notify_copyover_failure(
				"\r\n*** Copyover cancelled: a connection cannot survive this handoff; server remains live. ***\r\n");
			return false;
		}

	for (d = descriptor_list; d; d = d->next)
		if (d->descriptor >= 0 && d->connected == CON_PLAYING && d->original &&
		    !return_from_staff_switch(d))
		{
			notify_copyover_failure(
				"\r\n*** Copyover cancelled: a player must return to their original body. ***\r\n");
			return false;
		}

	logit(LOG_STATUS, "copyover: saving world state...");
	logit(LOG_STATUS, "copyover: world=%p top_of_world=%d", (void *)world, top_of_world);

	// Prove each persistence prerequisite while the live process owns the sockets.
	flush_racewar_xp(true);
	flush_pending_ship_saves();
	if (!drain_pending_ship_saves())
	{
		logit(LOG_FILE,
		      "copyover: aborted because pending ship saves could not be made durable");
		notify_copyover_failure(
			"\r\n*** Copyover cancelled: a pending ship save failed. ***\r\n");
		return false;
	}
	if (!locker_async_drain(3000))
	{
		logit(LOG_FILE,
		      "copyover: aborted because pending locker async saves could not drain");
		notify_copyover_failure(
			"\r\n*** Copyover cancelled: a pending locker save failed. ***\r\n");
		return false;
	}
	if (!artifact_guild_transaction_drain(3000))
	{
		logit(LOG_STATUS, "copyover: artifact/guild drain failed, aborting copyover");
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		return false;
	}
	copyover_worker_resume_guard resume_workers;
	// The payment ACK can release a realm held by the pre-copyover flush.
	// Capture any later resource changes before the writer drain below.
	kingdom_flush_persistent_state();
	maintenance_scheduler_quiesce();
	critical_command_coordinator_quiesce();
	critical_outbox_quiesce();
	if (!maintenance_scheduler_drain(3000))
	{
		logit(LOG_STATUS, "copyover: maintenance drain failed, aborting copyover");
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		return false;
	}
	if (!critical_command_coordinator_drain(3000))
	{
		logit(LOG_STATUS, "copyover: critical command drain failed, aborting copyover");
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		return false;
	}
	if (!critical_outbox_drain(3000))
	{
		logit(LOG_STATUS, "copyover: critical outbox drain failed, aborting copyover");
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		return false;
	}
	// Completions published by the drains above can add cargo and XP facts.
	flush_racewar_xp(true);
	flush_racewar_cargo(true);

	// Require every connected player's terminal revision before publication.
	for (d = descriptor_list; d; d = d_next)
	{
		d_next = d->next;

		logit(LOG_STATUS, "copyover: desc fd=%d state=%d char=%p ws=%d ssl=%d",
		      d->descriptor, d->connected, (void *)d->character, d->websocket,
		      d->sslses ? 1 : 0);

		if (d->descriptor < 0 || d->connected != CON_PLAYING || !d->character)
		{
			continue;
		}

		logit(LOG_STATUS, "copyover: saving %s with RENT_CRASH", GET_NAME(d->character));
		if (!persistence_save_character_terminal_database_acknowledged(d->character,
									       RENT_CRASH))
		{
			logit(LOG_STATUS, "copyover: save failed for %s, aborting copyover",
			      GET_NAME(d->character));
			notify_copyover_failure(
				"\r\n*** Copyover FAILED - server remains live. ***\r\n");
			return false;
		}
	}
	// Neither handoff serializes descriptorless PCs. Locker holders have no PID;
	// their contents are saved by the locker drain, not the player pipeline.
	for (ch = character_list; ch; ch = ch->next)
		if (!IS_NPC(ch) && !ch->desc && GET_PID(ch) > 0 &&
		    !persistence_save_character_terminal_database_acknowledged(ch, RENT_CRASH))
		{
			notify_copyover_failure(
				"\r\n*** Copyover cancelled: a linkdead player save failed. ***\r\n");
			return false;
		}
	// Preserve custom shop item state that the basic NPC file record omits. The saves go
	// to the writer, so they are queued before the drain below.
	if (!mini_mode && !snapshot_shopkeepers_for_copyover())
	{
		critical_command_coordinator_resume();
		logit(LOG_STATUS, "copyover: shopkeeper snapshot failed, aborting copyover");
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		return false;
	}
	if (!persistence_flush_all_character_saves())
	{
		critical_command_coordinator_resume();
		logit(LOG_STATUS, "copyover: pending character flush failed, aborting copyover");
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		return false;
	}
	player_save_pipeline_quiesce();
	// Copyover goes once the writer has written every queued save (persistence reset
	// step 8); otherwise it is called off and the game keeps running.
	if (!player_save_pipeline_drain(30000))
	{
		critical_command_coordinator_resume();
		player_save_pipeline_resume();
		logit(LOG_STATUS, "copyover: player pipeline drain failed, aborting copyover");
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		return false;
	}
	// The writer drain finishes receipts; publish their terminal state before exec.
	if (!sql_ship_write_pulse())
	{
		critical_command_coordinator_resume();
		player_save_pipeline_resume();
		logit(LOG_STATUS, "copyover: uncommitted ship receipt; aborting copyover");
		notify_copyover_failure("Copyover cancelled: a ship save needs retry.");
		return false;
	}
	// Settled trades and XP must not exec away while still only in memory.
	const bool xp_settled = flush_racewar_xp(true);
	if (!flush_racewar_cargo(true) || !xp_settled)
	{
		critical_command_coordinator_resume();
		player_save_pipeline_resume();
		logit(LOG_STATUS, "copyover: uncommitted racewar facts; aborting copyover");
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		return false;
	}
	racewar_collector_finish();
	/* Terminal player saves can dirty a locker after the initial locker drain,
	 * and critical movement ACKs can publish a locker transfer during the
	 * critical drain. Seal that final generation before serializing copyover. */
	if (!locker_async_drain(3000))
	{
		critical_command_coordinator_resume();
		player_save_pipeline_resume();
		logit(LOG_STATUS,
		      "copyover: final locker drain failed after character saves; aborting copyover");
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		return false;
	}
	if (copyover_preserve_world && !redis_world_recovery_drain(3000))
	{
		critical_command_coordinator_resume();
		logit(LOG_STATUS, "copyover: world recovery drain failed, aborting copyover");
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		return false;
	}

	redis_copyover_checkpoint redis_checkpoint = {};
	if (!copyover_preserve_world && !redis_world_checkpoint_for_copyover(&redis_checkpoint))
	{
		notify_copyover_failure(
			"\r\n*** Copyover cancelled: world checkpoint failed. ***\r\n");
		return false;
	}

	// Terminal player/shop/locker callbacks can have produced newer snapshots.
	if (!artifact_guild_transaction_drain(3000))
	{
		logit(LOG_STATUS, "copyover: final artifact/guild drain failed; aborting copyover");
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		return false;
	}

	// count items to save
	count_copyover_items(&num_descs, &num_mobs, &num_objs, &num_rooms);

	const int state_descriptor = mkstemp(copyover_tmp);
	if (state_descriptor >= 0)
		fp = fdopen(state_descriptor, "wb");
	if (!fp)
	{
		const int error = errno;
		if (state_descriptor >= 0)
		{
			close(state_descriptor);
			unlink(copyover_tmp);
		}
		logit(LOG_STATUS, "copyover: cant open %s for writing: %s", copyover_tmp,
		      strerror(error));
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		return false;
	}

	// write header
	memset(&header, 0, sizeof(header));
	memcpy(header.magic, copyover_preserve_world ? COPYOVER_MAGIC : COPYOVER_PLAYERS_MAGIC, 4);
	header.version = COPYOVER_VERSION;
	header.timestamp = time(NULL);
	header.num_descriptors = num_descs;
	header.num_mobs = num_mobs;
	header.num_objects = num_objs;
	header.num_rooms = num_rooms;
	header.num_combat = 0;

	if (fwrite(&header, sizeof(header), 1, fp) != 1 ||
	    fwrite(&mother_desc, sizeof(int), 1, fp) != 1 ||
	    fwrite(&mother_desc_ssl, sizeof(int), 1, fp) != 1 ||
	    fwrite(&ws_desc, sizeof(int), 1, fp) != 1 ||
	    (!copyover_preserve_world &&
	     fwrite(&redis_checkpoint, sizeof redis_checkpoint, 1, fp) != 1))
	{
		logit(LOG_STATUS, "copyover: failed to write header/sockets");
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		fclose(fp);
		unlink(copyover_tmp);
		return false;
	}

	// write descriptors
	for (d = descriptor_list; d; d = d->next)
	{
		if (d->descriptor > 0 && d->connected == CON_PLAYING && d->character &&
		    !d->websocket && !d->sslses)
		{
			if (!write_desc_entry(fp, d))
			{
				logit(LOG_STATUS,
				      "copyover: failed to write descriptor entry for %s host=%s term_type=%d",
				      GET_NAME(d->character), d->host, d->term_type);
				notify_copyover_failure(
					"\r\n*** Copyover FAILED - server remains live. ***\r\n");
				fclose(fp);
				unlink(copyover_tmp);
				return false;
			}
		}
	}

	/* The telemetry trailer is optional to telemetry operation, but is part of
	 * the versioned copyover record.  An unavailable writer produces an absent
	 * handoff and never vetoes the game-state copyover. */
	if (!write_telemetry_copyover_state(fp, num_descs))
	{
		logit(LOG_STATUS, "copyover: failed to write telemetry session handoff state");
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		fclose(fp);
		unlink(copyover_tmp);
		return false;
	}

	if (copyover_preserve_world)
	{
		// Write mobs (skip linked pets; player-owned pets are saved per descriptor).
		// Training dummies are recreated by training_dummy_bootstrap() during boot.
		for (ch = character_list; ch; ch = ch->next)
		{
			if (copyover_world_mob(ch))
			{
				if (!write_mob_entry(fp, ch) || !write_mob_affects(fp, ch) ||
				    !write_mob_inventory(fp, ch) ||
				    !write_generated_npc_state(fp, ch))
				{
					logit(LOG_STATUS,
					      "copyover: failed to write mob entry for %s",
					      GET_NAME(ch));
					notify_copyover_failure(
						"\r\n*** Copyover FAILED - server remains live. ***\r\n");
					fclose(fp);
					unlink(copyover_tmp);
					return false;
				}
			}
		}

		std::vector<char> object_buffer(WORLD_RECOVERY_MAX_RECORD_BYTES);
		// write objects on ground, skip ship stuff - already loaded
		// also skip objects in ship rooms (dynamic vnums 60000-64999)
		for (obj = object_list; obj; obj = obj->next)
		{
			if (copyover_root_room(obj) >= 0)
			{
				if (!write_obj_entry(fp, obj, object_buffer))
				{
					logit(LOG_STATUS,
					      "copyover: failed to write object entry vnum %d",
					      OBJ_VNUM(obj));
					notify_copyover_failure(
						"\r\n*** Copyover FAILED - server remains live. ***\r\n");
					fclose(fp);
					unlink(copyover_tmp);
					return false;
				}
			}
		}

		// write door states
		for (room = 0; room <= top_of_world; room++)
		{
			for (dir = 0; dir < NUM_EXITS; dir++)
			{
				if (world[room].dir_option[dir] &&
				    IS_SET(world[room].dir_option[dir]->exit_info, EX_ISDOOR))
				{
					if (!write_room_door(fp, room, dir))
					{
						logit(LOG_STATUS,
						      "copyover: failed to write room door %d/%d",
						      room, dir);
						notify_copyover_failure(
							"\r\n*** Copyover FAILED - server remains live. ***\r\n");
						fclose(fp);
						unlink(copyover_tmp);
						return false;
					}
				}
			}
		}
	}

	if (fclose(fp) != 0)
	{
		logit(LOG_STATUS, "copyover: failed to close %s: %s", copyover_tmp,
		      strerror(errno));
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		unlink(copyover_tmp);
		return false;
	}
	copyover_boot_snapshot validated;
	if (copyover_read_file(copyover_tmp, &validated) != copyover_boot_result::ready)
	{
		logit(LOG_STATUS,
		      "copyover: staged image failed bounded validation; retaining the live process");
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		unlink(copyover_tmp);
		return false;
	}
	copyover_fd_flags fd_flags;
	bool sockets_ready = fd_flags.prepare(mother_desc, true) &&
			     fd_flags.prepare(mother_desc_ssl, true) &&
			     (ws_desc < 0 || fd_flags.prepare(ws_desc, true));
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
	for (d = descriptor_list; sockets_ready && d; d = d->next)
	{
		if (d->descriptor < 0)
			continue;
		const bool inherit = copyover_descriptor_is_eligible(d);
		sockets_ready = fd_flags.prepare(d->descriptor, inherit);
		if (sockets_ready && inherit)
			sockets_ready = flush_copyover_telnet(d, deadline) &&
					compress_end(d, 1) == 0 &&
					flush_copyover_telnet(d, deadline);
	}
	if (!sockets_ready)
	{
		unlink(copyover_tmp);
		notify_copyover_failure(
			"\r\n*** Copyover cancelled: socket handoff could not drain or prepare. ***\r\n");
		return false;
	}
	if (renameat2(AT_FDCWD, copyover_tmp, AT_FDCWD, COPYOVER_FILE, RENAME_NOREPLACE) != 0)
	{
		logit(LOG_STATUS, "copyover: failed to publish %s as %s: %s", copyover_tmp,
		      COPYOVER_FILE, strerror(errno));
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		unlink(copyover_tmp);
		return false;
	}

	// RENAME_NOREPLACE protects the publication, but not a recovery claim
	// created during the drains/write. Preserve that claim and retire only
	// our own unused publication.
	struct stat recovery_claim = {};
	if (!lstat(recovering_path.c_str(), &recovery_claim) || errno != ENOENT ||
	    !lstat((recovering_path + ".consuming").c_str(), &recovery_claim) || errno != ENOENT)
	{
		if (!consume_copyover_image(published_path, validated))
			logit(LOG_STATUS, "copyover: failed publication retained for review");
		logit(LOG_STATUS,
		      "copyover: recovery claim appeared at publication; retaining live process");
		notify_copyover_failure(
			"\r\n*** Copyover cancelled: recovery state needs review; server remains live. ***\r\n");
		return false;
	}

	logit(LOG_STATUS, "copyover: saved %d descs, %d mobs, %d objs, %d doors", num_descs,
	      num_mobs, num_objs, num_rooms);

	// Best-effort diagnostics only; authoritative persistence has separate gates.
	if (!persistence_log_drain(3000))
		fprintf(stderr,
			"PERSISTENCE: copyover log drain timed out; diagnostic records may be lost.\n");

	// exec new binary
	snprintf(exec_buf, sizeof(exec_buf), "%d", RUNNING_PORT);

	copyover_binary_promotion binary;
	if (!binary.prepare())
	{
		logit(LOG_STATUS, "copyover: executable promotion failed: %s", strerror(errno));
		if (!consume_copyover_image(published_path, validated))
			logit(LOG_STATUS, "copyover: failed publication retained for review");
		notify_copyover_failure("\r\n*** Copyover FAILED - server remains live. ***\r\n");
		return false;
	}

	// Close-on-exec commits the disconnect only if exec succeeds. Leave TLS,
	// compression and WebSocket state intact for the live-process failure path.
	for (d = descriptor_list; d; d = d->next)
		if (d->descriptor >= 0 && !copyover_descriptor_is_eligible(d) &&
		    d->connected != CON_SSLNEGO && !d->write_failed &&
		    d->telnet_output_len == d->telnet_output_offset &&
		    d->ws_output_len == d->ws_output_offset &&
		    d->ws_control_output_len == d->ws_control_output_offset)
		{
			// Skip congested transports. A reconnect hint must not mark a
			// live session failed if the exec returns.
			if (d->websocket)
			{
				if (d->ws_handshake_done)
					notify_ws_copyover(d);
			}
			else
				write_to_descriptor(
					d,
					"\r\n*** If disconnected, please reconnect in about 20 seconds. ***\r\n");
			d->write_failed = 0;
		}

	logit(LOG_STATUS, "copyover: executing new binary...");
	// The log thread does not live through the exec.
	flush_log_writer();
	redis_world_writer_release();

	if (mini_mode)
		execl(DMS_RUNTIME_BINARY, "dms", "--minimal", "-C", exec_buf, (char *)NULL);
	else
		execl(DMS_RUNTIME_BINARY, "dms", "-C", exec_buf, (char *)NULL);

	const int error = errno;
	redis_world_writer_reclaim_after_copyover();
	binary.rollback();
	if (!consume_copyover_image(published_path, validated))
		logit(LOG_STATUS, "copyover: failed publication retained for review");
	logit(LOG_STATUS, "copyover: execl failed: %s", strerror(error));
	notify_copyover_failure("\r\n*** Copyover FAILED! Server remains live. ***\r\n", true);
	return false;
}

// find_player_by_name already declared in prototypes.h

// load a player character for copyover recovery
static P_char copyover_load_player(const copyover_desc &entry, int version, P_desc d,
				   std::string *account_name)
{
	P_char player;
	player_load_request request = {};
	player_load_result result = {};
	const uint64_t now = persistence_observability_now_usec();
	request.request_id = player_load_pipeline_next_request_id();
	request.player_name = entry.player_name;
	request.deadline_usec = now + PLAYER_LOAD_TIMEOUT_USEC;
	request.include_items = true;
	request.include_pets = true;
	const bool worker_loaded =
		player_load_pipeline_wait(request, &result, PLAYER_LOAD_TIMEOUT_USEC / 1000);
	if (!worker_loaded || result.request_id != request.request_id ||
	    result.outcome != player_load_outcome::applied ||
	    !player_load_items_read_current(result))
	{
		// Startup writes can overlap the first read. Refresh against an idle
		// writer within the original deadline before attaching artifact custody.
		const uint64_t retry_now = persistence_observability_now_usec();
		const uint64_t remaining = request.deadline_usec > retry_now ?
						   (request.deadline_usec - retry_now) / 1000 :
						   0;
		if (!player_load_items_read_current(result) &&
		    !persistence_writer_wait_idle(remaining))
		{
			logit(LOG_STATUS,
			      "copyover: player artifact read could not reach an idle writer");
			return nullptr;
		}
		player_load_result retry = {};
		if (!player_load_pipeline_execute_sync(request, &retry) ||
		    retry.request_id != request.request_id)
		{
			logit(LOG_STATUS, "copyover: player load failed (request=%llu outcome=%u)",
			      (unsigned long long)request.request_id, (unsigned int)result.outcome);
			return NULL;
		}
		result = std::move(retry);
	}
#ifdef USE_ACCOUNT
	if (version >= 20 &&
	    (!entry.account_name[0] || strcasecmp(entry.account_name, result.account_name.c_str())))
	{
		logit(LOG_STATUS, "copyover: saved account no longer owns %s", entry.player_name);
		return nullptr;
	}
#else
	(void)version;
#endif
	// The player repository supplies the authoritative owner, before materialization
	// can attach items/pets or publish a restored player to the world.
	if (!pwipe_launch_allows_at(result.account_name.c_str(), time(NULL)))
	{
		pwipe_launch_deny(d);
		return NULL;
	}
	player = (P_char)mm_get(dead_mob_pool);
	if (!player)
		return NULL;

	clear_char(player);

	if (!dead_pconly_pool)
		dead_pconly_pool =
			mm_create("PC_ONLY", sizeof(struct pc_only_data),
				  offsetof(struct pc_only_data, switched),
				  mm_find_best_chunk(sizeof(struct pc_only_data), 10, 25));

	player->only.pc = (struct pc_only_data *)mm_get(dead_pconly_pool);
	if (!player->only.pc)
	{
		mm_release(dead_mob_pool, player);
		return NULL;
	}

	player->desc = d;

	if (!player_load_materialize(player, result))
	{
		logit(LOG_STATUS, "copyover: failed to materialize worker result (request=%llu)",
		      (unsigned long long)request.request_id);
		free_char(player);
		return NULL;
	}
	*account_name = result.account_name;
	return player;
}

// Move the public claim into a private directory before checking/removing it.
// A crash or failed restoration leaves a visible barrier for later boot/save.
static bool consume_copyover_image(const std::string &path, const copyover_boot_snapshot &expected)
{
	const std::string directory = path + ".consuming";
	const std::string isolated = directory + "/image";
	if (mkdir(directory.c_str(), 0700))
		return false;
	if (renameat2(AT_FDCWD, path.c_str(), AT_FDCWD, isolated.c_str(), RENAME_NOREPLACE))
	{
		rmdir(directory.c_str());
		return false;
	}
	copyover_boot_snapshot current;
	// Moving across directories may change ctime. Verify the isolated inode and
	// complete pinned bytes; copyover_read_file checks stability during the read.
	if (copyover_read_file(isolated, &current) != copyover_boot_result::ready ||
	    expected.identity.st_dev != current.identity.st_dev ||
	    expected.identity.st_ino != current.identity.st_ino || expected.bytes != current.bytes)
	{
		// Never overwrite another publication while returning the changed claim.
		if (!renameat2(AT_FDCWD, isolated.c_str(), AT_FDCWD, path.c_str(),
			       RENAME_NOREPLACE))
			rmdir(directory.c_str());
		return false;
	}
	return !unlink(isolated.c_str()) && !rmdir(directory.c_str());
}

static int copyover_player_room(const copyover_desc &entry, int version, bool preserve_world,
				P_char ch)
{
	if (version >= 20 && entry.ship_id)
		if (const auto *ship = find_ship_by_database_id(entry.ship_id);
		    ship && SHIP_LOADED(ship) && entry.ship_room_slot >= 0 &&
		    entry.ship_room_slot < ship->room_count && entry.ship_room_slot < MAX_SHIP_ROOM)
		{
			const int cabin = real_room(SHIP_ROOM_NUM(ship, entry.ship_room_slot));
			if (cabin >= 0 && IS_SHIP_ROOM(cabin))
				return cabin;
		}
	int room = version < 20 && preserve_world ? entry.room : real_room(entry.room);
	if (room < 0 || room > top_of_world)
		room = real_room(GET_BIRTHPLACE(ch) ? GET_BIRTHPLACE(ch) : GET_HOME(ch));
	return room >= 0 && room <= top_of_world ? room : 0;
}

static bool copyover_is_listener(int fd)
{
	int accepting = 0;
	socklen_t length = sizeof accepting;
	return fd >= 0 && fd < FD_SETSIZE &&
	       getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &accepting, &length) == 0 &&
	       accepting == 1;
}

int copyover_recover(int *mother_desc, int *mother_desc_ssl, int *ws_desc)
{
	FILE *fp;
	struct copyover_header header;
	struct copyover_desc desc_entry;
	struct copyover_room room_entry;
	P_desc d;
	P_char ch;
	int i, rnum, save_room;
	int success = 0;
	std::vector<telemetry_copyover_entry> telemetry_entries;

	std::vector<std::pair<P_char, copyover_mob_record>> npc_items;
	copyover_npc_roots npc_roots;

	copyover_in_progress = 1;

	if (pinned_copyover_loaded || copyover_prepare_boot() != copyover_boot_result::ready)
	{
		logit(LOG_STATUS,
		      "copyover_recover: no validated pinned image; retained source is not consumed");
		copyover_in_progress = 0;
		return 0;
	}
	fp = fmemopen(pinned_copyover.bytes.data(), pinned_copyover.bytes.size(), "rb");
	if (!fp)
	{
		copyover_in_progress = 0;
		return 0;
	}

	artifact_restore_scope artifacts;
	if (!artifacts)
	{
		fclose(fp);
		copyover_in_progress = 0;
		logit(LOG_STATUS,
		      "copyover_recover: artifact checkpoint unavailable; image retained");
		return 0;
	}

	// read and verify header
	if (fread(&header, sizeof(header), 1, fp) != 1 ||
	    (memcmp(header.magic, COPYOVER_MAGIC, 4) &&
	     memcmp(header.magic, COPYOVER_PLAYERS_MAGIC, 4)) ||
	    !copyover_version_supported(header.version))
	{
		logit(LOG_STATUS, "copyover_recover: invalid header or version mismatch");
		goto copyover_recover_fail;
	}

	logit(LOG_STATUS, "copyover_recover: restoring %d descs, %d mobs, %d doors",
	      header.num_descriptors, header.num_mobs, header.num_rooms);

	// read listener sockets
	if (fread(mother_desc, sizeof(int), 1, fp) != 1 ||
	    fread(mother_desc_ssl, sizeof(int), 1, fp) != 1 ||
	    fread(ws_desc, sizeof(int), 1, fp) != 1)
	{
		logit(LOG_STATUS, "copyover_recover: failed to read listener sockets");
		goto copyover_recover_fail;
	}

	if (!copyover_restores_world() && header.version >= 20 &&
	    fseek(fp, sizeof(redis_copyover_checkpoint), SEEK_CUR))
		goto copyover_recover_fail;
	if (!copyover_is_listener(*mother_desc) || !copyover_is_listener(*mother_desc_ssl) ||
	    (*ws_desc != -1 && !copyover_is_listener(*ws_desc)) ||
	    *mother_desc == *mother_desc_ssl || *ws_desc == *mother_desc ||
	    *ws_desc == *mother_desc_ssl)
		goto copyover_recover_fail;

	// restore descriptors
	for (i = 0; i < header.num_descriptors; i++)
	{
		desc_entry = {};
		if (fread(&desc_entry, copyover_desc_bytes_for_version(header.version), 1, fp) != 1)
		{
			logit(LOG_STATUS, "copyover_recover: failed reading desc %d", i);
			goto copyover_recover_fail;
		}

		d = (P_desc)mm_get(dead_desc_pool);
		if (!d)
		{
			logit(LOG_STATUS,
			      "copyover_recover: descriptor pool exhausted after %d/%d descs; pool=%s used=%lu pages=%lu size=%zu",
			      i, header.num_descriptors,
			      dead_desc_pool ? dead_desc_pool->name : "<null>",
			      dead_desc_pool ? (unsigned long)dead_desc_pool->objs_used : 0UL,
			      dead_desc_pool ? (unsigned long)dead_desc_pool->pages_owned : 0UL,
			      dead_desc_pool ? dead_desc_pool->size : 0UL);
			close(desc_entry.fd);
			goto copyover_recover_fail;
		}
		memset(d, 0, sizeof(struct descriptor_data));

		d->descriptor = desc_entry.fd;

		// check if fd is still valid socket
		int sock_type;
		socklen_t optlen = sizeof(sock_type);
		if (getsockopt(d->descriptor, SOL_SOCKET, SO_TYPE, &sock_type, &optlen) < 0)
		{
			logit(LOG_STATUS,
			      "copyover: fd=%d is NOT a valid socket for %s host=%s! errno=%d",
			      d->descriptor, desc_entry.player_name, desc_entry.host, errno);
			close(d->descriptor);
			mm_release(dead_desc_pool, d);
			continue;
		}
		logit(LOG_STATUS, "copyover: fd=%d is valid socket type=%d", d->descriptor,
		      sock_type);

		nonblock(d->descriptor);
		int opt = 1;
		setsockopt(d->descriptor, SOL_TCP, TCP_NODELAY, &opt, sizeof(opt));

		strlcpy(d->host, desc_entry.host, sizeof(d->host));
		strlcpy(d->host2, desc_entry.host2, sizeof(d->host2));
		d->term_type = desc_entry.term_type;
		d->gmcp_enabled = desc_entry.gmcp_enabled;
		d->msp_group_manual = desc_entry.msp_group_manual;
		d->mxp_state = desc_entry.mxp_enabled ? MXP_ENABLED : MXP_OFF;
		if (!desc_entry.mxp_enabled)
			mxp_negotiate(d); // Old records/default-off peers negotiate before tags.
		d->gmcp_supports = desc_entry.gmcp_supports & GMCP_IMPLEMENTED_SUPPORTS;
		d->gmcp_interests = desc_entry.gmcp_interests & d->gmcp_supports &
				    GMCP_INTEREST_STREAMS;
		d->gmcp_session_generation = desc_entry.gmcp_session_generation;
		d->gmcp_session_body_revision = desc_entry.gmcp_session_body_revision;
		d->gmcp_input_sequence = desc_entry.gmcp_input_sequence;
		d->gmcp_command_receipts = desc_entry.gmcp_command_receipts != 0;
		strlcpy(d->gmcp_session_context, desc_entry.gmcp_session_context,
			sizeof(d->gmcp_session_context));

		d->mtts_flags = desc_entry.mtts_flags;
		strlcpy(d->client_name, desc_entry.ttype_client, sizeof(d->client_name));
		d->ttype_state = TTYPE_COMPLETE; // already negotiated before copyover
		d->wait = 1;
		d->prompt_mode = FALSE;
		d->connected = -1; // temp state until player loads
		used_descs++;
		check_cp437(d);

		// load character
		if (desc_entry.player_name[0])
		{
			std::string account_name;
			ch = copyover_load_player(desc_entry, header.version, d, &account_name);
			if (ch)
			{
				d->character = ch;
				ch->desc = d;
				d->connected = CON_PLAYING;
				gmcp_session_restored(d);
				if (GET_LEVEL(ch) < MINLVLIMMORTAL)
					update_ingame_racewar(GET_RACEWAR(ch));

#ifdef USE_ACCOUNT
				// restore account for preserved telnet connections
				account_read(d, account_name.c_str(),
					     [](P_desc reader, bool, P_acct loaded)
					     { reader->account = loaded; });
#endif

				// make them alive
				SET_POS(ch, POS_STANDING + STAT_NORMAL);

				// add to character_list first
				character_list_add(ch);

				save_room = copyover_player_room(desc_entry, header.version,
								 copyover_restores_world(), ch);
				ch->in_room = NOWHERE;
				// Recovery restores location without running movement hazards or procs.
				char_to_room(ch, save_room, -1);
				player_load_pets_place(ch);
				epic_bonus_hydrate(ch);
				schedule_pc_events(ch);

				// stash fighting info for later restoration
				ch->specials.copyover_fighting_type = desc_entry.fighting_type;
				ch->specials.copyover_fighting_id = desc_entry.fighting_id;
				if (desc_entry.fighting_name[0])
					strlcpy(ch->specials.copyover_fighting_name,
						desc_entry.fighting_name,
						sizeof(ch->specials.copyover_fighting_name));

				logit(LOG_STATUS, "copyover: restored %s fd=%d room=%d fighting=%d",
				      desc_entry.player_name, d->descriptor, save_room,
				      desc_entry.fighting_type);
			}
			else if (d->connected != CON_FLUSH)
			{
				logit(LOG_STATUS, "copyover: failed to load %s",
				      desc_entry.player_name);
				close(desc_entry.fd);
				mm_release(dead_desc_pool, d);
				used_descs--;
				continue;
			}
		}

		// add to descriptor list
		d->next = descriptor_list;
		descriptor_list = d;
	}

	if (header.version >= 15)
	{
		if (!read_telemetry_copyover_state(fp, header.num_descriptors, &telemetry_entries))
		{
			logit(LOG_STATUS,
			      "copyover_recover: invalid telemetry session handoff state");
			goto copyover_recover_fail;
		}
		restore_telemetry_copyover_sessions(&telemetry_entries);
	}
	else
	{
		/* Versions without the trailer have no safe predecessor identity.  The
		 * runtime resumes each restored player as an explicit absent handoff. */
		restore_telemetry_copyover_sessions(nullptr);
	}

	// restore mobs directly from saved data (zones were not reset)
	for (i = 0; i < header.num_mobs; i++)
	{
		copyover_mob_record decoded;
		size_t consumed = 0;
		const long position = ftell(fp);
		if (position < 0 ||
		    !copyover_decode_mob(pinned_copyover.bytes.data() + position,
					 pinned_copyover.bytes.size() -
						 static_cast<size_t>(position),
					 header.version, &decoded, &consumed) ||
		    fseek(fp, static_cast<long>(consumed), SEEK_CUR))
			goto copyover_recover_fail;
		const auto &mob_entry = decoded.mob;
		const auto &aff_entries = decoded.affects;
		const auto &inv_entries = decoded.inventory;
		const size_t num_affs = aff_entries.size(), num_inv = inv_entries.size();
		const auto &generated = decoded.generated;
		if (generated.empty() && generated_npc_vnum(mob_entry.vnum))
			logit(LOG_STATUS,
			      "generated NPC recovery review: legacy state missing vnum=%d id=%d room=%d; lost identity cannot be reconstructed",
			      mob_entry.vnum, mob_entry.idnum, mob_entry.room);

		int mob_rnum = real_mobile(mob_entry.vnum);
		if (mob_rnum < 0)
			goto copyover_recover_fail;

		rnum = real_room(mob_entry.room);
		if (rnum < 0 || rnum > top_of_world)
			goto copyover_recover_fail;

		// spawn mob from vnum
		if (legacy_summon_prototype(mob_entry.vnum))
			logit(LOG_STATUS,
			      "pet recovery review: legacy world candidate vnum=%d room=%d id=%ld; provenance unknown, retained",
			      mob_entry.vnum, mob_entry.room, static_cast<long>(mob_entry.idnum));
		P_char mob = read_mobile(mob_rnum, REAL);
		if (!mob)
		{
			logit(LOG_STATUS, "copyover: read_mobile failed for vnum %d at mob %d",
			      mob_entry.vnum, i);
			goto copyover_recover_fail;
		}
		if (!mob->only.npc)
		{
			logit(LOG_STATUS, "copyover: mob has null only.npc for vnum %d at mob %d",
			      mob_entry.vnum, i);
			goto copyover_recover_fail;
		}

		if (!generated_npc_apply(mob, generated))
		{
			extract_char(mob);
			goto copyover_recover_fail;
		}

		// restore idnum first

		GET_IDNUM(mob) = mob_entry.idnum;

		// place in saved room
		char_to_room(mob, rnum, -1);

		// restore saved state
		GET_HIT(mob) = mob_entry.hit;
		GET_MAX_HIT(mob) = mob_entry.max_hit;
		GET_MANA(mob) = mob_entry.mana;
		GET_MAX_MANA(mob) = mob_entry.max_mana;
		GET_VITALITY(mob) = mob_entry.vitality;
		GET_MAX_VITALITY(mob) = mob_entry.max_vitality;
		// force standing to avoid weird states like falling
		SET_POS(mob, POS_STANDING + STAT_NORMAL);

		// restore gold
		GET_GOLD(mob) = mob_entry.gold;
		GET_BIRTHPLACE(mob) = mob_entry.birthplace;
		if (mob_entry.shopkeeper_shop_id >= 0)
			bind_shopkeeper(mob, mob_entry.shopkeeper_shop_id);
		transport_restore(mob, mob_entry.transport);

		// restore affects
		for (size_t a = 0; a < num_affs; a++)
		{
			struct affected_type af;
			memset(&af, 0, sizeof(af));
			af.type = aff_entries[a].type;
			af.wear_off_message_index = aff_entries[a].wear_off_message_index;
			af.duration = aff_entries[a].duration;
			af.flags = aff_entries[a].flags;
			af.modifier = aff_entries[a].modifier;
			af.location = aff_entries[a].location;
			af.loc2 = aff_entries[a].skill_selector();
			af.level = aff_entries[a].level;
			af.bitvector = aff_entries[a].bitvector;
			af.bitvector2 = aff_entries[a].bitvector2;
			af.bitvector3 = aff_entries[a].bitvector3;
			af.bitvector4 = aff_entries[a].bitvector4;
			af.bitvector5 = aff_entries[a].bitvector5;
			affect_to_char(mob, &af);
		}

		if (header.version < 17)
		{
			// restore equipment
			for (int w = 0; w < MAX_WEAR; w++)
			{
				if (mob_entry.equipment_vnums[w] > 0)
				{
					P_obj obj = read_object_for_creation(
						mob_entry.equipment_vnums[w], VIRTUAL);
					if (!obj && errno == ENOMEM)
						goto copyover_recover_fail;
					if (obj)
					{
						equip_char(mob, obj, w, 0);
					}
				}
			}

			// restore carried items
			for (size_t c = 0; c < num_inv; c++)
			{
				if (inv_entries[c].vnum > 0)
				{
					P_obj obj = read_object_for_creation(inv_entries[c].vnum,
									     VIRTUAL);
					if (!obj && errno == ENOMEM)
						goto copyover_recover_fail;
					if (obj)
					{
						obj_to_char(obj, mob);
					}
				}
			}
		}

		if (!generated.empty() && header.version < 17)
		{
			affect_total(mob, FALSE);
			GET_MAX_HIT(mob) = mob_entry.max_hit;
			GET_HIT(mob) = mob_entry.hit;
			GET_MAX_MANA(mob) = mob_entry.max_mana;
			GET_MANA(mob) = mob_entry.mana;
			GET_MAX_VITALITY(mob) = mob_entry.max_vitality;
			GET_VITALITY(mob) = mob_entry.vitality;
		}

		// stash fighting info for later
		if (mob_entry.fighting_type)
		{
			mob->specials.copyover_fighting_type = mob_entry.fighting_type;
			mob->specials.copyover_fighting_id = mob_entry.fighting_id;
			if (mob_entry.fighting_name[0])
				strlcpy(mob->specials.copyover_fighting_name,
					mob_entry.fighting_name,
					sizeof(mob->specials.copyover_fighting_name));
		}
		if (header.version >= 17)
			npc_items.emplace_back(mob, std::move(decoded));
	}

	for (const auto &[mob, saved] : npc_items)
	{
		const int shop = singleton_shop_id(mob);
		for (const auto uid : saved.equipment_uids)
			if (uid)
				npc_roots.emplace(uid, std::pair<int, P_obj>{ shop, nullptr });
		for (const auto &item : saved.inventory)
			npc_roots.emplace(item.obj_uid, std::pair<int, P_obj>{ shop, nullptr });
	}
	// Version 12 stores bounded trees and their live custody handoff.
	for (i = 0; i < header.num_objects; ++i)
		if (!read_obj_entry(fp, &npc_roots))
		{
			logit(LOG_STATUS,
			      "copyover_recover: failed ground object record %d/%d; aborting copyover",
			      i + 1, header.num_objects);
			goto copyover_recover_fail;
		}

	for (const auto &[mob, saved] : npc_items)
	{
		const auto attach = [&](uint64_t uid, int vnum, int slot)
		{
			const auto found = npc_roots.find(uid);
			P_obj object = found == npc_roots.end() ? nullptr : found->second.second;
			if (object && OBJ_VNUM(object) == vnum &&
			    copyover_shop_stock(object, found->second.first))
				return true; // Singleton reconciliation retains the catalog keeper.
			// The pinned reader already matched this root to the saved NPC room.
			// char_to_room may legitimately relocate the restored NPC.
			if (!object || OBJ_VNUM(object) != vnum || !OBJ_NOWHERE(object))
			{
				logit(LOG_STATUS,
				      "copyover_recover: NPC item source mismatch uid=%llu vnum=%d npc=%d expected_room=%d actual_room=%d",
				      (unsigned long long)uid, vnum, GET_VNUM(mob), mob->in_room,
				      object && OBJ_ROOM(object) ? object->loc.room : -1);
				return false;
			}
			if (slot >= 0)
				equip_char(mob, object, slot, 9);
			else
				obj_to_char_at_end(object, mob);
			const bool positioned =
				slot >= 0 ? (OBJ_WORN(object) && object->loc.wearing == mob &&
					     mob->equipment[slot] == object) :
					    (OBJ_CARRIED(object) && object->loc.carrying == mob);
			if (!positioned)
				logit(LOG_STATUS,
				      "copyover_recover: NPC item placement refused uid=%llu vnum=%d npc=%d slot=%d",
				      (unsigned long long)uid, vnum, GET_VNUM(mob), slot);
			return positioned;
		};
		for (size_t slot = 0; slot < saved.equipment_uids.size(); ++slot)
			if (saved.equipment_uids[slot] &&
			    !attach(saved.equipment_uids[slot], saved.mob.equipment_vnums[slot],
				    slot))
				goto copyover_recover_fail;
		for (const auto &item : saved.inventory)
			if (!attach(item.obj_uid, item.vnum, -1))
				goto copyover_recover_fail;
		if (!saved.generated.empty())
		{
			affect_total(mob, FALSE);
			GET_MAX_HIT(mob) = saved.mob.max_hit;
			GET_HIT(mob) = saved.mob.hit;
			GET_MAX_MANA(mob) = saved.mob.max_mana;
			GET_MANA(mob) = saved.mob.mana;
			GET_MAX_VITALITY(mob) = saved.mob.max_vitality;
			GET_VITALITY(mob) = saved.mob.vitality;
		}
	}

	// restore door states
	for (i = 0; i < header.num_rooms; i++)
	{
		if (fread(&room_entry, sizeof(room_entry), 1, fp) != 1)
			goto copyover_recover_fail;

		rnum = real_room(room_entry.vnum);
		if (rnum >= 0 && rnum <= top_of_world && room_entry.dir >= 0 &&
		    room_entry.dir < NUM_EXITS && world[rnum].dir_option[room_entry.dir])
		{
			world[rnum].dir_option[room_entry.dir]->exit_info = room_entry.state;
		}
	}

	success = 1;

	copyover_in_progress = 0;
	fclose(fp);
	artifacts.commit();
	pinned_copyover_loaded = true;
	return success;

copyover_recover_fail:
	if (mother_desc)
		*mother_desc = -1;
	if (mother_desc_ssl)
		*mother_desc_ssl = -1;
	if (ws_desc)
		*ws_desc = -1;
	copyover_in_progress = 0;
	fclose(fp);
	pinned_copyover_state = copyover_boot_result::failed;
	logit(LOG_STATUS, "copyover_recover: failed; claimed state retained for disposition");
	return 0;
}

void copyover_commit_boot()
{
	if (!pinned_copyover_loaded)
		return;
	if (!consume_copyover_image(pinned_copyover_path, pinned_copyover))
		logit(LOG_STATUS,
		      "copyover_recover: claim could not be consumed; inspect recovery paths");
	for (P_desc d = descriptor_list; d; d = d->next)
		if (d->connected == CON_PLAYING && d->character)
			write_to_descriptor(d, "\r\n*** Copyover complete! ***\r\n");
	logit(LOG_STATUS, "copyover_recover: complete");
}

// link up fighting pointers after zones loaded
void copyover_restore_combat(void)
{
	P_desc d;
	P_char ch, target;

	for (d = descriptor_list; d; d = d->next)
	{
		if (d->connected != CON_PLAYING || !d->character)
			continue;

		ch = d->character;
		if (ch->specials.copyover_fighting_type == 0)
			continue;

		if (ch->specials.copyover_fighting_type == 1)
		{
			// fighting mob - find hostile mob in room (skip our own pets)
			target = world[ch->in_room].people;
			while (target)
			{
				if (IS_NPC(target) && target != ch &&
				    get_linked_char(target, LNK_PET) != ch)
				{
					break;
				}
				target = target->next_in_room;
			}

			if (target && IS_NPC(target) && !IS_FIGHTING(ch))
			{
				set_fighting(ch, target);
				if (!IS_FIGHTING(target))
					set_fighting(target, ch);
				logit(LOG_STATUS, "copyover: restored combat %s vs %s",
				      GET_NAME(ch), GET_NAME(target));

				// also make pets fight the same target
				struct follow_type *f;
				for (f = ch->followers; f; f = f->next)
				{
					if (IS_NPC(f->follower) &&
					    f->follower->in_room == ch->in_room &&
					    !IS_FIGHTING(f->follower))
					{
						set_fighting(f->follower, target);
						logit(LOG_STATUS,
						      "copyover: pet %s joins combat vs %s",
						      GET_NAME(f->follower), GET_NAME(target));
					}
				}
			}
		}
		else if (ch->specials.copyover_fighting_type == 2)
		{
			// fighting player
			target = find_player_by_name(ch->specials.copyover_fighting_name);
			if (target && !IS_FIGHTING(ch))
			{
				set_fighting(ch, target);
				if (!IS_FIGHTING(target))
					set_fighting(target, ch);
				logit(LOG_STATUS, "copyover: restored pvp %s vs %s", GET_NAME(ch),
				      GET_NAME(target));
			}
		}

		ch->specials.copyover_fighting_type = 0;
		ch->specials.copyover_fighting_id = 0;
		ch->specials.copyover_fighting_name[0] = '\0';
	}
}

// buffer-based helpers for redis world state saves

int copyover_write_mob_to_buffer(P_char mob, char *buf, size_t max_len)
{
	struct copyover_mob entry;
	struct copyover_affect aff_entry;
	copyover_carried_item inv_entry;
	struct affected_type *af;
	P_obj obj;
	size_t offset = 0;

	/* Keep this predicate self-contained: world-singletons extracts this
	 * serializer into a persistence-only harness without the file-local
	 * helper above. */
	if (!mob || (IS_NPC(mob) && mob->only.npc && mob->only.npc->training_dummy) ||
	    max_len < sizeof(entry))
		return -1;

	int mob_rnum = GET_RNUM(mob);
	if (mob_rnum < 0)
		return -1;

	updateShortAffects(mob);

	memset(&entry, 0, sizeof(entry));
	entry.vnum = mob_index[mob_rnum].virtual_number;
	entry.idnum = GET_IDNUM(mob);
	entry.room = world[mob->in_room].number;
	entry.hit = GET_HIT(mob);
	entry.max_hit = GET_MAX_HIT(mob);
	entry.mana = GET_MANA(mob);
	entry.max_mana = GET_MAX_MANA(mob);
	entry.vitality = GET_VITALITY(mob);
	entry.max_vitality = GET_MAX_VITALITY(mob);
	entry.position = GET_POS(mob);

	if (mob->specials.fighting)
	{
		P_char target = mob->specials.fighting;
		if (!target)
		{
			// stale pointer, skip
		}
		else if (IS_NPC(target))
		{
			entry.fighting_type = 2;
			entry.fighting_id = GET_IDNUM(target);
		}
		else
		{
			entry.fighting_type = 1;
			if (GET_NAME(target))
				strlcpy(entry.fighting_name, GET_NAME(target),
					sizeof(entry.fighting_name));
		}
	}

	entry.num_affects = 0;
	for (af = mob->affected; af; af = af->next)
	{
		if (sizeof(entry) +
			    (static_cast<size_t>(entry.num_affects) + 1) * sizeof(aff_entry) >
		    max_len)
			return -1;
		entry.num_affects++;
	}

	for (int w = 0; w < MAX_WEAR; w++)
	{
		if (mob->equipment[w])
			entry.equipment_vnums[w] = OBJ_VNUM(mob->equipment[w]);
		else
			entry.equipment_vnums[w] = -1;
	}

	entry.num_carrying = 0;
	for (obj = mob->carrying; obj; obj = obj->next_content)
	{
		if (sizeof(entry) + static_cast<size_t>(entry.num_affects) * sizeof(aff_entry) +
			    (static_cast<size_t>(entry.num_carrying) + 1) * sizeof(inv_entry) >
		    max_len)
			return -1;
		entry.num_carrying++;
	}

	entry.gold = GET_GOLD(mob);
	entry.birthplace = GET_BIRTHPLACE(mob);
	entry.shopkeeper_shop_id = mob->only.npc ? mob->only.npc->shopkeeper_shop_id : -1;
	transport_capture(mob, &entry.transport);

	memcpy(buf + offset, &entry, sizeof(entry));
	offset += sizeof(entry);

	// write affects
	for (af = mob->affected; af; af = af->next)
	{
		if (offset + sizeof(aff_entry) > max_len)
			return -1;

		memset(&aff_entry, 0, sizeof(aff_entry));
		aff_entry.type = af->type;
		aff_entry.wear_off_message_index = af->wear_off_message_index;
		aff_entry.duration = af->duration;
		aff_entry.flags = af->flags;
		aff_entry.modifier = af->modifier;
		aff_entry.location = af->location;
		aff_entry.set_skill_selector(af->loc2);
		aff_entry.level = af->level;
		aff_entry.bitvector = af->bitvector;
		aff_entry.bitvector2 = af->bitvector2;
		aff_entry.bitvector3 = af->bitvector3;
		aff_entry.bitvector4 = af->bitvector4;
		aff_entry.bitvector5 = af->bitvector5;

		memcpy(buf + offset, &aff_entry, sizeof(aff_entry));
		offset += sizeof(aff_entry);
	}

	// write inventory
	for (obj = mob->carrying; obj; obj = obj->next_content)
	{
		if (offset + sizeof(inv_entry) > max_len)
			return -1;

		memset(&inv_entry, 0, sizeof(inv_entry));
		inv_entry.obj_uid = obj->obj_uid;
		inv_entry.vnum = OBJ_VNUM(obj);
		memcpy(buf + offset, &inv_entry, sizeof(inv_entry));
		offset += sizeof(inv_entry);
	}

	std::string generated, extension;
	if (!generated_npc_capture(mob, &generated))
		return -1;
	if (!generated.empty())
	{
		if (!generated_npc_extension_encode(entry.vnum, generated, &extension) ||
		    extension.size() > max_len - offset)
			return -1;
		memcpy(buf + offset, extension.data(), extension.size());
		offset += extension.size();
	}
	return (int)offset;
}

int copyover_write_obj_to_buffer(P_obj obj, char *buf, size_t max_len)
{
	if (!obj || obj->loc_p != LOC_ROOM || obj->loc.room < 0 || obj->loc.room > top_of_world)
		return -1;
	return world_recovery_write_copyover_object_to_buffer(obj, world[obj->loc.room].number, buf,
							      max_len);
}

int copyover_write_door_to_buffer(int room_rnum, int dir, char *buf, size_t max_len)
{
	struct copyover_room entry;

	if (max_len < sizeof(entry))
		return -1;

	memset(&entry, 0, sizeof(entry));
	entry.vnum = world[room_rnum].number;
	entry.dir = dir;
	entry.state = world[room_rnum].dir_option[dir]->exit_info;

	memcpy(buf, &entry, sizeof(entry));
	return sizeof(entry);
}

int copyover_write_zone_age_to_buffer(int zone_rnum, char *buf, size_t max_len)
{
	struct zone_age_entry entry;

	if (max_len < sizeof(entry))
		return -1;

	memset(&entry, 0, sizeof(entry));
	entry.zone_rnum = zone_rnum;
	entry.age = zone_table[zone_rnum].age;
	entry.lifespan = zone_table[zone_rnum].lifespan;
	entry.fullreset_age = zone_table[zone_rnum].fullreset_age;
	entry.fullreset_lifespan = zone_table[zone_rnum].fullreset_lifespan;

	memcpy(buf, &entry, sizeof(entry));
	return sizeof(entry);
}

P_char copyover_restore_mob_from_buffer(const char *buf, size_t len, size_t *bytes_read)
{
	struct copyover_mob mob_entry;
	struct copyover_affect aff_entry;
	copyover_carried_item inv_entry;
	size_t offset = 0;
	int rnum;
	P_char mob;

	if (!bytes_read)
		return NULL;
	*bytes_read = 0;
	if (!buf)
		return NULL;
	if (len < sizeof(mob_entry))
	{
		*bytes_read = 0;
		return NULL;
	}

	memcpy(&mob_entry, buf + offset, sizeof(mob_entry));
	offset += sizeof(mob_entry);

	if (mob_entry.num_affects < 0 || mob_entry.num_carrying < 0 ||
	    static_cast<size_t>(mob_entry.num_affects) > (len - offset) / sizeof(aff_entry))
		return NULL;
	const size_t affects_end =
		offset + static_cast<size_t>(mob_entry.num_affects) * sizeof(aff_entry);
	if (static_cast<size_t>(mob_entry.num_carrying) > (len - affects_end) / sizeof(inv_entry))
		return NULL;
	const size_t base_size =
		affects_end + static_cast<size_t>(mob_entry.num_carrying) * sizeof(inv_entry);
	std::string generated;
	if (len > base_size && !generated_npc_extension_decode(mob_entry.vnum, buf + base_size,
							       len - base_size, &generated))
		return NULL;
	if (generated.empty() && generated_npc_vnum(mob_entry.vnum))
		logit(LOG_STATUS,
		      "generated NPC recovery review: legacy state missing vnum=%d id=%d room=%d; lost identity cannot be reconstructed",
		      mob_entry.vnum, mob_entry.idnum, mob_entry.room);

	int mob_rnum = real_mobile(mob_entry.vnum);
	if (mob_rnum < 0)
	{
		// skip affects and inventory
		offset += mob_entry.num_affects * sizeof(aff_entry);
		offset += mob_entry.num_carrying * sizeof(inv_entry);
		*bytes_read = offset;
		return NULL;
	}

	rnum = real_room(mob_entry.room);
	if (rnum < 0 || rnum > top_of_world)
	{
		offset += mob_entry.num_affects * sizeof(aff_entry);
		offset += mob_entry.num_carrying * sizeof(inv_entry);
		*bytes_read = offset;
		return NULL;
	}

	if (legacy_summon_prototype(mob_entry.vnum))
		logit(LOG_STATUS,
		      "pet recovery review: legacy world candidate vnum=%d room=%d id=%ld; provenance unknown, retained",
		      mob_entry.vnum, mob_entry.room, static_cast<long>(mob_entry.idnum));
	mob = read_mobile(mob_rnum, REAL);
	if (!mob)
	{
		offset += mob_entry.num_affects * sizeof(aff_entry);
		offset += mob_entry.num_carrying * sizeof(inv_entry);
		*bytes_read = offset;
		return NULL;
	}

	if (!generated_npc_apply(mob, generated))
	{
		extract_char(mob);
		return NULL;
	}
	GET_IDNUM(mob) = mob_entry.idnum;
	char_to_room(mob, rnum, -1);
	GET_HIT(mob) = mob_entry.hit;
	GET_MAX_HIT(mob) = mob_entry.max_hit;
	GET_MANA(mob) = mob_entry.mana;
	GET_MAX_MANA(mob) = mob_entry.max_mana;
	GET_VITALITY(mob) = mob_entry.vitality;
	GET_MAX_VITALITY(mob) = mob_entry.max_vitality;
	SET_POS(mob, POS_STANDING + STAT_NORMAL);
	GET_GOLD(mob) = mob_entry.gold;
	GET_BIRTHPLACE(mob) = mob_entry.birthplace;
	if (mob_entry.shopkeeper_shop_id >= 0)
		bind_shopkeeper(mob, mob_entry.shopkeeper_shop_id);
	transport_restore(mob, mob_entry.transport);

	// restore affects
	for (int a = 0; a < mob_entry.num_affects; a++)
	{
		if (offset + sizeof(aff_entry) > len)
			break;

		memcpy(&aff_entry, buf + offset, sizeof(aff_entry));
		offset += sizeof(aff_entry);

		struct affected_type af;
		memset(&af, 0, sizeof(af));
		af.type = aff_entry.type;
		af.wear_off_message_index = aff_entry.wear_off_message_index;
		af.duration = aff_entry.duration;
		af.flags = aff_entry.flags;
		af.modifier = aff_entry.modifier;
		af.location = aff_entry.location;
		af.loc2 = aff_entry.skill_selector();
		af.level = aff_entry.level;
		af.bitvector = aff_entry.bitvector;
		af.bitvector2 = aff_entry.bitvector2;
		af.bitvector3 = aff_entry.bitvector3;
		af.bitvector4 = aff_entry.bitvector4;
		af.bitvector5 = aff_entry.bitvector5;
		affect_to_char(mob, &af);
	}

	// restore equipment
	for (int w = 0; w < MAX_WEAR; w++)
	{
		if (mob_entry.equipment_vnums[w] > 0)
		{
			// debug: log redis equipment restore for artifact 58424
			if (mob_entry.equipment_vnums[w] == 58424)
			{
				logit(LOG_DEBUG,
				      "[copyover.c] REDIS restoring artifact 58424 on mob '%s' vnum=%d room=%d slot=%d",
				      GET_NAME(mob), mob_entry.vnum, mob_entry.room, w);
			}
			P_obj obj = read_object_for_creation(mob_entry.equipment_vnums[w], VIRTUAL);
			if (!obj && errno == ENOMEM)
			{
				world_recovery_discard_mob(mob);
				return nullptr;
			}
			if (obj)
				equip_char(mob, obj, w, 0);
		}
	}

	// restore inventory
	for (int c = 0; c < mob_entry.num_carrying; c++)
	{
		if (offset + sizeof(inv_entry) > len)
			break;

		memcpy(&inv_entry, buf + offset, sizeof(inv_entry));
		offset += sizeof(inv_entry);

		if (inv_entry.vnum > 0)
		{
			P_obj obj = read_object_for_creation(inv_entry.vnum, VIRTUAL);
			if (!obj && errno == ENOMEM)
			{
				world_recovery_discard_mob(mob);
				return nullptr;
			}
			if (obj)
				obj_to_char(obj, mob);
		}
	}

	// stash fighting info for later restoration
	if (mob_entry.fighting_type)
	{
		mob->specials.copyover_fighting_type = mob_entry.fighting_type;
		mob->specials.copyover_fighting_id = mob_entry.fighting_id;
		if (mob_entry.fighting_name[0])
			strlcpy(mob->specials.copyover_fighting_name, mob_entry.fighting_name,
				sizeof(mob->specials.copyover_fighting_name));
	}

	// Applying affects and equipment recalculates derived maxima. Restore the
	// captured resource deficit only after the generated base has been applied.
	if (!generated.empty())
	{
		affect_total(mob, FALSE);
		GET_MAX_HIT(mob) = mob_entry.max_hit;
		GET_HIT(mob) = mob_entry.hit;
		GET_MAX_MANA(mob) = mob_entry.max_mana;
		GET_MANA(mob) = mob_entry.mana;
		GET_MAX_VITALITY(mob) = mob_entry.max_vitality;
		GET_VITALITY(mob) = mob_entry.vitality;
	}
	*bytes_read = len;
	return mob;
}

P_obj copyover_restore_obj_from_buffer(const char *buf, size_t len, size_t *bytes_read,
				       bool detached)
{
	if (!bytes_read)
		return nullptr;
	*bytes_read = 0;
	const auto *source = copyover_boot_evidence();
	P_obj object = world_recovery_restore_copyover_object_from_buffer(
		buf, len, source ? static_cast<uint64_t>(source->identity.st_ino) : 0, detached);
	if (object)
		*bytes_read = len;
	return object;
}
