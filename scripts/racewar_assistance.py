"""Phase 3 policy built on the verified Phase 2 score and hysteresis."""
from dataclasses import dataclass, replace
from fractions import Fraction

from racewar_scoring import State, advance, target

REVISION = 7
HOUR = 3600
MAX_AGE = 2 * HOUR
SUSTAINED_HOURS = 48


@dataclass(frozen=True)
class Controller:
    state: State
    severe: int = 0
    stable_target: int = 0
    stable_hours: int = 0


def initial(epoch):
    return Controller(State(season=epoch + 1, revision=REVISION))


def evaluate(controller, *, hour, score, full_window, population_verified,
             good_hours, evil_hours, bootstrap=False):
    old = controller.state
    wanted = target(score) if full_window else None
    consecutive = old.available and hour == old.hour + 1
    state = advance(old, season=old.season, revision=REVISION, hour=hour,
                    score=score, full_window=full_window)
    if wanted is None:
        return Controller(state)
    good, evil = Fraction(good_hours), Fraction(evil_hours)
    if min(good, evil) < 0:
        raise ValueError("negative account hours")
    side = (wanted > 0) - (wanted < 0)
    severe = 0
    if population_verified and good + evil and side:
        weaker = good if side > 0 else evil
        if weaker * 10 < 3 * (good + evil):
            severe = side
            if consecutive and controller.severe * side > 0:
                severe = side * min(SUSTAINED_HOURS, abs(controller.severe) + 1)
    stable = 0 if not wanted else 1
    if wanted and consecutive and controller.stable_target == wanted:
        stable = min(SUSTAINED_HOURS, controller.stable_hours + 1)
    can_raise = side * old.tier >= 0 and side * state.tier >= 0 and abs(state.tier) < abs(wanted)
    if can_raise and bootstrap and stable >= SUSTAINED_HOURS:
        state = replace(state, tier=wanted, candidate=0, streak=0, last_transition=hour)
    elif (can_raise and abs(wanted) >= 3 and abs(state.tier) < 3
          and abs(severe) >= SUSTAINED_HOURS
          and (old.last_transition is None or hour - old.last_transition >= 24)):
        state = replace(state, tier=3 * side, candidate=0, streak=0, last_transition=hour)
    return Controller(state, severe, wanted, stable)


def active_tier(controller, *, epoch, now, enabled):
    state = controller.state
    end = (state.hour + 1) * HOUR
    if (not enabled or state.season != epoch + 1 or state.revision != REVISION
            or not state.available or state.hour < 0 or not end <= now < end + MAX_AGE
            or not -4 <= state.tier <= 4):
        return 0
    return state.tier


def economy_eligible(tier, good, evil, samples, verified):
    good, evil = Fraction(good), Fraction(evil)
    if min(good, evil) < 0 or samples < 0:
        raise ValueError("negative cargo measure")
    if not tier or not verified or samples < 10 or not good + evil:
        return False
    return 5 * (good if tier > 0 else evil) < 2 * (good + evil)
