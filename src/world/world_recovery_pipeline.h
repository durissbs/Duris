/****************************************************************************
 *
 *  File: world_recovery_pipeline.h                             Part of Duris
 *  Usage: world recovery pipeline types and interface
 *
 *  Copyright 1990, 1991 - see LICENSE for complete information
 *
 *  Additions since 2025 by the Duris maintainers and since 2026 by
 *    LuminariMUD maintainers are public domain (Unlicense, see LICENSE)
 *
 *  Created by: Duris, LuminariMUD, Zusuk                  Date: 2026-09-23
 *
 ****************************************************************************/

#ifndef WORLD_RECOVERY_PIPELINE_H
#define WORLD_RECOVERY_PIPELINE_H

#include "core/structs.h"
#include "redis/redis_command_observability.h"

#include <stddef.h>
#include <stdint.h>
#include <vector>
#include "item/item_ownership_runtime.h"

// Discard a partially restored NPC without normal teardown dropping its items.
void world_recovery_discard_mob(P_char mob);

constexpr uint32_t WORLD_RECOVERY_SCHEMA_VERSION = 13;
constexpr uint32_t WORLD_RECOVERY_ITEM_AUTHORITY_REQUIRED = 1U << 0;
// What one generation may take of the game's memory, and twice that of Redis's while the
// next one is published. An NPC is about 400 bytes and an item 3.3 KiB.
constexpr size_t WORLD_RECOVERY_MAX_BYTES = 256 * 1024 * 1024;
constexpr size_t WORLD_RECOVERY_MAX_RECORD_BYTES = 2 * 1024 * 1024;
constexpr size_t WORLD_RECOVERY_MAX_ITEM_TREE = 512;
constexpr size_t WORLD_RECOVERY_MAX_FLOOR_BYTES = 16 * 1024 * 1024;
constexpr size_t WORLD_RECOVERY_MAX_FLOOR_RECORDS = 32768;
constexpr uint64_t WORLD_RECOVERY_CAPTURE_TIME_BUDGET_USEC = 2000;
constexpr uint64_t WORLD_RECOVERY_CAPTURE_MAX_AGE_MSEC = 300000;
constexpr size_t WORLD_RECOVERY_QUEUE_CAPACITY = 2;
constexpr unsigned int WORLD_RECOVERY_MAX_RETRIES = 3;
constexpr unsigned int WORLD_RECOVERY_ALERT_FAILURES = 3;

struct world_recovery_header
{
	char magic[4];
	uint32_t schema_version;
	uint32_t header_size;
	uint64_t sequence;
	int64_t timestamp;
	uint64_t payload_size;
	uint32_t checksum;
	uint32_t mob_count;
	uint32_t object_count;
	uint32_t door_count;
	uint32_t zone_count;
	uint8_t complete;
	uint8_t reserved[7];
};

struct world_recovery_completion
{
	uint64_t sequence;
	bool published;
	unsigned int attempts;
	bool expired;
	int64_t timestamp;
};

struct world_recovery_item_snapshot
{
	uint64_t item_uid;
	uint64_t root_item_uid;
	uint64_t parent_item_uid;
	int32_t vnum;
	int32_t type;
	uint32_t flags;
	int32_t values[8];
	int64_t timers[6];
	// SQL accepts 512-byte item names and short descriptions. Keep room for the
	// terminator so copyover never turns a valid persisted value into a prefix.
	char name[513];
	char short_description[513];
	char description[1025];
	char action_description[1025];
	uint32_t wear_flags;
	uint32_t extra_flags;
	uint32_t anti_flags;
	uint32_t anti2_flags;
	uint32_t extra2_flags;
	int32_t weight;
	int32_t material;
	int32_t cost;
	int32_t trap_eff;
	int32_t trap_dam;
	int32_t trap_charge;
	int32_t trap_level;
	int32_t condition;
	int32_t craftsmanship;
	int32_t z_cord;
	uint64_t bitvector;
	uint64_t bitvector2;
	uint64_t bitvector3;
	uint64_t bitvector4;
	uint64_t bitvector5;
	int32_t affect_locations[MAX_OBJ_AFFECT];
	int32_t affect_modifiers[MAX_OBJ_AFFECT];
};

struct world_recovery_object_record
{
	int32_t room_vnum;
	uint32_t item_count;
};

static_assert(sizeof(world_recovery_object_record) +
		      WORLD_RECOVERY_MAX_ITEM_TREE * sizeof(world_recovery_item_snapshot) <=
	      WORLD_RECOVERY_MAX_RECORD_BYTES);

struct world_recovery_authority_item
{
	uint64_t item_uid;
	uint64_t root_item_uid;
	uint64_t parent_item_uid;
	int32_t room_vnum;
	int32_t vnum;
};

struct world_recovery_copyover_tree
{
	world_recovery_object_record record = {};
	std::vector<world_recovery_item_snapshot> items;
	std::vector<item_ownership_runtime_entry> custody;
};
// Pure native handoff inspection: no templates, materialization or custody writes.
// Failure preserves output.
bool world_recovery_read_copyover_object_record(const char *data, size_t size,
						world_recovery_copyover_tree *tree);

struct world_recovery_health
{
	uint64_t requested;
	uint64_t coalesced;
	uint64_t capture_failures;
	uint64_t capture_expirations;
	uint64_t captured_records;
	uint64_t captured_bytes;
	uint64_t submitted;
	uint64_t published;
	uint64_t publish_failures;
	uint64_t stale_completions;
	uint64_t last_submitted_sequence;
	uint64_t last_acknowledged_sequence;
	int64_t last_acknowledged_timestamp;
	// The age boot would judge the last published generation by; -1 when this boot has
	// published none.
	int64_t last_acknowledged_age_sec;
	uint64_t last_published_bytes;
	uint64_t high_water_bytes;
	uint64_t capture_age_msec;
	uint64_t last_capture_duration_msec;
	uint64_t worker_runtime_msec;
	redis_worker_operation_health publish_operations;
	uint64_t queued_generations;
	bool initialized;
	bool capture_active;
	bool worker_running;
	bool worker_busy;
};

typedef bool (*world_recovery_publish_fn)(const unsigned char *data, size_t size,
					  const world_recovery_header *header,
					  redis_shared_command_outcome *outcome, void *context);

bool world_recovery_pipeline_init(world_recovery_publish_fn publish, void *context);
bool world_recovery_pipeline_set_sequence_floor(uint64_t durable_sequence);
// Ship panels and hulls, cargo crates and player corpses have their own persistence;
// world recovery neither captures nor journals them.
bool world_recovery_restored_elsewhere(P_obj obj);
// The newest generation whose capture began before now; 0 when none is known.
// A floor record stamped with it is at least as new as that generation.
uint64_t world_recovery_pipeline_floor_sequence(void);
void world_recovery_pipeline_shutdown(void);
void world_recovery_pipeline_cancel(void);
bool world_recovery_pipeline_request(void);
void world_recovery_pipeline_pulse(void);
bool world_recovery_pipeline_take_completion(world_recovery_completion *completion);
bool world_recovery_pipeline_drain(uint64_t timeout_msec);
bool world_recovery_pipeline_busy(void);
world_recovery_health world_recovery_pipeline_health_copy(void);
bool world_recovery_capture_age_expired(uint64_t age_msec);

bool world_recovery_validate(const unsigned char *data, size_t size, int max_age_seconds,
			     uint64_t minimum_sequence, world_recovery_header *header_out);
bool world_recovery_restore(const unsigned char *data, size_t size, int max_age_seconds,
			    uint64_t minimum_sequence, world_recovery_header *header_out);
// Read-only semantic validation against loaded rooms, exits, zones and prototypes.
// Uses the same plan builder as restoration, without custody mutation/materialization.
// floor_record_sequences holds each record's stamp (see world_recovery_pipeline_floor_sequence);
// 0, or a null array, means the record predates stamping and its age is unknown.
bool world_recovery_validate_with_floor(const unsigned char *data, size_t size, int max_age_seconds,
					uint64_t minimum_sequence,
					const unsigned char *const *floor_records,
					const size_t *floor_record_sizes, size_t floor_record_count,
					const uint64_t *floor_record_sequences = nullptr);
bool world_recovery_restore_with_floor(const unsigned char *data, size_t size, int max_age_seconds,
				       uint64_t minimum_sequence,
				       const unsigned char *const *floor_records,
				       const size_t *floor_record_sizes, size_t floor_record_count,
				       world_recovery_header *header_out,
				       const uint64_t *floor_record_sequences = nullptr);
int world_recovery_write_object_to_buffer(P_obj obj, int room_vnum, char *buf, size_t max_len);

int world_recovery_write_copyover_object_to_buffer(P_obj obj, int room_vnum, char *buf,
						   size_t max_len);
P_obj world_recovery_restore_copyover_object_from_buffer(const char *buf, size_t len,
							 uint64_t source_context,
							 bool detached = false);

void world_recovery_capture_forget_character(P_char ch);
void world_recovery_capture_forget_object(P_obj obj);
void world_recovery_pipeline_reset_for_tests(void);

#endif
