#include "economy/divine_trade_runtime.h"

/*****************************************************
 * ship_cargo.c
 *
 * Ship trade goods: the commodity market
 *****************************************************/

/*
 * OVERVIEW -- where this file sits in the ship system
 * ---------------------------------------------------
 * The economy behind merchant shipping.  This file owns the *prices*; it does
 * not own the buying and selling.  The player-facing "buy cargo" / "sell
 * cargo" commands, and the customs inspection that catches contraband, all
 * live in ship_shop.c and call in here for a number.
 *
 * The trade game in one paragraph
 * -------------------------------
 * There are NUM_PORTS ports, and each produces exactly one cargo commodity
 * and one contraband commodity -- so "port index" and "commodity index" are
 * the same number space throughout this file, which is why you keep seeing
 * `[location][type]` pairs.  A port sells its own goods cheaply and pays well
 * for other ports' goods; how well depends on cargo_location_mod[], a
 * hand-tuned matrix of appetites.  Profit is the spread between the two, so
 * knowing which runs pay is the whole skill of the merchant game.
 *
 * The three market matrices
 * -------------------------
 *   ship_cargo_market_mod[port][type]          live cargo multipliers
 *   ship_contra_market_mod[port][type]         live contraband multipliers
 *   ship_cargo_market_mod_delayed[port][type]  the lagged copy players see
 *
 * The diagonal ([p][p]) is a port trading its own commodity; everything else
 * is one port trading another's.  Two forces move these numbers:
 *
 *   adjust_ship_market()  a player trade nudges one cell -- buying pushes the
 *                         price up, selling pushes it down, scaled by volume.
 *   adjust_cargo_market() a periodic drift pulls every cell back towards
 *                         neutral, faster the further it has strayed.
 *
 * The delayed matrix exists so ordinary players cannot trade on a price move
 * the instant it happens: they are shown a copy refreshed on its own timer
 * (update_delayed_cargo_prices()).  Immortals see live prices.  Contraband
 * has no delayed copy.
 *
 * Static data tables (all in this file)
 * -------------------------------------
 *   cargo_location_data[]  base cost of each port's cargo and contraband, and
 *                          the ship-frag reputation needed to buy the latter
 *   cargo_location_mod[]   each port's appetite for each other port's goods,
 *                          as a percentage; the heart of the trade game
 *   cargo_name[]           display names of the cargo commodities
 *   contra_name[]          display names of the contraband commodities
 * The port list itself (rooms and names) is ports[] in ship_variables.c.
 *
 * Money units
 * -----------
 * Every price function here returns COPPER, at 1000 copper to the platinum.
 * The display grids divide by 1000 to show platinum.
 *
 * Persistence
 * -----------
 * The market is saved through read_cargo() / write_cargo() to SQL tables.
 * There is a second path -- cargo_maintenance_snapshot() /
 * cargo_maintenance_complete() -- used when the periodic update is driven by
 * the maintenance subsystem rather than by the game loop; it hands the work
 * across as a flat array of int64 and is idempotent on retry.
 */

#include "core/prototypes.h"
#include "core/structs.h"
#include "net/comm.h"
#include "world/db.h"
#include "world/events.h"
#include "cmd/interp.h"
#include "core/utility.h"
#include "core/utils.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "world/graph.h"
#include "item/objmisc.h"
#include "ships/ships.h"
#include "ships/ship_cargo_transaction.h"
#include "economy/divine_trade_repository.h"
#include "persistence/critical_command_coordinator.h"
#include "magic/spells.h"
#include "sql/sql.h"
#include "sql/sql_async.h"
#include "sql/sql_player.h"
#include "world/timers.h"
#include <deque>
#include <new>

float ship_cargo_market_mod[NUM_PORTS][NUM_PORTS];
float ship_cargo_market_mod_delayed[NUM_PORTS][NUM_PORTS];
float ship_contra_market_mod[NUM_PORTS][NUM_PORTS];
static int cargo_maintenance_last_update;
static int cargo_maintenance_last_delayed_update;
static uint64_t cargo_maintenance_work_id;
static uint64_t trade_generation;
static size_t cargo_maintenance_value_count;
static int64_t cargo_maintenance_values[4 + NUM_PORTS * NUM_PORTS * 4];

/*
 * Keep a market modifier inside its configured band, ship.cargo.minPriceMod
 * to maxPriceMod, or the contraband pair.  An unset bound does not clamp.
 */
static float bound_market_mod(bool contraband, float modifier)
{
	const float low = get_property(
		contraband ? "ship.contraband.minPriceMod" : "ship.cargo.minPriceMod", 0.0);
	const float high = get_property(
		contraband ? "ship.contraband.maxPriceMod" : "ship.cargo.maxPriceMod", 1000.0);
	return BOUNDEDF(low, modifier, high);
}

// This matrix shows the base cost in platinum for each port's cargo/contraband,
// as well as the minimum number of ship frags required to be able to buy that
// type of contraband
const CargoData cargo_location_data[NUM_PORTS] = {
	//  Base cargo cost, Base contra cost, Required frags for contraband
	{ 42, 192, 150 }, { 46, 202, 150 }, { 40, 176, 100 }, { 56, 196, 150 }, { 36, 214, 200 },
	{ 44, 183, 100 }, { 38, 220, 200 }, { 52, 204, 150 }, { 48, 190, 150 }, { 69, 312, 250 },
};

// This is the matrix that shows each port's preference for the other ports' cargo. Number is percentage.
// Each value is the sailing distance printed by calculate_port_distances(), so the
// matrix is symmetric and longer runs pay more.
const int cargo_location_mod[NUM_PORTS][NUM_PORTS] = {
	//            Flann  Dalvik Menden Myrabo Torrha Sarmiz Storm  Venan' Thur'G Dera      MIN     MAX
	/*  Flann */ { 0, 254, 190, 214, 225, 311, 211, 249, 272, 267 }, // Menden  Sarmiz
	/* Dalvik */ { 254, 0, 286, 178, 235, 257, 275, 296, 201, 273 }, // Myrabo  Venan
	/* Menden */ { 190, 286, 0, 246, 271, 290, 179, 185, 297, 203 }, // Storm   Thur'G
	/* Myrabo */ { 214, 178, 246, 0, 273, 287, 290, 247, 239, 234 }, // Dalvik  Storm
	/* Torrha */ { 225, 235, 271, 273, 0, 308, 224, 254, 203, 294 }, // Thur'G  Sarmiz
	/* Sarmiz */ { 311, 257, 290, 287, 308, 0, 243, 276, 314, 238 }, // Dera    Thur'G
	/* Storm  */ { 211, 275, 179, 290, 224, 243, 0, 231, 271, 249 }, // Menden  Myrabo
	/* Venan' */ { 249, 296, 185, 247, 254, 276, 231, 0, 252, 165 }, // Dera    Dalvik
	/* Thur'G */ { 272, 201, 297, 239, 203, 314, 271, 252, 0, 292 }, // Dalvik  Sarmiz
	/* Dera   */ { 267, 273, 203, 234, 294, 238, 249, 165, 292, 0 } // Venan'  Torrha
	// Shortest route: Deramuth <-> Venan'Trut (165)
	// Longest route: Sarmiz'Duul <-> Thur'Gurax (314)
	// Num routes: 45, Average distance: 249
};

const char *cargo_name[NUM_PORTS] = {
	"&+LCured &+rMeats&N",	 "&+GExotic &+yFoods&N",
	"&+gPine &+LPitch&N",	 "&+CElven &+RWines&N",
	"&+LBulk &+yLumber&N",	 "&+LBlack&+WSteel &+wIngots&N",
	"&+LBulk Coal&N",	 "&+MSi&+mlk &+BCl&+Co&+Yth&N",
	"&+YCopper &+yIngots&N", "&+yDw&+Ya&+yrv&+Ye&+yn &+mMi&+Mthr&+mil&N"
};

const char *contra_name[NUM_PORTS] = {
	"&+gAncient &+LBooks &+gand &+yScrolls&N",
	"&+GExotic &+WHerbs&N",
	"&+GExotic &+COils&N",
	"&+CElvish &+BAntiquities&N",
	"&+GRare &+YMagical &+yComponents&N",
	"&+RRare &+MDyes&N",
	"&+LR&+woug&+Lh &+WD&+wi&+Wa&+wm&+Wo&+wn&+Wd&+ws&N",
	"&+LR&+woug&+Lh &+RR&+ru&+Rb&+ri&+Re&+rs&N",
	"&+mUnderdark &+MMithril&N",
	"&+WWhite Dragon &+rEggs&N",
};

/*
 * Return every market modifier -- cargo, contraband and the delayed copy --
 * to a neutral 1.0.  Used at boot before loading, and by the immortal
 * "world cargo reset" command.
 */
void reset_cargo()
{
	if (divine_trade_runtime_busy())
		return;
	// The trade generation names the durable market, not these values; a staff
	// reset must not make later saves, maintenance and trades look stale.
	for (int i = 0; i < NUM_PORTS; i++)
	{
		for (int j = 0; j < NUM_PORTS; j++)
		{
			ship_cargo_market_mod[i][j] = 1.0;
			ship_contra_market_mod[i][j] = 1.0;
			ship_cargo_market_mod_delayed[i][j] = 1.0;
		}
	}
}

/*
 * Boot the cargo market: neutralise it, then load the persisted modifiers
 * over the top and prime the maintenance timers.
 *
 * A failed load is logged and the neutral market is kept.
 */
void initialize_ship_cargo()
{
	reset_cargo();

	if (!read_cargo())
	{
		logit(LOG_SHIP, "Error reading market values from database!");
	}
	cargo_maintenance_last_update = get_timer("update_cargo");
	cargo_maintenance_last_delayed_update = get_timer("update_delayed_cargo_prices");
}

#define CARGO_MODS_QUERY "select type, port_id, cargo_type, modifier from ship_cargo_market_mods"

/* Apply one stored market modifier row. */
static void apply_cargo_mod(const char *type, const char *port, const char *cargo,
			    const char *stored_modifier)
{
	if (!type || !port || !cargo || !stored_modifier)
		return;
	int port_id = atoi(port);
	int cargo_type = atoi(cargo);
	float modifier = atof(stored_modifier);

	if (port_id < 0 || port_id >= NUM_PORTS || cargo_type < 0 || cargo_type >= NUM_PORTS ||
	    !isfinite(modifier) || modifier < 0.0f || modifier > 1000.0f)
	{
		logit(LOG_DEBUG, "read_cargo(): invalid cargo record: (%s, %d, %d, %f)", type,
		      port_id, cargo_type, modifier);
		return;
	}

	if (!strcmp(type, "CARGO"))
	{
		ship_cargo_market_mod[port_id][cargo_type] = bound_market_mod(false, modifier);
		ship_cargo_market_mod_delayed[port_id][cargo_type] =
			ship_cargo_market_mod[port_id][cargo_type];
	}
	else if (!strcmp(type, "CONTRABAND"))
	{
		ship_contra_market_mod[port_id][cargo_type] = bound_market_mod(true, modifier);
	}
}

/*
 * Load every market modifier from persistent storage into the live matrices.
 *
 * Both backends validate each record before applying it -- port and commodity
 * indices in range, the modifier finite and within [0, 1000] -- so a bad row
 * is skipped rather than corrupting the market.  The delayed matrix is seeded
 * from the same values.
 *
 * Returns FALSE on a backend failure, in which case the live market is left
 * as it was.
 */
int read_cargo()
{
	uint64_t generation = 0;
	if (!divine_trade_sql_generation(DB, &generation, false))
	{
		logit(LOG_DEBUG, "read_cargo(): market generation query failed!");
		return FALSE;
	}
	if (!qry("%s", CARGO_MODS_QUERY))
	{
		logit(LOG_DEBUG, "read_cargo(): cargo query failed!");
		return FALSE;
	}

	MYSQL_RES *res = mysql_store_result(DB);
	if (!res)
		return FALSE;

	MYSQL_ROW row;
	while ((row = mysql_fetch_row(res)))
		apply_cargo_mod(row[0], row[1], row[2], row[3]);

	mysql_free_result(res);
	trade_generation = generation;
	return TRUE;
}

/*
 * Persist the current market: both modifier matrices, plus a denormalised
 * price table for out-of-game reporting.
 *
 * One writer job replaces both tables, in one transaction.
 */
int write_cargo()
{
	std::string cargo_prices =
		"insert into ship_cargo_prices (type, port_id, cargo_type, price) values ";
	std::string contraband_prices = cargo_prices;
	std::string cargo_mods =
		"insert into ship_cargo_market_mods (type, port_id, cargo_type, modifier) values ";
	std::string contraband_mods = cargo_mods;
	for (int port = 0; port < NUM_PORTS; port++)
	{
		for (int type = 0; type < NUM_PORTS; type++)
		{
			const char *comma = port || type ? "," : "";
			int price = port == type ? cargo_sell_price(port) :
						   cargo_buy_price(port, type);
			cargo_prices +=
				sql_format("%s('CARGO', %d, %d, %d)", comma, port, type, price);
			const int contra_price = port == type ? contra_sell_price(port) :
								contra_buy_price(port, type);
			contraband_prices += sql_format("%s('CONTRABAND', %d, %d, %d)", comma, port,
							type, contra_price);
			cargo_mods += sql_format("%s('CARGO', %d, %d, %f)", comma, port, type,
						 ship_cargo_market_mod[port][type]);
			contraband_mods += sql_format("%s('CONTRABAND', %d, %d, %f)", comma, port,
						      type, ship_contra_market_mod[port][type]);
		}
	}
	std::vector<std::string> statements{ "delete from ship_cargo_market_mods",
					     "delete from ship_cargo_prices",
					     cargo_prices,
					     contraband_prices,
					     cargo_mods,
					     contraband_mods };
	const uint64_t captured_generation = trade_generation;
	return sql_queue_work(
		[statements = std::move(statements), captured_generation](MYSQL *connection)
		{
			uint64_t stored = 0;
			if (!divine_trade_sql_generation(connection, &stored, true))
				return mysql_errno(connection) ? mysql_errno(connection) :
								 static_cast<unsigned>(EILSEQ);
			if (stored != captured_generation)
				return 0U; // Obsolete full-market capture must not erase a committed trade.
			for (const auto &statement : statements)
				if (mysql_real_query(connection, statement.data(),
						     statement.size()))
					return mysql_errno(connection);
			return 0U;
		});
}

/*
- ship.cargo.autoSellAdjustMod
- ship.cargo.autoBuyAdjustMod
- ship.cargo.minPriceMod
- ship.cargo.maxPriceMod
- ship.contraband.autoSellAdjustMod
- ship.contraband.autoBuyAdjustMod
- ship.contraband.minPriceMod
- ship.contraband.maxPriceMod

ship.cargo.autoSellAdjustRate=0.05
ship.cargo.autoBuyAdjustRate=0.05
ship.cargo.sellPriceMod=1.0
ship.cargo.buyPriceMod=1.0
ship.contraband.autoSellAdjustRate=0.05
ship.contraband.autoBuyAdjustRate=0.05
ship.contraband.sellPriceMod=1.0
ship.contraband.buyPriceMod=1.0
*/

/*
 * Drift every market modifier back towards its configured neutral value.
 *
 * The correction is proportional to how far the modifier has strayed, so a
 * badly distorted route recovers fast and a nearly neutral one barely moves;
 * this is what stops a single trader permanently flattening a route.  The
 * diagonal (a port trading its own commodity) uses the sell-side rates and
 * everything else the buy-side rates.
 *
 * All four rates and both neutral points are runtime properties -- see the
 * ship.cargo.* / ship.contraband.* block above.
 */
static void adjust_cargo_market()
{
	int i, j;

	// all mods auto-balance to 1.0 with time, the farther it from 1.0, the faster it changes
	for (i = 0; i < NUM_PORTS; i++)
	{
		for (j = 0; j < NUM_PORTS; j++)
		{
			if (i == j)
			{
				float cargo_sell_mod = get_property("ship.cargo.sellPriceMod", 1.0);
				if (ship_cargo_market_mod[i][j] < cargo_sell_mod)
				{
					ship_cargo_market_mod[i][j] = MAX(
						cargo_sell_mod,
						ship_cargo_market_mod[i][j] +
							(cargo_sell_mod -
							 ship_cargo_market_mod[i][j] + 0.1) *
								get_property(
									"ship.cargo.autoSellAdjustRate",
									0.05));
				}
				if (ship_cargo_market_mod[i][j] > cargo_sell_mod)
				{
					ship_cargo_market_mod[i][j] = MIN(
						cargo_sell_mod,
						ship_cargo_market_mod[i][j] -
							(ship_cargo_market_mod[i][j] -
							 cargo_sell_mod + 0.1) *
								get_property(
									"ship.cargo.autoSellAdjustRate",
									0.05));
				}

				float contra_sell_mod =
					get_property("ship.contraband.sellPriceMod", 1.0);
				if (ship_contra_market_mod[i][j] < contra_sell_mod)
				{
					ship_contra_market_mod[i][j] = MAX(
						contra_sell_mod,
						ship_contra_market_mod[i][j] +
							(contra_sell_mod -
							 ship_contra_market_mod[i][j] + 0.1) *
								get_property(
									"ship.contraband.autoSellAdjustRate",
									0.05));
				}
				if (ship_contra_market_mod[i][j] > contra_sell_mod)
				{
					ship_contra_market_mod[i][j] = MIN(
						contra_sell_mod,
						ship_contra_market_mod[i][j] -
							(ship_contra_market_mod[i][j] -
							 contra_sell_mod + 0.1) *
								get_property(
									"ship.contraband.autoSellAdjustRate",
									0.05));
				}
			}
			else
			{
				float cargo_buy_mod = get_property("ship.cargo.buyPriceMod", 1.0);
				if (ship_cargo_market_mod[i][j] < cargo_buy_mod)
				{
					ship_cargo_market_mod[i][j] = MAX(
						cargo_buy_mod,
						ship_cargo_market_mod[i][j] +
							(cargo_buy_mod -
							 ship_cargo_market_mod[i][j] + 0.1) *
								get_property(
									"ship.cargo.autoBuyAdjustRate",
									0.05));
				}
				if (ship_cargo_market_mod[i][j] > cargo_buy_mod)
				{
					ship_cargo_market_mod[i][j] = MIN(
						cargo_buy_mod,
						ship_cargo_market_mod[i][j] -
							(ship_cargo_market_mod[i][j] -
							 cargo_buy_mod + 0.1) *
								get_property(
									"ship.cargo.autoBuyAdjustRate",
									0.05));
				}

				float contra_buy_mod =
					get_property("ship.contraband.buyPriceMod", 1.0);
				if (ship_contra_market_mod[i][j] < contra_buy_mod)
				{
					ship_contra_market_mod[i][j] = MAX(
						contra_buy_mod,
						ship_contra_market_mod[i][j] +
							(contra_buy_mod -
							 ship_contra_market_mod[i][j] + 0.1) *
								get_property(
									"ship.contraband.autoBuyAdjustRate",
									0.05));
				}
				if (ship_contra_market_mod[i][j] > contra_buy_mod)
				{
					ship_contra_market_mod[i][j] = MIN(
						contra_buy_mod,
						ship_contra_market_mod[i][j] -
							(ship_contra_market_mod[i][j] -
							 contra_buy_mod + 0.1) *
								get_property(
									"ship.contraband.autoBuyAdjustRate",
									0.05));
				}
			}
			/* A neutral point outside the band cannot pull a price out of it. */
			ship_cargo_market_mod[i][j] =
				bound_market_mod(false, ship_cargo_market_mod[i][j]);
			ship_contra_market_mod[i][j] =
				bound_market_mod(true, ship_contra_market_mod[i][j]);
		}
	}
}

/*
 * Run the periodic market drift and persist the result.
 *
 * Self-throttling: does nothing unless ship.cargo.update.secs has elapsed
 * since the last run, or `force` is true (the immortal "world cargo update"
 * command).  Also clears any pending maintenance snapshot, since the values
 * it captured are now stale.
 */
void update_cargo(bool force)
{
	if (divine_trade_runtime_busy())
		return;
	if (!force && !has_elapsed("update_cargo", get_property("ship.cargo.update.secs", 1800)))
		return;
	debug("update_cargo()");
	adjust_cargo_market();
	if (!write_cargo())
		logit(LOG_SHIP, "Error writing market values!");
	set_timer("update_cargo");
	cargo_maintenance_last_update = time(nullptr);
	cargo_maintenance_work_id = 0;
	cargo_maintenance_value_count = 0;
}

/*
 * update_cargo(false) -- the ordinary throttled tick.  Separate overload so
 * it can be used where a no-argument callback is wanted.
 */
void update_cargo()
{
	update_cargo(false);
}

/*
 * Copy the live cargo market into the delayed matrix that players are shown.
 *
 * Self-throttling on ship.cargo.updateDelayedPrices.secs.  This lag is the
 * whole point of the delayed matrix: players trade on prices up to an update
 * period old, so nobody can react to a market move the instant it happens.
 */
void update_delayed_cargo_prices()
{
	if (!has_elapsed("update_delayed_cargo_prices",
			 get_property("ship.cargo.updateDelayedPrices.secs", 1800)))
		return;

	debug("update_delayed_cargo_prices()");

	int i, j;

	for (i = 0; i < NUM_PORTS; i++)
	{
		for (j = 0; j < NUM_PORTS; j++)
		{
			ship_cargo_market_mod_delayed[i][j] = ship_cargo_market_mod[i][j];
		}
	}

	set_timer("update_delayed_cargo_prices");
	cargo_maintenance_last_delayed_update = time(nullptr);
}

/*
 * Per-minute market tick, called from the main game loop.
 *
 * Both halves are self-throttling -- they check their own timers and return
 * immediately when not yet due -- so calling this every minute is cheap.
 */
void cargo_activity()
{
	update_cargo();
	update_delayed_cargo_prices();
}

/*
 * Capture the work for one market-maintenance pass into a flat value array
 * that the maintenance subsystem can hand off and later confirm.
 *
 * Returns 0 when nothing is due yet or `capacity` is too small; otherwise
 * fills `values` and returns how many entries were written.  Repeating the
 * call with the same `work_id` replays the cached snapshot rather than
 * recomputing, so a retry cannot drift the market twice.
 *
 * Note that the drift and the delayed-price copy happen HERE, not in the
 * apply step -- the snapshot is the state after the update, and
 * cargo_maintenance_complete() only decides whether to keep the timestamps.
 */
size_t cargo_maintenance_snapshot(uint64_t work_id, int64_t *values, size_t capacity)
{
	if (divine_trade_runtime_busy())
		return 0;
	constexpr size_t required = 4 + NUM_PORTS * NUM_PORTS * 4;
	if (!values || capacity < required)
		return 0;
	if (cargo_maintenance_work_id == work_id && cargo_maintenance_value_count == required)
	{
		memcpy(values, cargo_maintenance_values, sizeof(cargo_maintenance_values));
		return required;
	}
	if (divine_trade_runtime_busy())
		return 0;
	if (critical_command_coordinator_is_fenced(
		    { critical_entity_type::system, DIVINE_TRADE_MARKET_KEY }, nullptr))
		return 0;
	const int now = time(nullptr);
	const bool cargo_due =
		now > cargo_maintenance_last_update + get_property("ship.cargo.update.secs", 1800);
	const bool delayed_due = now >
				 cargo_maintenance_last_delayed_update +
					 get_property("ship.cargo.updateDelayedPrices.secs", 1800);
	if (!cargo_due && !delayed_due)
		return 0;
	if (cargo_due)
		adjust_cargo_market();
	cargo_maintenance_values[0] = now;
	cargo_maintenance_values[1] = cargo_due ? 1 : 0;
	cargo_maintenance_values[2] = delayed_due ? 1 : 0;
	size_t offset = 3;
	for (int port = 0; port < NUM_PORTS; ++port)
		for (int type = 0; type < NUM_PORTS; ++type)
		{
			if (delayed_due)
				ship_cargo_market_mod_delayed[port][type] =
					ship_cargo_market_mod[port][type];
			cargo_maintenance_values[offset++] =
				port == type ? cargo_sell_price(port) : cargo_buy_price(port, type);
			cargo_maintenance_values[offset++] = port == type ?
								     contra_sell_price(port) :
								     contra_buy_price(port, type);
			cargo_maintenance_values[offset++] = static_cast<int64_t>(
				llround(ship_cargo_market_mod[port][type] * 1000000.0));
			cargo_maintenance_values[offset++] = static_cast<int64_t>(
				llround(ship_contra_market_mod[port][type] * 1000000.0));
		}
	cargo_maintenance_values[offset++] = static_cast<int64_t>(trade_generation);
	cargo_maintenance_work_id = work_id;
	cargo_maintenance_value_count = offset;
	memcpy(values, cargo_maintenance_values, sizeof(cargo_maintenance_values));
	return cargo_maintenance_value_count;
}

/*
 * Close out the maintenance pass identified by `work_id`.
 *
 * On success the "last updated" timestamps advance, so the next pass is not
 * due for another interval; on failure they are left alone and the work will
 * be offered again.  Either way the cached snapshot is dropped.  A `work_id`
 * that does not match the outstanding pass is ignored.
 */
void cargo_maintenance_complete(uint64_t work_id, bool success)
{
	if (work_id != cargo_maintenance_work_id)
		return;
	if (success)
	{
		if (cargo_maintenance_values[1])
			cargo_maintenance_last_update = cargo_maintenance_values[0];
		if (cargo_maintenance_values[2])
			cargo_maintenance_last_delayed_update = cargo_maintenance_values[0];
	}
	cargo_maintenance_work_id = 0;
	cargo_maintenance_value_count = 0;
}

/*
 * Log a matrix of sailing distances between every pair of ports, plus the
 * shortest, longest and average routes.
 *
 * A design tool: the numbers it prints are what cargo_location_mod[] in this
 * file was hand-tuned against, so re-run it after moving a port or changing
 * the sailable coastline and re-check that table.  Distances come from a
 * Dijkstra search over ship-navigable edges, not straight-line range.
 *
 * NOTE FOR MAINTAINERS: currently dormant -- nothing in the tree calls it.
 * It is kept because regenerating the distance matrix by hand is worse.
 */
void calculate_port_distances()
{
	logit(LOG_SHIP, "Calculating distances between ports...");

	char line[MAX_STRING_LENGTH];
	char buff[MAX_STRING_LENGTH];

	/*
	 * `line` is accumulated with strcat() throughout, so it has to start as
	 * a valid empty string -- strcat() onto uninitialised stack would read
	 * past whatever garbage happened to be there.  Every later reuse of the
	 * buffer resets it the same way.
	 */
	line[0] = '\0';
	strcat(line, "       ");

	for (int i = 0; i < NUM_PORTS; i++)
	{
		sprintf(buff, "%6s ", string(ports[i].loc_name).substr(0, 6).c_str());
		strcat(line, buff);
	}

	strcat(line, "MIN    MAX");

	logit(LOG_SHIP, "%s", line);
	line[0] = '\0';

	int global_min_route[3] = { 10000, 0, 0 };

	int global_max_route[3] = { 0, 0, 0 };

	float avg_distance = 0;
	int count = 0;

	for (int i = 0; i < NUM_PORTS; i++)
	{
		int min_port = 0;
		int min_dist = 10000;
		int max_port = 0;
		int max_dist = -1;

		sprintf(buff, "%6s ", string(ports[i].loc_name).substr(0, 6).c_str());
		strcat(line, buff);

		for (int j = 0; j < NUM_PORTS; j++)
		{
			if (i == j)
			{
				strcat(line, "     0,");
				continue;
			}

			vector<int> route;

			bool found_path = dijkstra(real_room0(ports[i].ocean_map_room),
						   real_room0(ports[j].ocean_map_room),
						   valid_ship_edge, route);

			if (found_path)
			{
				int dist = (int)route.size();
				dist = (dist + 250) / 2;

				if (dist < min_dist)
				{
					min_dist = dist;
					min_port = j;
				}
				else if (dist > max_dist)
				{
					max_dist = dist;
					max_port = j;
				}

				sprintf(buff, "%6d,", dist);
				strcat(line, buff);

				avg_distance += (float)dist;
				count++;
			}
			else
			{
				strcat(line, "     ? ");
			}
		}

		sprintf(buff, "%6s %6s", string(ports[min_port].loc_name).substr(0, 6).c_str(),
			string(ports[max_port].loc_name).substr(0, 6).c_str());
		strcat(line, buff);

		if (min_dist < global_min_route[0])
		{
			global_min_route[0] = min_dist;
			global_min_route[1] = i;
			global_min_route[2] = min_port;
		}
		else if (max_dist > global_max_route[0])
		{
			global_max_route[0] = max_dist;
			global_max_route[1] = i;
			global_max_route[2] = max_port;
		}

		logit(LOG_SHIP, "%s", line);
		line[0] = '\0';
	}

	logit(LOG_SHIP, "Shortest route: %s <-> %s (%d)", ports[global_min_route[1]].loc_name,
	      ports[global_min_route[2]].loc_name, global_min_route[0]);
	logit(LOG_SHIP, "Longest route: %s <-> %s (%d)", ports[global_max_route[1]].loc_name,
	      ports[global_max_route[2]].loc_name, global_max_route[0]);
	logit(LOG_SHIP, "Num routes: %d, Average distance: %d", count / 2,
	      (int)avg_distance / count);
}

/*
 * Price, in copper, that the port at `location` charges for one crate of its
 * OWN cargo -- the buy-side price from the player's point of view.
 *
 * Base commodity cost scaled by the port's self-modifier, which
 * adjust_ship_market() pushes up every time someone buys here.
 *
 * `delayed` true reads the hourly-lagged copy of the market instead of the
 * live one; that is what ordinary players are shown, so they cannot trade on
 * price movements faster than the rest of the world sees them.  Immortals see
 * live prices.
 */
int cargo_sell_price(int location, bool delayed)
{
	// the port sells its own cargo at just base price * market mod
	if (delayed)
	{
		return (int)(1000 * cargo_location_data[location].base_cost_cargo *
			     ship_cargo_market_mod_delayed[location][location]);
	}
	else
	{
		return (int)(1000 * cargo_location_data[location].base_cost_cargo *
			     ship_cargo_market_mod[location][location]);
	}
}

/*
 * Price, in copper, that the port at `location` will PAY for one crate of
 * `type`'s cargo -- the sell-side price from the player's point of view.
 *
 * This is where the trade game lives: the payout scales with
 * cargo_location_mod[location][type], each port's appetite for each other
 * port's goods, so profit comes from knowing which runs pay.  Selling a
 * commodity back to the port that produces it fetches only half its list
 * price.
 *
 * `delayed` has the same meaning as in cargo_sell_price().
 */
int cargo_buy_price(int location, int type, bool delayed)
{
	if (location == type)
		return cargo_sell_price(location, delayed) * 0.5;
	// Adding a 1.5 multiplier for cargo being sold to account for gem mines. 01/04/2015
	if (delayed)
	{
		return (int)(1500 * cargo_location_data[type].base_cost_cargo *
			     (cargo_location_mod[location][type] / 100.0) *
			     ship_cargo_market_mod_delayed[location][type]);
	}
	else
	{
		return (int)(1500 * cargo_location_data[type].base_cost_cargo *
			     (cargo_location_mod[location][type] / 100.0) *
			     ship_cargo_market_mod[location][type]);
	}
}

/*
 * Price, in copper, that the port at `location` charges for one crate of its
 * own contraband.  The contraband mirror of cargo_sell_price(); contraband has
 * no delayed-price variant, so everyone sees the live market.
 */
int contra_sell_price(int location)
{
	// the port sells its own contraband at just base price * market mod
	return (int)(1000 * cargo_location_data[location].base_cost_contra *
		     ship_contra_market_mod[location][location]);
}

/*
 * Price, in copper, that the port at `location` will pay for one crate of
 * `type`'s contraband.  The contraband mirror of cargo_buy_price(), including
 * the half-price penalty for selling a commodity back to its source.
 */
int contra_buy_price(int location, int type)
{
	if (location == type)
		return contra_sell_price(location) * 0.5;
	else
		// Adding a 1.5 multiplier for cargo being sold to account for gem mines. 01/04/2015
		return (int)(1500 * cargo_location_data[type].base_cost_contra *
			     (cargo_location_mod[location][type] / 100.0) *
			     ship_contra_market_mod[location][type]);
}

/*
 * Move the market in response to a player trade, then persist it.
 *
 * `transaction` is SOLD_CARGO / BOUGHT_CARGO / SOLD_CONTRA / BOUGHT_CONTRA
 * -- named from the player's side, so SOLD_* pushes the price DOWN (the port
 * now has more of it) and BOUGHT_* pushes it UP.  `volume` is the number of
 * crates, and the move scales with it, so a big shipment moves the market
 * more than a small one.
 *
 * The four rates are runtime properties; contraband moves several times
 * further per crate than ordinary cargo.
 */
divine_trade_market_cell cargo_trade_prepare_cell(int transaction, int location, int type,
						  int volume, float before)
{
	const bool contra = transaction == SOLD_CONTRA || transaction == BOUGHT_CONTRA;
	float modifier = before < 0 ? (contra ? ship_contra_market_mod :
						ship_cargo_market_mod)[location][type] :
				      before;
	if (transaction == SOLD_CARGO)
		modifier *= 1.0 - get_property("ship.cargo.sellAdjustMod", 0.005) * volume;
	else if (transaction == BOUGHT_CARGO)
		modifier *= 1.0 + get_property("ship.cargo.buyAdjustMod", 0.003) * volume;
	else if (transaction == SOLD_CONTRA)
		modifier *= 1.0 - get_property("ship.contraband.sellAdjustMod", 0.025) * volume;
	else
		modifier *= 1.0 + get_property("ship.contraband.buyAdjustMod", 0.015) * volume;
	modifier = bound_market_mod(contra, modifier);
	const auto base = contra ? cargo_location_data[type].base_cost_contra :
				   cargo_location_data[type].base_cost_cargo;
	const int price =
		location == type ?
			static_cast<int>(1000 * base * modifier) :
			static_cast<int>(1500 * base *
					 (cargo_location_mod[location][type] / 100.0) * modifier);
	return { static_cast<uint8_t>(location), static_cast<uint8_t>(type),
		 contra ? divine_trade_goods::contraband : divine_trade_goods::cargo, modifier,
		 price };
}

void adjust_ship_market(int transaction, int location, int type, int volume)
{
	const auto after = cargo_trade_prepare_cell(transaction, location, type, volume);
	(after.goods == divine_trade_goods::cargo ?
		 ship_cargo_market_mod :
		 ship_contra_market_mod)[location][type] = after.modifier;
	ship_cargo_market_mod[location][type] =
		bound_market_mod(false, ship_cargo_market_mod[location][type]);
	ship_contra_market_mod[location][type] =
		bound_market_mod(true, ship_contra_market_mod[location][type]);

	if (!write_cargo())
	{
		logit(LOG_SHIP, "Error writing market values!");
	}
}

/*
 * Ship frags needed before a port will sell you contraband of `type`.
 * Smugglers have to be known before they are trusted.
 */
int required_ship_frags_for_contraband(int type)
{
	return cargo_location_data[type].required_frags;
}

/*
 * Whether `ship` is reputable enough to buy contraband of `type`.
 *
 * Two ways to qualify: enough ship frags outright, or a crew skilled enough
 * across all three disciplines to substitute for a reputation -- weighted
 * towards sailing, which is the hardest of the three to fake.
 */
bool can_buy_contraband(P_ship ship, int type)
{
	int frags = required_ship_frags_for_contraband(type);
	if (ship->frags >= frags)
		return true;
	if (ship->crew.sail_skill >= frags * 4 && ship->crew.guns_skill >= frags * 1 &&
	    ship->crew.rpar_skill >= frags * 2)
	{
		return true;
	}
	return false;
}

/*
 * Display name of cargo commodity `type`, with colour codes.  Returns "" for
 * an out-of-range type, so it is safe to call on an unset slot index.
 */
const char *cargo_type_name(int type)
{
	if (type < 0 || type >= NUM_PORTS)
		return "";

	return cargo_name[type];
}

/*
 * Display name of contraband commodity `type`, with colour codes.  Returns
 * "" for an out-of-range type.
 */
const char *contra_type_name(int type)
{
	if (type < 0 || type >= NUM_PORTS)
		return "";

	return contra_name[type];
}

/*
 * Print the full cargo price grid to `ch`: commodities down the side, ports
 * across the top.
 *
 * The diagonal is each port's own selling price (white); everything else is
 * what that port pays, coloured green when it beats the source port's asking
 * price -- i.e. when the run is profitable -- and red when it does not.
 *
 * Immortals see live prices; everyone else sees the hourly-delayed copy.
 */
void show_cargo_prices(P_char ch)
{
	char line[MAX_STRING_LENGTH];
	char buff[MAX_STRING_LENGTH];

	bool delayed = (bool)!IS_TRUSTED(ch);

	send_to_char(
		"&+y/--------------------------------------------------------------------------------------------\\\r\n",
		ch);

	line[0] = '\0';
	strcat(line, "&+y|&n                    ");

	// Port names
	for (int i = 0; i < NUM_PORTS; i++)
	{
		sprintf(buff, "%6s ", string(ports[i].loc_name).substr(0, 6).c_str());
		strcat(line, buff);
	}
	strcat(line, " &+y|\r\n");
	send_to_char(line, ch);

	for (int type = 0; type < NUM_PORTS; type++)
	{
		line[0] = '\0';

		sprintf(buff, "&+y| %s ", pad_ansi(cargo_type_name(type), 18).c_str());
		strcat(line, buff);

		for (int port = 0; port < NUM_PORTS; port++)
		{
			if (type == port)
			{
				// show sell price
				sprintf(buff, "&+W%6.2f",
					(float)cargo_sell_price(port, delayed) / 1000);
			}
			else if (cargo_buy_price(port, type, delayed) >
				 cargo_sell_price(type, delayed))
			{
				sprintf(buff, "&+g%6.2f",
					(float)cargo_buy_price(port, type, delayed) / 1000);
			}
			else if (cargo_buy_price(port, type, delayed) <
				 cargo_sell_price(type, delayed))
			{
				sprintf(buff, "&+r%6.2f",
					(float)cargo_buy_price(port, type, delayed) / 1000);
			}
			else
			{
				sprintf(buff, "%6.2f",
					(float)cargo_buy_price(port, type, delayed) / 1000);
			}

			strcat(line, pad_ansi(buff, 6).c_str());
			strcat(line, " ");
		}

		strcat(line, " &+y|\r\n");
		send_to_char(line, ch);
	}

	send_to_char(
		"&+y|                                                                                            &+y|\r\n",
		ch);
	send_to_char(
		"&+y| &nAll prices in platinum per crate, and are current within the last hour.                    &+y|\r\n",
		ch);
	send_to_char(
		"&+y\\--------------------------------------------------------------------------------------------/\r\n",
		ch);
}

/*
 * Print the full contraband price grid to `ch`, in the same layout and with
 * the same colour convention as show_cargo_prices().  Contraband has no
 * delayed matrix, so these are always live prices.
 */
void show_contra_prices(P_char ch)
{
	char line[MAX_STRING_LENGTH];
	char buff[MAX_STRING_LENGTH];

	send_to_char(
		"&+yCurrent contraband market:\r\n"
		"&+y---------------------------------------------------------------------------------------------------------\r\n",
		ch);

	line[0] = '\0';
	strcat(line, "                          ");

	// Port names
	for (int i = 0; i < NUM_PORTS; i++)
	{
		sprintf(buff, "%7s ", string(ports[i].loc_name).substr(0, 7).c_str());
		strcat(line, buff);
	}
	strcat(line, "\r\n");
	send_to_char(line, ch);

	for (int type = 0; type < NUM_PORTS; type++)
	{
		line[0] = '\0';

		sprintf(buff, "%s ", pad_ansi(contra_type_name(type), 25).c_str());
		strcat(line, buff);

		for (int port = 0; port < NUM_PORTS; port++)
		{
			if (type == port)
			{
				// show sell price
				sprintf(buff, "&+W%7.2f", (float)contra_sell_price(port) / 1000);
			}
			else if (contra_buy_price(port, type) > contra_sell_price(type))
			{
				sprintf(buff, "&+g%7.2f",
					(float)contra_buy_price(port, type) / 1000);
			}
			else if (contra_buy_price(port, type) < contra_sell_price(type))
			{
				sprintf(buff, "&+r%7.2f",
					(float)contra_buy_price(port, type) / 1000);
			}
			else
			{
				sprintf(buff, "%7.2f", (float)contra_buy_price(port, type) / 1000);
			}

			strcat(line, pad_ansi(buff, 6).c_str());
			strcat(line, " ");
		}

		strcat(line, "\r\n");
		send_to_char(line, ch);
	}

	send_to_char("\r\nAll prices in platinum per crate.\r\n", ch);
}

/*
 * Special procedure for the immortal cargo-info item.
 *
 * Must be held, and only responds to immortals.  "look cargo" prints the
 * cargo price grid; "look ships" lists every ship in the game with its
 * location and status flags.  Returns TRUE when it handled the command.
 */
int ship_cargo_info_stick(P_obj obj, P_char ch, int cmd, char *arg)
{
	ShipVisitor svs;

	/*
	 check for periodic event calls
	 */
	if (cmd == CMD_SET_PERIODIC)
		return FALSE;

	if (!obj || !ch)
		return (FALSE);

	if (!OBJ_WORN_POS(obj, HOLD))
		return (FALSE);

	if (!(IS_TRUSTED(ch)))
		return (FALSE);

	if (arg && (cmd == CMD_LOOK))
	{
		if (isname(arg, "cargo"))
		{
			show_cargo_prices(ch);
			return TRUE;
		}
		if (isname(arg, "ships"))
		{
			act("&+yListing &+YALL ships &+yin game:&n", FALSE, ch, obj, obj, TO_CHAR);
			// LOOP through all ships
			for (bool fn = shipObjHash.get_first(svs); fn;
			     fn = shipObjHash.get_next(svs))
			{
				send_to_char_f(ch, "&+yShip:&+C %s&+y Owner: &+C%s ",
					       SHIP_NAME(svs), SHIP_OWNER(svs));
				send_to_char_f(ch, "&+yRoom: %s ", world[svs->location].name);
				if (SHIP_DOCKED(svs))
				{
					send_to_char_f(ch, "&+y | &+LDOCKED&+y");
				}
				if (SHIP_ANCHORED(svs))
				{
					send_to_char_f(ch, "&+y | &+YANCHORED&+y");
				}
				if (SHIP_IMMOBILE(svs))
				{
					send_to_char_f(ch, "&+y | &+rIMMOBILE&+y");
				}
				if (SHIP_SINKING(svs))
				{
					send_to_char_f(ch, "&+y | &+RSINKING&+y");
				}
				send_to_char_f(ch, "\n");
			}
			return TRUE;
		}
	}

	return FALSE;
}

/*
 * The immortal "world cargo" command.
 *
 * No argument prints both price grids.  "reload" re-reads the market from
 * storage, "reset" flattens every modifier to 1.0, "save" writes the current
 * market out, and "update" forces a drift tick that would otherwise wait for
 * its timer.
 */
void do_world_cargo(P_char ch, char *arg)
{
	if (!ch)
		return;
	if (arg && *arg && divine_trade_runtime_busy() &&
	    (is_abbrev(arg, "reload") || is_abbrev(arg, "reset") || is_abbrev(arg, "save") ||
	     is_abbrev(arg, "update")))
	{
		send_to_char("Cargo settlement is pending; retry after it completes.\r\n", ch);
		return;
	}

	if (!arg || !*arg)
	{
		show_cargo_prices(ch);
		send_to_char("\r\n", ch);
		show_contra_prices(ch);
	}
	else if (is_abbrev(arg, "reload"))
	{
		send_to_char("Reloading cargo mods from persistent storage...\r\n", ch);
		const uint64_t generation = trade_generation;
		sql_read_for(ch, CARGO_MODS_QUERY,
			     [generation](P_char actor, const sql_rows &rows)
			     {
				     if (divine_trade_runtime_busy() ||
					 trade_generation != generation)
				     {
					     send_to_char("Cargo changed during reload; retry.\r\n",
							  actor);
					     return;
				     }
				     for (const sql_row &row : rows)
					     apply_cargo_mod(row[0], row[1], row[2], row[3]);
			     });
	}
	else if (is_abbrev(arg, "reset"))
	{
		send_to_char("Resetting cargo mods...\r\n", ch);
		reset_cargo();
	}
	else if (is_abbrev(arg, "save"))
	{
		send_to_char("Writing cargo mods to persistent storage...\r\n", ch);
		if (!write_cargo())
			send_to_char("FAILED!\r\n", ch);
	}
	else if (is_abbrev(arg, "update"))
	{
		send_to_char("Updating cargo prices...\r\n", ch);
		update_cargo(true);
	}
}

uint64_t cargo_trade_generation()
{
	return trade_generation;
}

bool cargo_trade_market_available()
{
	return !cargo_maintenance_work_id && trade_generation != UINT64_MAX;
}

static bool cargo_trade_cells_valid(const std::vector<divine_trade_market_cell> &cells)
{
	for (const auto &cell : cells)
	{
		if (cell.port >= NUM_PORTS || cell.commodity >= NUM_PORTS ||
		    !std::isfinite(cell.modifier) || cell.modifier < 0 || cell.modifier > 1000 ||
		    (cell.goods != divine_trade_goods::cargo &&
		     cell.goods != divine_trade_goods::contraband))
			return false;
	}
	return true;
}

bool cargo_trade_reconcile(uint64_t committed_generation,
			   const std::vector<divine_trade_market_cell> &cells)
{
	if (!committed_generation || !cargo_trade_cells_valid(cells))
		return false;
	for (const auto &cell : cells)
		(cell.goods == divine_trade_goods::cargo ?
			 ship_cargo_market_mod :
			 ship_contra_market_mod)[cell.port][cell.commodity] = cell.modifier;
	trade_generation = committed_generation;
	return true;
}

bool cargo_trade_publish(uint64_t expected_generation,
			 const std::vector<divine_trade_market_cell> &cells)
{
	if (trade_generation != expected_generation || trade_generation == UINT64_MAX)
		return false;
	if (!cargo_trade_cells_valid(cells))
		return false;
	for (const auto &cell : cells)
		(cell.goods == divine_trade_goods::cargo ?
			 ship_cargo_market_mod :
			 ship_contra_market_mod)[cell.port][cell.commodity] = cell.modifier;
	++trade_generation;
	return true;
}

namespace
{
struct cargo_audit_pending
{
	std::string sql;
	time_t occurred_at;
	std::shared_ptr<sql_write_receipt> receipt;
};
std::deque<cargo_audit_pending> cargo_audit_queue;
constexpr size_t CARGO_AUDIT_LIMIT = 4096;
constexpr size_t CARGO_AUDIT_BATCH = 64;
time_t cargo_audit_retry_at = 0;
} // namespace

bool flush_racewar_cargo(bool drain)
{
	const time_t now = time(nullptr);
	size_t submitted = 0;
	for (auto entry = cargo_audit_queue.begin(); entry != cargo_audit_queue.end();)
	{
		if (entry->receipt)
		{
			if (!entry->receipt->finished.load(std::memory_order_acquire))
			{
				++entry;
				continue;
			}
			if (!entry->receipt->ok)
			{
				const auto stamp = static_cast<long long>(entry->occurred_at);
				const auto error = entry->receipt->error_code;
				logit(LOG_SHIP,
				      "racewar_cargo: outcome=write_unconfirmed occurred_at=%lld error=%u",
				      stamp, error);
				racewar_collector_gap("cargo_write_unconfirmed");
			}
			// An unknown commit must not be submitted again.
			entry = cargo_audit_queue.erase(entry);
			continue;
		}
		if (!drain && (submitted >= CARGO_AUDIT_BATCH || now < cargo_audit_retry_at))
			break;
		try
		{
			auto receipt = std::make_shared<sql_write_receipt>();
			const bool admitted = sql_queue_statements(
				{ racewar_collector_segment_sql(), entry->sql }, receipt);
			if (!admitted)
			{
				if (sql_async_booting())
				{
					logit(LOG_SHIP,
					      "racewar_cargo: outcome=boot_write_unconfirmed");
					racewar_collector_gap("cargo_boot_write");
					entry = cargo_audit_queue.erase(entry);
					continue;
				}
				cargo_audit_retry_at = now + 1;
				logit(LOG_SHIP, "racewar_cargo: outcome=queue_rejected_retained");
				break;
			}
			entry->receipt = std::move(receipt);
			++submitted;
			++entry;
		}
		catch (const std::bad_alloc &)
		{
			cargo_audit_retry_at = now + 1;
			logit(LOG_SHIP, "racewar_cargo: outcome=allocation_retry");
			break;
		}
	}
	if (drain && !cargo_audit_queue.empty())
		logit(LOG_SHIP, "racewar_cargo: outcome=unconfirmed_at_drain count=%zu",
		      cargo_audit_queue.size());
	return cargo_audit_queue.empty();
}

void record_cargo_trade(int pid, int racewar, int level, time_t occurred_at, int ship_id, bool sale,
			bool contraband, int commodity, int port, int crates, int64_t amount,
			int64_t cost_basis)
{
	if (pid <= 0 || commodity < 0 || commodity >= NUM_PORTS || port < 0 || port >= NUM_PORTS ||
	    crates <= 0)
		return;
	const auto stamp = static_cast<long long>(occurred_at);
	if (cargo_audit_queue.size() >= CARGO_AUDIT_LIMIT)
	{
		logit(LOG_SHIP, "racewar_cargo: outcome=capacity_gap occurred_at=%lld", stamp);
		racewar_collector_gap("cargo_capacity");
		return;
	}
	// Every fact is fixed now, so retries cannot pick up a later faction or level.
	constexpr char query[] =
		"INSERT INTO cargo_trade(occurred_at,pid,racewar,level,ship_id,action,goods,commodity,"
		"port,crates,amount_copper,cost_basis_copper) "
		"VALUES(FROM_UNIXTIME(%lld),%d,%d,%d,%d,%d,%d,%d,%d,%d,%lld,%lld)";
	const int action = sale ? 2 : 1;
	const int goods = contraband ? 2 : 1;
	const auto proceeds = static_cast<long long>(amount);
	const auto basis = static_cast<long long>(cost_basis);
	try
	{
		auto sql = sql_format(query, stamp, pid, racewar, level, ship_id, action, goods,
				      commodity, port, crates, proceeds, basis);
		cargo_audit_queue.push_back({ std::move(sql), occurred_at, {} });
	}
	catch (const std::bad_alloc &)
	{
		logit(LOG_SHIP, "racewar_cargo: outcome=allocation_gap occurred_at=%lld", stamp);
		racewar_collector_gap("cargo_allocation");
	}
}

time_t racewar_cargo_oldest_pending(void)
{
	time_t oldest = divine_trade_runtime_pending_since();
	for (const auto &entry : cargo_audit_queue)
		if (!oldest || entry.occurred_at < oldest)
			oldest = entry.occurred_at;
	return oldest;
}
