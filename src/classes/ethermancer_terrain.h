#ifndef DURIS_ETHERMANCER_TERRAIN_H
#define DURIS_ETHERMANCER_TERRAIN_H

#include "core/structs.h"
#include "magic/spells.h"

inline bool ether_terrain_active(const room_data &room, int spell)
{
	for (const auto *af = room.affected; af; af = af->next)
		if (af->type == spell)
			return true;
	return false;
}

#endif
