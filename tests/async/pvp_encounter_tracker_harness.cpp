#include "combat/pvp_encounter_tracker.h"
#include <cassert>

int main()
{
	pvp_encounter::tracker tracker;
	const pvp_encounter::participant a{1, 1, 40, {}}, b{2, 2, 40, {}},
		c{3, 1, 40, {}}, d{4, 2, 40, {}};
	unsigned closed = 0;
	auto sink = [&](const pvp_encounter::encounter &e) {
		++closed;
		assert(e.count == 4);
		assert(e.fatal);
		assert(e.started == 0 && e.last == 40);
	};
	assert(tracker.observe(0, a, b, 1, {}));
	assert(tracker.observe(10, c, d, 2, {}));
	assert(tracker.observe(40, b, c, 1, {}));
	tracker.death(1);
	tracker.expire(99, sink);
	assert(closed == 0);
	tracker.expire(100, sink);
	assert(closed == 1);
	tracker.expire(200, sink);
	assert(closed == 1);
}
