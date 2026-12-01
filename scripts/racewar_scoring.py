"""Pure, observation-only racewar scoring over verified aggregate windows.

No database, gameplay, or publication side effects. The caller must establish
source coverage and serialize/persist recommendation updates atomically.
"""

from dataclasses import dataclass
from fractions import Fraction

DOMAINS = ("land_pvp", "zones", "population", "naval_pvp", "cargo", "progression")
DEFAULT_WEIGHTS = (30, 25, 20, 8, 7, 10)


@dataclass(frozen=True)
class Domain:
    good: Fraction
    evil: Fraction
    samples: int
    complete: bool


@dataclass(frozen=True)
class Score:
    good: Fraction | None
    coverage: int

    @property
    def evil(self):
        return None if self.good is None else 100 - self.good


def calculate(domains, weights=DEFAULT_WEIGHTS):
    """Return percentage and covered weight; unknown is never treated as zero."""
    if len(weights) != len(DOMAINS) or any(
        type(w) is not int or w < 0 for w in weights
    ) or sum(weights) != 100:
        raise ValueError("invalid weights")
    if set(domains) != set(DOMAINS):
        raise ValueError("explicit observation required for every domain")
    coverage = 0
    weighted = Fraction(0)
    population_valid = False
    for name, weight in zip(DOMAINS, weights):
        domain = domains[name]
        if (
            not isinstance(domain, Domain)
            or type(domain.samples) is not int
            or domain.samples < 0
            or type(domain.complete) is not bool
            or any(type(v) not in (int, Fraction) or v < 0
                   for v in (domain.good, domain.evil))
        ):
            raise ValueError("invalid domain observation")
        total = domain.good + domain.evil
        valid = domain.complete and domain.samples >= 10 and total > 0
        if name == "population":
            population_valid = valid
        if valid:
            coverage += weight
            weighted += weight * Fraction(domain.good, total)
    if coverage < 80 or not population_valid:
        return Score(None, coverage)
    return Score(100 * weighted / coverage, coverage)


def target(score):
    """Signed tier: positive assists Good, negative assists Evil, zero neutral."""
    if score.good is None:
        return None
    if not 0 <= score.good <= 100:
        raise ValueError("score outside percentage range")
    weaker = min(score.good, 100 - score.good)
    tier = 0 if weaker >= 45 else 1 if weaker >= 40 else 2 if weaker >= 35 else 3 if weaker >= 25 else 4
    return tier if score.good <= 50 else -tier


@dataclass(frozen=True)
class State:
    season: int
    revision: int
    hour: int = -1
    tier: int = 0
    candidate: int = 0
    streak: int = 0
    last_transition: int | None = None
    available: bool = False


def advance(state, *, season, revision, hour, score, full_window):
    """Advance one completed UTC hour; historical replay uses its own state.

    Caller establishes the watermark and full seven-day window. Persist the
    returned state and evaluation slot together; do not publish stale state.
    """
    if any(type(v) is not int or v <= 0 for v in (season, revision)):
        raise ValueError("invalid season or revision")
    if type(hour) is not int or hour < 0 or type(full_window) is not bool:
        raise ValueError("invalid evaluation slot")
    if season != state.season:
        raise ValueError("season rollover requires fresh state")
    if hour <= state.hour or revision < state.revision:
        raise ValueError("stale or duplicate evaluation")
    wanted = target(score) if full_window else None
    consecutive = hour == state.hour + 1 and revision == state.revision
    if wanted is None:
        return State(season, revision, hour, state.tier, 0, 0,
                     state.last_transition, False)
    current = state.tier
    # Always recover through neutral before assisting the opposite side.
    if current * wanted < 0:
        wanted = 0
    direction = (wanted > current) - (wanted < current)
    if direction == 0:
        return State(season, revision, hour, current, 0, 0,
                     state.last_transition, True)
    step = current + direction
    escalating = abs(step) > abs(current)
    streak = state.streak + 1 if (
        consecutive and state.available and state.candidate == step
    ) else 1
    required = 24 if escalating else 48
    last = state.last_transition
    if streak >= required and (last is None or hour - last >= 24):
        return State(season, revision, hour, step, 0, 0, hour, True)
    return State(season, revision, hour, current, step, min(streak, required),
                 last, True)
