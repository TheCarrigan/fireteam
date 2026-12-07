# Fireteam

3-4 player co-op for [Zombies Aren't Real](https://store.steampowered.com/app/5185890/).

> **Unofficial mod.** Fireteam is not made, endorsed or supported by the game's developer.
> It works by replacing the game's `steam_api64.dll` with its own, which then runs inside the game
> and changes some of its code in memory. Only install it if you're happy with that.
> **Please don't report bugs to the game's developer while Fireteam is installed.** Uninstall it first,
> or [report them here](https://github.com/TheCarrigan/fireteam/issues).

## What it does

The game's co-op is for 2 players. With Fireteam the host can bring up to 3 guests.

- **Up to 4 players.** Guests join through the normal Steam invite. All guests play the guest side together.
- **Everyone's on screen.** The menu lists every player, and you see each player's cursor, name and pings in their own colour.
- **Fair planning.** Each guest gets their own share of the guests' money, and nobody can refund someone else's placements.
- **Your own loadout.** Each guest buys their own levels. Levels add up, and the 7 battle-bar slots go first come, first served.
- **Your own abilities.** In battle, each guest can only use the charges their own levels paid for.
- **Dropping out is fine.** If a guest leaves, the rest carry on, and if player 2 leaves, player 3 takes their place. Players can rejoin mid-battle.
- **Saved campaigns remember who placed what.** If someone's missing when you resume, their things are shared out or go to the host (your choice).
- **Leaderboard and achievement uploads are blocked** while Fireteam is installed, so 3-4 player runs don't mix with 2-player ones.

Every feature can be switched off in `fireteam.ini`.

## Status

**Beta.** Fireteam supports one game build, **v0.45.1-5-ge8c1348dd**. On any other build it switches its hooks off and the game runs as normal, so expect an update after each game patch.

- Up to version 0.4, it was played by three of us over several sessions. Across 15 battles, every one of the game's desync checks matched.
- Versions 0.5 to 0.7 (leavers, rejoining, saved ownership, personal loadouts and abilities) pass the simulations in `test/` but haven't been played for real yet.

## Install

1. Download **Maxwell Simple Installer - Fireteam (version).exe** from [Releases](https://github.com/TheCarrigan/fireteam/releases). Only download it from there.
2. Close the game and run the installer from wherever you saved it. It finds the game through Steam, backs up your saves the first time, and offers **Install**, **Update** or **Uninstall**.
3. Start the game. The main menu says "Fireteam (version) loaded".

**Everyone in the session needs the same version.** Windows may say "Windows protected your PC" because the installer isn't signed: click **More info**, then **Run anyway**. Each release lists SHA-256 checksums so you can check your download (PowerShell: `Get-FileHash "<file>"`).

To uninstall, run the installer again and choose **Uninstall**. That puts the game's own `steam_api64.dll` back and removes Fireteam's files. Your saves aren't touched.

## Known limits

- **One side for all guests.** The game itself still sees one guest side, so the guests' money, loadout and abilities are shared, and Fireteam divides them up. A change that breaks a rule snaps back rather than being greyed out.
- **Building upgrades come out of the shared pool.** They cost the guests' skill points from everyone's pool, not from your personal share.
- **Loadout ownership isn't saved.** Who bought which levels is kept only while the host's game is open.

## How it works

The game's co-op is deterministic lockstep between two peers. Fireteam's code on the host turns that into a star. Every guest talks only to the host, which relays commands, merges all guests into the guest side, and gives each guest its own range of command numbers. It also holds each tick until every player has sent theirs. The battle simulation itself is unchanged. Planning edits, ownership, budgets and ability charges are handled by the host's Fireteam before the game sees them.

| File | What it is |
| --- | --- |
| `src/relay.c`, `relay.h` | The relay: joining, roles, ticks, the menu pause, leavers, rejoining, map downloads, cursors and pings |
| `src/plan.inc` | Planning: edit versions, ownership, refunds, budgets, personal loadouts |
| `src/charges.c`, `charges.h` | Splitting the battle abilities between guests |
| `src/fireteam.c` | The Windows side: the `steam_api64.dll` proxy, Steam wrappers and hooks |
| `src/builds.h` | The game addresses Fireteam uses, which it checks before it touches anything |
| `setup/` | The Maxwell Simple Installer |
| `dist/` | The players' README, default settings and uninstall script |
| `test/` | Simulations of 2-4 games in lockstep, with lag and dropouts |

## Building

On Linux, with `gcc` and MinGW-w64 installed:

```sh
git clone --recursive https://github.com/TheCarrigan/fireteam
cd fireteam
./build.sh          # runs the tests, then builds the DLL, the installer, a zip and SHA256SUMS.txt in build/
./build.sh tests    # tests only
```

Each test ends with `ALL OK`. Each one also runs a control with its fix switched off, which must fail. `test_builds` checks `builds.h` against the game itself:
`gcc -o build/test_builds test/test_builds.c src/charges.c && build/test_builds path/to/zombies-arent-real.exe`

Releases are built by GitHub Actions (`.github/workflows/build.yml`) when a `v*` tag is pushed. The version is in `src/fireteam.c` (`FIRETEAM_VERSION`) and `setup/setup.rc`.

## Forks and contributions

Fork it, fix it, add to it: it's MIT licensed. [CONTRIBUTING.md](CONTRIBUTING.md) explains how to build and test it, how to update it for a new game version, and the few ground rules that keep it acceptable to the game's developer (only your own code, keep it marked unofficial, keep leaderboards blocked). Pull requests are welcome.

## Reporting bugs

[Open an issue](https://github.com/TheCarrigan/fireteam/issues/new?template=bug_report.md) with:
- your game and Fireteam versions
- what happened and how many players were in the session
- the `fireteam-*.txt` logs from the game's `logs` folder

The logs contain your Steam ID and name.

## Credits

- **Made by** TheCarrigan, with heavy help from Claude (Anthropic's AI), which did most of the reverse engineering and code.
- **Testing:** two friends who played every test build.
- **The game:** thanks to Jo, the developer of Zombies Aren't Real, for the game and for being OK with this mod being shared.
- **Hooking:** [MinHook](https://github.com/TsudaKageyu/minhook) by Tsuda Kageyu.

## Licence

Fireteam's own code is under the [MIT licence](LICENSE). MinHook keeps its BSD licence: see [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt). This repository contains no code or files from the game.
