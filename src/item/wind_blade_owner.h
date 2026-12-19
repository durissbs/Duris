#ifndef DURIS_WIND_BLADE_OWNER_H
#define DURIS_WIND_BLADE_OWNER_H

#include "core/structs.h"
#include "core/utils.h"
#include "magic/spells.h"
#include <string>
#include <vector>
#include <algorithm>

extern P_index obj_index;

inline bool wind_blade_is(P_obj obj)
{
	return obj && obj_index && obj->R_num >= 0 && obj_index[obj->R_num].virtual_number == 98;
}

// The action description persists with STRUNG_DESC3, unlike a runtime owner pointer.
inline std::string wind_blade_owner_token(long pid)
{
	return "wind-blade-owner-" + std::to_string(pid);
}

inline bool wind_blade_pickup_owner(P_char ch, P_obj obj)
{
	return wind_blade_is(obj) && ch && IS_PC(ch) && ch->only.pc && GET_PID(ch) > 0 &&
	       obj->action_description &&
	       wind_blade_owner_token(GET_PID(ch)) == obj->action_description;
}

inline bool wind_blade_use_allowed(P_char ch, P_obj obj)
{
	if (!wind_blade_is(obj))
		return true;
	// The first packed spell identifies the durable Flail of Stars variant.
	return wind_blade_pickup_owner(ch, obj) &&
	       (obj->value[5] % 1000 != SPELL_COMET ||
		GET_SPEC(ch, CLASS_ETHERMANCER, SPEC_STARMAGUS));
}

// Reject malformed trees conservatively. Voluntary container storage is
// forbidden; old nested blades can still be removed by their creator.
inline bool wind_blade_tree_contains(P_obj root)
{
	if (!root)
		return false;
	if (!root->contains)
		return wind_blade_is(root);
	std::vector<P_obj> pending{ root }, seen;
	while (!pending.empty())
	{
		P_obj current = pending.back();
		pending.pop_back();
		if (std::find(seen.begin(), seen.end(), current) != seen.end() ||
		    wind_blade_is(current))
			return true;
		seen.push_back(current);
		for (P_obj child = current->contains; child; child = child->next_content)
		{
			if (std::find(seen.begin(), seen.end(), child) != seen.end() ||
			    std::find(pending.begin(), pending.end(), child) != pending.end())
				return true;
			pending.push_back(child);
		}
	}
	return false;
}

#endif
