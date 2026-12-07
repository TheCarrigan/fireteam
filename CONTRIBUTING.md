# Contributing to Fireteam

Forks, fixes and new features are welcome. Fireteam is MIT licensed, so you can fork it, change it and share your version. Keep the licence and MinHook's notice with it.

## Ground rules

These keep the mod acceptable to the game's developer and safe for players. Please keep them in forks too.

- **Only your own code.** No code, assets or decompiled output from the game, and no patched game files. Addresses and constants you find are fine.
- **Say it's unofficial.** Keep the "unofficial, not supported by the developer" notice in the README and the players' README. Ask people not to report bugs to the developer while a mod is installed.
- **Keep leaderboard and achievement uploads blocked.** 3-4 player runs shouldn't mix with 2-player ones.
- **Build releases in public.** Publish releases from GitHub Actions, never from your own PC, so downloads can be checked against the source.
- **Use a different name for a fork you publish.** If your changes aren't merged back, rename your version (and the menu text) so players can tell them apart.
- **Credit where it's due.** Keep the credits, and add your own.

## Building and testing

You need Linux (or WSL) with `gcc`, `zip` and MinGW-w64 (`sudo apt install mingw-w64 zip`).

```sh
git clone --recursive https://github.com/<you>/fireteam
cd fireteam
./build.sh tests    # the simulations
./build.sh          # tests + DLL + installer + zip + checksums in build/
```

Every test prints `ALL OK`. Most also run a control with their fix switched off, which has to fail. If a control ever passes, the test has stopped seeing the bug.

## Where things go

- **Logic belongs in plain C** in `src/relay.c`, `src/plan.inc` or `src/charges.c`, behind the `RelayEnv` callbacks, so it runs in the Linux simulations.
- **Keep `src/fireteam.c` thin:** Windows, Steam wrappers, hooks and reading game memory.
- **New rules need a test:** a simulation in `test/` and, where you can, a control run without the fix that must fail.
- **Never change anything the game includes in its world hash** (battle state). Display tricks may only touch memory the game uses for the screen, or the games will desync.
- **Every new feature gets a setting** in `dist/fireteam.ini` with a sensible default, read in `load_config()`.

## Updating for a new game version

A game update moves code, so Fireteam switches its hooks off on any build it doesn't know.

1. Find each function, field and patch site listed in `src/builds.h` in the new build, and add a new entry for it. Don't edit the old one.
2. Run `test_builds` against the new exe. Every function, field and table must show OK:

   ```sh
   gcc -o build/test_builds test/test_builds.c src/charges.c
   build/test_builds path/to/zombies-arent-real.exe
   ```

3. Check that the game's co-op protocol version hasn't changed. If it has, the message formats in `src/relay.h` need checking too.
4. Play a real 3-player session before releasing.

## Pull requests

- **Keep each one focused:** one fix or feature per pull request.
- **Say what you tested:** which simulations, and whether you played it with real players.
- **Bump the version only when releasing:** `FIRETEAM_VERSION` in `src/fireteam.c`, the version in `setup/setup.rc`, and a "New in" section in `dist/README.txt`.

## Releasing (maintainers)

Publish a GitHub release with a new tag such as `v0.8`, marked as a pre-release while it's a beta. The workflow builds the files, attaches them with `SHA256SUMS.txt`, and adds the standard install notes under whatever you wrote.
