#ifndef DURIS_NAMED_SETS_H
#define DURIS_NAMED_SETS_H

#include <cstddef>
#include <string>

struct named_set_definition
{
	int zone;
	int proc_spells[3][2]; // Matching pieces, effect ID; unused tiers are zero.
};

extern const named_set_definition named_sets[];
extern const size_t named_set_count;

// Group the three Ceothia producers without changing stored item origins.
inline int named_set_family_zone(int zone)
{
	return zone == 811 || zone == 814 ? 808 : zone;
}

bool named_set_effect_supported(int effect);
bool validate_named_sets();
std::string named_set_bonuses(int zone);

#endif
