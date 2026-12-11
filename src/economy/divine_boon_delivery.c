#include "economy/divine_boon_delivery.h"

#include "core/prototypes.h"
#include "core/utils.h"
#include "persistence/persistence_checkpoint.h"
#include "world/epic.h"
#include "world/zone_touch_command.h"

#include <algorithm>
#include <limits>
#include <map>
#include <new>

namespace
{
std::map<uint32_t, std::map<uint64_t, divine_epic_delivery>> pending;
// The watermark (plus one) for which a gap recovery was last requested, per pid.
std::map<uint32_t, uint64_t> recovery_requested;

bool effect_proof(const divine_epic_delivery &delivery)
{
	// A bartender award has no entity effects to prove.
	if (delivery.artifact_intents || delivery.quest)
		return true;
	uint64_t words[2] = {};
	for (size_t i = 0; i < delivery.operation_id.bytes.size(); ++i)
		words[i / 8] = (words[i / 8] << 8) | delivery.operation_id.bytes[i];
	persistence_alert(AVATAR, "divine_effects", "redacted", "none", "none", "legacy_unproven",
			  "operation=%llu:%llu sequence=%llu",
			  static_cast<unsigned long long>(words[0]),
			  static_cast<unsigned long long>(words[1]),
			  static_cast<unsigned long long>(delivery.sequence));
	return false; // Keep the original receipt; it cannot prove which entity effects were saved.
}

bool apply(P_char ch, const divine_epic_delivery &delivery)
{
	if (!ch || IS_NPC(ch) || GET_PID(ch) != static_cast<int>(delivery.pid) ||
	    !divine_epic_delivery_valid(delivery))
		return false;
	auto *pc = ch->only.pc;
	if (delivery.sequence <= pc->divine_boon_delivery_seq)
		return true;
	if (!effect_proof(delivery))
		return false;
	if (delivery.previous != pc->divine_boon_delivery_seq ||
	    pc->epics > std::numeric_limits<int64_t>::max() - delivery.amount)
		return false;
	// Level/achievement hooks can request saves while publishing. Hold those
	// captures until the balance, watermark and all recipient effects agree.
	pc->divine_boon_delivery_applying = true;
	// Immutable entity intents belong to the primary transaction, independently of login.
	pc->epics += delivery.amount;
	pc->epic_revision = std::max(pc->epic_revision, delivery.sequence);
	pc->divine_boon_delivery_seq = delivery.sequence;
	if (delivery.spill_blood)
		if (auto *task = get_epic_task(ch);
		    task && (task->modifier == SPILL_BLOOD || task->modifier == -SPILL_BLOOD))
			affect_remove(ch, task);
	if (delivery.zone)
	{
		zone_touch_result result;
		result.zone_number = delivery.zone_number;
		result.stone_level = delivery.stone_level;
		result.group_size = 1;
		result.participant_pids[0] = delivery.pid;
		result.awards[0] = { static_cast<int32_t>(delivery.amount), delivery.errand,
				     delivery.flags };
		epic_publish_stone_award(ch, result, 0);
	}
	else if (delivery.quest)
		epic_publish_quest_award(ch, static_cast<int>(delivery.amount));
	else
		epic_publish_pvp_award(ch, static_cast<int>(delivery.amount));
	pc->divine_boon_delivery_applying = false;
	mark_player_dirty_components(GET_PID(ch), PLAYER_COMPONENT_STATUS |
							  PLAYER_COMPONENT_AFFECTS |
							  PLAYER_COMPONENT_SKILLS);
	if (pc->divine_boon_delivery_ready)
		writeCharacter(ch, 1, NOWHERE);
	return true;
}

void publish_pending(P_char ch)
{
	if (!ch || IS_NPC(ch) || !ch->only.pc->divine_boon_delivery_ready)
		return;
	auto found = pending.find(static_cast<uint32_t>(GET_PID(ch)));
	if (found == pending.end())
		return;
	while (!found->second.empty())
	{
		auto next = found->second.begin();
		if (!apply(ch, next->second))
		{
			// An older receipt must arrive or be recovered first. A missed bartender
			// read is the one gap with no other publisher: ask once per watermark.
			const uint64_t watermark = ch->only.pc->divine_boon_delivery_seq;
			auto &asked = recovery_requested[found->first];
			if (next->second.previous > watermark && asked != watermark + 1)
			{
				asked = watermark + 1;
				world_quest_bartender_recover(found->first, watermark);
			}
			break;
		}
		found->second.erase(next);
	}
	if (found->second.empty())
	{
		recovery_requested.erase(found->first);
		pending.erase(found);
	}
}
}

bool divine_epic_delivery_from_bartender(const critical_operation_id &operation, uint32_t pid,
					 int64_t amount, uint64_t sequence, uint64_t previous,
					 int64_t occurred_at, divine_epic_delivery *delivery)
{
	divine_epic_delivery next;
	next.operation_id = operation;
	next.pid = pid;
	next.sequence = sequence;
	next.previous = previous;
	next.amount = amount;
	next.prepared_at = occurred_at;
	next.base = static_cast<double>(amount);
	next.quest = true;
	if (!delivery || !divine_epic_delivery_valid(next))
		return false;
	*delivery = next;
	return true;
}

void divine_boon_delivery_completed(const divine_epic_delivery &delivery)
{
	if (!divine_epic_delivery_valid(delivery))
		return;
	P_char ch = find_player_by_pid(delivery.pid);
	if (!ch || IS_NPC(ch))
		return; // The durable parent receipt is read by the next login.
	if (delivery.sequence <= ch->only.pc->divine_boon_delivery_seq)
		return;
	try
	{
		auto &waiting = pending[delivery.pid];
		if (waiting.size() >= DIVINE_EPIC_RECOVERY_MAX)
		{
			logit(LOG_STATUS,
			      "Divine epic delivery retained for reconnect: pending limit reached.");
			return;
		}
		waiting.emplace(delivery.sequence, delivery);
	}
	catch (const std::bad_alloc &)
	{
		logit(LOG_STATUS,
		      "Divine epic delivery retained for reconnect: insufficient memory.");
		return;
	}
	publish_pending(ch);
}

bool divine_boon_delivery_recover(P_char ch, const std::vector<divine_epic_delivery> &deliveries)
{
	if (!ch || IS_NPC(ch) || deliveries.size() > DIVINE_EPIC_RECOVERY_MAX)
		return false;
	uint64_t previous = ch->only.pc->divine_boon_delivery_seq;
	int64_t balance = ch->only.pc->epics;
	for (const auto &delivery : deliveries)
	{
		if (!divine_epic_delivery_valid(delivery) ||
		    delivery.pid != static_cast<uint32_t>(GET_PID(ch)))
			return false;
		if (delivery.sequence <= previous)
			continue;
		if (!effect_proof(delivery))
			return false;
		if (delivery.previous != previous || balance > INT64_MAX - delivery.amount)
			return false;
		previous = delivery.sequence;
		balance += delivery.amount;
	}
	for (const auto &delivery : deliveries)
		if (!apply(ch, delivery))
			return false;
	return true;
}

void divine_boon_delivery_player_ready(P_char ch)
{
	if (!ch || IS_NPC(ch))
		return;
	ch->only.pc->divine_boon_delivery_ready = true;
	publish_pending(ch);
}
