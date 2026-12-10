#ifndef RACEWAR_ASSISTANCE_POLICY_H
#define RACEWAR_ASSISTANCE_POLICY_H

#include <algorithm>
#include <cstdint>
#include <limits>

namespace racewar_assistance
{
struct benefits
{
	int damage;
	int protection;
	int epics;
	int cargo;
	int repair;
};

// XP intentionally has no assistance multiplier.
constexpr benefits defaults(int tier)
{
	switch (tier)
	{
	case 1:
		return { 5, 5, 0, 0, 0 };
	case 2:
		return { 15, 10, 5, 10, 10 };
	case 3:
		return { 30, 20, 10, 15, 20 };
	case 4:
		return { 50, 30, 20, 25, 30 };
	default:
		return {};
	}
}

// Bartender rewards are fixed epic credits, not a percentage multiplier.
// Tier is signed (positive Good, negative Evil); callers pass zero whenever
// the adaptive grant is disabled, stale, unverified or from another season.
constexpr int faction_tier(int side, int signed_tier)
{
	if (side == 1 && signed_tier >= 1 && signed_tier <= 4)
		return signed_tier;
	if (side == 2 && signed_tier >= -4 && signed_tier <= -1)
		return -signed_tier;
	return 0;
}

constexpr int assisted_faction(int signed_tier)
{
	if (faction_tier(1, signed_tier))
		return 1;
	if (faction_tier(2, signed_tier))
		return 2;
	return 0;
}

constexpr int bartender_epics(int side, int signed_tier)
{
	switch (faction_tier(side, signed_tier))
	{
	case 1:
		return 30;
	case 2:
		return 35;
	case 3:
		return 40;
	case 4:
		return 50;
	default:
		return 25;
	}
}

constexpr int bartender_daily_cap = 8;
constexpr int bartender_min_level = 30;

// Must be evaluated under the account's transaction lock, using the number
// of previously credited completions on its UTC day, not a character cache.
// The durable reward path must independently reject staff and NPC actors.
constexpr int bartender_award(int accepted_level, int current_level, int side, int signed_tier,
			      int credited_today)
{
	if (accepted_level < bartender_min_level || current_level < bartender_min_level)
		return 0;
	if (credited_today < 0 || credited_today >= bartender_daily_cap)
		return 0;
	return bartender_epics(side, signed_tier);
}

enum class actor
{
	unknown,
	mortal,
	natural_npc,
	controlled_npc,
};

constexpr int scale(int amount, int percent)
{
	if (amount <= 0 || !percent)
		return amount;
	const int factor = 100 + std::clamp(percent, -100, 100);
	const auto result = static_cast<int64_t>(amount) * factor / 100;
	return static_cast<int>(std::clamp<int64_t>(result, 1, std::numeric_limits<int>::max()));
}

// Caller must resolve ownership, current season and fresh tier. Unknowns get nothing.
constexpr double damage(double amount, actor source, actor target, int source_side, int target_side,
			int assisted_side, int tier, benefits rates)
{
	if (amount <= 0 || (assisted_side != 1 && assisted_side != 2) || tier < 1 || tier > 4)
		return amount;
	if (source == actor::mortal && target == actor::natural_npc && source_side == assisted_side)
		return amount * (100 + std::clamp(rates.damage, 0, 50)) / 100;
	if (source == actor::natural_npc && target == actor::mortal && target_side == assisted_side)
		return amount * (100 - std::clamp(rates.protection, 0, 30)) / 100;
	return amount;
}

// Base already includes mandatory penalties, but not discretionary bonuses.
// Preserve the ordinary award even when it exceeds the combined cap.
enum class epic_source
{
	unknown,
	zone_pve,
	naval_npc_pve,
	bartender,
	other,
};

constexpr int epic_bonus(epic_source source, int base, int ordinary, int requested_percent,
			 int cap_percent)
{
	if (source != epic_source::zone_pve && source != epic_source::naval_npc_pve)
		return 0;
	if (base <= 0 || ordinary <= 0 || requested_percent <= 0 || cap_percent <= 0)
		return 0;
	const int64_t existing = std::max<int64_t>(0, static_cast<int64_t>(ordinary) - base);
	const int64_t room = static_cast<int64_t>(base) * cap_percent / 100 - existing;
	const int percent = std::min(requested_percent, 20);
	const int64_t requested = static_cast<int64_t>(base) * percent / 100;
	const int64_t headroom = std::numeric_limits<int>::max() - ordinary;
	const int64_t bonus = std::min({ room, requested, headroom });
	return static_cast<int>(std::max<int64_t>(0, bonus));
}

constexpr int cargo_price(int amount, int percent)
{
	return scale(amount, -std::clamp(percent, 0, 25));
}

constexpr int repair_price(int amount, int percent)
{
	return scale(amount, -std::clamp(percent, 0, 30));
}
} // namespace racewar_assistance

#endif
