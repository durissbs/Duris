#!/usr/bin/env python3
"""Regressions for the defects found in the 2026-08-29 minimal-boot Memcheck sweep.

The sweep's headline finding was an orphan `player_items` row - a payload row the
ownership ledger had never heard of - which made the owning character permanently
unloadable. The load path was made tolerant of that separately; these are the
remaining defects the same session turned up, each of which is a source contract
rather than a runtime check because the code paths need a live world.

1. do_load handed a wizard-created object straight over with obj_to_char() and
   submitted no transfer, so it arrived carrying a uid with no ledger row. That is
   how the orphan was created in the first place.
2. extract_obj() deliberately does not retire the ledger row; the reasoning and explicit
   operator-repair requirement have to stay written down or someone will "fix" it onto a
   teardown path or falsely promise that a snapshot save repairs custody authority.
3. generate_modif() leaked its scratch copy and generate_desc() dropped every
   string its helpers returned - once per descriptor in the game, via ztestdesc.
4. free_char() released every player string except long_descr, so each login that
   set one leaked it.
5. do_build() leaked the Building it declined to keep.
6. The world prototype files stay open while the game runs, then close during
   final world teardown after object instantiation has ended.
"""
from _paths import SRC
from pathlib import Path

root = Path(__file__).resolve().parents[2]
actwiz = (SRC / "actwiz.c").read_text()
handler = (SRC / "handler.c").read_text()
movement = (SRC / "item_movement_transaction.c").read_text()
nanny = (SRC / "nanny.c").read_text()
utility = (SRC / "utility.c").read_text()
db = (SRC / "db.c").read_text()
buildings = (SRC / "buildings.c").read_text()
capture = (SRC / "player_snapshot_capture.c").read_text()
fight = (SRC / "fight.c").read_text()
account_reward = (SRC / "account_reward.c").read_text()
magic = (SRC / "magic.c").read_text()
mail = (SRC / "mail.c").read_text()
shop = (SRC / "shop.c").read_text()

failures = []


def check(name, ok):
    """Record one source-contract result for the final process status."""
    print(("[PASS] " if ok else "[FAIL] ") + name)
    if not ok:
        failures.append(name)


def condition_after(source, anchor):
    """Return the complete parenthesized C++ if-condition after an anchor."""
    start = source.index("if (", source.index(anchor)) + len("if (")
    depth = 1
    for pos in range(start, len(source)):
        if source[pos] == "(":
            depth += 1
        elif source[pos] == ")":
            depth -= 1
            if depth == 0:
                return source[start:pos]
    raise AssertionError(f"unterminated condition after: {anchor}")


def braced_block_after(source, anchor):
    """Return the complete C++ brace block following an anchor."""
    brace = source.index("{", source.index(anchor))
    depth = 0
    for pos in range(brace, len(source)):
        if source[pos] == "{":
            depth += 1
        elif source[pos] == "}":
            depth -= 1
            if depth == 0:
                return source[brace + 1 : pos]
    raise AssertionError(f"unterminated block after: {anchor}")


def normalize_cxx(source):
    """Remove formatting whitespace before comparing a C++ expression."""
    return "".join(source.split())


# 1. A wizard-loaded object is placed at once; the next save of whoever holds it
#    records it (a save inserts the ownership row a new item does not have yet).
load = actwiz[actwiz.index("void do_load("):]
load = load[:load.index("void do_purge(")]
check("do_load places the object in memory",
      "obj_to_char(obj, ch)" in load and "obj_to_room(obj, ch->in_room)" in load)
check("do_load no longer waits for an ownership transaction",
      "item_movement_transaction_submit" not in actwiz
      and "submit_wizard_load_establish" not in actwiz)

# 2. extract_obj's silence about the ledger is deliberate and documented: the next boot
#    reaps a player's row for an item that is gone (#11), a save never releases one.
extract_preamble = handler[:handler.index("void extract_obj(")]
check("extract_obj records why it leaves the ownership row alone",
      "does not retire" in extract_preamble[-1100:]
      and "missing_payload_rows" in extract_preamble[-1100:]
      and "reap_unheld_player_items()" in extract_preamble[-1100:]
      and "a save never\n// releases a row" in extract_preamble[-1100:]
      and "explicit operator repair" not in extract_preamble[-1100:])

# 3. The description generators own and release their scratch strings.
modif = utility[utility.index("char *generate_modif("):]
modif = modif[:modif.index("\n}")]
check("generate_modif frees a rejected candidate", "str_free(buf);" in modif)
check("generate_modif hands back its own copy rather than duplicating again",
      "return str_dup(buf);" not in modif and "return buf;" in modif)
desc = utility[utility.index("void generate_desc("):]
desc = desc[:desc.index("\n}")]
check("generate_desc releases every generated string",
      desc.count("str_free(shape);") == 1
      and desc.count("str_free(appear);") == 1
      and desc.count("str_free(modif);") == 1)
check("generate_desc never passes a generator straight into snprintf",
      "generate_shape(ch))" not in desc.replace("shape = generate_shape(ch);", "")
      and "generate_modif(ch));" not in desc.replace("modif = generate_modif(ch);", ""))
check("generate_desc frees the description it replaces",
      "if (IS_PC(ch))" in desc and "str_free(ch->player.short_descr);" in desc
      and "if (ch->only.pc)" not in desc)

# 4. free_char releases long_descr on the player path.
free_char = db[db.index("void free_char("):]
free_char = free_char[:free_char.index("\n/* release memory allocated for an obj struct */")]
check("free_char frees a player's long_descr",
      "str_free(ch->player.long_descr);" in free_char.split("if (IS_NPC(ch))")[1])

# 5. do_build does not leak the building it rejects.
build = buildings[buildings.index("void do_build("):]
build = build[:build.index("\n// Called in place of die()")]
check("do_build deletes a building nothing took ownership of", "delete building;" in build)

# 6. The world prototype files stay available for runtime instantiation and
# close only in the final world teardown.
check("boot records why mob_f and obj_f stay open during runtime",
      "read_object() fseek into them" in db and "not descriptors to close after boot" in db)
free_world = db[db.index("void free_world("):db.index("/* read direction data */")]
check("final world teardown closes both prototype files",
      "fclose(mob_f);" in free_world and "fclose(obj_f);" in free_world)

# The save-time line naming an object the in-memory ledger does not know. Under the claim
# model that is every item picked up since the last login, on every save, so it is a
# trace (#11): test_player_snapshot_capture.py runs it with the switch off and on.
check("the save path reports an object the ownership ledger does not know",
      "outcome=unowned_object" in capture
      and "item_ownership_runtime_lookup(object->obj_uid, &ownership)" in capture
      and "if (!ownership_loaded && persistence_trace_enabled())" in capture)
check("transfer serialization does not masquerade as an unowned player save",
      "if (audit_ownership && object->obj_uid)" in capture
      and "budget, seen, 1, false, false" in capture
      and "true, true);" in capture)

# Memory is the authority: obj_to_char places an object without asking the ownership
# catalog, and the holder's next save records a new item.
to_char = handler[handler.index("bool obj_to_char("):]
to_char = to_char[:to_char.index("void obj_from_char(")]
check("obj_to_char has no ownership gate",
      "item_ownership_runtime_lookup" not in to_char
      and "item_creation_grant_submit_to_player" not in to_char)
check("new characters initialize their item-owner revision before receiving equipment",
      "item_ownership_runtime_hydrate_owner(" in nanny
      and "item_owner_type::player" in nanny[nanny.index("void init_char("):])
check("creation grants publish only after the ownership commit",
      "struct creation_grant_queue" in movement
      and "creation_grant_completion" in movement
      and movement.index("if (!committed)", movement.index("creation_grant_completion"))
      < movement.index("else if (!publish_creation_grant(actor, request))",
                       movement.index("creation_grant_completion"))
      and "item_ownership_runtime_apply(entry.payload, result)" in movement)
check("multi-item creation rewards serialize owner revisions",
      "std::deque<pending_creation_grant> requests" in movement
      and "queue.requests.pop_front()" in movement
      and "start_creation_grant(actor, queue, &reject)" in movement
      and "expected_from_revision = from_revision" in movement
      and "expected_to_revision = to_revision" in movement)
check("container placement waits before advancing a multi-item grant queue",
      "if (creation_grant_conflicts(next))" in movement
      and "pump_creation_grants();" in movement
      and "queue.requests.pop_front()" in movement)
grant_start = movement[movement.index("bool start_creation_grant("):]
grant_start = grant_start[:grant_start.index("bool queue_creation_grant(")]
grant_publication = movement[movement.index("bool publish_creation_grant("):]
grant_publication = grant_publication[:grant_publication.index("void creation_grant_completion(")]
grant_completion = movement[movement.index("void creation_grant_completion("):]
grant_completion = grant_completion[:grant_completion.index("void creation_grant_batch_completion(")]
check("container grants commit their durable parent before live publication",
      "submit_grant(actor, object, target_container, creation_grant_owner(request), reject)"
      in grant_start
      and "obj_from_char(object);" in grant_publication
      and "obj_to_obj(object, container);" in grant_publication
      and "publish_creation_grant(actor, request)" in grant_completion
      and "put(recipient, object, container" not in grant_completion)
newbie = nanny[nanny.index("static P_obj materialize_legacy_newbie_item("):]
newbie = newbie[:newbie.index("/* check for a legal player name")]
check("newbie item keywords are captured before asynchronous grants",
      newbie.count("add_newbie_keyword(") == 1
      and newbie.index("add_newbie_keyword(obj);") < newbie.index("return obj;")
      and newbie.index("add_newbie_keyword(obj);") < newbie.index("obj_to_char(obj, ch);"))
soulbind = magic[magic.index("void load_soulbind("):]
soulbind = soulbind[:soulbind.index("void spell_contain_being(")]
check("soulbind flags are captured before asynchronous publication",
      soulbind.index("SET_BIT(obj->extra_flags, ITEM_NOSELL);") <
      soulbind.index("obj_to_char(obj, ch);"))
holiday = mail[mail.index("void do_mail("):]
check("holiday ownership metadata is captured before asynchronous publication",
      holiday.index("new_obj->value[6] = GET_PID(ch);") <
      holiday.index("obj_to_char(new_obj, ch);"))
summon = account_reward[account_reward.index("static bool summon_one("):]
summon = summon[:summon.index("static bool parse_positive")]
check("divine claims reserve cooldown before submitting an asynchronous grant",
      summon.index("account_bound_reward_summons") <
      summon.index("item_creation_grant_submit_to_player(ch, obj, ch)")
      and "OBJ_CARRIED(obj)" not in summon)
# Minimal-world death must remain valid when the optional corpse portal prototype
# is absent. This was found while exercising the player-corpse transfer boundary.
death_portal = fight[fight.index("P_obj portal = read_object(400220, VIRTUAL);"):]
death_portal = death_portal[:death_portal.index("DestroyStuff(victim,")]
check("death skips the optional corpse portal when its prototype is unavailable",
      "if (portal)" in death_portal
      and death_portal.index("if (portal)") < death_portal.index("portal->value[0]"))

if failures:
    print("\nFailed regression checks:")
    for f in failures:
        print("- " + f)
    raise SystemExit(1)
print("orphan-item session regressions passed")
