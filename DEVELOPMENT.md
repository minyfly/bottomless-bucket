# How Bottomless Bucket works

Notes for anyone reading or changing the code. The player guide is [mod/bottomless_bucket/README.md](mod/bottomless_bucket/README.md); building and testing are in the [README](README.md#building-from-source).

The loader's SDK has no grain or bucket API, so the mod finds the game's own grain system in memory and queues new grains through the same routine the game uses. It never moves or deletes existing grains.

## Files

| Path | Role |
| --- | --- |
| `mod/bottomless_bucket/mod.toml` | Manifest: loader 2.4.0, the live-tested `game` builds, the `tick` event and the four settings. |
| `mod/bottomless_bucket/bottomless_bucket.c` | `DllMain`, the tick callback, keyboard and controller toggles, settings polling, the one-time settings-file tidy, the player card. |
| `mod/bottomless_bucket/refill.c` / `refill.h` | Choosing the bucket, locking the target, counting, placement, native queueing, the on/off/paused rule, log lines. |
| `mod/bottomless_bucket/scan.c` / `scan.h` | Address scanner (reads the mapped `dirttown.exe`), the `5c25db8fe242` fallback table, the queue-routine pattern. |
| `mod/bottomless_bucket/settings_cleanup.c` / `.h` | Retired setting names, the current settings' help text, and the rule that tidies the INI. |
| `mod/bottomless_bucket/pad.c` / `pad.h` | Controller binding parser, press/hold logic, XInput polling. |
| `mod/bottomless_bucket/grain.h` | The game's grain and container-pose records, world/local transforms. |
| `mod/bottomless_bucket/debug.c` / `debug.h` | Developer-mode diagnostics: spacing, gaps, following new grains, the numbers card. |
| `tests/refill-polish-smoke.c` | Offline test of the refill logic with a simulated loader, queue and readback. |
| `tests/scan-smoke.c` | Offline test of the scanner against a `dirttown.exe` mapped from disk. |
| `scripts/Build-BottomlessBucket.ps1` | Builds the DLL with Zig and packs the release zip (`-Zip`). |
| `scripts/ConvertTo-PlainReadme.ps1` | Turns the player `README.md` into the zip's plain-text `README.txt`. |
| `scripts/Compare-BucketDumps.ps1` | Counts bucket grains in two of the game's debug dumps. |
| `scripts/Read-DtPack.ps1` | Read-only lister/extractor for the game's `data.pack` (a PowerShell port of the loader's `tools/dt_files.py`), used to check default key bindings. |

## On, off and paused

The mod starts off. The keyboard or controller toggle only counts while the player drives a large loader (`MachineName` is `large_loader` or `large_loader_<n>`; the SDK has no machine-class call). Elsewhere a press does nothing and shows nothing, so D-pad Down keeps its on-foot use (stake height).

The player's choice (`wanted`) is kept apart from whether the refill runs (`wanted` and driving a large loader). Getting out logs `mode=paused reason=left-loader` and resets the refill; getting back in logs `mode=on reason=back-in-loader`. A tick where `Controlled` returns nothing counts as no change. Leaving the site or joining multiplayer turns it off and forgets the choice. The rule is `mode_step` in `refill.c`.

## Which container is the bucket

Haulers, crushers and tippers are grain containers too. Once a load locks, that machine's container is remembered until the site changes, and other containers are ignored. Before that, the bucket is the only container holding at least 128 grains; with two such loads and nothing learned, the mod waits and logs `refill=bucket-choice` once per switch-on. No positions are used: `PlayerPos` was seen to return (0,0,0), and the grain frame is not the world frame.

Known limit: a learned container index is trusted until the site changes. If containers were renumbered mid-site, it could point at another container.

## Target and refill

- **Target.** The count and fill height lock once the load has settled: at least 128 grains steady for 400 ms. Switching on mid-scoop is fine. If more gravel arrives before the first pour, the target re-locks.
- **Start.** Refilling starts after the first loss of 16 grains.
- **Admission.** Up to `grains per batch` grains at most every 33 ms, trimmed to the free room in the game's pending queue. The count toward the target is physical: tagged grains plus untagged live grains inside the scoop's box, plus unresolved requests. (With the bucket curled far back the game leaves new grains untagged, so tags alone undercount.)
- **Placement.** A 0.1 m spatial hash holds tagged, loose and reserved grains. Candidates are the settled scoop's grain sites, deepest first. A site needs no grain centre within 0.9 x the measured spacing, and must be either a hole with half a grain of gravel above it, or resting on the floor site of its column or on a grain directly below (bottom-up). New grains get the bucket's full rigid-body velocity; stock physics takes over from there.
- **After a pour** the raised bucket tops off to the target. It pauses at the target, or after 400 ms with no open spot (`placement-saturated`), until the next forward tip.

## Game addresses

At load a short worker thread scans the mapped `dirttown.exe` (read only; pages are checked with `VirtualQuery` first) and logs one `scan:` line. Refill waits (`address-scan-running`) until it finishes.

| Item | Rule | On `5c25db8fe242` |
| --- | --- | --- |
| queue routine | prologue `41 56 57 56 53 48 83 EC ?? 48 B8 AB AA AA AA AA AA AA AA 49 89 CA`; exactly one match, at a `.pdata` function start (`0xAAAAAAAAAAAAAAAB` is the divide-by-3 constant for the 48-byte grain record) | `0x12dc740` |
| free slots, pending | inside the queue routine, the vector-size idiom `mov r,[b+d(+8)]` / `sub` / `sar r,s` (/ `imul r,magic`) gives field `d` and the record size. Free slots = the only 4-byte vector, pending = the only 48-byte one | `0x2f8`, `0x310` |
| grain-system methods | functions that touch both fields and size one of them with its record size | 5 functions |
| site to grain system | vote over `lea rcx,[reg+d]` followed by `call <method>`; needs 3+ votes and twice any rival | `0x4a70` |
| grain snapshot | over the functions called with `rcx = site+system`: the only other vector whose usual record size is 48 | `0x4c8` |
| container poses, stride | same functions: the only vector with records of 512 bytes or more; the stride must also appear as `imul r,r,imm32` | `0x5c8`, stride `0x560` |

On a build in the table (only `5c25db8fe242`) the table fills in a missed item and wins on disagreement. Elsewhere, if any item is missing, refill stays off: `refill=skipped reason=<item>-not-found`, and the card says "Not available in this game version". There is no game-ID check. On staging2 build `3c3449b46d64` the offline scan found all 7 items (queue `0x1351700`, grain system `0x4a90`, the rest unchanged).

Before the first native call in each site, `check_layout` tests the found fields once: 48-byte snapshot records with `alive` only 0 or 1 and finite positions; 4-byte free-slot ids below 524,288 that are mostly not live; 48-byte pending records; a finite, orthonormal bucket pose. A failure stops refill for the site (`refill=skipped reason=<item>-check-failed`); a pass logs `refill=checks ok`.

Assumed and checked: `sizeof(Grain) == 48` and the container tag (`0x84000000`, bits 16-19 = container).

## Settings file tidy

The loader adds INI rows for new settings and keeps existing values, but never removes rows a mod stops declaring and never updates the note above a row. On the first tick, `tidy_settings_file` reads `<game folder>\mod_configs\bottomless_bucket.ini`, removes rows (and their notes) for retired settings, rewrites stale notes above current rows to `# <help>`, writes a `.tmp` and swaps it in. Values are never touched, and nothing is written when nothing changes. It logs `settings: removed=N (...) notes_refreshed=N (...)`.

**When changing settings:**
- When a setting is removed or renamed in `mod.toml`, add its old name to `retired_settings[]` in `settings_cleanup.c`.
- When a setting's help text changes in `mod.toml`, change it in `current_settings[]` too.

`refill-polish-smoke` fails if `current_settings[]` differs from `mod.toml` in any name or help, or if a current name is retired.

## Log lines

All lines go to `mods/modloader.log`, prefixed `bottomless_bucket:`.

**Always written:**
- `ready: mod=... loader=... api=... game=...`, or `inactive: ...` if the loader can't run the mod.
- `settings: removed=... notes_refreshed=...` (first tick, only when the INI changed), or `settings: could not tidy the file (error N)`.
- `options grains_per_batch=N developer_mode=on|off` at start and on each change.
- `controller=<label>`, or `controller=unreadable ...` / `controller=unavailable ...`.
- `scan: found=N/7 ...`, each item as `name=0x.../pattern`, `/table`, `/table-pattern-differs(...)` or `missing`, then `refill=addresses-ready` or `refill=unavailable`.
- `mode=on|off reason=hotkey|controller|entered-site|left-site|multiplayer-session`, `mode=paused reason=left-loader`, `mode=on reason=back-in-loader`.
- `refill=bucket-choice ...`, `refill=armed container=... bucket_grains=... target=...`, `refill=checks ok grain_slots=N`, `refill=full ... batches=N`, `refill=placement-saturated ...`.
- Problems: `refill=skipped reason=...`, `refill=blocked reason=...`.

**Developer mode only:** `refill=ceiling-locked` (target, fill height, spacing), `refill=waiting reason=...` on each change, `refill=batch` (batch 1 and every 16th: counts, placement depth, rejections, gaps, `queue_clamped_to`), and `refill=physics` each second (follows each new grain for 500 ms: `ejected`, speeds, `finished_in_bucket`, with a stock-grain baseline). The 3 m/s ejection threshold also catches normal pouring, so read `ejected` against the stock baseline, not against zero.

## Testing in game

1. In a single-player site, get in the large loader and press D-pad Down (or Ctrl+Shift+B). Expect the note `Bottomless Bucket on` and the card `Scoop a load to start`.
2. Scoop. The card should read `Hold the bucket still`, then `Ready: N grains` (`refill=armed` in the log).
3. Pour. The card should read `Refilling: x of N`.
4. Curl back and hold. The bucket refills from the floor up and the card reaches `Full - tip to pour`. Pour again without scooping.
5. Press the toggle again: note `Bottomless Bucket off`, the card goes away and the log stops reporting batches.
6. Set `developer mode = on` in the INI: within a second the numbers card replaces the player card, and the next pour logs `refill=batch` and `refill=physics` lines.

The game writes a debug dump on F8 (or Debug dump in the esc menu); `scripts/Compare-BucketDumps.ps1 -Before <zip> -After <zip>` counts bucket-tagged grains in two of them. Mid-pour the game untags most of the load, so judge what is in the bucket by grain positions, not tags.
