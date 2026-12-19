#!/usr/bin/env python3
"""Portable pet-state and legacy-checkpoint compatibility regressions."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
HARNESS = r'''
#include "player/pet_restore_state.h"
#include "player/player_snapshot_codec.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <iostream>

int main()
{
    pet_restore_state s;
    s.kind = summoned_pet_kind::undead_first;
    s.name = "undead skeleton _owner_";
    s.short_description = "the skeleton of a particular victim";
    s.long_description = "The skeleton of a particular victim stands here.\r\n";
    s.level = 21; s.race = 10; s.sex = 0; s.size = 2; s.alignment = -1000;
    s.base_stats.fill(90);
    s.base_points = {1234, 55, 100, -25, 17, 19, 0};
    s.damage_dice = {4, 8}; s.spell_slots[3] = 7;
    s.intrinsic_affects[2] = UINT64_C(1) << 45;
    s.charm_expires_at = 2000000000; s.death_expires_at = 2000000060;
    std::string encoded;
    assert(pet_restore_state_encode(s, &encoded));
    pet_restore_state decoded;
    assert(pet_restore_state_decode(encoded, &decoded));
    assert(decoded.name == s.name && decoded.base_points == s.base_points);
    assert(decoded.base_stats == s.base_stats && decoded.spell_slots == s.spell_slots);
    assert(decoded.intrinsic_affects == s.intrinsic_affects);
    assert(decoded.charm_expires_at == s.charm_expires_at && decoded.death_expires_at == s.death_expires_at);
    std::string again;
    assert(pet_restore_state_encode(decoded, &again) && again == encoded);
    for (size_t size = 0; size < encoded.size(); ++size)
        assert(!pet_restore_state_decode(encoded.substr(0, size), &decoded));
    auto invalid = encoded; invalid[0] = 'g';
    assert(!pet_restore_state_decode(invalid, &decoded));
    invalid = encoded; invalid[0] = '3'; // unknown payload version
    assert(!pet_restore_state_decode(invalid, &decoded));
    s.charm_expires_at = s.death_expires_at = 0;
    assert(pet_restore_state_encode(s, &again) && pet_restore_state_decode(again, &decoded));
    assert(!decoded.charm_expires_at && !decoded.death_expires_at);
    s.base_points[1] = INT32_MAX;
    assert(!pet_restore_state_encode(s, &again));

    pet_restore_state timed;
    timed.version = 2;
    timed.named_set_cooldowns = {2000000001, 2000000300, 2000000060};
    assert(pet_restore_state_encode(timed, &again));
    assert(pet_restore_state_decode(again, &decoded));
    assert(decoded.kind == summoned_pet_kind::ordinary);
    assert(decoded.named_set_cooldowns == timed.named_set_cooldowns);
    assert(summoned_pet_matches_prototype(decoded.kind, 200));
    assert(!summoned_pet_matches_prototype(decoded.kind, 1201));
    timed.named_set_cooldowns[0] = -1;
    assert(!pet_restore_state_encode(timed, &again));
    timed.named_set_cooldowns[0] = INT64_MAX;
    assert(!pet_restore_state_encode(timed, &again));
    timed.named_set_cooldowns[0] = 1;
    timed.version = 1;
    assert(!pet_restore_state_encode(timed, &again));

    s.base_points[1] = 55;
    s.version = 2;
    s.named_set_cooldowns = {2000000001, 0, 0};
    assert(pet_restore_state_encode(s, &again));
    assert(pet_restore_state_decode(again, &decoded));
    assert(decoded.kind == s.kind && decoded.base_points == s.base_points);
    assert(decoded.named_set_cooldowns == s.named_set_cooldowns);
    for (uint32_t kind = 1; kind <= 22; ++kind)
        assert(summoned_pet_cost(static_cast<summoned_pet_kind>(kind)) > 0);
    assert(summoned_pet_cost(summoned_pet_kind::dracolich) == 37);
    assert(summoned_pet_cost(summoned_pet_kind::greater_dracolich) == 75);
    for (auto kind : {summoned_pet_kind::conjured_fire_elemental,
                      summoned_pet_kind::conjured_fire_mephit}) {
        assert(summoned_pet_cost(kind) == 0); // Existing elemental-count caps own capacity.
        for (int vnum : {1100,1110,1111,1112})
            assert(summoned_pet_matches_prototype(kind,vnum));
        for (int vnum : {1099,1101,1109,1113,1201})
            assert(!summoned_pet_matches_prototype(kind,vnum));
    }
    for (auto [kind, vnum] : {std::pair{summoned_pet_kind::greater_ethereal_air, 43},
                            std::pair{summoned_pet_kind::greater_ethereal_ice, 1157},
                            std::pair{summoned_pet_kind::greater_ethereal_void, 76}}) {
        s.kind = kind;
        assert(pet_restore_state_encode(s, &again) && pet_restore_state_decode(again, &decoded));
        assert(decoded.kind == kind && summoned_pet_matches_prototype(kind, vnum));
        assert(!summoned_pet_matches_prototype(kind, 1201));
    }
    assert(summoned_pet_matches_prototype(summoned_pet_kind::titan, 78));
    assert(!summoned_pet_matches_prototype(summoned_pet_kind::titan, 3));
    assert(legacy_summon_prototype(1201) && !legacy_summon_prototype(200));

    player_snapshot snapshot = {};
    snapshot.schema_version = PLAYER_SNAPSHOT_SCHEMA_VERSION;
    snapshot.pid = 42; snapshot.revision = 1; snapshot.components = PLAYER_COMPONENT_PETS;
    snapshot.encoded_size_bound = PLAYER_SNAPSHOT_MAX_BYTES;
    player_pet_snapshot pet = {};
    pet.pet_uid = UINT64_C(0x123456789abcdef0);
    pet.mob_vnum = 1201; pet.max_hit = pet.hit = 50;
    pet.restore_state = encoded; pet.hold_reason = pet_hold_reason::over_capacity;
    snapshot.pets.push_back(pet);
    std::vector<uint8_t> bytes;
    assert(player_snapshot_encode(snapshot, &bytes) == player_snapshot_codec_result::ok);
    player_snapshot restored;
    assert(player_snapshot_decode(bytes.data(), bytes.size(), &restored) == player_snapshot_codec_result::ok);
    assert(restored.pets[0].restore_state == encoded);
    assert(restored.pets[0].pet_uid == pet.pet_uid);
    assert(restored.pets[0].hold_reason == pet_hold_reason::over_capacity);
    snapshot.pets[0].restore_state.clear(); snapshot.pets[0].hold_reason = pet_hold_reason::none;
    assert(player_snapshot_encode(snapshot, &bytes) == player_snapshot_codec_result::ok);
    // Author the fixed v1 wire format directly. Trimming a current checkpoint
    // accidentally retained v11/v12 wallet/trade fields and stopped testing v1.
    bytes.clear();
    const auto put = [&bytes]<typename T>(T value) {
        for (size_t i=0; i<sizeof(T); ++i)
            bytes.push_back(static_cast<uint64_t>(value) >> (i*8));
    };
    put(uint32_t{1}); put(snapshot.pid); put(snapshot.revision); put(snapshot.components);
    put(snapshot.save_intent); put(snapshot.room_vnum); put(uint64_t(snapshot.encoded_size_bound));
    put(uint32_t{0}); put(uint32_t{0}); // status integers and strings
    for (auto value:snapshot.conditions) put(value);
    for (auto value:snapshot.quest_values) put(value);
    // languages, introductions, timers, slots, forged items, commands, skills,
    // affects and inventory are empty in this synthetic checkpoint.
    for (int i=0; i<9; ++i) put(uint32_t{0});
    put(uint32_t{1}); // one pet, with no UID or restore-state extension in v1
    const auto &legacy_pet=snapshot.pets[0];
    for (int32_t value : {legacy_pet.mob_vnum,legacy_pet.order,legacy_pet.hit,
                          legacy_pet.max_hit,legacy_pet.mana,legacy_pet.max_mana,
                          legacy_pet.vitality,legacy_pet.max_vitality,
                          legacy_pet.charm_duration,legacy_pet.room_vnum}) put(value);
    put(uint32_t{0}); // pet inventory
    put(uint32_t{0}); put(uint32_t{0}); put(uint8_t{0}); // shapes, trophies, recipes
    assert(player_snapshot_decode(bytes.data(), bytes.size(), &restored) == player_snapshot_codec_result::ok);
    assert(restored.schema_version == PLAYER_SNAPSHOT_SCHEMA_VERSION);
    assert(restored.pets[0].restore_state.empty());
    assert(restored.pets[0].pet_uid == 0);
    assert(restored.pets[0].hold_reason == pet_hold_reason::none);
    std::cout << "pet-state identity/stats/deadlines, malformed input, subtype costs and v1 checkpoint compatibility passed\n";
}
'''
with tempfile.TemporaryDirectory(prefix="duris-pet-state-") as directory:
    source = Path(directory) / "test.cpp"
    binary = Path(directory) / "test"
    source.write_text(HARNESS)
    subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Isrc",
                    str(source), "src/player/pet_restore_state.c",
                    "src/player/player_snapshot_codec.c", "-o", str(binary)], cwd=ROOT, check=True)
    subprocess.run([str(binary)], check=True)
