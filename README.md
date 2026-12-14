# Bottomless Bucket

A code mod for Dirt Town. With it on, the large loader's bucket refills while you pour, so one scoop keeps pouring. New gravel appears deep inside the load, not on top, and lands with normal physics. Turn it off and the bucket drains normally.

By minyfly. Current version: **1.0.1**.

## Requirements

- Windows 10 or newer.
- [Dirt Town Mod Loader](https://github.com/veilednet/DirtTownModLoader) 2.4.0 or newer (also on Nexus as mod 87), installed as `version.dll` beside `dirttown.exe`.
- Tested on Dirt Town 0.2.0, game builds `5c25db8fe242` (Steam build 27290801) and `25c710534b58` (Steam build 27366926, the December 13, 2026 update; needs loader 4.0.1 or newer). The mod finds the game addresses it needs at start-up instead of hard-coding them. It isn't tied to those builds: it runs on any game build your loader supports, so after a game update you only need a loader that knows the new build. If something the refill needs is missing, only the refill turns off and the log says why.
- Single player only. The mod switches itself off in multiplayer sessions.

## Install

1. Download `bottomless_bucket-<version>.zip` from [Releases](../../releases/latest).
2. Unzip it into the Dirt Town folder (the one with `dirttown.exe`), so you get `mods/bottomless_bucket/`. Or drop the zip into the `mods` folder as it is.
3. Start the game. `mods/modloader.log` should show `bottomless_bucket: ready: mod=1.0.1`.

To remove it, delete `mods/bottomless_bucket` (or the zip). To park it, put `_` in front of its name.

## Use

The mod only works **while you drive a large loader**.

1. Get in the large loader and press **Ctrl+Shift+B** or **D-pad Down**. A note says **Bottomless Bucket on**.
2. Scoop a load and hold the bucket still for a moment. The card shows `Ready: N grains`.
3. Pour. The bucket keeps refilling. Curl it back and it tops off to the amount you scooped.
4. Press the same button again to turn it off.

Getting out pauses the mod; getting back in carries on if you left it on. Outside a large loader the button does nothing, so D-pad Down keeps its usual jobs on foot and in other machines. Changing site starts with the mod off.

## Settings

The loader creates `mod_configs/bottomless_bucket.ini` in the Dirt Town folder on first start. Edit it in any text editor; changes apply within a second and survive mod updates.

| Setting | Default | What it does |
| --- | --- | --- |
| `toggle bottomless bucket` | `Ctrl+Shift+B` | Keyboard key that turns the mod on and off. |
| `controller toggle` | `Down` | Controller button. Names: `A B X Y LB RB LT RT Back Start LS RS Up Down Left Right` (the last four are the D-pad). Combos with `+` (`Back+Down`), choices with `or`, `hold` in front for a half-second hold, `none` to turn it off. |
| `grains per batch` | `256` | Refill speed: new grains about every 33 ms, 1-256. Lower refills more gently. |
| `developer mode` | `off` | `on` shows a numbers card and writes detailed refill lines to `mods/modloader.log`. |

Settings left over from older versions are removed from the file automatically (0.6.6 and later). The full player guide, including the card messages and the changelog, is [mod/bottomless_bucket/README.md](mod/bottomless_bucket/README.md); the zip carries it as `README.txt`.

## Building from source

You need Windows, [Zig 0.15.2](https://ziglang.org/download/) (used as the C compiler) and the Dirt Town Mod Loader installed in the game, whose `mods/mod_loader/sdk/modloader.h` the build includes. Nothing else: no Visual Studio, no Python.

From the repository root in PowerShell, with `$zig` the path to `zig.exe` and `$game` your Dirt Town folder:

```powershell
New-Item -ItemType Directory build -Force | Out-Null

# Offline tests: expect a PASS: line from each
& $zig cc -target x86_64-windows-gnu -std=c17 -Wall -Wextra -Werror -I "$game/mods/mod_loader/sdk" tests/refill-polish-smoke.c -o build/refill-polish-smoke.exe
& $zig cc -target x86_64-windows-gnu -std=c17 -Wall -Wextra -Werror -O2 tests/scan-smoke.c mod/bottomless_bucket/scan.c -o build/scan-smoke.exe
./build/refill-polish-smoke.exe
./build/scan-smoke.exe "$game/dirttown.exe"

# Build the DLL and the release zip
./scripts/Build-BottomlessBucket.ps1 -ZigPath $zig -GamePath $game -Zip
```

- `refill-polish-smoke` runs the refill logic against a simulated loader, grain queue and bucket.
- `scan-smoke` maps `dirttown.exe` from disk and runs the address scanner on it. On build `5c25db8fe242` it must print `PASS: scanner reproduces the 5c25db8fe242 table`; on another build it reports what it finds (add `-v` to trace each step).
- The build writes `build/bottomless_bucket/` (DLL, `mod.toml`, `README.txt`) and, with `-Zip`, `build/bottomless_bucket-<version>.zip`.

See [DEVELOPMENT.md](DEVELOPMENT.md) for how the mod works inside.

## Licence

[MIT](LICENSE).
