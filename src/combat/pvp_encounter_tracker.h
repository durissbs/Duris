#ifndef PVP_ENCOUNTER_TRACKER_H
#define PVP_ENCOUNTER_TRACKER_H

#include <array>
#include <cstdint>

namespace pvp_encounter
{
constexpr std::int64_t idle_seconds = 60;
constexpr std::int64_t overlap_seconds = 5;
constexpr std::size_t max_players = 64;
constexpr std::size_t max_encounters = 128;
constexpr std::size_t max_edges = 128;

struct participant
{
	std::uint32_t pid = 0;
	unsigned side = 0;
	unsigned level = 0;
};

struct edge
{
	std::uint32_t a = 0, b = 0;
	std::int64_t last = 0;
	int room = 0;

	bool pair(std::uint32_t x, std::uint32_t y) const noexcept
	{
		return (a == x && b == y) || (a == y && b == x);
	}
	bool touches(std::uint32_t x, std::uint32_t y) const noexcept
	{
		return a == x || a == y || b == x || b == y;
	}
};

struct encounter
{
	bool active = false;
	bool fatal = false;
	bool incomplete = false;
	std::int64_t started = 0;
	std::int64_t last = 0;
	std::int64_t start_utc = 0;
	int room_vnum = 0;
	std::array<char, 128> room{};
	std::array<participant, max_players> players{};
	std::array<edge, max_edges> edges{};
	std::size_t count = 0, edge_count = 0;

	void add(const participant &p) noexcept
	{
		for (std::size_t i = 0; i < count; ++i)
			if (players[i].pid == p.pid)
				return;
		if (count == players.size())
			incomplete = true;
		else
			players[count++] = p;
	}

	void add_edge(const edge &value) noexcept
	{
		for (std::size_t i = 0; i < edge_count; ++i)
			if (edges[i].pair(value.a, value.b))
			{
				if (edges[i].last <= value.last)
					edges[i] = value;
				return;
			}
		if (edge_count == edges.size())
			incomplete = true;
		else
			edges[edge_count++] = value;
	}

	bool matches(std::int64_t now, std::uint32_t a, std::uint32_t b, int room) const noexcept
	{
		for (std::size_t i = 0; i < edge_count; ++i)
		{
			const auto &e = edges[i];
			if (e.pair(a, b) && now - e.last < idle_seconds)
				return true;
			if (e.room == room && now - e.last <= overlap_seconds && e.touches(a, b))
				return true;
		}
		return false;
	}
};

class tracker
{
	std::array<encounter, max_encounters> active_{};

    public:
	template <class Sink> void expire(std::int64_t now, Sink sink)
	{
		for (auto &e : active_)
			if (e.active && now - e.last >= idle_seconds && sink(e))
				e = {};
	}

	bool observe(std::int64_t now, std::int64_t utc, const participant &a, const participant &b,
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
			if (!e.matches(now, a.pid, b.pid, room_vnum))
				continue;
			if (!target)
			{
				target = &e;
				continue;
			}
			if (e.started < target->started)
			{
				target->started = e.started;
				target->start_utc = e.start_utc;
				target->room = e.room;
				target->room_vnum = e.room_vnum;
			}
			target->fatal = target->fatal || e.fatal;
			target->incomplete = target->incomplete || e.incomplete;
			for (std::size_t i = 0; i < e.count; ++i)
				target->add(e.players[i]);
			for (std::size_t i = 0; i < e.edge_count; ++i)
				target->add_edge(e.edges[i]);
			e = {};
		}
		if (!target)
		{
			if (!empty)
				return false;
			target = empty;
			target->active = true;
			target->started = now;
			target->start_utc = utc;
			target->room_vnum = room_vnum;
			target->room = room;
		}
		target->last = now;
		target->add(a);
		target->add(b);
		target->add_edge({ a.pid, b.pid, now, room_vnum });
		return !target->incomplete;
	}

	void death(std::int64_t now, std::uint32_t killer, std::uint32_t victim) noexcept
	{
		for (auto &e : active_)
			if (e.active)
				for (std::size_t i = 0; i < e.edge_count; ++i)
					if (e.edges[i].pair(killer, victim) &&
					    now - e.edges[i].last < idle_seconds)
						e.fatal = true;
	}

	void invalidate() noexcept
	{
		for (auto &e : active_)
			if (e.active)
				e.incomplete = true;
	}
};
} // namespace pvp_encounter

#endif
