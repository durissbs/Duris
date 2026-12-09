#include "combat/pvp_encounter_tracker.h"
#include <cassert>

int main()
{
	using namespace pvp_encounter;
	const participant a{ 1, 1, 40 }, b{ 2, 2, 40 }, c{ 3, 2, 40 }, d{ 4, 1, 40 };
	tracker t;
	unsigned closed = 0;
	auto sink = [&](const encounter &e)
	{
		++closed;
		assert(!e.fatal);
		assert(e.count == 2);
		return true;
	};
	assert(t.observe(0, 1000, a, b, 1, {}));
	assert(t.observe(50, 1050, a, c, 2, {}));
	t.death(51, d.pid, b.pid); // unrelated death
	t.expire(60, sink);
	assert(closed == 1);
	t.expire(110, [](const encounter &) { return false; });
	assert(closed == 1);
	t.expire(111, sink);
	assert(closed == 2);
	tracker group;
	assert(group.observe(0, 1000, a, b, 1, {}));
	assert(group.observe(1, 1001, d, b, 1, {}));
	assert(group.observe(50, 1050, a, b, 1, {}));
	group.death(51, a.pid, b.pid);
	group.expire(109, [](const encounter &) { assert(false); return true; });
	group.expire(110, [](const encounter &e) {
		assert(e.fatal && e.count == 3);
		return true;
	});
}
