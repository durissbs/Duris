// Weak stubs for the server functions that native harnesses most often do not link.
//
// Compile this file with a harness instead of copying a stub into it. Every definition is
// weak: the real source, when the harness links it, or a harness's own definition (one
// that counts calls, keeps the output or returns a value) replaces it at link time. A
// harness therefore keeps a local stub only where it must behave differently.
#include "core/prototypes.h"
#include "core/utils.h"
#include "magic/spells.h"
#include "account/account.h"
#include "item/storage_lockers.h"
#include "item/starter_kit_intent.h"
#include "item/item_transfer_command.h"
#include "player/player_revision_state.h"
#include "economy/boon_reward_transaction.h"
#include "guild/artifact_admission.h"
#include "guild/artifact_guild_delivery.h"
#include "guild/artifact_guild_state.h"
#include "persistence/persistence_log.h"
#include "player/player_save_worker.h"
#include "player/player_save_pipeline.h"
#include "player/player_load_items.h"
#include "economy/divine_boon_activity.h"
#include "economy/divine_boon_delivery.h"
#include "sql/sql_async.h"
#include "sql/item_owner_rows.h"
#include "economy/divine_trade_runtime.h"
#include "economy/currency_transaction.h"
#include "player/player_snapshot_capture.h"

#include <cstdlib>
#include <cerrno>

#define HARNESS_STUB __attribute__((weak))
HARNESS_STUB void end_ethereal_alliance(P_char) {}
// Output-only fixtures can keep their existing raw-queue capture. Runtime link
// fixtures link output_links.c, replacing this boundary with the real scanner.
HARNESS_STUB void write_to_q(const char *, txt_q *, int)
{
	std::abort();
}
HARNESS_STUB void write_output(const char *text, txt_q *queue)
{
	write_to_q(text, queue, 1);
}
// Ordinary-effect fixtures have no named equipment. Named-set regressions link
// the real implementation, which replaces these empty ownership boundaries.
HARNESS_STUB named_set_ordinary_cast::named_set_ordinary_cast(P_char, P_char, int) {}
HARNESS_STUB named_set_ordinary_cast::~named_set_ordinary_cast() {}
HARNESS_STUB bool named_set_sneak_active(P_char)
{
	return false;
}
HARNESS_STUB void update_named_set_suspension(P_char, const affected_type *) {}
HARNESS_STUB int named_set_cooldown_remaining(P_char, int)
{
	return 0;
}
HARNESS_STUB void start_named_set_cooldown(P_char, int, int) {}
// Ordinary item fixtures do not provide durable starter-kit storage. Dedicated
// starter/revision tests link the real implementations, overriding these refusals.
HARNESS_STUB bool starter_kit_intent_bind(uint32_t, const critical_command &)
{
	return false;
}
HARNESS_STUB bool starter_kit_intent_finish(uint32_t, const critical_command &, bool)
{
	return false;
}
HARNESS_STUB starter_kit_state starter_kit_intent_read(uint32_t, critical_command *)
{
	return starter_kit_state::invalid;
}
HARNESS_STUB bool player_revision_snapshot_copy(int, player_revision_snapshot *)
{
	return false;
}
// A fixture without the save pipeline cannot prepare a new destination container.
HARNESS_STUB player_save_pipeline_result player_save_pipeline_request(P_char,
								      player_component_mask_t, int,
								      int)
{
	return player_save_pipeline_result::unavailable;
}
HARNESS_STUB bool player_save_pipeline_reserve_trade(uint32_t,
						     const player_pending_trade_snapshot &)
{
	return false;
}
HARNESS_STUB void player_save_pipeline_release_trade(uint32_t) {}
HARNESS_STUB bool currency_transaction_reserve_atomic_trade(P_char, int64_t)
{
	return false;
}
HARNESS_STUB bool item_transfer_command_decode_result(const uint8_t *, size_t,
						      item_transfer_result *)
{
	return false;
}
HARNESS_STUB bool sql_persistence_item_owner_fields_match(unsigned long long, const char *,
							  unsigned long long, unsigned long long,
							  const char *const *)
{
	return false;
}
// Fixtures without the account creation state machine have no pending Keep.
HARNESS_STUB bool account_creation_pending(int)
{
	return false;
}
HARNESS_STUB bool account_character_body_held(int, struct descriptor_data *)
{
	return false;
}
HARNESS_STUB bool account_creation_owner_pending(const char *)
{
	return false;
}
HARNESS_STUB void account_creation_saved(const player_save_completion &) {}
HARNESS_STUB void deferred_save_recovery_written(int, player_revision_t) {}
HARNESS_STUB void account_creation_pulse() {}
// Fixtures without the player-save pipeline have no pending quest transition.
HARNESS_STUB bool player_save_pipeline_world_quest_pending(int)
{
	return false;
}
HARNESS_STUB bool currency_transaction_chest_busy(P_char);
HARNESS_STUB bool currency_transaction_wallet_busy(P_char ch)
{
	return currency_transaction_chest_busy(ch);
}
struct player_snapshot;
// Isolated affect/abort fixtures have no shoreline movement callback to execute.
HARNESS_STUB void event_water_crossing(P_char, P_char, P_obj, void *) {}
// Isolated terminal-save fixtures have no account projection or departure state.
// Account lifecycle tests link the real implementation or supply their own boundary.
HARNESS_STUB int sync_account_character_projection(P_char, int, int)
{
	return 1;
}
HARNESS_STUB bool save_account_character_departure(P_char)
{
	return true;
}
// Extraction fixtures without locker authority have no departure to refuse.
HARNESS_STUB bool locker_leave_for_extraction(P_char)
{
	return true;
}
// Ordinary NPC fixtures use their own race. Tutorial profile/parity coverage
// links the real lookup, including the full-world read_mobile_probe comparison.
HARNESS_STUB int tutorial_mobile_mechanics_race(char_data *ch)
{
	return ch->player.race;
}
HARNESS_STUB bool divine_trade_runtime_save_busy(const ShipData *)
{
	return false;
}

// Legacy-only load/transaction fixtures carry no prepared Divine receipts.
// Dedicated delivery tests link the real publication and recovery implementation.
HARNESS_STUB void divine_boon_delivery_completed(const divine_epic_delivery &) {}
HARNESS_STUB bool divine_boon_delivery_recover(char_data *,
					       const std::vector<divine_epic_delivery> &deliveries)
{
	return deliveries.empty();
}
HARNESS_STUB void divine_boon_delivery_player_ready(char_data *) {}
HARNESS_STUB bool critical_command_coordinator_is_fenced(const critical_entity_key &,
							 critical_operation_id *)
{
	return false;
}

// Input-queue fixtures do not collect population. The focused Divine activity
// harness links the real observer in place of these no-op boundaries.
HARNESS_STUB divine_boon_input_activity divine_boon_activity_begin(char_data *, int)
{
	return {};
}
HARNESS_STUB void divine_boon_activity_end(const divine_boon_input_activity &) {}
HARNESS_STUB void divine_boon_runtime_pulse() {}
HARNESS_STUB bool divine_boon_runtime_pending()
{
	return false;
}
HARNESS_STUB int ordered_command_number(const char *)
{
	return 0;
}

// Legacy-only fixtures have no Divine runtime. Divine integration harnesses
// link the real gate and exercise draining/unavailable states explicitly.
HARNESS_STUB bool divine_boon_legacy_admissions_allowed()
{
	return true;
}

HARNESS_STUB boon_reward_health boon_reward_transaction_health_copy()
{
	return {};
}
HARNESS_STUB bool sql_read_at(persistence_query_site, std::string,
			      std::function<void(bool, const sql_rows &)>)
{
	return false;
}

// Fixtures that do not link the artifact authority have no artifact state to
// checkpoint. Focused admission tests and server builds use the real methods.
HARNESS_STUB artifact_restore_scope::artifact_restore_scope()
	: active_(true)
{
}
HARNESS_STUB artifact_restore_scope::~artifact_restore_scope() {}
HARNESS_STUB void artifact_restore_scope::commit()
{
	active_ = false;
}

// Fixtures without artifact state still exercise their ordinary item lifecycle.
HARNESS_STUB void artifact_object_placed(P_obj) {}
HARNESS_STUB bool artifact_tracks_vnum(int)
{
	return false;
}
HARNESS_STUB int artifact_others_of_type(P_char, P_obj)
{
	return 0;
}
// Fixtures that do not track affects take short ones as given.
HARNESS_STUB void set_short_affected_by(P_char, int, int) {}
// Fixtures without a scheduler have no events pending.
HARNESS_STUB P_nevent get_scheduled(P_char, event_func_type)
{
	return nullptr;
}
HARNESS_STUB P_nevent get_scheduled_excluding_current(P_char, event_func_type)
{
	return nullptr;
}
HARNESS_STUB bool player_load_items_read_current(const player_load_result &)
{
	return true;
}
HARNESS_STUB void artifact_log_source_error(const artifact_payload_projection &, unsigned int,
					    const char *, const char *)
{
}
HARNESS_STUB bool artifact_reconcile_player_owner(P_obj)
{
	return false;
}
HARNESS_STUB void artifact_object_extracted(P_obj, bool) {}
HARNESS_STUB void guildhall_forget_object(P_obj) {}
HARNESS_STUB void guildhall_forget_char(P_char) {}
HARNESS_STUB void remove_restored_guildhall_copies() {}

HARNESS_STUB void logit(const char *, const char *, ...) {}
HARNESS_STUB bool sql_async_booting(void)
{
	return true;
}
HARNESS_STUB player_save_submit_result persistence_writer_submit(persistence_job_kind, uint64_t,
								 size_t, persistence_job_write_fn)
{
	errno = ESHUTDOWN;
	return player_save_submit_result::unavailable;
}
HARNESS_STUB player_save_worker_health player_save_worker_health_copy()
{
	return {};
}
HARNESS_STUB void gmcp_char_vitals(P_char) {}
HARNESS_STUB void gmcp_items_changed(P_char) {}
HARNESS_STUB void gmcp_item_changed(P_obj) {}
HARNESS_STUB void gmcp_item_edit_begin(P_desc, P_obj) {}
HARNESS_STUB void gmcp_item_edit_done(P_desc) {}
HARNESS_STUB void gmcp_item_edit_extracted(P_obj) {}
HARNESS_STUB bool gmcp_item_selector_matches(P_char, P_obj, const char *)
{
	return false;
}
HARNESS_STUB void gmcp_combat_damage(P_char, P_char, int, const damage_messages *) {}
HARNESS_STUB void gmcp_session_update(P_desc) {}
HARNESS_STUB void gmcp_preferences_changed(P_desc) {}
HARNESS_STUB void gmcp_session_restored(P_desc) {}
HARNESS_STUB bool gmcp_handle_control_json(P_desc, const struct cJSON *, const char *, size_t,
					   const char *)
{
	return false;
}

HARNESS_STUB void debug(const char *, ...) {}
HARNESS_STUB void wizlog(int, const char *, ...) {}
HARNESS_STUB void statuslog(int, const char *, ...) {}
HARNESS_STUB bool persistence_log_submit(const char *)
{
	return true;
}
HARNESS_STUB void sql_log(P_char, const char *, const char *, ...) {}
HARNESS_STUB void persistence_alert(int, const char *, const char *, const char *, const char *,
				    const char *, const char *, ...)
{
}
HARNESS_STUB bool persistence_trace_enabled(void)
{
	return false;
}
HARNESS_STUB void panic_corruption(const char *, const char *, ...)
{
	std::abort();
}
HARNESS_STUB int panic_corruption_int(const char *, const char *, ...)
{
	std::abort();
}

HARNESS_STUB void send_to_char(const char *, P_char) {}
HARNESS_STUB void send_to_char(const char *, P_char, int) {}
HARNESS_STUB void act(const char *, int, P_char, P_obj, void *, int) {}
HARNESS_STUB void update_pos(P_char) {}
HARNESS_STUB void updateShortAffects(P_char) {}
// Snapshot fixtures without short affects only need these symbols to link.
// Tests that exercise scheduled expiry supply their own implementations.
HARNESS_STUB void event_short_affect(P_char, P_char, P_obj, void *)
{
	std::abort();
}
HARNESS_STUB void event_poison(P_char, P_char, P_obj, void *)
{
	std::abort();
}
HARNESS_STUB int ne_event_time(P_nevent)
{
	std::abort();
}
// Scheduler fixtures identify this callback but do not run mana regeneration.
HARNESS_STUB void event_mana_regen(P_char, P_char, P_obj, void *)
{
	std::abort();
}
HARNESS_STUB int process_proxy_protocol(P_desc)
{
	return 0;
}
HARNESS_STUB P_char get_linked_char(P_char, ush_int)
{
	return nullptr;
}
HARNESS_STUB bool has_innate(P_char, int)
{
	return false;
}
HARNESS_STUB bool notch_skill(P_char, int, float)
{
	return false;
}
HARNESS_STUB bool affected_by_spell(P_char, int)
{
	return false;
}
HARNESS_STUB bool isname(const char *, const char *)
{
	return false;
}

// sql_async.h supplies the backend's MYSQL type; the pool has C linkage.
extern "C"
{
	HARNESS_STUB MYSQL *sql_pool_acquire(void)
	{
		return nullptr;
	}
	HARNESS_STUB void sql_pool_release(MYSQL *) {}
	HARNESS_STUB MYSQL *sql_pool_replace_connection(MYSQL *)
	{
		return nullptr;
	}
}

// Unrelated harnesses have no hydrated prepared-effect service. Focused tests
// link the real delivery module or explicitly control its projection boundary.
HARNESS_STUB bool artifact_guild_delivery_boot()
{
	return false;
}
HARNESS_STUB bool artifact_guild_delivery_reserve(const std::vector<critical_command> &commands)
{
	return commands.empty();
}
HARNESS_STUB void artifact_guild_delivery_complete(const std::vector<critical_command> &, bool) {}
HARNESS_STUB void artifact_guild_delivery_pulse() {}
HARNESS_STUB size_t artifact_guild_delivery_pending()
{
	return 0;
}
HARNESS_STUB bool artifact_guild_delivery_holds(uint64_t)
{
	return false;
}
HARNESS_STUB critical_outbox_delivery_result
artifact_guild_delivery_outbox(const critical_outbox_record &)
{
	return critical_outbox_delivery_result::terminal_failure;
}
HARNESS_STUB artifact_guild_capture_status artifact_guild_state_prepare_delivery(
	P_char, int, int, const critical_operation_id &, critical_command *)
{
	return artifact_guild_capture_status::unavailable;
}

// Ordinary-container fixtures have no live locker registry. The private-chest
// regression links production access and audit routing instead of these boundaries.
HARNESS_STUB bool locker_container_access_allowed(P_char, P_obj)
{
	return true;
}
HARNESS_STUB LockerMovementAudit::LockerMovementAudit(P_char, P_obj, P_obj, P_obj, const char *) {}
HARNESS_STUB LockerMovementAudit::~LockerMovementAudit() {}
HARNESS_STUB void LockerMovementAudit::Commit(void) {}
HARNESS_STUB bool currency_transaction_chest_busy(P_char)
{
	return false;
}

HARNESS_STUB bool locker_object_is_private_chest(P_obj)
{
	return false;
}
HARNESS_STUB bool sql_chest_log_available(void)
{
	return true;
}

HARNESS_STUB bool auction_transaction_player_busy(P_char)
{
	return false;
}

HARNESS_STUB bool collector_transaction_player_busy(P_char)
{
	return false;
}

HARNESS_STUB int set_obj_condition(P_obj object, int condition)
{
	object->condition = condition;
	gmcp_item_changed(object);
	return object->condition;
}
HARNESS_STUB void set_obj_extra_flags(P_obj object, unsigned flags)
{
	object->extra_flags = flags;
	gmcp_item_changed(object);
}
HARNESS_STUB void set_obj_extra2_flags(P_obj object, unsigned flags)
{
	object->extra2_flags = flags;
	gmcp_item_changed(object);
}

HARNESS_STUB bool obj_name_matches(P_char, P_obj object, const char *name)
{
	return object && name && strncasecmp(name, "@i:", 3) && isname(name, object->name);
}

void __attribute__((weak)) update_group_vitals(P_char, bool) {}
// Non-group fixtures do not deliver group observer notifications.
HARNESS_STUB void update_groupies(P_char, bool) {}

__attribute__((weak)) bool kept_character_recovery_pending(int)
{
	return false;
}

__attribute__((weak)) bool kept_character_recovery_owner_pending(const char *)
{
	return false;
}
HARNESS_STUB void refresh_enhancement_item_values() {}
HARNESS_STUB void refresh_world_quest_item_values() {}
// A character inside a locker is recorded in the room outside its door; nothing here is in a locker.
HARNESS_STUB int player_save_room_vnum(P_char, int room_vnum)
{
	return room_vnum;
}

// Unrelated movement fixtures have no player-only Bard song links. Their lifecycle fixture
// supplies the real cleanup and tests both ordinary walks and relocations.
HARNESS_STUB void check_bard_song_rooms(P_char ch, bool)
{
	for (auto *af = ch->affected; af; af = af->next)
		if (af->type == SONG_SHADOW_PIPER || af->type == SONG_NIMBLENESS)
			std::abort();
	for (auto *link = ch->linked; link; link = link->next_linked)
		if (link->affect && (link->affect->type == SONG_SHADOW_PIPER ||
				     link->affect->type == SONG_NIMBLENESS))
			std::abort();
}

// Standalone cast/damage fixtures have no Bard spell Echo scope.
HARNESS_STUB bool bard_spell_echo(P_char, int, char *, uint64_t, int)
{
	return false;
}
HARNESS_STUB double bard_spell_echo_factor()
{
	return 1.0;
}

// Isolated expiry fixtures never exercise offensive tupor unless they supply wake handlers.
HARNESS_STUB void do_wake(P_char, char *, int)
{
	std::abort();
}
HARNESS_STUB void do_alert(P_char, char *, int)
{
	std::abort();
}
