"""Phase 3 policy built on the verified Phase 2 score and hysteresis."""
from dataclasses import dataclass, replace
from fractions import Fraction

from racewar_scoring import State, advance, target

REVISION = 8
HOUR = 3600
MAX_AGE = 2 * HOUR
SUSTAINED_HOURS = 48
# Longer than the one-day scoring window: one collector gap makes every
# window that overlaps it unavailable, which is at least 24 hours.
OUTAGE_RESET_HOURS = 48
RECOVERY_HOURS = 2


@dataclass(frozen=True)
class Controller:
    state: State
    severe: int = 0
    stable_target: int = 0
    stable_hours: int = 0
    population_only: bool = False
    bootstrap_used: bool = False
    suspended_since: int | None = None
    recovery_target: int = 0
    recovery_hours: int = 0


def initial(epoch):
    return Controller(State(season=epoch + 1, revision=REVISION))


def population_side(good_hours, evil_hours):
    good, evil = Fraction(good_hours), Fraction(evil_hours)
    if min(good, evil) < 0:
        raise ValueError("negative account hours")
    total = good + evil
    if not total:
        return 0
    return 1 if 10 * good < 3 * total else -1 if 10 * evil < 3 * total else 0


def sparse_stones_verified(stones, activity, verified):
    """A small complete sample is not missing evidence; never ignore bad receipts."""
    return (verified and activity["unique_accounts"] >= 10 and not activity["ambiguous_rows"]
            and not any(stones[key] for key in
                        ("unknown_attribution", "unknown_configuration", "unmatched_awards"))
            and 0 <= stones["known_touches"] - stones.get("paired_other_only", 0) < 10)


def evaluate(controller, *, hour, score, full_window, population_verified,
             good_hours, evil_hours, bootstrap=False, sparse_verified=False):
    old = controller.state
    wanted = target(score) if full_window else None
    contiguous = hour == old.hour + 1
    if hour <= old.hour:
        raise ValueError("duplicate or stale hour")
    # Preserve short-outage history, never its authority. A skipped hour is
    # an outage too, even when the process did not publish an unavailable row.
    suspended = controller.suspended_since
    if old.tier and not contiguous:
        suspended = suspended if suspended is not None else old.hour + 1
    if old.tier and not old.available and suspended is None:
        suspended = old.hour
    # A skipped observation invalidates population-only authority; it must
    # build a new independently verified severe streak before granting again.
    if controller.population_only and not contiguous:
        old = replace(old, tier=0, candidate=0, streak=0, available=False)
        suspended = None
    # Contiguous unavailable hours are counted below; qualified recovery hours
    # do not age the outage. Only a skipped stretch is judged by elapsed time.
    if suspended is not None and not contiguous and hour - suspended >= OUTAGE_RESET_HOURS:
        old = replace(old, tier=0, candidate=0, streak=0, available=False)
        suspended = None
    pop = population_side(good_hours, evil_hours) if full_window and population_verified else 0
    sparse = wanted is None and full_window and sparse_verified and pop != 0
    side = (wanted > 0) - (wanted < 0) if wanted is not None else pop if sparse else 0
    # A T1/T2 progression target is not evidence for a T3 shortcut.
    qualifying = pop == side and side != 0 and (sparse or abs(wanted) >= 3)
    severe = side if qualifying else 0
    if qualifying and contiguous and controller.severe * side > 0:
        severe = side * min(SUSTAINED_HOURS, abs(controller.severe) + 1)
    stable = 1 if wanted else 0
    if wanted and contiguous and controller.state.available and controller.stable_target == wanted:
        stable = min(SUSTAINED_HOURS, controller.stable_hours + 1)

    if wanted is None:
        # Population-only emergency assistance is explicitly separate from
        # the normalized score. At most T3, after 48 verified hours; no economics.
        eligible = sparse and abs(severe) >= SUSTAINED_HOURS
        if eligible and suspended is None and old.tier * side >= 0:
            transition = old.last_transition
            if old.tier == 3 * side or transition is None or hour - transition >= 24:
                state = State(old.season, REVISION, hour, 3 * side, 0, 0,
                              transition if old.tier == 3 * side else hour, True)
                return Controller(state, severe, 0, 0, True, controller.bootstrap_used)
        # Retain a normal grant during a short gap, but never carry a
        # population-only grant without its own sustained evidence.
        if old.tier and not controller.population_only:
            suspended = hour if suspended is None else suspended
            if hour - suspended + 1 >= OUTAGE_RESET_HOURS:
                old = replace(old, tier=0)
                suspended = None
        else:
            old = replace(old, tier=0)
            suspended = None
        state = State(old.season, REVISION, hour, old.tier, 0, 0,
                      old.last_transition, False)
        return Controller(state, severe, 0, 0, False, controller.bootstrap_used,
                          suspended_since=suspended)

    if suspended is not None and old.tier:
        # Neutral/opposite evidence invalidates the old grant immediately.
        if wanted * old.tier <= 0:
            old = replace(old, tier=0, candidate=0, streak=0,
                          last_transition=hour, available=False)
        else:
            recovery = (controller.recovery_hours + 1
                        if contiguous and controller.recovery_target == wanted else 1)
            if recovery < RECOVERY_HOURS:
                state = State(old.season, REVISION, hour, old.tier, 0, 0,
                              old.last_transition, False)
                return Controller(state, 0, 0, 0, controller.population_only,
                                  controller.bootstrap_used, suspended, wanted, recovery)
            # Never restore a stronger grant than the fresh evidence supports.
            restored = side * min(abs(old.tier), abs(wanted))
            state = State(old.season, REVISION, hour, restored, 0, 0,
                          hour if restored != old.tier else old.last_transition, True)
            return Controller(state, 0, wanted, recovery, False, controller.bootstrap_used)
    # Do not inherit the population-only grant if progression evidence
    # disagrees. A new progression qualification must build from neutral.
    if controller.population_only and (old.tier * wanted <= 0 or abs(wanted) < 3):
        old = replace(old, tier=0, candidate=0, streak=0, last_transition=hour, available=False)
    state = advance(old, season=old.season, revision=REVISION, hour=hour,
                    score=score, full_window=full_window)
    can_raise = side * old.tier >= 0 and side * state.tier >= 0 and abs(state.tier) < abs(wanted)
    used = controller.bootstrap_used
    if can_raise and bootstrap and not used and stable >= SUSTAINED_HOURS:
        state = replace(state, tier=wanted, candidate=0, streak=0, last_transition=hour)
        used = True
    elif (can_raise and abs(wanted) >= 3 and abs(state.tier) < 3
          and abs(severe) >= SUSTAINED_HOURS
          and (old.last_transition is None or hour - old.last_transition >= 24)):
        state = replace(state, tier=3 * side, candidate=0, streak=0, last_transition=hour)
    return Controller(state, severe, wanted, stable, False, used)


def active_tier(controller, *, epoch, now, enabled):
    state = controller.state
    end = (state.hour + 1) * HOUR
    if (not enabled or state.season != epoch + 1 or state.revision != REVISION
            or not state.available or state.hour < 0 or not end <= now < end + MAX_AGE
            or not -4 <= state.tier <= 4):
        return 0
    return state.tier


def economy_candidate(tier, good_volume, evil_volume, good_profit, evil_profit,
                      accounts, routes, verified):
    """A conservative economic diagnostic, never an activation authority."""
    good, evil = Fraction(good_volume), Fraction(evil_volume)
    gp, ep = Fraction(good_profit), Fraction(evil_profit)
    if min(good, evil, accounts, routes) < 0:
        raise ValueError("negative cargo measure")
    if not tier or not verified or accounts < 10 or routes < 2 or not good + evil:
        return False
    gp, ep = max(0, gp), max(0, ep)
    if not gp + ep:
        return False
    return (5 * (good if tier > 0 else evil) < 2 * (good + evil)
            and 5 * (gp if tier > 0 else ep) < 2 * (gp + ep))
