/****************************************************************************
 *
 *  File: racewar_assistance.h                                  Part of Duris
 *  Usage: Phase 3 adaptive faction assistance, runtime authority
 *
 *  Additions since 2025 by the Duris maintainers are public domain
 *    (Unlicense, see LICENSE)
 *
 ****************************************************************************/

#ifndef RACEWAR_ASSISTANCE_H
#define RACEWAR_ASSISTANCE_H

#include <cstdint>
#include <ctime>

#include "core/structs.h"
#include "world/racewar_assistance_policy.h"

// Which separately switched benefit a caller wants. Each has its own property
// racewar.assist.<name> under the global racewar.assist.enabled kill switch.
enum class racewar_benefit
{
	land,
	naval,
	epics,
	cargo,
	repair,
};

// Signed live tier (positive Good, negative Evil), zero unless enabled and fresh.
int racewar_assistance_signed_tier(void);
// The tier (1-4) `side` receives for `benefit`, zero when it receives nothing.
int racewar_assistance_tier(int side, racewar_benefit benefit);
// The percentage `ch` receives for one benefit: a mortal on the assisted side only.
racewar_assistance::benefits racewar_assistance_rates(P_char ch, racewar_benefit benefit);

// Land and naval PvE combat: scales damage between a mortal and a natural NPC.
double racewar_assistance_damage(P_char ch, P_char victim, double dam);

void racewar_assistance_refresh_event(P_char, P_char, P_obj, void *);
void racewar_assistance_staff(P_char ch, const char *argument);
// The benefits in force now, for every player: no scores, no thresholds.
void racewar_assistance_public(P_char ch);
const racewar_assistance_decision &racewar_assistance_current(void);
void racewar_assistance_set_for_tests(const racewar_assistance_decision &decision);

#endif
