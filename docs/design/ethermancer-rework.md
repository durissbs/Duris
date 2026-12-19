# Ethermancer rework (durissbs/Duris#54)

## Player-facing changes

- Base Ethermancers gain earlier Recharge and Mass Fly, Fly, Levitate, Way of
  the Wind and Ethereal Alliance. Alliance provides flight and haste to up to
  two consenting group members (four for Tempest). It neither shares nor
  reduces incoming damage. Recharge can heal allied targets. Faerie Sight
  detects invisibility earlier with dust; Arcane Whirlwind can dispel eligible
  self-only effects rather than steal them.
- Frost Beacons have owner-specific simultaneous limits and an awareness roll
  based on effective Wisdom. Frost can maintain one additional beacon per
  tier, earns 30% longer duration and a 25% relative detection reduction.
  Use the `beacons` command to review your own active markers.
- Tempest casts Ethereal Travel sooner and arrives without spell-imposed lag;
  actively allied passengers receive four seconds and other passengers eight.
  Fighting passengers are left behind. Windwalk and Way of the Wind are
  lagless for Tempest; existing independent wait states are preserved.
  Windwalk retains the same configured range as Shadowmage Dimension Door,
  Dark Dreamer Shadow Travel and Spiritualist Spirit Jump: base range +15
  rooms (90 rooms at level 56 with the default 1.35 multiplier).
- Tempest gains Tailwind, a co-located group movement regeneration buff,
  and exclusive Tempest Terrain. Hurricane and Cyclone receive modest
  specialization-only control buffs. Binding Wind and Wind Tunnel remain
  available to their other classes.
- Frost gains Iceball, Tundra Terrain, and Path of Frost. Polar Vortex and
  Blizzard gain modest specialization-specific buffs. Lightning Ring is no
  longer a Frost spell.
- Star gains Blur, improved Double Attack, 1H Flaying, Spellstrike and an
  owner-bound Flail of Stars. Supernova can be cast indoors. Void Terrain
  removes combat footing and applies negative-plane-style drain. Zealots
  also gain Spellstrike; Scoundrels do not.
- Each specialization gains one large greater elemental at circle 11, with
  a warrior specialization and level capped at 55. Existing ordinary
  elementals remain available; the one-elemental total remains enforced.

## Initial tuning, subject to live balance testing

Tailwind: +5 movement regeneration rating, eight game hours; does not stack
with Song of Flight or another Tailwind. Tundra and Void Terrain: 60 seconds,
no overlap or protected-room casting. Tundra: 10% chance of slipping on an
otherwise eligible grounded takedown (one round of lag and prone), and +10%
Frost cold spell damage. Void: existing negative-sector cadence, 3 HP per
three pulses for eligible occupants including PCs and their pets; undead and
Protection from Undead are exempt, and protection is not consumed. Lethal
drain requires a present raidable enemy caster and is credited to them; other
exposure is nonlethal and respects raidability and protected rooms. Void
removes combat footing without causing a physical fall or altering the room's
stored sector. Path of Frost: 30 seconds, caster and nearby active allies only;
no public trail.

Cyclone's primary failed-save flying stun roll extends from 50 to 60 for
Tempest only (same lag). Hurricane: +10% damage, +5 percentage points of
outdoor knockdown threshold (flying) or +3 (grounded). Polar Vortex: +1 save
modifier (+2 to +3), no reapplication of Frost's major paralysis on a victim
already under major paralysis. Blizzard: +15% damage.

Squall is unchanged. At level 56 its raw per-target damage is 281–300 before
modifiers; flying and Wind Tunnel each multiply by 1.2, Binding Wind divides
by 1.2, indoors halves and the default PvP factor halves again. The existing
area scaling and defenses still apply. Retest after removing Tempest access to
the two wind effects before deciding whether to change Squall.

The Flail of Stars has an initial combined 1-in-60 proc chance, with Solar
Flare added to its pool at level 56. Spellstrike makes at most three
independent skill rolls on eligible normal melee opportunities (80 cap,
level 46); it does not create additional attacks. Battle Mages Aura keeps guaranteed
eligibility but respects the three-opportunity cap for these specs. Test both Star and Zealot
at levels 46, 51 and 56 before release.

These are implementation starting values, not a claim of live balance or
completed acceptance testing. Refer to issue #54 for the full test plan.
