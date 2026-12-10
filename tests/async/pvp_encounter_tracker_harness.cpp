#include "combat/pvp_encounter_tracker.h"
#include <cassert>

namespace
{
using namespace pvp_encounter;

unsigned closed = 0;

bool nonfatal(const encounter &e)
{
	++closed;
	assert(!e.fatal);
	assert(e.count == 2);
	return true;
}

bool retry(const encounter &)
{
	return false;
}

bool unexpected(const encounter &)
{
	assert(false);
	return true;
}

bool fatal(const encounter &e)
{
	assert(e.fatal && e.count == 3);
	return true;
}
} // namespace

int main()
{
	const participant a{ 1, 1, 40 };
	const participant b{ 2, 2, 40 };
	const participant c{ 3, 2, 40 };
	const participant d{ 4, 1, 40 };
	tracker t;
	assert(t.observe(0, 1000, a, b, 1, {}));
	assert(t.observe(50, 1050, a, c, 2, {}));
	t.death(51, d.pid, b.pid); // unrelated death
	t.expire(60, nonfatal);
	assert(closed == 1);
	t.expire(110, retry);
	assert(closed == 1);
	t.expire(111, nonfatal);
	assert(closed == 2);

	tracker group;
	assert(group.observe(0, 1000, a, b, 1, {}));
	assert(group.observe(1, 1001, d, b, 1, {}));
	assert(group.observe(50, 1050, a, b, 1, {}));
	group.death(51, a.pid, b.pid);
	group.expire(109, unexpected);
	group.expire(110, fatal);
}
