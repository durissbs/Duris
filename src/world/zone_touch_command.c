/****************************************************************************
 *
 *  File: zone_touch_command.c                                  Part of Duris
 *  Usage: encodes and decodes zone touch award commands
 *
 *  Copyright 1990, 1991 - see LICENSE for complete information
 *
 *  Additions since 2025 by the Duris maintainers and since 2026 by
 *    LuminariMUD maintainers are public domain (Unlicense, see LICENSE)
 *
 *  Created by: Duris, LuminariMUD, Zusuk                  Date: 2026-09-23
 *
 ****************************************************************************/

#include "world/zone_touch_command.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include "economy/divine_boon_delivery.h"
#include "world/epic_command.h"

namespace
{
template <typename T> void append_le(std::vector<uint8_t> *output, T value)
{
	for (size_t byte = 0; byte < sizeof(T); ++byte)
		output->push_back(static_cast<uint8_t>(static_cast<uint64_t>(value) >> (byte * 8)));
}

template <typename T> bool read_le(const uint8_t **cursor, const uint8_t *end, T *value)
{
	if (!cursor || !*cursor || !value || static_cast<size_t>(end - *cursor) < sizeof(T))
		return false;
	uint64_t decoded = 0;
	for (size_t byte = 0; byte < sizeof(T); ++byte)
		decoded |= static_cast<uint64_t>((*cursor)[byte]) << (byte * 8);
	*cursor += sizeof(T);
	*value = static_cast<T>(decoded);
	return true;
}

bool valid(const zone_touch_payload &payload)
{
	if (!((payload.zone_number || (payload.stone_uid && !payload.record_zone)) &&
	      payload.toucher_pid && payload.group_size &&
	      payload.group_size <= ZONE_TOUCH_MAX_PARTICIPANTS &&
	      payload.participant_pids[0] == payload.toucher_pid &&
	      std::all_of(payload.participant_pids.begin(),
			  payload.participant_pids.begin() + payload.group_size,
			  [](uint32_t pid) { return pid != 0; }) &&
	      std::all_of(payload.participant_pids.begin() + payload.group_size,
			  payload.participant_pids.end(), [](uint32_t pid) { return pid == 0; }) &&
	      payload.alignment_delta >= -1 && payload.alignment_delta <= 1 &&
	      payload.reset_requested <= 1 && payload.record_zone <= 1))
		return false;
	if (payload.configured_epic_base < 0 || payload.configured_group_size < 0 ||
	    ((payload.configured_epic_base == 0) != (payload.configured_group_size == 0)) ||
	    (payload.configured_epic_base && !payload.stone_uid))
		return false;
	if (payload.stone_uid)
	{
		for (size_t index = 0; index < payload.awards.size(); ++index)
		{
			const auto &award = payload.awards[index];
			if (index < payload.group_size ?
				    (award.amount <= 0 || award.flags > 3 || award.assist < 0 ||
				     award.assist >= award.amount ||
				     (award.assist && !payload.prepared_delivery) ||
				     (payload.prepared_delivery &&
				      (!std::isfinite(award.base) || award.base <= 0))) :
				    (award.amount || award.errand || award.flags || award.assist))
				return false;
		}
	}
	for (size_t index = 0; index < payload.group_size; ++index)
		if (std::find(payload.participant_pids.begin(),
			      payload.participant_pids.begin() + index,
			      payload.participant_pids[index]) !=
		    payload.participant_pids.begin() + index)
			return false;
	if ((!payload.artifact_intents && !payload.artifact_deliveries.empty()) ||
	    (payload.artifact_intents && (!payload.prepared_delivery || !payload.stone_uid)) ||
	    payload.artifact_deliveries.size() > payload.group_size)
		return false;
	std::array<uint32_t, ZONE_TOUCH_MAX_PARTICIPANTS> actors{};
	for (size_t i = 0; i < payload.artifact_deliveries.size(); ++i)
	{
		artifact_guild_payload effect{};
		const auto &child = payload.artifact_deliveries[i];
		if (child.payload_version != ARTIFACT_GUILD_PREPARED_PAYLOAD_VERSION ||
		    !artifact_guild_command_decode_payload(child, &effect) ||
		    std::find(actors.begin(), actors.begin() + i, effect.actor_pid) !=
			    actors.begin() + i ||
		    std::find(payload.participant_pids.begin(),
			      payload.participant_pids.begin() + payload.group_size,
			      effect.actor_pid) ==
			    payload.participant_pids.begin() + payload.group_size)
			return false;
		actors[i] = effect.actor_pid;
	}
	return true;
}
} // namespace

bool zone_touch_command_build(critical_command *command, critical_operation_id operation_id,
			      const zone_touch_payload &payload)
{
	if (!command || !valid(payload))
		return false;
	uint16_t version = 1;
	if (std::any_of(payload.awards.begin(), payload.awards.end(),
			[](const zone_touch_award &award) { return award.assist; }))
		version = ZONE_TOUCH_ASSIST_VERSION;
	else if (payload.configured_epic_base)
		version = ZONE_TOUCH_BASE_PAYOUT_VERSION;
	else if (payload.stone_uid && payload.artifact_intents)
		version = 4;
	else if (payload.stone_uid && payload.prepared_delivery)
		version = 3;
	else if (payload.stone_uid)
		version = ZONE_TOUCH_PAYLOAD_VERSION;
	*command = { .schema_version = CRITICAL_COMMAND_SCHEMA_VERSION,
		     .operation_id = operation_id,
		     .type = critical_command_type::zone,
		     .payload_version = version,
		     .source_site = critical_source_site::zone_event,
		     .deadline_class = critical_deadline_class::interactive,
		     .accepted_at_usec = 0,
		     .keys = {},
		     .expected_revisions = {},
		     .payload = {} };
	for (size_t index = 0; index < payload.group_size; ++index)
		command->keys.push_back(
			{ critical_entity_type::player, payload.participant_pids[index] });
	command->keys.push_back(
		payload.record_zone ?
			critical_entity_key{ critical_entity_type::zone, payload.zone_number } :
			critical_entity_key{ critical_entity_type::item, payload.stone_uid });
	for (const auto &child : payload.artifact_deliveries)
	{
		if (!artifact_guild_command_valid_delivery(child, operation_id))
			return false;
		for (const auto &key : child.keys)
			if (std::none_of(command->keys.begin(), command->keys.end(),
					 [&](const auto &prior)
					 { return critical_entity_key_equal(prior, key); }))
				command->keys.push_back(key);
	}
	std::sort(command->keys.begin(), command->keys.end(), critical_entity_key_less);
	append_le<uint32_t>(&command->payload, payload.zone_number);
	append_le<uint32_t>(&command->payload, payload.toucher_pid);
	append_le<int32_t>(&command->payload, payload.boot_time);
	append_le<int32_t>(&command->payload, payload.touched_at);
	append_le<uint16_t>(&command->payload, payload.group_size);
	for (size_t index = 0; index < payload.group_size; ++index)
		append_le<uint32_t>(&command->payload, payload.participant_pids[index]);
	append_le<int32_t>(&command->payload, payload.epic_value);
	append_le<int16_t>(&command->payload, payload.alignment_delta);
	append_le<uint8_t>(&command->payload, payload.reset_requested);
	if (payload.stone_uid)
	{
		append_le<uint64_t>(&command->payload, payload.stone_uid);
		append_le<int32_t>(&command->payload, payload.stone_level);
		append_le<uint8_t>(&command->payload, payload.record_zone);
		if (version >= ZONE_TOUCH_BASE_PAYOUT_VERSION)
		{
			uint8_t flags = 0;
			if (payload.prepared_delivery)
				flags |= 1;
			if (payload.artifact_intents)
				flags |= 2;
			append_le<uint8_t>(&command->payload, flags);
			append_le<int32_t>(&command->payload, payload.configured_epic_base);
			append_le<int32_t>(&command->payload, payload.configured_group_size);
		}
		for (size_t i = 0; i < payload.group_size; ++i)
		{
			append_le<int32_t>(&command->payload, payload.awards[i].amount);
			append_le<int32_t>(&command->payload, payload.awards[i].errand);
			append_le<uint8_t>(&command->payload, payload.awards[i].flags);
			if (payload.prepared_delivery)
			{
				append_le<uint64_t>(&command->payload, payload.awards[i].boon_id);
				append_le<uint64_t>(
					&command->payload,
					std::bit_cast<uint64_t>(payload.awards[i].base));
			}
			if (version == ZONE_TOUCH_ASSIST_VERSION)
				append_le<int32_t>(&command->payload, payload.awards[i].assist);
		}
	}
	if (payload.artifact_intents)
	{
		append_le<uint16_t>(&command->payload, payload.artifact_deliveries.size());
		for (const auto &child : payload.artifact_deliveries)
		{
			std::vector<uint8_t> encoded;
			if (critical_command_encode(child, &encoded) !=
				    critical_command_codec_result::ok ||
			    encoded.size() > 2048)
				return false;
			append_le<uint16_t>(&command->payload, encoded.size());
			command->payload.insert(command->payload.end(), encoded.begin(),
						encoded.end());
		}
	}
	return true;
}

bool zone_touch_command_decode_payload(const critical_command &command, zone_touch_payload *payload)
{
	if (!payload || command.type != critical_command_type::zone ||
	    (command.payload_version < 1 || command.payload_version > ZONE_TOUCH_ASSIST_VERSION))
		return false;
	*payload = {};
	const uint8_t *cursor = command.payload.data();
	const uint8_t *end = cursor + command.payload.size();
	if (!read_le(&cursor, end, &payload->zone_number) ||
	    !read_le(&cursor, end, &payload->toucher_pid) ||
	    !read_le(&cursor, end, &payload->boot_time) ||
	    !read_le(&cursor, end, &payload->touched_at) ||
	    !read_le(&cursor, end, &payload->group_size) ||
	    payload->group_size > ZONE_TOUCH_MAX_PARTICIPANTS)
		return false;
	for (size_t index = 0; index < payload->group_size; ++index)
		if (!read_le(&cursor, end, &payload->participant_pids[index]))
			return false;
	if (!read_le(&cursor, end, &payload->epic_value) ||
	    !read_le(&cursor, end, &payload->alignment_delta) ||
	    !read_le(&cursor, end, &payload->reset_requested))
		return false;
	if (command.payload_version >= 2)
	{
		if (!read_le(&cursor, end, &payload->stone_uid) || !payload->stone_uid ||
		    !read_le(&cursor, end, &payload->stone_level) ||
		    !read_le(&cursor, end, &payload->record_zone))
			return false;
		if (command.payload_version >= ZONE_TOUCH_BASE_PAYOUT_VERSION)
		{
			uint8_t flags = 0;
			if (!read_le(&cursor, end, &flags) || flags > 3 || flags == 2 ||
			    !read_le(&cursor, end, &payload->configured_epic_base) ||
			    !read_le(&cursor, end, &payload->configured_group_size))
				return false;
			// v5 exists for the configured base; v6 carries it only when known.
			if (command.payload_version == ZONE_TOUCH_BASE_PAYOUT_VERSION &&
			    (payload->configured_epic_base <= 0 ||
			     payload->configured_group_size <= 0))
				return false;
			payload->prepared_delivery = flags & 1;
			payload->artifact_intents = flags & 2;
		}
		else
		{
			payload->prepared_delivery = command.payload_version >= 3;
			payload->artifact_intents = command.payload_version >= 4;
		}
		for (size_t i = 0; i < payload->group_size; ++i)
		{
			if (!read_le(&cursor, end, &payload->awards[i].amount) ||
			    !read_le(&cursor, end, &payload->awards[i].errand) ||
			    !read_le(&cursor, end, &payload->awards[i].flags))
				return false;
			if (payload->prepared_delivery)
			{
				uint64_t base = 0;
				if (!read_le(&cursor, end, &payload->awards[i].boon_id) ||
				    !read_le(&cursor, end, &base))
					return false;
				payload->awards[i].base = std::bit_cast<double>(base);
			}
			if (command.payload_version == ZONE_TOUCH_ASSIST_VERSION &&
			    (!read_le(&cursor, end, &payload->awards[i].assist) ||
			     !payload->prepared_delivery))
				return false;
		}
	}
	if (payload->artifact_intents)
	{
		uint16_t count = 0;
		if (!read_le(&cursor, end, &count) || count > payload->group_size)
			return false;
		for (size_t i = 0; i < count; ++i)
		{
			uint16_t size = 0;
			critical_command child;
			if (!read_le(&cursor, end, &size) || size > 2048 ||
			    static_cast<size_t>(end - cursor) < size ||
			    critical_command_decode(cursor, size, &child) !=
				    critical_command_codec_result::ok)
				return false;
			cursor += size;
			payload->artifact_deliveries.push_back(std::move(child));
		}
	}
	if (cursor != end)
		return false;
	critical_command expected = {};
	return valid(*payload) &&
	       zone_touch_command_build(&expected, command.operation_id, *payload) &&
	       expected.keys.size() == command.keys.size() &&
	       std::equal(expected.keys.begin(), expected.keys.end(), command.keys.begin(),
			  critical_entity_key_equal) &&
	       command.expected_revisions.empty();
}

bool zone_touch_award_command(const critical_command &parent, size_t index, critical_command *award)
{
	zone_touch_payload payload = {};
	critical_operation_id id = {};
	const bool built =
		award && zone_touch_command_decode_payload(parent, &payload) && payload.stone_uid &&
		index < payload.group_size &&
		critical_operation_id_derive(parent.operation_id, 0x5a544132,
					     payload.participant_pids[index], &id) &&
		epic_command_build(award, id,
				   { payload.participant_pids[index], payload.awards[index].amount,
				     payload.prepared_delivery ?
					     epic_reason_type::divine_zone_award :
					     epic_reason_type::zone_award,
				     0, payload.zone_number },
				   UINT64_MAX, critical_source_site::zone_event,
				   critical_deadline_class::interactive);
	if (built)
		award->accepted_at_usec = parent.accepted_at_usec;
	return built;
}

bool zone_touch_command_encode_result(const zone_touch_result &result,
				      std::array<uint8_t, ZONE_TOUCH_RESULT_BYTES> *encoded)
{
	critical_command command = {};
	critical_operation_id operation = {};
	operation.bytes[0] = 1;
	zone_touch_payload projection = result;
	projection.artifact_deliveries.clear(); // Descriptor history is in the child receipts.
	if (!encoded || !zone_touch_command_build(&command, operation, projection))
		return false;
	std::vector<uint8_t> bytes;
	append_le<uint16_t>(&bytes, command.payload_version);
	append_le<uint16_t>(&bytes, static_cast<uint16_t>(command.payload.size()));
	bytes.insert(bytes.end(), command.payload.begin(), command.payload.end());
	for (size_t i = 0; i < result.group_size; ++i)
	{
		append_le<int64_t>(&bytes, result.balances[i]);
		append_le<uint64_t>(&bytes, result.revisions[i]);
	}
	if (result.prepared_delivery)
		for (size_t i = 0; i < result.group_size; ++i)
			append_le<uint64_t>(&bytes, result.previous[i]);
	if (result.prepared_delivery)
		bytes.insert(bytes.end(), result.parent_operation.bytes.begin(),
			     result.parent_operation.bytes.end());
	append_le<uint8_t>(&bytes, result.recovered_claim ? 1 : 0);
	if (bytes.size() > encoded->size())
		return false;
	encoded->fill(0);
	std::copy(bytes.begin(), bytes.end(), encoded->begin());
	return true;
}

bool zone_touch_command_decode_result(const uint8_t *encoded, size_t size,
				      zone_touch_result *result)
{
	if (!encoded || !result ||
	    (size != ZONE_TOUCH_RESULT_BYTES && size != ZONE_TOUCH_V2_RESULT_BYTES &&
	     size != ZONE_TOUCH_LEGACY_RESULT_BYTES))
		return false;
	*result = {};
	const uint8_t *cursor = encoded;
	const uint8_t *end = encoded + size;
	uint16_t version = 1, payload_size = 0;
	if (size != ZONE_TOUCH_LEGACY_RESULT_BYTES)
	{
		if (!read_le(&cursor, end, &version) || !read_le(&cursor, end, &payload_size) ||
		    payload_size > static_cast<size_t>(end - cursor))
			return false;
	}
	else
	{
		// Legacy v1 used a compact payload padded to 88 bytes.
		uint16_t group = static_cast<uint16_t>(encoded[16] | (encoded[17] << 8));
		if (group > ZONE_TOUCH_MAX_PARTICIPANTS)
			return false;
		payload_size = static_cast<uint16_t>(25 + 4 * group);
	}
	critical_command command = {};
	command.type = critical_command_type::zone;
	command.payload_version = version;
	command.payload.assign(cursor, cursor + payload_size);
	cursor += payload_size;
	// Recover canonical keys from the prefix before validating the full command.
	const uint8_t *key_cursor = command.payload.data();
	const uint8_t *key_end = key_cursor + command.payload.size();
	uint32_t zone = 0, toucher = 0, stamp = 0;
	uint16_t group = 0;
	if (!read_le(&key_cursor, key_end, &zone) || !read_le(&key_cursor, key_end, &toucher) ||
	    !read_le(&key_cursor, key_end, &stamp) || !read_le(&key_cursor, key_end, &stamp) ||
	    !read_le(&key_cursor, key_end, &group) || group > ZONE_TOUCH_MAX_PARTICIPANTS)
		return false;
	for (size_t i = 0; i < group; ++i)
	{
		uint32_t pid = 0;
		if (!read_le(&key_cursor, key_end, &pid))
			return false;
		command.keys.push_back({ critical_entity_type::player, pid });
	}
	uint64_t uid = 0;
	uint32_t value = 0;
	uint16_t delta = 0;
	uint8_t reset = 0, record = 1;
	if (!read_le(&key_cursor, key_end, &value) || !read_le(&key_cursor, key_end, &delta) ||
	    !read_le(&key_cursor, key_end, &reset))
		return false;
	if (version >= 2 &&
	    (!read_le(&key_cursor, key_end, &uid) || !read_le(&key_cursor, key_end, &value) ||
	     !read_le(&key_cursor, key_end, &record)))
		return false;
	command.keys.push_back(record ? critical_entity_key{ critical_entity_type::zone, zone } :
					critical_entity_key{ critical_entity_type::item, uid });
	std::sort(command.keys.begin(), command.keys.end(), critical_entity_key_less);
	if (!zone_touch_command_decode_payload(command, result))
		return false;
	if (size != ZONE_TOUCH_LEGACY_RESULT_BYTES)
	{
		for (size_t i = 0; i < result->group_size; ++i)
			if (!read_le(&cursor, end, &result->balances[i]) ||
			    !read_le(&cursor, end, &result->revisions[i]))
				return false;
		if (result->prepared_delivery)
			for (size_t i = 0; i < result->group_size; ++i)
				if (!read_le(&cursor, end, &result->previous[i]))
					return false;
		if (result->prepared_delivery)
		{
			if (static_cast<size_t>(end - cursor) <
			    result->parent_operation.bytes.size())
				return false;
			std::copy_n(cursor, result->parent_operation.bytes.size(),
				    result->parent_operation.bytes.begin());
			cursor += result->parent_operation.bytes.size();
		}
		uint8_t recovered = 0;
		if (!read_le(&cursor, end, &recovered) || recovered > 1)
			return false;
		result->recovered_claim = recovered;
	}
	return std::all_of(cursor, end, [](uint8_t byte) { return byte == 0; });
}

bool divine_epic_delivery_from_zone(const critical_operation_id &operation,
				    const zone_touch_result &result, size_t index,
				    divine_epic_delivery *delivery)
{
	if (!delivery || !result.prepared_delivery || index >= result.group_size)
		return false;
	divine_epic_delivery next;
	next.operation_id = operation;
	next.pid = result.participant_pids[index];
	next.sequence = result.revisions[index];
	next.previous = result.previous[index];
	next.boon_id = result.awards[index].boon_id;
	next.amount = result.awards[index].amount;
	next.prepared_at = result.touched_at;
	next.base = result.awards[index].base;
	next.zone = true;
	next.zone_number = result.zone_number;
	next.stone_level = result.stone_level;
	next.errand = result.awards[index].errand;
	next.flags = result.awards[index].flags;
	next.artifact_intents = result.artifact_intents;
	if (!divine_epic_delivery_valid(next))
		return false;
	*delivery = next;
	return true;
}
