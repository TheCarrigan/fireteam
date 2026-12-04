Fireteam v0.7 - 3-4 player co-op for Zombies Aren't Real
========================================================
(Fireteam was called zarmod before 0.7. Updating carries your settings and
saved owners across to the new file names, and removes the old zarmod folder.)

UNOFFICIAL MOD. Fireteam is not made, endorsed or supported by the developer
of Zombies Aren't Real. It works by replacing the game's steam_api64.dll with
its own, which then runs inside the game. Only install it if you're happy with
that, and only download it from https://github.com/TheCarrigan/fireteam/releases
Please don't report bugs to the game's developer while Fireteam is installed:
uninstall it first, or report them at https://github.com/TheCarrigan/fireteam/issues
Source code: https://github.com/TheCarrigan/fireteam

WHAT THIS VERSION DOES
New in 0.7 (with 3 or more players):
  - Everyone picks their own loadout. Each guest buys levels on the loadout
    screen as normal and the levels add up: if player 2 buys airstrike 2
    and player 3 buys airstrike 1, the guests' loadout has airstrike 3.
    Everyone sees the whole loadout.
      - You can only take away levels you bought (or levels nobody here
        owns, e.g. from a player who left). Taking someone else's snaps back.
      - The battle bar holds 7 different abilities. They go first come,
        first served: once 7 are picked, the next new one snaps back, but
        anyone can still add levels to one that's already on the bar.
      - Each guest gets an equal share of the guests' skill points to spend
        on levels (host's Fireteam works it out from the game). A level-up
        past your share snaps back.
  - Battle abilities are your own. The charges come from everyone's levels
    added up, and each guest gets the share their levels paid for. With
    airstrike 2 + 1 = 6 charges, player 2 gets 4 and player 3 gets 2. Your
    ability buttons show what's left of YOUR share, and your game won't send
    a use past it, so nobody can spend anyone else's charges.
      - Abilities nobody bought levels in (or levels from someone who left)
        are shared evenly. A player who leaves keeps what they used; the
        rest of their share goes to the others.
      - Charges added mid-battle are shared out the same way.
  - Settings (fireteam.ini): personal_loadouts, personal_charges,
    max_abilities. lock_loadout from 0.5 only applies with
    personal_loadouts=0.

New in 0.6:
  - If player 2 leaves (or crashes), player 3 takes their place and the
    game carries on for everyone left. Before, co-op ended.
  - A player who left can rejoin a battle in progress: they join the host
    from Steam as usual, their game replays the battle from its start to
    catch up (fast, but a long battle can take a minute or two), and then
    they're back in. Nobody waits for them while they catch up, and they
    can't place or fire anything until they're caught up.
  - Continuing a saved campaign gives every guest their placements back.
    The host's Fireteam writes down who placed what at the start of every
    battle (fireteam_owners.txt in the game folder). Placements of anyone who
    isn't there go to the host, or are split among the guests who are
    (absent_owners_split in fireteam.ini).
  - Pings show in each player's colour (host blue, player 2 orange,
    player 3 green, player 4 purple).
  - Map downloads go to every guest at once. Someone who asks halfway
    through gets the parts so far straight away, and after it's finished
    the host's Fireteam hands it out without the game sending it again.
  - Fixed: when player 3 or 4 left with their menu open, 0.5 sent their
    "menu closed" with the wrong time, so the pause could stay.

New in 0.5 (with 3 or more players; the host's settings decide):
  - Guests' planning stays in step. Before, each guest's changes were
    numbered on their own and carried the whole guest money, so changes
    overwrote each other and every screen showed different money. The host
    now numbers everyone's changes in one sequence and adds up spending.
  - A guest can't refund (or upgrade) what another guest placed. The
    refund snaps back on their screen and the host's log says why.
    REFUND ALL by a guest is refused while the other guest has things
    down: refund your own things one by one instead.
  - Personal budgets: each guest can spend up to their share of the guest
    money (half each with two guests). The money shown is still the shared
    total; a placement past your share snaps back. Money that comes in
    from elsewhere (the host refunding, REFUND ALL) is shared equally.
  - Only player 2 picks the guests' loadout and battle abilities, so they
    no longer come out as a mix. Player 3's picks snap back to player 2's.
  - The menu's partner box shows "Name +1" when the names don't fit.
  - If player 3 or 4 leaves or crashes mid-battle, the others carry on.
    Before, a player who quit with their menu open left co-op paused for
    good. The host now spots them leaving the lobby straight away and
    sends "menu closed" for them.

New in 0.4:
  - Each extra player's cursor has its own colour on the planning screen:
    player 3 green, player 4 purple (the host stays blue, player 2 orange).
  - Planning messages are written to the log (capture_plans=1) so that
    personal budgets and refund protection can be built next.

New in 0.3 (with 3 or more players):
  - The "CO-OP with ..." text lists every other player, e.g.
    "CO-OP with Alex, Sam", on every PC.
  - You see every player's cursor and name tag, on the planning screen and
    in battle, not just the one partner the game knows about. Extra guests'
    cursors use their own colour (0.4).

From 0.2: over Steam co-op, the host can have up to 3 guests (4 players).
  - Everyone who joins plays the Guest side together: guests share the
    Guest money, gates and units, and have the same colour.
  - The host passes messages between the guests, so every PC runs the same
    commands on the same tick. Nobody connects to anyone but the host.
  - Each guest's Fireteam checks in with the host. A guest without Fireteam 0.2
    or later is turned away (the host sees why in its log).
Also:
  - The version text in the menu's top-right corner reads
    "v0.45.1-5-ge8c1348dd + Fireteam 0.7 loaded" while the mod is active.
    If it doesn't say that, the mod isn't hooking the game.
  - Blocks leaderboard uploads and achievements, and logs co-op traffic.

SUPPORTED GAME BUILD: v0.45.1-5-ge8c1348dd (git:e8c1348d) only.
When the game updates, Fireteam switches its game hooks off (leaderboards and
achievements stay blocked) and the menu text goes back to normal, until
Fireteam is updated for the new build. Everyone in a session must be on the
same game build anyway.

EVERYONE needs Fireteam 0.7 installed, the host and every guest.

HOW TO PLAY WITH 3 OR 4
1. Host: start co-op as normal (Host game). Invite your friends from the
   Steam overlay.
2. Every guest joins the lobby BEFORE the host starts the stage. Nobody can
   join a stage that's already running.
3. Everyone readies up; the host starts when all guests are ready.
The first guest to join is the one the game itself knows about. If that
person leaves, player 3 takes their place (promote_guest). If anyone else
leaves, the rest carry on.

KNOWN LIMITS IN 0.7
  - If the HOST leaves, the session ends: the host's game is the game.
  - Saves made before 0.6 don't say who placed what, so continuing one of
    those still gives everything to the host. From now on it's recorded.
  - Your own pings show in your side's colour on your own screen (others
    see them in your colour).
  - A rejoining player needs the map; if they don't have it, it comes from
    the copy the host's Fireteam kept.
  - All guests share one side (a true third or fourth side would mean
    changing the game's money and ownership code).
  - Guests still share one wallet, one loadout and one battle stock as far
    as the game is concerned. Budgets, refund protection and loadout shares
    are enforced by the host's Fireteam, so a refused change snaps back rather
    than being greyed out. In battle, your buttons are capped at your share.
  - Skill point shares only count loadout levels. Upgrading a placed
    building also costs the guests' skill points, and that comes out of
    everyone's pool, not your share.
  - Who bought which levels is remembered while the host's game is open,
    not across a restart. After a restart, levels already in the loadout
    count as nobody's: anyone can remove them and their charges are shared
    evenly.
  - If two guests open a menu at once, the pause can end when the first one
    closes theirs.
  - Steam co-op only. The local --coop-host / --coop-join copies still work,
    but only for 2 players.
  - Maps the game has to send over (workshop maps a guest doesn't have) go
    to one guest at a time, so it's quicker if everyone already has the map.

INSTALL / UPGRADE
1. Close the game.
2. Double-click "Maxwell Simple Installer - Fireteam 0.7.exe", wherever you
   downloaded it (Downloads is fine). It finds the game through Steam, backs up your saves the first
   time, and gives you buttons: Install (or Update), Uninstall, Cancel.
   Updating keeps your fireteam.ini settings.
   If Windows says "Windows protected your PC", click More info > Run anyway
   (the installer isn't signed by a big company, that's all).
3. Start the game. The main menu says "Fireteam 0.7 loaded".
If it can't find the game it asks you to pick the folder: in Steam,
right-click the game > Manage > Browse local files shows where it is.
To go back to plain 2-player behaviour, set relay=0 in fireteam.ini in the
game folder.

UNINSTALL
Double-click the Maxwell Simple Installer and click "Uninstall Fireteam", or
run Fireteam\uninstall.bat in the game folder (both work for any Fireteam
version). They:
  - puts the original steam_api64.dll back
  - deletes fireteam.ini, fireteam_owners.txt, the Fireteam logs (logs\fireteam-*.txt)
    and the Fireteam zip
  - asks before deleting your save backup (steam_cloud_backup_fireteam), and
    never deletes it if your steam_cloud folder is missing
  - asks whether to delete the Fireteam folder itself
The game's own files, saves and logs are not touched.

REPORTING BUGS
Open an issue at https://github.com/TheCarrigan/fireteam/issues with:
  - your game version (bottom of the main menu) and Fireteam version
  - what happened, and how many players were in the session
  - the fireteam-*.txt logs from the logs folder in the game folder, from
    every player in the session if you can. The logs contain your Steam ID
    and name, so remove them first if you'd rather not share them.
If the game won't start with the mod, uninstall it (run the installer again
and choose Uninstall) and attach the newest Fireteam log.

Settings are in fireteam.ini in the game folder (not the copy in this folder).

Fireteam contains only its own code (MIT licence) and MinHook (BSD licence).
See LICENSE and THIRD_PARTY_NOTICES at https://github.com/TheCarrigan/fireteam
