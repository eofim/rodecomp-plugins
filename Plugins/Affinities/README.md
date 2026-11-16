# Affinities

Native equipment extension for the rebuilt rodecomp Ragexe 2026-02-19.
Adds six slots below the local character's **Equip** page in Alt+Q. The first
three are unlocked by default; the remaining slots follow the server's account
unlock state. The normal equipment, costume, title and damage-skin pages keep
their original handlers.

## Build and enable

```powershell
python scripts/build.py --no-exe --plugin Affinities
```

Output: `build/plugins/Affinities.dll`, `.pdb` and `.plugin`. Install those files
through ro-plugins against the matching rebuilt Ragexe with its plugin loader.
The manager's ordinary plugin enable/disable switch controls the whole feature.
Restart the client after changing it.

The plugin is not automatically installed into a running game or a production
client. It does not change the rodecomp source or reuse addresses from the old
2025 executable.

## Server contract

| Slot | Equipment mask | Internal item slot | Lua equipment ID |
| --- | --- | --- | --- |
| 1 | `0x00400000` | 16 | 36 |
| 2 | `0x00800000` | 17 | 37 |
| 3 | `0x01000000` | 18 | 38 |
| 4 | `0x02000000` | 19 | 39 |
| 5 | `0x04000000` | 20 | 40 |
| 6 | `0x08000000` | 21 | 41 |

Unlocks use the existing 14-byte `0141` packet: a 32-bit `AFFS` tag
(`0x41464653`) at offset 2, guard `0xA6060001` at offset 6 and count 3..6 at
offset 10, all little endian. Reserved AFFS packets with an invalid guard/count
are consumed and logged; unrelated status packets go to the original handler.
The server maps `#MOREAFFINITIS` values 0/1/2/3+ to 3/4/5/6 slots. Inventory
reset clears cached items and restores the default three slots until resync.

Items must be equipment with the appropriate affinity location bits in both
the item database and itemInfo. Drag an identified inventory item to an unlocked
slot to send the native equip request. Double-click an equipped icon to unequip;
hover and right-click use the native tooltip/item-description paths. Items are
retained during initial list loading, equip ACKs, subsequent property updates
and unequip ACKs, including the stale-identity check on removal.

Affinity items use separate storage; the game's ten-element equipment, alternate
equipment and equipment-swap arrays are not enlarged or indexed out of bounds.
Affinity slots are local equipment only: other-player equipment views and
affinity equipment-swap sets are not added by this plugin. Native unequip-all
continues to use its normal location mask; remove affinities individually.

### Card/random-option layouts are a separate requirement

This plugin keeps rodecomp's existing item records and packet parsers. It does
**not** implement the old cumulative executable's six-card/nine-option expansion.
The server and client must already agree on item-record layouts.

The adjacent Kafraverse-Server checkout currently enables
`KAFRAVERSE_CARD_SLOTS6` and `KAFRAVERSE_RANDOM_OPTIONS9` in
`src/config/custom_mod.hpp`, while this rodecomp's `ITEM_INFO` has four cards and
five random options. This plugin alone therefore does not establish protocol
compatibility with that expanded server build. The six-card/nine-option client
profile has been reverted; the client uses four cards and five options.
No server flags were changed.

## Lua HUD

The built-in layout works without additional resources. Add the table from
`AffinityHUD.lua.example` to the hotkey Lua VM's `hateffect_f.lua/.lub` to customize
panel height, title, background, six positions, spacing, frame and lock textures.
Frames and locks are centered using their actual texture dimensions; a 34x34
frame can surround each 24x24 item icon. Empty images use native drawn squares/X.
The additional height is present only on the local Equip tab and not when minimized.
Stored window placement uses the native height to avoid cumulative expansion.

Existing `WAffinityHUD(index, width)` functions are supported with five results:
four numbers and a string. Indices: 0 panel settings, 1..6 positions, -1 lock,
-2 frame and -3 title. Older helpers without -2/-3 retain their old behavior.
The embedded `RoAffinitiesQuery` validates values and falls back to table/default
settings when an existing helper throws. It does not replace `WAffinityHUD`.

`HudQuery.inc` embeds `HudQuery.lua`. After changing the Lua helper, regenerate it:

```python
from pathlib import Path
p = Path('Plugins/Affinities')
(p / 'HudQuery.inc').write_text('R"lua(\n' + (p / 'HudQuery.lua').read_text() + '\n)lua"\n')
```

## Validation

```powershell
python scripts/test_affinities.py
python -m pip install --target build/tests/affinities/python-deps lupa
python scripts/test_affinities.py --lua --startup --client "path/to/client"
```

Checks cover masks, guarded unlock counts, invalid inputs, Lua 5.1 settings,
legacy helpers and real DLL initialization against the rebuilt executable.
The startup test patches only a test copy to exit after plugin initialization,
before the Ragexe CRT; it does not start a game/login session. In-game rendering,
server equip/unequip round trips and map/relogin transitions still require a
compatible server and gameplay validation.

## Hook implementation and license

Uses [MinHook v1.3.4](https://github.com/TsudaKageyu/minhook/tree/v1.3.4), vendored
under `vendor/minhook`, to retain typed calls to the original functions.
Initialization prepares all 22 hooks before enabling them, rejects shared export
addresses/already-detoured targets and removes its hooks if initialization fails.
Virtual UI overrides are resolved by exported names rather than MSVC vcall thunks.
Do not combine with another plugin replacing these same session/equipment methods.

Preserve [the MinHook license](vendor/minhook/LICENSE.txt) with binary distributions.
The four `MinHook_*.cpp` files compile the upstream C sources with this repository's
existing C++ plugin builder. No additional runtime DLL is required.

Behavior sources: Kafraverse-Server `tools/client/affinity_slots6/slots.c`,
`hateffect_affinity_hud.lua`, `src/map/custom/affinity_system.cpp` and
`src/common/mmo.hpp`; current rodecomp Session, GameMode and UIEquipWnd sources.
