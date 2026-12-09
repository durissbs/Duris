#ifndef PVP_ENCOUNTER_TRACKER_H
#define PVP_ENCOUNTER_TRACKER_H

#include <array>
#include <cstdint>

namespace pvp_encounter
{
constexpr std::int64_t idle_seconds = 60;
constexpr std::size_t max_players = 64;
constexpr std::size_t max_encounters = 128;

struct participant
{
	std::uint32_t pid = 0;
	unsigned side = 0;
	unsigned level = 0;
	std::array<char, 64> name{};
};

struct encounter
{
	bool active = false;
	bool fatal = false;
	bool incomplete = false;
	std::int64_t started = 0;
	std::int64_t last = 0;
	int room_vnum = 0;
	std::array<char, 128> room{};
	std::array<participant, max_players> players{};
	std::size_t count = 0;

	bool contains(std::uint32_t pid) const noexcept
	{
		for (std::size_t i = 0; i < count; ++i)
			if (players[i].pid == pid)
				return true;
		return false;
	}

	void add(const participant &p) noexcept
	{
		if (contains(p.pid))
			return;
		if (count == players.size())
		{
			incomplete = true;
			return;
		}
		players[count++] = p;
	}
};

class tracker
{
	std::array<encounter, max_encounters> active_{};

public:
	template <class Sink> void expire(std::int64_t now, Sink sink)
	{
		for (auto &e : active_)
			if (e.active && now - e.last >= idle_seconds)
			{
				if (!e.incomplete)
					sink(e);
				e = {};
			}
	}

	// Observe real opposing participants, not the entire group roster.
	bool observe(std::int64_t now, const participant &a, const participant &b,
		     int room_vnum, const std::array<char, 128> &room) noexcept
	{
		if (!a.pid || !b.pid || a.pid == b.pid || a.side == b.side)
			return false;
		encounter *target = nullptr;
		encounter *empty = nullptr;
		for (auto &e : active_)
		{
			if (!e.active)
			{
				if (!empty)
					empty = &e;
				continue;
			}
			if (!e.contains(a.pid) && !e.contains(b.pid))
				continue;
			if (!target)
			{
				target = &e;
				continue;
			}
			if (e.started < target->started)
			{
				target->started = e.started;
				target->room = e.room;
				target->room_vnum = e.room_vnum;
			}
			target->fatal = target->fatal || e.fatal;
			target->incomplete = target->incomplete || e.incomplete;
			for (std::size_t i = 0; i < e.count; ++i)
				target->add(e.players[i]);
			e = {};
		}
		if (!target)
		{
			if (!empty)
				return false;
			target = empty;
			target->active = true;
			target->started = now;
			target->room_vnum = room_vnum;
			target->room = room;
		}
		target->last = now;
		target->add(a);
		target->add(b);
		return !target->incomplete;
	}

	void death(std::uint32_t pid) noexcept
	{
		for (auto &e : active_)
			if (e.active && e.contains(pid))
				e.fatal = true;
	}
};
} // namespace pvp_encounter

#endif
