/****************************************************************************
 *
 *  File: redis_world_runtime.c                                 Part of Duris
 *  Usage: Redis world state runtime: leases, secrets, capture, reconnect
 *
 *  Copyright 1990, 1991 - see LICENSE for complete information
 *
 *  Additions since 2025 by the Duris maintainers and since 2026 by
 *    LuminariMUD maintainers are public domain (Unlicense, see LICENSE)
 *
 *  Created by: Duris, LuminariMUD, Zusuk                  Date: 2026-09-23
 *
 ****************************************************************************/

#include "redis/redis_world_runtime.h"

#include "core/prototypes.h"
#include "redis/redis_command_observability.h"
#include "redis/redis_connection.h"
#include "redis/redis_floor_runtime.h"
#include "redis/redis_floor_store.h"
#include "redis/redis_key_registry.h"
#include "redis/redis_namespace.h"
#include "redis/redis_world_store.h"
#include "world/world_recovery_codec.h"
#include "world/world_recovery_pipeline.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <future>
#include <new>
#include <string>
#include <strings.h>
#include <thread>
#include <vector>

#ifndef __NO_REDIS__
#include <hiredis/hiredis.h>
#include <openssl/rand.h>
#endif

namespace
{
constexpr int WORLD_STATE_INTERVAL_DEFAULT = 600;
// The maximum age follows the interval by this much: five minutes for a capture's budget and
// five for the restart.
constexpr int WORLD_STATE_INTERVAL_MARGIN = 600;
// An attempt that could not start is made again this soon, as the first one after a boot is.
constexpr int WORLD_STATE_RETRY_SECONDS = 30;
constexpr uint64_t WORLD_DRAIN_TIMEOUT_MSEC = 30000;
constexpr uint64_t FLOOR_DRAIN_TIMEOUT_MSEC = 1000;

redisContext *world_context = NULL;
const redis_connection_settings *world_connection = NULL;
bool world_enabled = false;
#ifndef __NO_REDIS__
bool world_recovery_requested()
{
	const char *redis = getenv("REDIS");
	const char *world = getenv("REDIS_WORLD_STATE");
	return redis && strcasecmp(redis, "TRUE") == 0 && world && strcasecmp(world, "TRUE") == 0;
}
#endif
bool world_boot_prepared = false;
bool world_boot_restored = false;
redis_world_boot_result world_boot_result = redis_world_boot_result::failed;
redis_world_boot_snapshot world_boot_snapshot;
bool recovery_boot = false;
bool clean_restart_boot = false;
int world_state_interval = WORLD_STATE_INTERVAL_DEFAULT;
int world_state_max_age = WORLD_STATE_INTERVAL_DEFAULT + WORLD_STATE_INTERVAL_MARGIN;
bool world_recovery_quiesced = false;
bool world_copyover_discard_pending = false;
std::string world_writer_token;
std::string world_authentication_secret;
std::string world_previous_authentication_secret;
std::string world_key_namespace;
uint64_t world_writer_lease_msec = 0;
uint64_t world_writer_epoch = 0;
uint64_t world_runtime_epoch = 0;
bool world_floor_barrier_waiting = false;
bool world_floor_handoff_active = false;
uint64_t clean_shutdown_sequence = 0;
uint64_t world_sequence_floor = 0;

#ifndef __NO_REDIS__
constexpr std::array<unsigned int, 7> WORLD_WRITER_RETRY_SECONDS = { 1, 2, 4, 8, 16, 30, 60 };
// The lease is short, so that a crashed writer's runs out within a minute of the crash, and
// the game loop renews it.
constexpr uint64_t WORLD_WRITER_LEASE_MSEC = 60000;
constexpr auto WORLD_WRITER_RENEW_INTERVAL = std::chrono::seconds(20);
constexpr int WORLD_BOOT_READ_ATTEMPTS = 5;
constexpr auto WORLD_DEGRADED_LOG_INTERVAL = std::chrono::seconds(60);
bool world_writer_retryable = false;
std::future<bool> world_writer_retry_future;
std::string world_writer_retry_token;
uint64_t world_writer_retry_epoch = 0;
unsigned int world_writer_retry_failures = 0;
std::chrono::steady_clock::time_point world_writer_retry_after;
std::future<bool> world_writer_renew_future;
std::chrono::steady_clock::time_point world_writer_renew_after;
std::chrono::steady_clock::time_point world_degraded_log_after;
const char *world_degraded_reason = "none";
unsigned int world_capture_failures = 0;
// Written only by the publisher. The game thread reads after draining the
// pipeline, whose mutex publishes the completion after the callback returns.
unsigned char world_published_manifest_tag[32] = {};

auto redis_world_recovery_ensure_initialized() -> bool;

// An attempt that left no generation. A published one ends the run; the third in a row
// raises the run's one alert.
void redis_world_capture_failed(const char *reason)
{
	if (++world_capture_failures != WORLD_RECOVERY_ALERT_FAILURES)
		return;
	const world_recovery_health health = world_recovery_pipeline_health_copy();
	persistence_alert(AVATAR, "world_recovery", "none", "none", "none", reason,
			  "failures=%u last_ack_sequence=%llu last_ack_age_secs=%lld",
			  world_capture_failures,
			  (unsigned long long)health.last_acknowledged_sequence,
			  (long long)health.last_acknowledged_age_sec);
}

void redis_clear_world_authentication_secrets()
{
	std::fill(world_authentication_secret.begin(), world_authentication_secret.end(), '\0');
	std::fill(world_previous_authentication_secret.begin(),
		  world_previous_authentication_secret.end(), '\0');
	world_authentication_secret.clear();
	world_previous_authentication_secret.clear();
}

bool redis_configure_world_authentication()
{
	const char *current = getenv("REDIS_WORLD_STATE_SECRET");
	const char *previous = getenv("REDIS_WORLD_STATE_SECRET_PREVIOUS");
	const size_t current_size = current ? strlen(current) : 0;
	const size_t previous_size = previous ? strlen(previous) : 0;
	if (current_size < 32 || current_size > 256 ||
	    (previous_size && (previous_size < 32 || previous_size > 256)))
		return false;
	try
	{
		world_authentication_secret.assign(current, current_size);
		if (previous_size)
			world_previous_authentication_secret.assign(previous, previous_size);
	}
	catch (const std::bad_alloc &)
	{
		redis_clear_world_authentication_secrets();
		return false;
	}
	return true;
}

bool redis_epoch_key(char *buffer, size_t size, uint64_t epoch, const char *suffix)
{
	return redis_namespace_season_key(world_key_namespace.c_str(), epoch, suffix, buffer, size);
}

redis_world_store_config redis_world_store_config_copy()
{
	redis_world_store_config config = {};
	config.connection = world_connection;
	config.key_namespace = world_key_namespace.c_str();
	config.authentication_secret = world_authentication_secret.c_str();
	config.previous_authentication_secret =
		world_previous_authentication_secret.empty() ?
			NULL :
			world_previous_authentication_secret.c_str();
	config.season_epoch = world_writer_epoch ? world_writer_epoch : world_runtime_epoch;
	config.generation_ttl_seconds = std::max<uint64_t>(3600, world_state_max_age * 4);
	return config;
}

void redis_log_command_failure(const char *outcome)
{
	static time_t last_log = 0;
	const time_t now = time(NULL);
	if (now == last_log)
		return;
	last_log = now;
	logit(LOG_DEBUG, "redis redis_command failed: outcome=%s", outcome);
}

redisReply *redis_command_finish(redis_shared_command_scope scope, redis_shared_command_kind kind,
				 uint64_t started_usec, redisReply *reply)
{
	const uint64_t finished_usec = redis_observability_now_usec();
	const uint64_t duration_usec =
		finished_usec >= started_usec ? finished_usec - started_usec : 0;
	redis_shared_command_outcome outcome = REDIS_SHARED_OUTCOME_SUCCESS;
	const char *label = NULL;
	if (!world_context || world_context->err)
	{
		outcome = redis_command_outcome(world_context, false);
		label = outcome == REDIS_SHARED_OUTCOME_UNAVAILABLE ? "unavailable" :
			outcome == REDIS_SHARED_OUTCOME_TIMEOUT	    ? "timeout" :
								      "transport";
	}
	else if (!reply)
	{
		outcome = REDIS_SHARED_OUTCOME_NO_REPLY;
		label = "no_reply";
	}
	else if (reply->type == REDIS_REPLY_ERROR)
	{
		outcome = REDIS_SHARED_OUTCOME_ERROR_REPLY;
		label = "error_reply";
	}
	redis_shared_command_observability_record(scope, kind, outcome, duration_usec);
	if (outcome == REDIS_SHARED_OUTCOME_SUCCESS)
		return reply;
	redis_log_command_failure(label);
	if (reply)
		freeReplyObject(reply);
	return NULL;
}

redisReply *redis_command(redis_shared_command_scope scope, redis_shared_command_kind kind,
			  const char *format, ...)
{
	const uint64_t started_usec = redis_observability_now_usec();
	redisReply *reply = NULL;
	if (world_context && !world_context->err)
	{
		va_list arguments;
		va_start(arguments, format);
		reply = static_cast<redisReply *>(redisvCommand(world_context, format, arguments));
		va_end(arguments);
	}
	return redis_command_finish(scope, kind, started_usec, reply);
}

redisReply *redis_command_argv(redis_shared_command_scope scope, redis_shared_command_kind kind,
			       int argc, const char **arguments, const size_t *lengths)
{
	const uint64_t started_usec = redis_observability_now_usec();
	redisReply *reply = NULL;
	if (world_context && !world_context->err)
		reply = static_cast<redisReply *>(
			redisCommandArgv(world_context, argc, arguments, lengths));
	return redis_command_finish(scope, kind, started_usec, reply);
}

bool redis_reconnect()
{
	if (world_context)
	{
		redisFree(world_context);
		world_context = NULL;
	}
	world_context = redis_connection_open(world_connection);
	if (!world_context || world_context->err)
	{
		if (world_context)
		{
			redisFree(world_context);
			world_context = NULL;
		}
		redis_shared_connection_observability_record(true, false);
		return false;
	}
	redis_shared_connection_observability_record(true, true);
	logit(LOG_SYS, "redis reconnected");
	return true;
}

// Retry a whole capture on fresh connections after transport failure. Invalid
// evidence fails immediately; a missed reply is not evidence of absence.
template <typename Read> bool redis_world_boot_read(Read read)
{
	for (int attempt = 0; attempt < WORLD_BOOT_READ_ATTEMPTS; ++attempt)
	{
		if (attempt)
			std::this_thread::sleep_for(std::chrono::milliseconds(250));
		if ((!world_context || world_context->err) && !redis_reconnect())
			continue;
		if (read())
			return true;
		if (world_context && !world_context->err)
			return false;
	}
	return false;
}

// Redis strings have an explicit length: a numeric prefix or an embedded NUL is
// not a complete identity. Failure leaves no previous value for a caller to use.
bool redis_positive_u64(const redisReply *reply, uint64_t *value)
{
	*value = 0;
	if (!reply || reply->type != REDIS_REPLY_STRING || !reply->str || !reply->len)
		return false;
	uint64_t parsed = 0;
	const char *end = reply->str + reply->len;
	const auto result = std::from_chars(reply->str, end, parsed);
	if (result.ec != std::errc{} || result.ptr != end || !parsed)
		return false;
	*value = parsed;
	return true;
}

// A floor index score: the record's capture-sequence stamp, 0 for records written
// before stamping. Only whole non-negative integers are valid.
bool floor_index_sequence(const redisReply *reply, uint64_t *value)
{
	*value = 0;
	if (!reply || reply->type != REDIS_REPLY_STRING || !reply->str || !reply->len)
		return false;
	const char *end = reply->str + reply->len;
	const auto result = std::from_chars(reply->str, end, *value);
	return result.ec == std::errc{} && result.ptr == end;
}

// The current generation's sequence. Only a genuine missing key succeeds with 0;
// malformed or unavailable evidence fails, rather than establishing absence.
bool redis_world_boot_sequence(uint64_t *sequence)
{
	*sequence = 0;
	char current_key[128];
	if (!redis_epoch_key(current_key, sizeof current_key, world_runtime_epoch,
			     REDIS_WORLD_CURRENT_SUFFIX))
		return false;
	redisReply *reply = redis_command(REDIS_SHARED_SCOPE_WORLD, REDIS_SHARED_COMMAND_READ,
					  "GET %s", current_key);
	if (!reply)
		return false;
	const bool valid = reply->type == REDIS_REPLY_NIL || redis_positive_u64(reply, sequence);
	freeReplyObject(reply);
	return valid;
}

bool redis_world_writer_token_create(std::string *token)
{
	unsigned char random[16] = {};
	if (RAND_bytes(random, sizeof random) != 1)
		return false;
	static const char hex[] = "0123456789abcdef";
	token->resize(sizeof random * 2);
	for (size_t index = 0; index < sizeof random; ++index)
	{
		(*token)[index * 2] = hex[random[index] >> 4];
		(*token)[index * 2 + 1] = hex[random[index] & 0x0f];
	}
	return true;
}

bool redis_world_writer_fence_claim()
{
	if (!world_writer_token.empty())
	{
		const redis_world_store_config config = redis_world_store_config_copy();
		return redis_world_store_renew_fence(&config, world_writer_token.c_str(),
						     world_writer_lease_msec);
	}
	world_writer_epoch = world_runtime_epoch;
	if (!world_writer_epoch || !redis_world_writer_token_create(&world_writer_token))
	{
		world_writer_epoch = 0;
		return false;
	}
	world_writer_lease_msec = WORLD_WRITER_LEASE_MSEC;
	const redis_world_store_config config = redis_world_store_config_copy();
	if (redis_world_store_claim_fence(&config, world_writer_token.c_str(),
					  world_writer_lease_msec))
		return true;
	world_writer_token.clear();
	world_writer_lease_msec = 0;
	world_writer_epoch = 0;
	return false;
}

void redis_world_writer_retry_schedule(const char *reason)
{
	world_writer_retryable = true;
	world_degraded_reason = reason;
	const size_t index = std::min<size_t>(world_writer_retry_failures,
					      WORLD_WRITER_RETRY_SECONDS.size() - 1);
	const unsigned int delay = WORLD_WRITER_RETRY_SECONDS[index];
	if (world_writer_retry_failures < WORLD_WRITER_RETRY_SECONDS.size())
		++world_writer_retry_failures;
	world_writer_retry_after = std::chrono::steady_clock::now() + std::chrono::seconds(delay);
	logit(LOG_SYS, "redis: world writer unavailable reason=%s retry_in=%us attempt=%u", reason,
	      delay, world_writer_retry_failures);
}

void redis_world_writer_retry_cancel()
{
	world_writer_retryable = false;
	if (world_writer_renew_future.valid())
		world_writer_renew_future.get();
	if (world_writer_retry_future.valid())
	{
		const bool claimed = world_writer_retry_future.get();
		if (claimed && !world_writer_retry_token.empty())
		{
			const redis_world_store_config config = redis_world_store_config_copy();
			redis_world_store_release_fence(&config, world_writer_retry_token.c_str());
			if (world_writer_token == world_writer_retry_token)
			{
				world_writer_token.clear();
				world_writer_lease_msec = 0;
				world_writer_epoch = 0;
			}
		}
	}
	world_writer_retry_token.clear();
	world_writer_retry_epoch = 0;
}

void redis_world_writer_retry_pulse()
{
	if (!world_enabled || !world_writer_retryable || world_recovery_quiesced)
		return;
	if (world_writer_retry_future.valid())
	{
		if (world_writer_retry_future.wait_for(std::chrono::seconds(0)) !=
		    std::future_status::ready)
			return;
		const bool claimed = world_writer_retry_future.get();
		if (!claimed)
		{
			if (world_writer_token == world_writer_retry_token)
			{
				world_writer_token.clear();
				world_writer_lease_msec = 0;
				world_writer_epoch = 0;
			}
			world_writer_retry_token.clear();
			world_writer_retry_epoch = 0;
			redis_world_writer_retry_schedule("lease_contention_or_redis_unavailable");
			return;
		}
		world_writer_token = std::move(world_writer_retry_token);
		world_writer_epoch = world_writer_retry_epoch;
		world_writer_lease_msec = WORLD_WRITER_LEASE_MSEC;
		world_writer_retry_epoch = 0;
		if ((!world_context || world_context->err) && !redis_reconnect())
		{
			redis_world_writer_retry_schedule("world_context_unavailable");
			return;
		}
		world_writer_retryable = false;
		if (!redis_world_recovery_ensure_initialized())
		{
			redis_world_writer_retry_schedule("pipeline_initialization_failed");
			return;
		}
		world_writer_retry_failures = 0;
		world_degraded_reason = "none";
		redis_floor_runtime_set_quiesced(false);
		logit(LOG_SYS,
		      "redis: world writer lease recovered epoch=%llu; floor and world publication resumed",
		      (unsigned long long)world_writer_epoch);
		return;
	}
	if (std::chrono::steady_clock::now() < world_writer_retry_after)
		return;
	const bool renewing = !world_writer_token.empty();
	if (renewing)
		world_writer_retry_token = world_writer_token;
	else if (!redis_world_writer_token_create(&world_writer_retry_token))
	{
		redis_world_writer_retry_schedule("token_generation_failed");
		return;
	}
	world_writer_retry_epoch = world_runtime_epoch;
	const redis_world_store_config config = redis_world_store_config_copy();
	const std::string token = world_writer_retry_token;
	try
	{
		world_writer_retry_future =
			std::async(std::launch::async,
				   [config, token, renewing]()
				   {
					   return renewing ? redis_world_store_renew_fence(
								     &config, token.c_str(),
								     WORLD_WRITER_LEASE_MSEC) :
							     redis_world_store_claim_fence(
								     &config, token.c_str(),
								     WORLD_WRITER_LEASE_MSEC);
				   });
	}
	catch (const std::exception &)
	{
		world_writer_retry_token.clear();
		world_writer_retry_epoch = 0;
		redis_world_writer_retry_schedule("retry_dispatch_failed");
	}
}

// A renewal that fails is made again at the next one: it takes the lease once it is free, and
// a publish says so while another writer holds it.
void redis_world_writer_renew_pulse()
{
	if (!world_enabled || world_writer_retryable || world_recovery_quiesced ||
	    world_writer_token.empty())
		return;
	if (world_writer_renew_future.valid())
	{
		if (world_writer_renew_future.wait_for(std::chrono::seconds(0)) !=
		    std::future_status::ready)
			return;
		world_writer_renew_future.get();
	}
	const auto now = std::chrono::steady_clock::now();
	if (now < world_writer_renew_after)
		return;
	world_writer_renew_after = now + WORLD_WRITER_RENEW_INTERVAL;
	const redis_world_store_config config = redis_world_store_config_copy();
	const std::string token = world_writer_token;
	try
	{
		world_writer_renew_future =
			std::async(std::launch::async,
				   [config, token]() {
					   return redis_world_store_renew_fence(
						   &config, token.c_str(), WORLD_WRITER_LEASE_MSEC);
				   });
	}
	catch (const std::exception &)
	{
		// As a renewal that failed.
	}
}

bool redis_publish_world_generation(const unsigned char *data, size_t size,
				    const world_recovery_header *header,
				    redis_shared_command_outcome *outcome, void * /*context*/)
{
	if (!data || !size || !header || world_writer_token.empty() || !world_writer_lease_msec)
		return false;
	const redis_world_store_config config = redis_world_store_config_copy();
	return redis_world_store_publish_observed(&config, world_writer_token.c_str(),
						  world_writer_lease_msec, data, size,
						  header->sequence, header->timestamp,
						  header->checksum, outcome,
						  world_published_manifest_tag);
}

bool redis_world_recovery_ensure_initialized()
{
	if (world_recovery_quiesced || world_copyover_discard_pending || world_writer_retryable)
		return false;
	if (world_recovery_pipeline_health_copy().initialized)
		return true;
	if (world_writer_token.empty() || !world_writer_lease_msec)
		return false;
	const redis_world_store_config config = redis_world_store_config_copy();
	if (!world_recovery_pipeline_init(redis_publish_world_generation, NULL))
	{
		redis_world_store_release_fence(&config, world_writer_token.c_str());
		world_writer_token.clear();
		world_writer_lease_msec = 0;
		world_writer_epoch = 0;
		return false;
	}
	if (world_context)
	{
		char current_key[128];
		redisReply *sequence_reply =
			redis_epoch_key(current_key, sizeof current_key, world_writer_epoch,
					REDIS_WORLD_CURRENT_SUFFIX) ?
				redis_command(REDIS_SHARED_SCOPE_WORLD, REDIS_SHARED_COMMAND_READ,
					      "GET %s", current_key) :
				NULL;
		uint64_t sequence = 0;
		if (redis_positive_u64(sequence_reply, &sequence))
			world_sequence_floor = std::max(world_sequence_floor, sequence);
		if (sequence_reply)
			freeReplyObject(sequence_reply);
	}
	if (world_sequence_floor)
		world_recovery_pipeline_set_sequence_floor(world_sequence_floor);
	return true;
}

bool redis_read_floor_records(std::vector<std::vector<unsigned char>> *records,
			      std::vector<uint64_t> *sequences, size_t maximum_bytes)
{
	if (!records || !sequences || !world_enabled || !world_context)
		return false;
	char floor_key[128];
	char floor_index_key[128];
	if (!redis_epoch_key(floor_key, sizeof floor_key, world_runtime_epoch,
			     REDIS_FLOOR_DROPS_SUFFIX) ||
	    !redis_epoch_key(floor_index_key, sizeof floor_index_key, world_runtime_epoch,
			     REDIS_FLOOR_DROP_INDEX_SUFFIX))
		return false;
	redisReply *index_count_reply = redis_command(
		REDIS_SHARED_SCOPE_FLOOR, REDIS_SHARED_COMMAND_READ, "ZCARD %s", floor_index_key);
	redisReply *hash_count_reply = redis_command(
		REDIS_SHARED_SCOPE_FLOOR, REDIS_SHARED_COMMAND_READ, "HLEN %s", floor_key);
	const bool counts_valid =
		index_count_reply && index_count_reply->type == REDIS_REPLY_INTEGER &&
		index_count_reply->integer >= 0 && hash_count_reply &&
		hash_count_reply->type == REDIS_REPLY_INTEGER && hash_count_reply->integer >= 0 &&
		index_count_reply->integer == hash_count_reply->integer &&
		static_cast<uint64_t>(index_count_reply->integer) <=
			WORLD_RECOVERY_MAX_FLOOR_RECORDS;
	const size_t record_count = counts_valid ? static_cast<size_t>(index_count_reply->integer) :
						   0;
	const long long index_count = index_count_reply && index_count_reply->type ==
								   REDIS_REPLY_INTEGER ?
					      index_count_reply->integer :
					      -1;
	const long long hash_count = hash_count_reply &&
						     hash_count_reply->type == REDIS_REPLY_INTEGER ?
					     hash_count_reply->integer :
					     -1;
	if (index_count_reply)
		freeReplyObject(index_count_reply);
	if (hash_count_reply)
		freeReplyObject(hash_count_reply);
	if (!counts_valid || (record_count && !maximum_bytes) ||
	    maximum_bytes > WORLD_RECOVERY_MAX_FLOOR_BYTES)
	{
		logit(LOG_SYS,
		      "redis: world recovery floor counts rejected index=%lld hash=%lld budget=%zu",
		      index_count, hash_count, maximum_bytes);
		return false;
	}
	try
	{
		records->clear();
		records->reserve(record_count);
		sequences->clear();
		sequences->reserve(record_count);
	}
	catch (const std::bad_alloc &)
	{
		return false;
	}
	constexpr size_t page_size = 64;
	size_t aggregate_size = 0;
	for (size_t first = 0; first < record_count; first += page_size)
	{
		const size_t count = std::min(page_size, record_count - first);
		redisReply *fields = redis_command(REDIS_SHARED_SCOPE_FLOOR,
						   REDIS_SHARED_COMMAND_READ,
						   "ZRANGE %s %lld %lld WITHSCORES",
						   floor_index_key, static_cast<long long>(first),
						   static_cast<long long>(first + count - 1));
		if (!fields || fields->type != REDIS_REPLY_ARRAY || fields->elements != count * 2)
		{
			logit(LOG_SYS,
			      "redis: world recovery floor index page rejected first=%zu count=%zu",
			      first, count);
			if (fields)
				freeReplyObject(fields);
			records->clear();
			return false;
		}
		std::array<const char *, page_size + 2> arguments = {};
		std::array<size_t, page_size + 2> lengths = {};
		std::array<uint64_t, page_size> field_uids = {};
		arguments[0] = "HMGET";
		lengths[0] = 5;
		arguments[1] = floor_key;
		lengths[1] = strlen(floor_key);
		bool valid = true;
		std::array<uint64_t, page_size> field_sequences = {};
		for (size_t index = 0; index < count; ++index)
		{
			const redisReply *field = fields->element[index * 2];
			valid = valid && redis_positive_u64(field, &field_uids[index]) &&
				floor_index_sequence(fields->element[index * 2 + 1],
						     &field_sequences[index]);
			arguments[index + 2] = field ? field->str : nullptr;
			lengths[index + 2] = field ? field->len : 0;
		}
		redisReply *values = nullptr;
		if (valid)
			values = redis_command_argv(REDIS_SHARED_SCOPE_FLOOR,
						    REDIS_SHARED_COMMAND_READ,
						    static_cast<int>(count + 2), arguments.data(),
						    lengths.data());
		if (!values || values->type != REDIS_REPLY_ARRAY || values->elements != count)
		{
			logit(LOG_SYS,
			      "redis: world recovery floor values page rejected first=%zu count=%zu",
			      first, count);
			valid = false;
		}
		for (size_t index = 0; valid && index < count; ++index)
		{
			const redisReply *value = values->element[index];
			uint64_t root_uid = 0;
			valid = value && value->type == REDIS_REPLY_STRING && value->str &&
				value->len > WORLD_RECOVERY_FLOOR_PREFIX_BYTES &&
				value->len <= WORLD_RECOVERY_FLOOR_PREFIX_BYTES +
						      WORLD_RECOVERY_MAX_RECORD_BYTES &&
				world_recovery_floor_object_root_uid(
					reinterpret_cast<const unsigned char *>(value->str),
					value->len, &root_uid) &&
				root_uid == field_uids[index];
			if (!valid)
			{
				logit(LOG_SYS,
				      "redis: world recovery floor value rejected first=%zu index=%zu uid=%llu bytes=%zu root=%llu",
				      first, index, (unsigned long long)field_uids[index],
				      value && value->str ? value->len : 0,
				      (unsigned long long)root_uid);
				break;
			}
			const size_t record_size = value->len;
			if (record_size > maximum_bytes - aggregate_size)
			{
				logit(LOG_SYS,
				      "redis: world recovery floor budget exceeded record=%zu aggregate=%zu budget=%zu",
				      record_size, aggregate_size, maximum_bytes);
				valid = false;
				break;
			}
			std::vector<unsigned char> record;
			try
			{
				record.resize(record_size);
			}
			catch (const std::bad_alloc &)
			{
				valid = false;
				break;
			}
			memcpy(record.data(), value->str, record_size);
			aggregate_size += record_size;
			records->push_back(std::move(record));
			sequences->push_back(field_sequences[index]);
		}
		if (values)
			freeReplyObject(values);
		freeReplyObject(fields);
		if (!valid)
		{
			records->clear();
			sequences->clear();
			return false;
		}
	}
	index_count_reply = redis_command(REDIS_SHARED_SCOPE_FLOOR, REDIS_SHARED_COMMAND_READ,
					  "ZCARD %s", floor_index_key);
	hash_count_reply = redis_command(REDIS_SHARED_SCOPE_FLOOR, REDIS_SHARED_COMMAND_READ,
					 "HLEN %s", floor_key);
	const bool stable = index_count_reply && index_count_reply->type == REDIS_REPLY_INTEGER &&
			    hash_count_reply && hash_count_reply->type == REDIS_REPLY_INTEGER &&
			    index_count_reply->integer == static_cast<long long>(record_count) &&
			    hash_count_reply->integer == static_cast<long long>(record_count);
	const long long final_index_count = index_count_reply && index_count_reply->type ==
									 REDIS_REPLY_INTEGER ?
						    index_count_reply->integer :
						    -1;
	const long long final_hash_count = hash_count_reply && hash_count_reply->type ==
								       REDIS_REPLY_INTEGER ?
						   hash_count_reply->integer :
						   -1;
	if (index_count_reply)
		freeReplyObject(index_count_reply);
	if (hash_count_reply)
		freeReplyObject(hash_count_reply);
	if (!stable)
	{
		logit(LOG_SYS,
		      "redis: world recovery floor changed during read expected=%zu index=%lld hash=%lld",
		      record_count, final_index_count, final_hash_count);
		records->clear();
		sequences->clear();
	}
	return stable;
}
#endif
} // namespace

bool redis_world_runtime_start(const redis_world_runtime_config *config)
{
#ifdef __NO_REDIS__
	(void)config;
	return true;
#else
	if (!config || !config->connection || !config->key_namespace || !*config->key_namespace ||
	    !config->season_epoch)
		return false;
	world_connection = config->connection;
	world_runtime_epoch = config->season_epoch;
	try
	{
		world_key_namespace.assign(config->key_namespace);
	}
	catch (const std::bad_alloc &)
	{
		world_connection = NULL;
		world_runtime_epoch = 0;
		return false;
	}
	world_enabled = false;
	world_boot_prepared = false;
	world_boot_restored = false;
	world_boot_result = redis_world_boot_result::failed;
	world_boot_snapshot = {};
	recovery_boot = false;
	clean_restart_boot = false;
	world_state_interval = WORLD_STATE_INTERVAL_DEFAULT;
	world_state_max_age = WORLD_STATE_INTERVAL_DEFAULT + WORLD_STATE_INTERVAL_MARGIN;
	world_recovery_quiesced = world_copyover_discard_pending = false;
	world_writer_token.clear();
	world_writer_lease_msec = 0;
	world_writer_epoch = 0;
	world_floor_barrier_waiting = false;
	world_floor_handoff_active = false;
	clean_shutdown_sequence = 0;
	world_sequence_floor = 0;
	world_writer_retryable = false;
	world_writer_retry_token.clear();
	world_writer_retry_epoch = 0;
	world_writer_retry_failures = 0;
	world_degraded_log_after = std::chrono::steady_clock::time_point();
	world_degraded_reason = "none";
	world_capture_failures = 0;
	redis_clear_world_authentication_secrets();

	world_context = redis_connection_open(world_connection);
	if (!world_context)
		logit(LOG_SYS, "redis: failed to allocate context");
	else if (world_context->err)
	{
		logit(LOG_SYS, "redis connect failed: outcome=unavailable");
		redisFree(world_context);
		world_context = NULL;
	}
	else if (config->unix_socket)
		logit(LOG_SYS, "redis connected through configured Unix socket");
	else
		logit(LOG_SYS, "redis connected to %s:%d", config->host, config->port);
	redis_shared_connection_observability_record(false, world_context != NULL);

	if (world_recovery_requested())
	{
		world_enabled = true;
		if (!redis_configure_world_authentication())
		{
			logit(LOG_SYS,
			      "redis: world recovery disabled; REDIS_WORLD_STATE_SECRET must be 32-256 bytes");
			world_enabled = false;
		}
		const char *interval_text = getenv("REDIS_WORLD_STATE_INTERVAL");
		if (interval_text && *interval_text)
		{
			const int interval = atoi(interval_text);
			if (interval >= 5 && interval <= 3600)
				world_state_interval = interval;
		}
		// A generation is as old as the interval and its capture when the next one
		// replaces it: a lower maximum age would refuse every one.
		world_state_max_age = world_state_interval + WORLD_STATE_INTERVAL_MARGIN;
		const char *max_age_text = getenv("REDIS_WORLD_STATE_MAX_AGE");
		if (max_age_text && *max_age_text)
		{
			const int max_age = atoi(max_age_text);
			if (max_age >= world_state_max_age && max_age <= 86400)
				world_state_max_age = max_age;
		}
		if (world_enabled)
			logit(LOG_SYS, "redis world state enabled: interval=%ds, max_age=%ds",
			      world_state_interval, world_state_max_age);
		const redis_floor_store_config floor_config = { world_connection };
		if (world_enabled && !redis_floor_store_init(&floor_config))
		{
			logit(LOG_SYS, "redis: floor worker unavailable; world recovery disabled");
			world_enabled = false;
		}
		if (world_enabled)
			redis_floor_runtime_set_enabled(true);
		if (world_enabled)
		{
			const redis_world_store_config world_config =
				redis_world_store_config_copy();
			clean_shutdown_sequence =
				redis_world_store_consume_clean_shutdown(&world_config);
		}
	}
	if (world_context)
	{
		if (world_enabled && !redis_world_writer_fence_claim())
		{
			redis_floor_runtime_set_quiesced(true);
			redis_world_writer_retry_schedule("writer_lease_unavailable_at_boot");
		}
	}
	else if (world_enabled)
	{
		redis_floor_runtime_set_quiesced(true);
		redis_world_writer_retry_schedule("redis_unavailable_at_boot");
	}
	return true;
#endif
}

void redis_world_runtime_shutdown(bool pwipe)
{
#ifndef __NO_REDIS__
	redis_world_writer_retry_cancel();
	bool recovery_drained = true;
	redis_floor_runtime_set_enabled(false);
	redis_floor_runtime_set_quiesced(true);
	if (world_enabled)
	{
		recovery_drained = !world_recovery_pipeline_health_copy().initialized ||
				   redis_world_recovery_drain(WORLD_DRAIN_TIMEOUT_MSEC);
		// The players are saved and gone. One last capture, so that a clean restart
		// restores the world as this shutdown leaves it and not as the last periodic
		// capture, up to an interval ago, had it.
		if (recovery_drained && !pwipe && !world_copyover_discard_pending &&
		    !world_writer_token.empty() && redis_save_world_state())
			recovery_drained = redis_world_recovery_drain(WORLD_DRAIN_TIMEOUT_MSEC);
		if (!recovery_drained)
			logit(LOG_SYS, "redis: world recovery drain timed out during shutdown");
		if (world_recovery_pipeline_health_copy().initialized)
		{
			if (recovery_drained)
				world_recovery_pipeline_shutdown();
			else
				world_recovery_pipeline_cancel();
		}
	}
	const bool floor_drained = redis_floor_store_shutdown(FLOOR_DRAIN_TIMEOUT_MSEC);
	if (!floor_drained)
		logit(LOG_SYS, "redis: floor worker drain timed out during shutdown");
	if (!pwipe && !world_recovery_quiesced && !world_copyover_discard_pending &&
	    recovery_drained && floor_drained && world_enabled && !world_writer_token.empty())
	{
		const redis_world_store_config config = redis_world_store_config_copy();
		if (!redis_world_store_mark_clean_shutdown(&config, world_writer_token.c_str()))
			logit(LOG_SYS, "redis: clean shutdown recovery marker was not recorded");
	}
	// The drains above pulse the renewal: one still under way would take the lease back.
	if (world_writer_renew_future.valid())
		world_writer_renew_future.get();
	if (!world_writer_token.empty())
	{
		const redis_world_store_config config = redis_world_store_config_copy();
		redis_world_store_release_fence(&config, world_writer_token.c_str());
	}
	world_writer_token.clear();
	world_writer_lease_msec = 0;
	world_writer_epoch = 0;
	clean_shutdown_sequence = 0;
	world_sequence_floor = 0;
	recovery_boot = false;
	clean_restart_boot = false;
	if (world_context)
	{
		redisFree(world_context);
		world_context = NULL;
	}
	redis_clear_world_authentication_secrets();
	world_key_namespace.clear();
	world_connection = NULL;
	world_runtime_epoch = 0;
	world_enabled = false;
	world_boot_prepared = false;
	world_boot_restored = false;
	world_boot_result = redis_world_boot_result::failed;
	world_boot_snapshot = {};
#else
	(void)pwipe;
#endif
}

bool redis_world_runtime_enabled(void)
{
	return world_enabled;
}

bool redis_world_recovery_boot_active(void)
{
	return recovery_boot;
}

void redis_world_recovery_boot_set(bool active)
{
	recovery_boot = active;
}

bool redis_world_clean_restart_boot(void)
{
	return clean_restart_boot;
}

void redis_world_recovery_boot_clear(void)
{
	world_boot_snapshot = {};
	world_boot_result = redis_world_boot_result::failed;
	world_boot_restored = false;
	recovery_boot = false;
	clean_restart_boot = false;
}

bool redis_save_world_state(void)
{
#ifdef __NO_REDIS__
	return false;
#else
	if (!world_enabled)
		return false;
	if (!redis_world_recovery_ensure_initialized())
	{
		const auto now = std::chrono::steady_clock::now();
		if (now >= world_degraded_log_after)
		{
			const world_recovery_health health = world_recovery_pipeline_health_copy();
			logit(LOG_SYS,
			      "redis: world recovery worker unavailable reason=%s retry_attempts=%u last_ack_sequence=%llu last_ack_age_secs=%lld",
			      world_degraded_reason, world_writer_retry_failures,
			      (unsigned long long)health.last_acknowledged_sequence,
			      (long long)health.last_acknowledged_age_sec);
			world_degraded_log_after = now + WORLD_DEGRADED_LOG_INTERVAL;
		}
		redis_world_capture_failed("writer_unavailable");
		return false;
	}
	redis_world_recovery_pulse();
	if (world_recovery_pipeline_busy() || world_floor_handoff_active)
		return true;
	// A barrier still waiting since the last attempt: the floor worker cannot write.
	if (world_floor_barrier_waiting || !redis_flush_floor_drops() ||
	    !redis_floor_store_request_barrier())
	{
		redis_world_capture_failed("floor_unavailable");
		return false;
	}
	world_floor_barrier_waiting = true;
	return true;
#endif
}

void redis_world_recovery_pulse(void)
{
#ifndef __NO_REDIS__
	redis_world_writer_retry_pulse();
	redis_world_writer_renew_pulse();
	if (!world_enabled || !world_recovery_pipeline_health_copy().initialized)
		return;
	bool barrier_succeeded = false;
	if (world_floor_barrier_waiting && redis_floor_store_take_barrier(&barrier_succeeded))
	{
		world_floor_barrier_waiting = false;
		if (barrier_succeeded && world_recovery_pipeline_request())
		{
			world_floor_handoff_active = true;
			logit(LOG_SYS, "redis: starting bounded world recovery capture");
		}
		else
		{
			redis_floor_store_resume();
			logit(LOG_SYS, "redis: floor preflight failed; recovery capture deferred");
			redis_world_capture_failed(barrier_succeeded ? "capture_failed" :
								       "floor_unavailable");
		}
	}
	world_recovery_pipeline_pulse();
	world_recovery_completion completion = {};
	while (world_recovery_pipeline_take_completion(&completion))
	{
		if (world_floor_handoff_active)
		{
			redis_floor_store_resume();
			world_floor_handoff_active = false;
		}
		const world_recovery_health recovery = world_recovery_pipeline_health_copy();
		if (completion.published &&
		    completion.sequence == recovery.last_acknowledged_sequence)
		{
			world_capture_failures = 0;
			logit(LOG_SYS,
			      "redis: world recovery generation and floor handoff acknowledged sequence=%llu attempts=%u bytes=%llu capture_msec=%llu",
			      (unsigned long long)completion.sequence, completion.attempts,
			      (unsigned long long)recovery.last_published_bytes,
			      (unsigned long long)recovery.last_capture_duration_msec);
		}
		else if (!completion.published)
		{
			// The pipeline has logged a capture that failed or expired.
			if (completion.attempts)
				logit(LOG_SYS,
				      "redis: world recovery generation publish failed sequence=%llu attempts=%u",
				      (unsigned long long)completion.sequence, completion.attempts);
			redis_world_capture_failed(completion.attempts ? "publish_failed" :
						   completion.expired  ? "capture_expired" :
									 "capture_failed");
		}
	}
	if (world_floor_handoff_active && !world_recovery_pipeline_busy())
	{
		redis_floor_store_resume();
		world_floor_handoff_active = false;
		logit(LOG_SYS, "redis: recovery capture failed; floor publication resumed");
	}
#endif
}

bool redis_world_recovery_drain(uint64_t timeout_msec)
{
#ifdef __NO_REDIS__
	(void)timeout_msec;
	return true;
#else
	if (!world_enabled || !world_recovery_pipeline_health_copy().initialized)
		return true;
	const auto deadline =
		std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_msec);
	while (std::chrono::steady_clock::now() < deadline)
	{
		redis_world_recovery_pulse();
		// A capture that was asked for starts once the floor worker's barrier is in.
		if (!world_recovery_pipeline_busy() && !world_floor_barrier_waiting)
			return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	return false;
#endif
}

void redis_world_writer_release(void)
{
#ifndef __NO_REDIS__
	if (world_writer_renew_future.valid())
		world_writer_renew_future.wait();
	if (world_writer_token.empty())
		return;
	const redis_world_store_config config = redis_world_store_config_copy();
	redis_world_store_release_fence(&config, world_writer_token.c_str());
#endif
}

void redis_world_writer_reclaim_after_copyover(void)
{
#ifndef __NO_REDIS__
	if (world_enabled && !world_writer_token.empty() && !redis_world_writer_fence_claim())
	{
		redis_floor_runtime_set_quiesced(true);
		redis_world_writer_retry_schedule("writer_lease_unavailable_after_exec_failure");
	}
#endif
}

bool redis_world_recovery_quiesce(void)
{
#ifdef __NO_REDIS__
	return true;
#else
	world_recovery_quiesced = true;
	redis_world_writer_retry_cancel();
	redis_floor_runtime_set_quiesced(true);
	redis_floor_store_cancel();
	world_floor_barrier_waiting = false;
	world_floor_handoff_active = false;
	if (world_recovery_pipeline_health_copy().initialized)
		world_recovery_pipeline_cancel();
	return !world_enabled || redis_world_writer_fence_claim();
#endif
}

namespace
{
#ifndef __NO_REDIS__
bool redis_status(redisReply *reply, const char *expected)
{
	const bool ok = reply && reply->type == REDIS_REPLY_STATUS && reply->str &&
			reply->len == strlen(expected) && !memcmp(reply->str, expected, reply->len);
	if (reply)
		freeReplyObject(reply);
	return ok;
}

bool redis_capture_boot_snapshot(redis_world_boot_snapshot *snapshot)
{
	char current[128], floor[128], index[128];
	if (!redis_epoch_key(current, sizeof current, world_runtime_epoch,
			     REDIS_WORLD_CURRENT_SUFFIX) ||
	    !redis_epoch_key(floor, sizeof floor, world_runtime_epoch, REDIS_FLOOR_DROPS_SUFFIX) ||
	    !redis_epoch_key(index, sizeof index, world_runtime_epoch,
			     REDIS_FLOOR_DROP_INDEX_SUFFIX) ||
	    !redis_status(redis_command(REDIS_SHARED_SCOPE_WORLD, REDIS_SHARED_COMMAND_READ,
					"WATCH %s %s %s", current, floor, index),
			  "OK"))
		return false;
	// On every early return, including allocation failure, clear the transaction.
	struct watch_scope
	{
		bool multi = false;
		~watch_scope()
		{
			if (world_context && !world_context->err)
			{
				redisReply *reply = redis_command(REDIS_SHARED_SCOPE_WORLD,
								  REDIS_SHARED_COMMAND_READ,
								  multi ? "DISCARD" : "UNWATCH");
				if (!redis_status(reply, "OK"))
				{
					redisFree(world_context);
					world_context = nullptr;
				}
			}
		}
	} watch;
	redis_world_boot_snapshot staged;
	if (!redis_world_boot_sequence(&staged.sequence))
		return false;
	if (staged.sequence)
	{
		char suffix[96], manifest[160];
		snprintf(suffix, sizeof suffix, REDIS_WORLD_GENERATION_FORMAT,
			 static_cast<unsigned long long>(staged.sequence));
		if (!redis_epoch_key(manifest, sizeof manifest, world_runtime_epoch, suffix) ||
		    !redis_status(redis_command(REDIS_SHARED_SCOPE_WORLD, REDIS_SHARED_COMMAND_READ,
						"WATCH %s", manifest),
				  "OK"))
			return false;
		const auto config = redis_world_store_config_copy();
		bool transport_failure = false;
		if (!redis_world_store_read_generation(&config, staged.sequence, &staged.generation,
						       &transport_failure, staged.manifest_tag))
		{
			if (transport_failure)
			{
				// Drop WATCH too, so the existing retry path restarts the entire cut.
				redisFree(world_context);
				world_context = nullptr;
			}
			return false;
		}
		world_recovery_header header = {};
		if (!world_recovery_validate(staged.generation.data(), staged.generation.size(),
					     world_state_max_age, staged.sequence, &header) ||
		    header.sequence != staged.sequence)
			return false;
	}
	const size_t floor_budget = std::min(WORLD_RECOVERY_MAX_FLOOR_BYTES,
					     WORLD_RECOVERY_MAX_BYTES - staged.generation.size());
	if (!redis_read_floor_records(&staged.floor_records, &staged.floor_sequences,
				      floor_budget) ||
	    (!staged.sequence && !staged.floor_records.empty()))
		return false; // orphan floor evidence is unresolved, never absent
	if (!redis_status(redis_command(REDIS_SHARED_SCOPE_WORLD, REDIS_SHARED_COMMAND_READ,
					"MULTI"),
			  "OK"))
		return false;
	watch.multi = true;
	if (!redis_status(redis_command(REDIS_SHARED_SCOPE_WORLD, REDIS_SHARED_COMMAND_READ,
					"PING"),
			  "QUEUED"))
		return false;
	redisReply *sealed =
		redis_command(REDIS_SHARED_SCOPE_WORLD, REDIS_SHARED_COMMAND_READ, "EXEC");
	// EXEC clears MULTI even when WATCH aborts. A transport failure is retried
	// only by restarting the entire capture on a new connection.
	watch.multi = !sealed;
	const bool stable = sealed && sealed->type == REDIS_REPLY_ARRAY && sealed->elements == 1 &&
			    sealed->element[0] && sealed->element[0]->type == REDIS_REPLY_STATUS &&
			    sealed->element[0]->len == 4 &&
			    !memcmp(sealed->element[0]->str, "PONG", 4);
	if (sealed)
		freeReplyObject(sealed);
	if (!stable)
		return false;
	*snapshot = std::move(staged);
	return true;
}
#endif
} // namespace

redis_world_boot_result redis_world_prepare_boot(void)
{
#ifdef __NO_REDIS__
	return redis_world_boot_result::disabled;
#else
	if (world_boot_prepared)
		return world_boot_result;
	world_boot_prepared = true;
	const bool requested = world_recovery_requested();
	world_boot_result = requested ? redis_world_boot_result::failed :
					redis_world_boot_result::disabled;
	clean_restart_boot = false;
	if (!requested || !world_enabled)
		return world_boot_result;
	try
	{
		redis_world_boot_snapshot staged;
		if (!redis_world_boot_read([&] { return redis_capture_boot_snapshot(&staged); }))
			return world_boot_result;
		world_boot_snapshot = std::move(staged);
	}
	catch (const std::bad_alloc &)
	{
		return world_boot_result;
	}
	const auto sequence = world_boot_snapshot.sequence;
	world_boot_result = sequence ? redis_world_boot_result::ready :
				       redis_world_boot_result::absent;
	world_sequence_floor = std::max(world_sequence_floor, sequence);
	clean_restart_boot = sequence && clean_shutdown_sequence == sequence;
	clean_shutdown_sequence = 0;
	return world_boot_result;
#endif
}

const redis_world_boot_snapshot *redis_world_boot_evidence(void)
{
	return world_boot_result == redis_world_boot_result::ready ||
			       world_boot_result == redis_world_boot_result::absent ?
		       &world_boot_snapshot :
		       nullptr;
}

bool redis_consume_world_state(void)
{
#ifdef __NO_REDIS__
	return false;
#else
	if (!world_enabled || !world_boot_restored ||
	    world_boot_result != redis_world_boot_result::ready)
		return false;
	const auto config = redis_world_store_config_copy();
	if (!redis_world_store_consume_generation(
		    &config, world_boot_snapshot.sequence, world_boot_snapshot.generation,
		    world_boot_snapshot.floor_records, nullptr, world_boot_snapshot.manifest_tag))
		return false;
	world_boot_restored = false;
	return true;
#endif
}

bool redis_world_checkpoint_for_copyover(redis_copyover_checkpoint *checkpoint)
{
	*checkpoint = {};
#ifndef __NO_REDIS__
	if (!world_recovery_requested())
		return true;
	if (!world_enabled || !redis_world_recovery_drain(WORLD_DRAIN_TIMEOUT_MSEC))
		return false;
	const auto previous = world_recovery_pipeline_health_copy().last_acknowledged_sequence;
	if (!redis_save_world_state() || !redis_world_recovery_drain(WORLD_DRAIN_TIMEOUT_MSEC))
		return false;
	const auto acknowledged = world_recovery_pipeline_health_copy().last_acknowledged_sequence;
	if (acknowledged <= previous || !redis_world_writer_fence_claim())
		return false;
	try
	{
		redis_world_boot_snapshot cut;
		if (!redis_world_boot_read([&] { return redis_capture_boot_snapshot(&cut); }) ||
		    cut.sequence != acknowledged || !cut.floor_records.empty() ||
		    world_key_namespace.size() >= sizeof checkpoint->key_namespace ||
		    memcmp(cut.manifest_tag, world_published_manifest_tag, sizeof cut.manifest_tag))
			return false;
		memcpy(checkpoint->key_namespace, world_key_namespace.c_str(),
		       world_key_namespace.size() + 1);
		checkpoint->epoch = world_runtime_epoch;
		checkpoint->sequence = acknowledged;
		memcpy(checkpoint->manifest_tag, cut.manifest_tag, sizeof checkpoint->manifest_tag);
	}
	catch (const std::bad_alloc &)
	{
		return false;
	}
#endif
	return true;
}

bool redis_world_prepare_copyover(const redis_copyover_checkpoint &checkpoint)
{
	if (!checkpoint.sequence)
		return redis_world_prepare_boot() == redis_world_boot_result::disabled;
#ifndef __NO_REDIS__
	if (!world_enabled || checkpoint.epoch != world_runtime_epoch ||
	    world_key_namespace != checkpoint.key_namespace || !redis_world_writer_fence_claim())
		return false;
	// Startup may materialize a fresh world but cannot publish over its fallback.
	world_copyover_discard_pending = true;
	redis_floor_runtime_set_quiesced(true);
	if (redis_world_prepare_boot() != redis_world_boot_result::ready ||
	    world_boot_snapshot.sequence != checkpoint.sequence ||
	    !world_boot_snapshot.floor_records.empty())
		return false;
	return !memcmp(world_boot_snapshot.manifest_tag, checkpoint.manifest_tag,
		       sizeof checkpoint.manifest_tag);
#else
	return false;
#endif
}

bool redis_world_discard_for_copyover()
{
#ifndef __NO_REDIS__
	if (!world_copyover_discard_pending)
		return world_boot_result == redis_world_boot_result::disabled;
	const auto config = redis_world_store_config_copy();
	// Renew in case boot took longer than the lease. The compare/delete also
	// checks this token inside Redis, so a later lease change cannot authorize it.
	if (!redis_world_writer_fence_claim() ||
	    !redis_world_store_consume_generation(
		    &config, world_boot_snapshot.sequence, world_boot_snapshot.generation, {},
		    world_writer_token.c_str(), world_boot_snapshot.manifest_tag))
		return false;
	world_boot_snapshot = {};
	world_boot_result = redis_world_boot_result::absent;
	world_copyover_discard_pending = false;
	redis_floor_runtime_set_quiesced(false);
#endif
	return true;
}

#ifndef __NO_REDIS__
static const uint64_t *boot_floor_sequences(void)
{
	return world_boot_snapshot.floor_sequences.size() ==
			       world_boot_snapshot.floor_records.size() ?
		       world_boot_snapshot.floor_sequences.data() :
		       nullptr;
}
#endif

bool redis_world_validate_boot(void)
{
#ifdef __NO_REDIS__
	return false;
#else
	if (world_boot_result != redis_world_boot_result::ready)
		return false;
	std::vector<const unsigned char *> floor_data;
	std::vector<size_t> floor_sizes;
	try
	{
		floor_data.reserve(world_boot_snapshot.floor_records.size());
		floor_sizes.reserve(world_boot_snapshot.floor_records.size());
		for (const auto &record : world_boot_snapshot.floor_records)
		{
			floor_data.push_back(record.data() + WORLD_RECOVERY_FLOOR_PREFIX_BYTES);
			floor_sizes.push_back(record.size() - WORLD_RECOVERY_FLOOR_PREFIX_BYTES);
		}
	}
	catch (const std::bad_alloc &)
	{
		return false;
	}
	return world_recovery_validate_with_floor(world_boot_snapshot.generation.data(),
						  world_boot_snapshot.generation.size(),
						  world_state_max_age, world_boot_snapshot.sequence,
						  floor_data.data(), floor_sizes.data(),
						  floor_data.size(), boot_floor_sequences());
#endif
}

bool redis_load_world_state(void)
{
#ifdef __NO_REDIS__
	return false;
#else
	if (!world_enabled || world_boot_result != redis_world_boot_result::ready ||
	    world_boot_restored)
		return false;
	std::vector<const unsigned char *> floor_data;
	std::vector<size_t> floor_sizes;
	try
	{
		floor_data.reserve(world_boot_snapshot.floor_records.size());
		floor_sizes.reserve(world_boot_snapshot.floor_records.size());
		for (const auto &record : world_boot_snapshot.floor_records)
		{
			floor_data.push_back(record.data() + WORLD_RECOVERY_FLOOR_PREFIX_BYTES);
			floor_sizes.push_back(record.size() - WORLD_RECOVERY_FLOOR_PREFIX_BYTES);
		}
	}
	catch (const std::bad_alloc &)
	{
		return false;
	}
	world_recovery_header header = {};
	if (!world_recovery_restore_with_floor(
		    world_boot_snapshot.generation.data(), world_boot_snapshot.generation.size(),
		    world_state_max_age, world_boot_snapshot.sequence, floor_data.data(),
		    floor_sizes.data(), floor_data.size(), &header, boot_floor_sequences()) ||
	    header.sequence != world_boot_snapshot.sequence)
		return false;
	world_boot_restored = true;
	logit(LOG_SYS,
	      "redis: restored world recovery generation sequence=%llu mobs=%u objs=%u doors=%u zones=%u",
	      static_cast<unsigned long long>(header.sequence), header.mob_count,
	      header.object_count, header.door_count, header.zone_count);
	return true;
#endif
}

void event_save_world_state(P_char /*ch*/, P_char /*victim*/, P_obj /*obj*/, void * /*data*/)
{
	nevent_periodic_next_after(world_state_interval * WAIT_SEC);
	if (!world_enabled)
		nevent_periodic_mark_failure("world-state persistence is disabled");
	else if (!redis_save_world_state())
		// A boot after a crash waits for the crashed writer's lease, not for an interval.
		nevent_periodic_retry_after(
			std::min(world_state_interval, WORLD_STATE_RETRY_SECONDS) * WAIT_SEC,
			"world-state persistence did not complete");
}
