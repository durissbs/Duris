"""Contracts preventing saved inventory from becoming duplicate room drops."""

from _paths import SRC
from pathlib import Path

from contract_text import contains


ROOT = Path(__file__).resolve().parents[2]
handler = (SRC / "handler.c").read_text()
limits = (SRC / "limits.c").read_text()
affects = (SRC / "affects.c").read_text()
actoth = (SRC / "actoth.c").read_text()
rooms = (SRC / "specs.room.c").read_text()
actwiz = (SRC / "actwiz.c").read_text()
fight = (SRC / "fight.c").read_text()
comm = (SRC / "comm.c").read_text()


def body(text, signature):
    start = text.index(signature)
    opening = text.index("{", start)
    depth = 0
    for position in range(opening, len(text)):
        if text[position] == "{":
            depth += 1
        elif text[position] == "}":
            depth -= 1
            if depth == 0:
                return text[start:position + 1]
    raise AssertionError(f"unterminated function: {signature}")


saved_extract = body(handler, "void extract_char_after_terminal_save(P_char ch)")
assert saved_extract.index("CHAR_RFLAG_TERMINAL_ITEMS_SAVED") < saved_extract.index(
    "extract_char(ch)"
)

extract = body(handler, "void extract_char(P_char ch)")
assert contains(extract, "terminal_items_saved")
assert extract.count("extract_char_items(ch, terminal_items_saved)") == 2
items = body(handler, "static void extract_char_items(P_char ch, bool terminal_items_saved)")
assert items.count("terminal_items_saved || ch->in_room == NOWHERE") == 2
assert items.index("terminal_items_saved || ch->in_room == NOWHERE") < items.index(
    "obj_to_room(obj, ch->in_room)"
)

# Each non-death terminal-save flow must use the saved-item extraction path.
idle_rent = body(limits, "void point_update(void)")
assert idle_rent.index("persistence_save_character_terminal(i, RENT_LINKDEAD)") < idle_rent.index(
    "extract_char_after_terminal_save(i)"
)
assert idle_rent.index("if (GET_STAT(i) == STAT_DEAD)") < idle_rent.index(
    "persistence_save_character_terminal(i, RENT_LINKDEAD)"
)

camp = body(affects, "int camp(P_char ch)")
assert camp.index("persistence_save_character_terminal(ch, RENT_CAMPED)") < camp.index(
    "extract_char_after_terminal_save(ch)"
)
assert camp.count('sql_log_player_login(ch, "logout")') == 1
assert camp.index('sql_log(ch, CONNECTLOG, "Camped")') < camp.index(
    "if (!locker_leave_for_extraction(ch))"
) < camp.index('sql_log_player_login(ch, "logout")') < camp.index(
    "redis_player_offline(ch)"
) < camp.index("extract_char_after_terminal_save(ch)")

quit_flow = body(actoth, "void do_quit(P_char ch")
assert quit_flow.index("persistence_save_character_terminal(ch, RENT_INN)") < quit_flow.index(
    "extract_char_after_terminal_save(ch)"
)

for inn_signature in ("int inn(", "int undead_inn("):
    inn = body(rooms, inn_signature)
    assert "persistence_save_character_terminal" in inn
    assert "extract_char_after_terminal_save(ch)" in inn

ghost_attempt = body(actwiz, "static bool extractlink_attempt(P_char ch")
assert ghost_attempt.count("extract_char_after_terminal_save(vict)") == 1
assert ghost_attempt.index(
    "persistence_save_character_terminal(vict, RENT_LINKDEAD)"
) < ghost_attempt.index("extract_char_after_terminal_save(vict)")
ghosts = body(actwiz, "void do_extractlink(P_char ch")
assert ghosts.count("extractlink_attempt(ch, vict)") == 1

death = body(fight, "void die(P_char ch, P_char killer)")
assert death.index("persistence_save_character_terminal(ch, RENT_DEATH)") < death.index(
    "extract_char_after_terminal_save(ch)"
)
assert "event_death_extract_retry" not in fight

shutdown = body(comm, "void game_loop(")
assert shutdown.index("persistence_save_all_characters_terminal(RENT_CRASH)") < shutdown.index(
    "extract_char_after_terminal_save(point->character)"
)
assert "extract_char(point->character)" not in shutdown

print("terminal saved-item extraction contracts passed")
