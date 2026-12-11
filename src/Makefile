# Makefile for Project Duris!

SHELL = /bin/sh

CC	= g++
DEBUG	= -ggdb3
#LDFLAGS	= -ggdb3

HARDENING_FLAGS = -D_FORTIFY_SOURCE=3 -fstack-protector-strong -fstack-clash-protection
WARNING_FLAGS = -Wall -Wextra -Wpedantic -Werror \
	-Wformat=2 -Wformat-overflow=2 -Wformat-truncation=2 \
	-Wnull-dereference -Wduplicated-cond -Wduplicated-branches -Wlogical-op \
	-Wimplicit-fallthrough=5 -Walloca -Wvla -Wdate-time -Wundef \
	-Wshadow=compatible-local -Wcast-align=strict -Wstringop-overflow=4 \
	-Warray-bounds=2 -Wstrict-overflow=2 -Wuse-after-free=3 \
	-Wwrite-strings -Wunused-parameter -Wunused-variable \
	-Wunused-but-set-variable -Wmissing-field-initializers -Wunused-function

# No legacy warning exceptions remain.  If a diagnostic in one of the six
# categories above reappears, resolve it rather than reintroducing a -Wno- flag:
# see docs/guides/BUILDING.md ("Warning profile") and
# tests/async/test_compiler_warning_profile.py, which fails if one is added.

# EXTRA_CFLAGS / EXTRA_LDFLAGS are appended last so a wrapper such as
# scripts/build-san.sh can add instrumentation without discarding the warning
# profile or the feature defines below.
EXTRA_CFLAGS =
EXTRA_LDFLAGS =
# Microseconds per game pulse; empty keeps 250000 (config.h).
# tests/async/server_build_artifacts.py shortens it for the journeys' flat-file server,
# which has its own OBJDIR, so the default objects and dms_new never mix clocks.
TEST_PULSE_USEC =
PERSISTENCE_BACKEND ?= mariadb
BUILD_PROFILE ?= development

# A development build stays debuggable at -Og; a production build is optimised.
# The warning profile holds at both levels: -O2 follows values through inlined
# code and reports what -Og does not see, so `make test-all` builds both.
CFLAGS = -g -std=c++20 $(HARDENING_FLAGS) $(WARNING_FLAGS)
ifeq ($(BUILD_PROFILE),development)
CFLAGS += -Og -DTEST_MUD
else ifeq ($(BUILD_PROFILE),production)
CFLAGS += -O2
else
$(error BUILD_PROFILE must be development or production)
endif
ifneq ($(TEST_PULSE_USEC),)
ifneq ($(origin OBJDIR),command line)
$(error TEST_PULSE_USEC needs its own OBJDIR)
endif
CFLAGS += -DOPT_USEC=$(TEST_PULSE_USEC)
endif
CFLAGS += $(EXTRA_CFLAGS)
LDFLAGS += $(EXTRA_LDFLAGS)

ifneq ($(PERSISTENCE_BACKEND),mariadb)
$(error PERSISTENCE_BACKEND must be mariadb; the flat-file server backend has been removed)
endif
MYSQL_INCLUDES = -I/usr/include/mysql
MYSQL_LIBS = -lmysqlclient

#CFLAGS += -DCTF_MUD=1

INCLUDES	= -I. -I/usr/include/libxml2 $(MYSQL_INCLUDES)

GENERAL_LIBS    = -lm -lstdc++ -lz -lxml2 -lcrypt $(MYSQL_LIBS) -lgnutls -lssl -lcrypto -lcjson -lhiredis -lhiredis_ssl -lbsd -lcurl -pthread

# GENERAL_LIBS += -lcygipc
LIBS += $(GENERAL_LIBS)

# Keep every compiled artifact under the repository's bin/ tree.  Callers may
# override these paths for specialized builds, such as the sanitizer wrapper.
ROOT_DIR          := $(abspath ..)
BIN_ROOT          ?= $(ROOT_DIR)/bin
SERVER_BIN_DIR    ?= $(BIN_ROOT)/server
TOOL_BIN_DIR      ?= $(BIN_ROOT)/tools
OBJDIR            ?= $(BIN_ROOT)/objects/server/$(PERSISTENCE_BACKEND)/$(BUILD_PROFILE)
DMS_BINARY        ?= $(SERVER_BIN_DIR)/dms_new
PFILE_BINARY      ?= $(TOOL_BIN_DIR)/pfile
TELEMETRY_STATE_BINARY ?= $(TOOL_BIN_DIR)/telemetry-state
BACKEND_STAMP     := $(dir $(DMS_BINARY)).$(notdir $(DMS_BINARY))-backend
DEPFLAGS := -MMD -MP

# files that would be compiled as dynamic libs if USE_SHARED was defined
#    make sure that they are NOT included in ANY form in OBJS!!!
# The makefile will deal with compiling SH_LIBS as normal files
# if USE_SHARED isn't defined

SH_LIBS 	=

SHIP_SRCS = \
	ship_auto.c \
	ship_base.c \
	ship_cargo.c \
	ship_combat.c \
	ship_control.c \
	ship_identity.c \
	ship_npc.c \
	ship_npc_ai.c \
	ship_shop.c \
	ship_utils.c \
	ship_variables.c \

SHIP_OBJS = $(SHIP_SRCS:%.c=ships/%.o)

OBJS =  $(SHIP_OBJS) \
				 item/item_actions.o \
				 item/item_value.o \
				 item/item_value_runtime.o \
				 item/item_value_procs.o \
				 item/item_removal_audit.o \
				 item/legacy_object_identity.o \
				 item/native_artifact_actions.o \
				 item/tsunami_actions.o \
				 item/ioun_actions.o \
				 item/necroplasm_actions.o \
				 item/sword_actions.o \
				 item/studio_ability_model.o \
				 item/studio_abilities.o \
				 item/weapon_actions.o \
				 item/device_actions.o \
				 item/wonder_actions.o \
				 item/artifact_mana.o \
				 item/artifact_mana_model.o \
				 item/artifact_mana_runtime.o \
				 item/artifact_mana_store.o \
				 magic/magic.o \
				 world/achievements.o \
				 account/account.o \
				 account/racewar_admission.o \
				 account/password_hash.o \
				 account/password_async.o \
				 account/account_recovery.o \
				 account/account_recovery_nanny.o \
				 account/account_reward.o \
				 account/account_reward_snapshot.o \
				 account/account_reward_config.o \
				 world/hardcore_config.o \
				 account/creation_availability_config.o \
				 account/login_mode_banner.o \
				 account/pwipe_launch.o \
				 combat/frag_cap_config.o \
				 combat/frag_cap.o \
				 combat/frag_cap_repository.o \
				 combat/frag_cap_runtime.o \
				 cmd/actcomm.o \
				 cmd/actinf.o \
				 cmd/race.o \
				 cmd/class.o \
				 cmd/skills.o \
				 cmd/spells.o \
				 abilities/abilities.o \
				 cmd/actmove.o \
				 cmd/actnew.o \
				 cmd/actobj.o \
				 cmd/actoff.o \
				 cmd/divine_refusal_policy.o \
				 cmd/actoth.o cmd/color_command.o \
				 cmd/actset.o \
				 cmd/actwiz.o \
				 cmd/community_spellup.o \
				 net/ansi.o net/chat_presentation.o net/output_links.o net/mxp.o \
				 net/output_presentation.o \
				 net/output_style.o \
				 net/output_profiles.o \
				 specs/specs.ailvio.o \
				 guild/alliances.o \
				 mob/automatic_rules.o \
				 magic/affects.o \
				 world/falling.o \
				 world/falling_policy.o \
				 combat/arena.o \
				 guild/artifact.o \
				 guild/artifact_population.o \
				 guild/artifact_population_boot.o \
				 guild/artifact_population_repository.o \
				 guild/artifact_population_recovery.o \
				 guild/artifact_cache_codec.o \
				 economy/donation_event.o \
				 redis/redis_connection.o \
				 redis/redis_command_observability.o \
				 redis/redis_donation_runtime.o \
				 redis/redis_key_registry.o \
				 redis/redis_namespace.o \
				 world/world_recovery_codec.o \
				 world/generated_npc_state.o \
				 world/generated_npc_runtime.o \
				 redis/redis_donation_worker.o \
				 guild/assocs.o \
				 economy/auction_houses.o \
				 economy/auction_room_registry.o \
				 economy/collector_command.o \
				 economy/collector_codec.o \
				 economy/collector_policy.o \
				 economy/collector_config.o \
				 economy/collector_death_enrollment.o \
				 economy/collector_catalog_source.o \
				 economy/collector_catalog_cache.o \
				 economy/collector_maintenance.o \
				 economy/collector_listing_pipeline.o \
				 economy/collector_collection_preparation.o \
				 economy/collector_purchase_preparation.o \
				 economy/collector_expiry_preparation.o \
				 economy/collector_runtime.o \
				 economy/collector_presence.o \
				 economy/collector_service.o \
				 economy/collector_notification.o \
				 economy/collector_transaction.o \
				 economy/collector_repository.o \
				 classes/bard.o \
				 magic/beh_magic.o \
         magic/blispells.o \
				 cmd/boards.o \
				 economy/boon.o \
				 economy/divine_boon.o \
				 economy/divine_boon_repository.o \
				 economy/divine_boon_runtime.o \
				 economy/divine_boon_activity.o \
				 economy/divine_boon_commands.o \
				 economy/divine_boon_selection.o \
				 economy/divine_boon_delivery.o \
				 economy/divine_trade.o \
				 economy/divine_trade_command.o \
				 economy/divine_trade_repository.o \
                 economy/divine_trade_runtime.o \
				 combat/breath_weapons.o \
				 world/buildings.o \
         economy/cardgames.o \
         combat/chaos.o \
				combat/chaos_materials.o \
				combat/chaos_config.o \
				net/command_latency.o \
				 net/comm.o \
				 net/discord_bridge.o \
				 net/discord_petition.o \
				 persistence/copyover.o \
				 core/common.o \
				 world/condition.o \
				 core/constant.o \
				 combat/ctf.o \
				 combat/dam_mods.o \
				 world/db.o \
				 account/character_identity.o \
				 core/debug.o \
				 world/difficulty.o \
				 world/racial_pulse.o \
				 classes/disguise.o \
				 classes/drannak.o \
				 item/enhance.o \
				 economy/crafting.o \
				 economy/mining.o \
				 economy/mining_config.o \
				 item/random_equipment_config.o \
				 core/safe_format.o \
				 core/safe_io.o \
				 item/salvage.o \
				 item/material_rarity.o \
				 classes/dreadlord.o \
				 net/editor.o \
				 mob/encounters.o \
				 world/epic.o \
				 world/epic_bonus.o \
				 world/epic_bonus_state.o \
				 world/racewar_assistance.o \
				 world/bartender_settlement.o \
				 persistence/deferred_save_policy.o \
				 classes/epic_skills.o \
				 classes/ethermancer.o \
				 world/events.o \
				 world/event_names.o \
				 world/new_events.o \
				 world/nevent_periodic.o \
				 combat/training_dummy.o \
				 combat/attack_continuation.o \
				 combat/fight.o \
				 core/files.o \
				 combat/fraglist.o \
				 item/forge_items.o \
				 world/graph.o \
				 guild/group.o \
				 guild/guild.o \
				 guild/guildhall.o \
				 guild/guildhall_rooms.o \
				 guild/guildhall_cmds.o \
				 guild/guildhall_procs.o \
				 guild/guildhall_db.o \
				 combat/grapple.o \
				 world/handler.o \
				 world/hardcore.o \
				 classes/innates.o \
				 cmd/interp.o \
				 combat/justice.o \
				 combat/kick.o \
				 combat/forced_movement.o \
				 classes/language.o \
				 world/limits.o \
				 item/linked_objects.o\
				 net/listen.o\
				 cmd/mail.o \
				 world/map.o \
				 net/mccp.o \
				 net/mssp.o \
				 net/mail_sender.o \
				 classes/memorize.o \
				 core/memory.o \
				 core/mm.o \
				 mob/mobact.o \
				 world/world_quest.o \
				 world/world_quest_policy.o \
				 combat/mobcombat.o \
				 mob/mobconv.o \
				 mob/mobpatrol.o \
				 net/modify.o \
				 classes/mount.o \
				 mob/name_gen.o \
				 account/nanny.o \
				 account/newbie_kit_plan.o \
				 classes/necromancy.o \
				 classes/new_skills.o \
				 cmd/nq.o \
				 item/objconv.o \
				 item/objmisc.o \
				 world/outposts.o \
				 persistence/persistence_checkpoint.o \
				 persistence/persistence_observability.o \
				 persistence/persistence_mode.o \
				 core/env_file.o \
				 flatfile/flatfile_store.o \
				 flatfile/flatfile_help_catalog.o \
				 flatfile/flatfile_shopkeeper_capture.o \
				 persistence/critical_command.o \
				 persistence/critical_command_coordinator.o \
				 persistence/critical_command_repository.o \
				 item/item_transfer_command.o \
				 item/item_ownership_runtime.o \
				 item/item_command_policy.o \
				 item/item_command_parser.o \
				 item/forced_weapon_drop.o \
				 item/item_movement_transaction.o \
				 item/starter_kit_intent.o \
				 account/kept_character_recovery.o \
				 economy/shopkeeper_boot.o \
				 economy/shop_sales_since.o \
				 economy/shop_price.o \
				 economy/shopkeeper_restock.o \
				 item/item_transfer_repository.o \
				 item/item_claim.o \
				 item/item_claim_repository.o \
				 persistence/dupe_log.o \
				 item/item_uid_allocator.o \
				 persistence/critical_outbox.o \
				 world/epic_command.o \
				 world/epic_transaction.o \
				 economy/currency_command.o \
				 economy/auction_command.o \
				 economy/auction_repository.o \
				 economy/auction_transaction.o \
				 combat/combat_outcome_command.o \
				 combat/combat_outcome_repository.o \
				 combat/combat_outcome_transaction.o \
				 combat/combat_outcome_intent.o \
				 guild/artifact_guild_command.o \
				 guild/artifact_guild_repository.o \
				 guild/artifact_guild_state.o \
				 guild/artifact_guild_delivery.o \
				 guild/artifact_guild_transaction.o \
				 economy/boon_reward_command.o \
				 economy/boon_reward_repository.o \
				 economy/boon_reward_transaction.o \
				 world/zone_story_quest_tracking.o \
				 world/zone_story_quest_catalog.o \
				 world/zone_story_quest_repository.o \
				 world/zone_story_quest_feature.o \
				 world/zone_story_quest_production.o \
				 world/zone_story_quest_runtime.o \
				 sql/zone_story_quest_state_repository.o \
				 world/zone_touch_command.o \
				 world/zone_touch_repository.o \
				 world/zone_touch_transaction.o \
				 account/session_audit_command.o \
				 account/session_audit_repository.o \
				 account/session_audit_transaction.o \
				 player/player_load_repository.o \
				 player/player_load_topology.o \
				 player/player_load_pipeline.o \
				 player/player_load_items.o \
				 player/player_load_pets.o \
				 player/pet_restore_state.o \
				 player/pet_restore_runtime.o \
				 persistence/gameplay_read_state.o \
				 world/epic_task_catalog.o \
				 persistence/maintenance_scheduler.o \
				 persistence/maintenance_repository.o \
				 persistence/maintenance_snapshot.o \
				 player/player_load_materialize.o \
				 player/player_load_offline.o \
				 persistence/presence_policy.o \
				 redis/redis_cache_store.o \
				 redis/redis_report_cache.o \
				 redis/redis_runtime_config.o \
				 redis/redis_maintenance.o \
				 redis/redis_ship_legacy.o \
				 redis/redis_floor_runtime.o \
				 redis/redis_floor_store.o \
				 redis/redis_presence_payload.o \
				 redis/redis_presence_runtime.o \
				 redis/redis_presence_worker.o \
				 redis/redis_world_runtime.o \
				 redis/redis_world_store.o \
				 economy/currency_transaction.o \
				 player/player_revision_state.o \
				 player/player_save_worker.o \
				 player/player_save_pipeline.o \
				 world/world_recovery_npc_items.o \
				 world/world_recovery_pipeline.o \
				 player/player_snapshot_repository.o \
				 player/news.o player/output_preferences.o player/output_message.o player/player_snapshot_capture.o \
				 player/player_snapshot_codec.o \
				 persistence/latency_trace.o \
				 sql/sql_pool.o \
				 item/plushit.o \
				 net/poll.o \
				 net/prompt.o \
				 world/properties.o \
				 classes/psionics.o \
				 world/quest.o \
				 core/random.o \
				 item/named_sets.o \
				 item/named_set_effects.o \
				 item/named_set_origin.o \
				 item/random_equipment.o \
				 item/random_equipment_drop.o \
				 item/random_equipment_tables.o \
				 world/random.mob.o \
				 world/random.zone.o \
				 item/randobj.o \
				 combat/range.o \
				 classes/rogues.o \
				 classes/shaman.o \
				 economy/shop.o \
				 core/signals.o \
				 classes/skills.o \
				 magic/smagic.o \
				 classes/salchemist.o \
				 classes/sillusionist.o \
				 net/sparser.o \
				 mob/specials.o \
				 classes/specializations.o \
				 specs/specs.assign.o \
				 specs/specs.barovia.o \
				 specs/specs.clwcvrn.o \
				 specs/specs.dragonnia.o \
				 specs/specs.eth2.o \
				 specs/specs.halfcut.o \
				 specs/specs.ravenloft.o \
				 specs/specs.snogres.o \
				 specs/specs.ioun.o \
				 specs/specs.jot.o \
				 specs/specs.library.o \
				 mob/studioproc.o \
				 mob/studioproclib.o \
				 specs/specs.lohrr.o \
				 specs/specs.mobile.o \
				 specs/specs.morgs.o \
				 specs/specs.mist.o \
				 specs/specs.object.o \
				 specs/specs.realm.o \
				 specs/specs.room.o \
				 specs/specs.snikzone.o \
				 specs/specs.grove.o \
				 specs/specs.hoa.o \
				 specs/specs.highway.o \
				 specs/specs.tharnadia.o \
				 specs/specs.twintowers.o \
				 specs/specs.undermountain.o \
				 specs/specs.underworld.o \
				 specs/specs.vecna.o \
				 specs/specs.venthix.o \
				 specs/specs.verzanan.o \
				 specs/specs.zalrix.o \
				 specs/specs.set.o \
				 specs/specs.shabo.o \
				 specs/specs.juiblex.o \
				 specs/specs.keleks.o \
				 specs/specs.caertannad.o \
				 specs/specs.firep.o \
				 specs/specs.winterhaven.o \
				 specs/specs.zion.o \
				 magic/spells.o \
				 redis/redis.o \
				 redis/wizredis.o \
				 sql/sql.o \
				 sql/sql_player.o \
				 sql/sql_async.o \
				 sql/item_extra_descr_codec.o \
				 net/ssl.o \
				 world/statistics.o \
				 item/storage_lockers.o \
				 item/private_chest_purchase.o \
				 item/locker_identify.o \
				 item/locker_receipt.o \
				 persistence/locker_async.o \
				 persistence/locker_recovery.o \
				 world/timers.o \
				 cmd/track.o \
				 economy/tradeskill.o \
				 combat/trap.o \
				 combat/trap_legacy.o \
				 kingdom/kingdom.o \
				 kingdom/kingdom_geometry.o \
				 kingdom/kingdom_config.o \
				 kingdom/kingdom_placement.o \
				 kingdom/kingdom_claim.o \
				 kingdom/kingdom_upkeep.o \
				 kingdom/kingdom_harvest.o \
				 kingdom/kingdom_guards.o \
				 kingdom/kingdom_display.o \
				 kingdom/kingdom_craft.o \
				 kingdom/kingdom_cmds.o \
				 kingdom/kingdom_db.o \
				 world/transport.o \
				 world/world_singletons.o \
				 item/trophy.o \
				 net/unicode.o \
				 persistence/persistence_log.o \
				 core/utility.o \
				 world/weather.o \
				 world/ferry.o \
				 world/ferryact.o \
				 classes/paladins.o \
				 combat/guard.o \
				 world/makeexit.o \
				 combat/racewar_stat_mods.o \
				 economy/nexus_stones.o \
				 cmd/testcmd.o \
				 cmd/wikihelp.o \
				 cmd/information_cache.o \
				 cmd/help_cache.o \
				 classes/reavers.o \
				 classes/avengers.o \
				 specs/specs.lucrot.o \
				 specs/specs.gellz.o \
				 core/smoke.o \
				 account/multiplay_whitelist.o \
				 world/home.o \
				 net/websocket.o \
				 net/ws_handlers.o \
				 core/json_utils.o \
				 net/gmcp.o \
				 net/ttype.o \
				 account/wiz_newchar.o \
				 account/wiz_sideswap.o \
				 cmd/battleprep.o \
				 cmd/last.o \
				 world/zcheck.o \
				 telemetry/telemetry_activity.o \
				 telemetry/telemetry_config.o \
				 telemetry/telemetry_encounter.o \
				 telemetry/telemetry_combat_summary.o \
				 telemetry/telemetry_failure.o \
				 telemetry/telemetry_health.o \
				 telemetry/telemetry_outage.o \
				 telemetry/telemetry_posthog.o \
				 telemetry/telemetry_runtime.o \
				 telemetry/telemetry_progression.o \
				 telemetry/telemetry_session.o \
				 telemetry/telemetry_transport.o \
				 telemetry/telemetry_queue.o


# Name lists (no paths) for pfile-related objs
SHARED_PFILE_OBJS_NAMES = classes/skills.pf.o core/files.pf.o
PFILE_OBJS_NAMES        = account/pfile-stubs.o account/pfile.o core/safe_format.o

#******************************************************************************
#******************************************************************************
#
# Don't mess around below this point.  Everything past here are makefile rules,
# and NOT dependency lists that need to be changed

PROGS = $(DMS_BINARY)

# Build object paths under OBJDIR (preserve subdirs like ships/)
DMS_OBJS = $(addprefix $(OBJDIR)/,$(OBJS))
PFILE_OBJS        = $(addprefix $(OBJDIR)/,$(PFILE_OBJS_NAMES))
SHARED_PFILE_OBJS = $(addprefix $(OBJDIR)/,$(SHARED_PFILE_OBJS_NAMES))

ifndef USE_SHARED
	DMS_OBJS   += $(addprefix $(OBJDIR)/,$(SH_LIBS))
	PFILE_OBJS += $(addprefix $(OBJDIR)/,$(SH_LIBS))
else
	PROGS += $(addprefix $(SERVER_BIN_DIR)/,$(SH_LIBS:.o=.so))
endif

all: $(PROGS)

.PHONY: dms_new pfile telemetry-state clean clean-server debug valgrind FORCE

telemetry-state: $(TELEMETRY_STATE_BINARY)

$(TELEMETRY_STATE_BINARY): telemetry/telemetry_state.cc $(OBJDIR)/telemetry/telemetry_outage.o
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ $^ -lcrypto $(EXTRA_LDFLAGS)

dms_new: $(DMS_BINARY)

FORCE:

# Only the report object embeds Git identity; a new revision need not rebuild
# the whole server. The executable hash also identifies exported/dirty builds.
VALUE_REVISION_HEADER := $(BIN_ROOT)/generated/item_value_revision.h
$(VALUE_REVISION_HEADER): FORCE
	@python3 ../scripts/write_build_revision.py "$@" "$(ROOT_DIR)"
$(OBJDIR)/item/material_rarity.o: CFLAGS += -include $(VALUE_REVISION_HEADER)
$(OBJDIR)/item/material_rarity.o: $(VALUE_REVISION_HEADER)

# A backend/profile switch must relink even if its objects are older than the
# previous binary. Publish the build stamp only with a completed link.
DMS_BUILD_ID := $(PERSISTENCE_BACKEND)/$(BUILD_PROFILE)
DMS_PROFILE_CHANGED := $(shell test "$$(cat "$(BACKEND_STAMP)" 2>/dev/null)" = "$(DMS_BUILD_ID)" || echo yes)

$(DMS_BINARY): $(DMS_OBJS) $(if $(DMS_PROFILE_CHANGED),FORCE)
	@mkdir -p $(dir $@)
	@set -eu; tmp=$$(mktemp "$@.XXXXXX"); trap 'rm -f "$$tmp" "$$tmp.backend"' EXIT; \
	$(CC) $(CFLAGS) $(LDFLAGS) -rdynamic -g -o "$$tmp" $(DMS_OBJS) $(LIBS); \
	chmod 755 "$$tmp"; \
	printf '%s\n' "$(DMS_BUILD_ID)" >"$$tmp.backend"; \
	exec 8<"$(dir $@)"; flock -x 8; \
	rm -f "$(BACKEND_STAMP)"; \
	mv -T "$$tmp" "$@"; \
	mv -T "$$tmp.backend" "$(BACKEND_STAMP)"

pfile: $(PFILE_BINARY)

$(PFILE_BINARY): $(PFILE_OBJS) $(SHARED_PFILE_OBJS) $(OBJDIR)/core/mm.o $(OBJDIR)/core/common.o \
		$(OBJDIR)/core/memory.o $(OBJDIR)/combat/trap_legacy.o
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -g -o $@ \
		$(PFILE_OBJS) $(SHARED_PFILE_OBJS) \
		$(OBJDIR)/core/common.o $(OBJDIR)/core/mm.o $(OBJDIR)/core/memory.o \
		$(OBJDIR)/combat/trap_legacy.o $(LIBS)

# Build any C object into OBJDIR, creating folders as needed.
$(OBJDIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDES) $(DEBUG) $(DEPFLAGS) -c $< -o $@

# Build any C++ object into OBJDIR, creating folders as needed.
$(OBJDIR)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDES) $(DEBUG) $(DEPFLAGS) -c $< -o $@

# Shared pfile objects (*.pf.o) also go into OBJDIR
$(OBJDIR)/%.pf.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -D_PFILE_ $(INCLUDES) $(DEBUG) $(DEPFLAGS) -c $< -o $@

# Shared libs (if you ever use SH_LIBS / USE_SHARED)
$(SERVER_BIN_DIR)/%.so: %.c
	@mkdir -p $(OBJDIR) $(dir $@)
	$(CC) $(CFLAGS) $(DEBUG) -fpic -c $< -o $(OBJDIR)/$*.o
	ld -shared -o $@ /usr/lib/crtbeginS.o $(OBJDIR)/$*.o /usr/lib/crtendS.o

clean-server:
	@if [ -d "$(dir $(DMS_BINARY))" ]; then \
		flock -x "$(dir $(DMS_BINARY))" rm -f "$(DMS_BINARY)" "$(BACKEND_STAMP)"; \
	fi
	rm -rf $(OBJDIR)

clean: clean-server
	rm -f *~ */*~ .depend */.depend
	rm -f $(PFILE_BINARY)
	rm -f $(TELEMETRY_STATE_BINARY)

debug: $(PROGS)
	cd ..; ./scripts/gdbdms

# Memory/thread checking; see docs/guides/valgrind.md.
valgrind: $(PROGS)
	cd ..; ./scripts/valgrind_mud.sh

# Auto-generated dependency files alongside objects
DEPFILES := $(DMS_OBJS:.o=.d) $(PFILE_OBJS:.o=.d) $(SHARED_PFILE_OBJS:.o=.d)
-include $(DEPFILES)

# DO NOT DELETE THIS LINE -- make depend depends on it.
