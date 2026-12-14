# Bottomless Bucket 1.0.1

A code mod for Dirt Town. With the mod on, the large loader's bucket refills while you pour, so one scoop keeps pouring. Turn it off and the bucket drains normally.

## Requirements

- Dirt Town Mod Loader 2.4.0 or newer (Nexus mod 87), installed as `version.dll` beside `dirttown.exe`.
- Windows 10 or newer.
- Tested on Dirt Town 0.2.0, game IDs `5c25db8fe242` (Steam build 27290801) and `25c710534b58` (Steam build 27366926, the December 13, 2026 update; needs loader 4.0.1 or newer). The mod finds what it needs in the game itself at start-up. It isn't tied to those builds: it runs on any game build your loader supports, so after a game update you only need a loader that knows the new build. If something it needs is missing, only the refill turns off; the toggle and card still work.
- Single player only. The mod switches itself off in multiplayer sessions.

## Install

Unzip so that `mods/bottomless_bucket/` sits beside `dirttown.exe`, or drop the zip into the `mods` folder as it is. Start the game and check `mods/modloader.log` for `bottomless_bucket: ready: mod=1.0.1`.

To remove the mod, delete `mods/bottomless_bucket` (or the zip). To park it without deleting, put `_` in front of its name. Your settings file is left in `mod_configs`.

## Use

1. Get in the large loader. Press **D-pad Down** on your controller, or `Ctrl+Shift+B` on the keyboard. A note at the top says **Bottomless Bucket on**.
2. Scoop a load and hold the bucket still for a moment.
3. Pour. The bucket keeps refilling. Curl it back and it tops off to the amount you scooped.
4. Press the same button again to turn it off.

The mod only runs while you drive a large loader. Get out and it pauses; get back in and it carries on if you left it on, then locks onto the next load you scoop. The button only works in a large loader. Pressing it on foot or in another machine does nothing, so D-pad Down keeps its own jobs there (stake height on foot, the dozer's blade pitch and others). Changing site always starts with the mod off.

While the mod is on, a **Bottomless Bucket** card at the bottom of the screen shows what it is doing:

| Card says | Meaning |
| --- | --- |
| Scoop a load to start | No load in the bucket yet. |
| Hold the bucket still | Measuring the load. |
| Ready: 4,451 grains | Locked to this amount. Tip to pour. |
| Refilling: 3,210 of 4,451 | Topping the bucket back up. |
| Full - tip to pour | Back to the scooped amount. Refilling starts again on the next pour. |
| Not available in this game version | This game version changed something the refill needs, so the refill is off. The rest of the mod is fine. |

The card goes away when you turn the mod off or get out of the loader.

### Controller

The mod reads the controller the same way Dirt Town does, through Windows' built-in XInput. Nothing else needs to run. Xbox pads work directly. PlayStation pads work through Steam Input, which Steam turns on by default.

If D-pad Down already does something in your loader setup, change `controller toggle` to `hold Down` so a quick tap no longer turns the mod on or off. Or pick a combo, such as `Back+Down`.

### Changing the buttons

The mod's settings file is `mod_configs/bottomless_bucket.ini` in your Dirt Town folder, beside `dirttown.exe`. The loader creates it the first time you start the game with the mod. Open it in any text editor, change the text after `=`, and save. The change takes effect within a second, so you don't need to restart the game. Mod updates keep your edits.

```ini
toggle bottomless bucket = F7
controller toggle = hold Down
controller toggle = Back+Y
controller toggle = none
```

Each line is a separate example; keep one line per setting. `none` turns that button off. If a keyboard key isn't recognised, the default key keeps working. If a controller button name isn't recognised, the controller toggle stops working until you fix it. Either way, a note goes in `mods/modloader.log` (`controller=unreadable` for the controller).

## Settings

All settings live in `mod_configs/bottomless_bucket.ini` (see [Changing the buttons](#changing-the-buttons)). Changes take effect within a second, even mid-pour.

| Setting | Default | What it does |
| --- | --- | --- |
| `toggle bottomless bucket` | `Ctrl+Shift+B` | Keyboard key that turns the mod on and off. |
| `controller toggle` | `Down` | Controller button. Names: `A B X Y LB RB LT RT Back Start LS RS Up Down Left Right` (the last four are the D-pad). Combos with `+`, choices with `or`, `hold` in front for a half-second hold, `none` to turn it off. |
| `grains per batch` | `256` | How fast it refills: new grains about every 33 ms, 1-256. Lower refills more gently. |
| `developer mode` | `off` | For troubleshooting. `on` shows a numbers card instead of the player card and writes detailed refill lines to `mods/modloader.log`. |

With developer mode off, the log stays short: a few start-up lines, then one line each time the mod turns on or off, locks onto a load, or fills the bucket back up.

Updating from an older version? Settings the mod no longer uses, such as `developer card`, `hole size` or `placement rule`, are removed from your settings file automatically the first time you start the game with 0.6.6 or later. Out-of-date notes above the remaining settings are refreshed at the same time. The log notes it with one `settings: removed=...` line. Your values are left as they are.

## Changelog

- **1.0.1:** Runs on the December 13, 2026 game update (game ID `25c710534b58`, Steam build 27366926), which needs Dirt Town Mod Loader 4.0.1 or newer. The mod is no longer pinned to particular game builds: it runs on any build the loader supports. If a future update moves something it can't find, only the refill turns off and the log says why. The refill itself is unchanged.
- **1.0.0:** First public release. The same mod as 0.6.6, renumbered.
- **0.6.6:** Tidies your settings file. Rows for settings that older versions had and this one no longer reads (for example `developer card` and `toggle developer card`, which looked like they did something) are removed when the game starts, with the note above each one. Notes above the current settings that still describe an older version (such as "1-128" for `grains per batch`) are rewritten to match this one. Your values are never changed.
- **0.6.5:** Only runs while you drive a large loader. Getting out pauses it, getting back in resumes it if you left it on, and the button does nothing outside a loader, where D-pad Down keeps its own jobs.
- **0.6.4:** A better way to tell the bucket from a hauler or crusher. A few stray grains in another container no longer stop the refill. Once the mod has locked onto a load, it remembers that loader's bucket until you leave the site, so gravel in a hauler can't confuse it, and an emptied bucket is never mistaken for the hauler. The distance check from 0.6.2 is gone; it couldn't work.
- **0.6.3:** Fixes 0.6.2, which could stop refilling even with only the bucket loaded. When the bucket is the only container holding gravel, the mod uses it, as before. Only when gravel is also in a hauler, crusher or other container does the mod pick the one nearest the loader. It writes one `refill=bucket-choice` line to the log each time you switch it on in that case.
- **0.6.2:** Gravel left in a hauler, crusher or other container no longer stops the refill. The mod uses the loaded container nearest the loader (within 10 m) as its bucket.
- **0.6.1:** Works with a second large loader. When a save has more than one, the game names the others `large_loader_2` and so on, and 0.6.0 and earlier kept showing "get in the loader" in them.
- **0.6.0:** Fewer settings. The refill tuning is now fixed at the values that felt right in testing, so only the buttons, the refill speed and `developer mode` remain. `developer mode` replaces the developer card setting and its `Ctrl+Shift+D` key, and also turns the detailed log on. The default log is much shorter.
- **0.5.2:** No longer tied to one game build. The mod runs on any build where it finds what it needs; if something is missing, only the refill turns off and the log names what is missing.
- **0.5.0:** Finds the game addresses it needs by searching the game at start-up, instead of using fixed addresses for one build. Refilling is unchanged.
- **0.4.0:** Controller toggle (`controller toggle`, D-pad Down by default). New player card that shows the mod is on and what it is doing. The numbers card is now the developer card, off by default, switched with `Ctrl+Shift+D`. Friendlier on/off notes.
- **0.3.8:** `grains per batch` goes up to 256 (the new default). Each batch is limited to the room in the game's grain queue instead of failing.
- **0.3.7:** Refills four times faster by default (`grains per batch`, 64). Counts gravel physically in the bucket, not only grains the game has tagged, so it stops at the scooped amount instead of overfilling.
- **0.3.6:** New grains fill from the bottom up: into holes inside the gravel, or resting on the floor or a grain below, deepest first. An emptied bucket now refills.
- **0.3.5:** The target locks only after the scoop settles, so pressing the key mid-scoop works.
- **0.3.4:** New grains go only into real holes inside the gravel, never on top of the pile.
- **0.3.3:** New grains avoid loose grains inside the bucket. Added the debug card, the `refill=spacing` and `refill=physics` log lines, and live settings for clearance and inherited velocity. The manifest now requires Loader 2.4.0 and names the supported game build.
- **0.3.2:** Prefers low pockets and pauses after top-off until the next tip.
- **0.3.1:** Locks the count and fill height when switched on with a load, and keeps track of grains still on their way into the bucket.
- **0.3.0:** Refills again and again through a pour, so you can pour a second time without scooping.
- **0.2.0 to 0.2.4:** The first refill: replacement grains go in through the game's own grain queue, deeper in the bucket, once a settled load starts to pour.
- **0.1.0:** First version: an off-by-default toggle with an on/off note, a configurable key, a single-player guard and log lines.
