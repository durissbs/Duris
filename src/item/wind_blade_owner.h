#ifndef DURIS_WIND_BLADE_OWNER_H
#define DURIS_WIND_BLADE_OWNER_H

#include "core/structs.h"
#include "core/utils.h"
#include <string>

extern P_index obj_index;

// The action description persists with STRUNG_DESC3, unlike a runtime owner pointer.
inline std::string wind_blade_owner_token(long pid)
{
	return "wind-blade-owner-" + std::to_string(pid);
}

inline bool wind_blade_use_allowed(P_char ch, P_obj obj)
{
	if (!obj || OBJ_VNUM(obj) != 98)
		return true;
	return ch && IS_PC(ch) && GET_PID(ch) > 0 && obj->action_description &&
	       wind_blade_owner_token(GET_PID(ch)) == obj->action_description;
}

#endif
