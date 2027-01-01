# Changelog

## v0.4.8

- Maps: refresh now updates the map cards too.
- Spectating a player who hasn't moved since a state load works.
- Video render: open menus close when it starts.
- Video render: "follow the path" off is respected.
- Site: legacy progress bars and a legacy beaten filter.

## v0.4.7

- Replay viewer: a new player bar; H shows the less used keys.
- Replay viewer: , and . step one tick; S saves the replay's state for its map.
- Replay viewer: seeking back is quiet and stops at the earliest point.
- Video render: the first frame no longer shows the menu.
- Video render: a progress card, and no chat or hub news in the video.
- Free camera: the wheel shows the floatspeed; Shift+wheel works on macOS.
- Maps: the refresh button reloads the boards.
- Lists no longer flicker a scrollbar.

## v0.4.6

- Settings profiles: swap settings and binds; default stays shared with other clients.
- Named save states: a savestate menu keeps states across maps and restarts.
- A map's saved state comes back when you play the map again.
- Race servers: reset and practice assists work in an online life; assisted runs stay off the record.
- Race servers: save and load state keys work again.
- Option to not get the server's map after leaving edit mode.
- Video render needs ffmpeg; the settings link to a download.
- Keys for recent maps, the board, the split editor and visualizers on / off.
- Race start settings say "playerstart".
- Flag boards fade out when you stand inside them.
- The notice about a patched map shows only when the map loads.

## v0.4.5

- Splits: a split can have several triggers; the first one reached times it.
- Race servers: dying and /suicide work again after a quick respawn then edit mode.
- Vanilla and wc-ng clients: leaving edit mode on a race server gets the server's map again.
- Vanilla and wc-ng clients: watch a replay without leaving a race server.
- wc-ng client: a replay video rendered while minimized no longer skips frames.
- Discord: map posts wait 2 minutes, and players on the same race server map share one line.

## v0.4.4

- Windows: no more lag spike when opening the race tab for the first time.
- Race servers: players you spectated no longer stay frozen in place once you play.
- Picking a race start in the world shows "left click a race start" under the crosshair.

## v0.4.3

- Race start window: pick the race start with < and >, or click one in the world.
- Keys for the race start window and for picking a start in the world.
- Hub: spectating someone or joining their lobby while on a game server leaves the server first.
- Race servers: watch a replay without leaving the server.
- Watching a replay or demo on other game servers leaves the server and rejoins it afterwards.
- Race servers: leaving edit mode gets the server's map again, so runs count.
- Replays: stats opened from a replay show the replay's mode.
- Server browser: favourites tabs are spaced out.
- The replay browser opens faster with many runs.

## v0.4.2

- Server browser: favourite servers in the wc-ng client too.
- Shared replay file names spell accented and Cyrillic letters in ASCII instead of dropping them.
- Vanilla and wc-ng clients: the main menu drops the old speedrun entry and the second campaign entry.
- Vanilla and wc-ng clients: the main menu's name field shows your own name while watching a replay or spectating.
- Vanilla and wc-ng clients: the speedbraten version shows at launch.
- Vanilla and wc-ng clients: spectating a hub run shows the runner and how far behind you are, bottom right.
- Speedbraten screens share one size and keep their layout on any screen shape, shrinking instead of overlapping on narrow screens.
- Hub: the top row no longer overlaps; the map page's ghost buttons no longer cover the scrollbar.
- Settings: Esc closes the colour picker instead of the whole screen; the split set name field no longer covers its label.
- Speedbraten UI scale only goes as high as the window's shape can show; the loadout panel shrinks to fit the screen.
- The run timer works on race servers out of the box (online life is on by default).
- Map cards: the #1 time and your PB no longer run together, and the legacy time has a legacy chip with a check once it's beaten.
- Scrolling the map lists no longer drops frames when new map pictures come into view.
- wc-ng: "wc-ng settings.." sits in its own block above options.
- Windows: opening the replay settings or rendering a video no longer flashes a console window or minimizes the game.
- Stats: singleplayer shows only campaigns, no DMSP; the tab is called campaign.
- Race maps: a copy that differs from the hub's (another version, or on Windows a hub map whose name differs only in case) is replaced by the hub's before you play, so the run counts; on race servers the local life starts once it's here.

## v0.4.1

- Replays: a free camera; Space flies, a click follows the player again.
- Replays: record a camera path (C), play it (X) and render videos through it.
- Replays: F fast-forwards, Left works after the end, P pauses after it.
- Replays: a map's scripts no longer desync with the third-person or free camera.
- Replay blob: watch many runs at once, the fastest played, the rest as ghosts.
- Pick runs for the blob in the replay browser (Ctrl/Shift) or by boxing dots in stats.
- Stats: search maps; selection numbers beside the cursor and in the tiles.
- Stats buttons on map picker cards and finished replays.
- Render video from the replay viewer (V) uses the new screen.
- After a render, O shows the video in the file browser.
- The hub shows when someone is watching a replay.
- Race servers: race maps in the main menu; play sends #forcemap (Online setting).
- Flagrun spawns, race starts and race item rules no longer carry over to regular servers.
- Joining a server while spectating or watching a replay no longer leaves you unable to move.
- Practice: auto jump (hold jump) and forward boost (hitscan pushes you where you aim); runs using them don't count.
- Practice visualizer: rocket and grenade paths and where they explode, for the held gun and shots in flight.
- Map search: the clear button no longer covers close.
- Map pages: the board is taller and scrolls, so every entry can be seen.
- PB replays are marked keep automatically (Replays setting, on by default).
- Practice visualizers: only clip, noclip, death, flags, race and campaign finishes are on by default.
- The cursor of the new screens no longer shows a black square on installs whose cursor image has no transparency.

## v0.4.0

- New screens replace the speedrun menus: hub, maps, map pages, replays, stats and settings, opened from the top-right bar.
- Settings: every speedbraten setting on one screen, with search.
- Hub view: a grid of players and lobbies, with a chat panel for #global and #lobby.
- Maps: flagrun, race and singleplayer maps in one list with filters, pictures and a Recent tab; `/board` opens a map's page.
- Map pages: the board with the legacy record, your stats and your replays of the map.
- Replays: a faster browser with details, rendering, cleanup and shared replays.
- Practice loadout: set health, armour, ammo and quad, or play invincible (assisted runs).
- UI sounds, with their own volume slider.
- Race PBs and records count across ffa and coop edit.
- Replays of a map updated since play on the version they were recorded on.
- An open map page shows new PBs and records.
- Legacy records mark lagruns.
- Settings: open the backgrounds folder, choose ffmpeg, and undo what you changed since opening.
- Spectating: holding TAB keeps the scoreboard open when the player you watch dies.
- Play along from spectating joins the player's lobby instead of opening your own.

## v0.3.16

- Practice visualizers: "stuck exits" — while stuck building fall speed, where letting go of W (or adding a key) throws you, and whether through a wall.
- Practice visualizers: "stuck spots" — `/practicestuckmapscan` finds the spots where holding W gets you stuck, green where a release can clip through a wall; saved per map.
- Spectating: the scoreboard no longer opens on every reset of the player you watch.
- Online servers: race on hub-listed servers (Speedyruns) with recorded, witnessed runs.
- Online servers: spectators see your shots, pickups, respawns, teleports and jumppads.
- Online servers: a run with assists can't finish on the server.
- Online servers: changing the race start respawns you; a chosen start isn't an assist.
- Hub: player cards show which server someone is on; "spectate" joins it.
- Spectators following someone no longer hear teleporter sounds repeat.
- Splits: several split sets per map, chosen, created, renamed and deleted in the splits tab.
- Splits: "map_splits" sets for An Army Of One and Private Stan Sauer.
- "hold keys through respawn" (keys tab): held movement keys move you right away.
- Segmented runs: the ghost follows the earlier segments instead of flying from the spawn.
- The vanilla build is based on Sauerbraten 2020 again.

## v0.3.15

- Practice visualizers (an assist): triggers, clip, finishes, spawns, monster groups and health.
- Monsters through walls within a set distance, to find stuck ones.
- Spectating someone shows "waiting" while they're in a menu, replay or demo.
- Spectating ends cleanly when you play, leave, join a server or disconnect.
- After spectating, you get your lobby back, so you see who spectates you.
- Watching a legacy record demo while spectating resumes spectating after.
- Races in ffa and coop edit share one board per map.
- Following a player right as a demo starts no longer leaves the view stuck under the map.
- Spectating or watching a replay shows the runner's name, not yours (scoreboard, dialogue).
- Share a replay in the hub from its replay menu; others see it in the console and watch it with /sharedlist.
- The shared replays list shows each replay's mode, size, when and by whom it was shared; downloads are named map_time_runner.
- The speedrun menu and the replay browser open without a freeze.
- Custom menu backgrounds show from the loading screen on, in full quality.
- Practice visualizers mark bounce edges: ledges that cut gravity when risen past, with their gain and approaches.
- Practice visualizers show the last jump's takeoff and the last bump's numbers.
- /gamespeed goes down to 1.
- After spectating or a replay, leaving to the menu no longer keeps the runner's name.
- Render a replay to an .mp4 video with sound (needs ffmpeg): "render video" in its replay menu, V while watching it, or /replayrender; any size and fps.
- /movie records a compact .mp4 when ffmpeg is installed.
- Replay input display: the chat/console key no longer stays lit; jumps and moves on a mouse button light that button, not the key boxes.
- Run timer option "sub-tick": after a flagrun or race finish, how many ms earlier the finish would have made the time a tick less.

## v0.3.14

- TAB marks lobby players who are in do not disturb (dnd) or away for 30 s (afk).
- Map browser filters: never played / played / has a run / has the record, has a record / no record, legacy not beaten / beaten.

## v0.3.13

- Opening a replay while spectating works; leaving it goes back to spectating.
- Binds a map's menu makes (Lost's B) last only for that map.
- Legacy flagrun records: race them as a ghost or watch their demo from the board, following the record holder (R restarts it, Backspace leaves).
- Watching a demo is no longer recorded as a run or sent to the witness.
- The first run after watching a demo is no longer rejected ("life start differs: messages").
- Spectating a hub player shows their name, how far behind, and SPECTATOR like vanilla.
- While spectating a hub player, your spectator binds apply: MOUSE1/MOUSE2 go to the next/previous player.
- Spectating catches up in a moment, from the current flagrun or race life, without freezing and jumping every minute.
- When the player you spectate leaves or starts spectating, you watch another player of their lobby.
- Flagruns and races: an option to suicide after a finish, to start the next run.
- The board page shows the top 10.
- The hub tab fits 8 players on one page.
- Do not disturb (hub tab, off at every launch): others' chat and joins and leaves go to the full console only; no lobby ghosts or record sound.
- TAB shows your runs on the map, last run, 10-run average, board place and the record.
- /demo no longer tries to download the demo's name as a map.

## v0.3.12

- No false "won't be witnessed" warning when a race starts.
- Replays show your keys and mouse movement; I toggles it, shift plays at half speed.
- Flagrun and race map pickers: a random map button.

## v0.3.11

- The ghost diff near the flag now ends close to your finish time.
- Flagrun finish line: your PB from that flag next to the map's PB.
- A console warning when a run starts that won't be witnessed, with the reason.
- Fewer stutters during runs and when a life ends.
- Hub chat shows in the Discord channel; Discord messages show in game as [discord].
- Equal times share a place on the leaderboards.
- The console says when a newer release is out.
- Flagruns start on the flag your map PB was run from.
- The ghost is called PB when it is your map PB, flag PB only when the other flag's is faster.
- Discord emoji and server nicknames show in game.

## v0.3.10

- Restarting a campaign run no longer reloads the map; flagruns and races respawn instead.
- Keys tab: instant reset can be turned off, and its loading screen time set (200 ms by default).
- Race maps can be browsed as pictures; the pictures download on request.
- Long map names fit on their pictures in the flagrun and race grids.
- Race maps downloaded from the hub are used over your own copies (races tab setting).
- A race map that changed on the hub is downloaded again.
- No more freeze on respawn when you have many replays.
- Local flagruns and races have the campaign button in the main menu.
- The lobby host's name is green on the scoreboard.

## v0.3.9

- The console says how many players are on the hub when you connect.
- The console shows players joining and leaving the hub.
- /version shows your client's version, build and platform.

## v0.3.8alpha

- Main menu: flagrun maps and race maps buttons.
- Picking a map opens its page: picture, your PB and average, watch or race your PB, start.
- Server browser: favourite servers in named tabs (speedbraten and vanilla clients).
- Hub chat: say talks to everyone, sayteam to your lobby.
- Flagruns start at the spawn nearest the enemy flag.
- Custom flagrun spawns are saved per team.
- Flagruns tab: minimap checkbox, and the ghost can hide while the timer is stopped.
- Replays are saved in folders by kind, map and mode; existing ones are moved.
- Loading a map while spectating stops spectating instead of running the game fast.
- Map particles no longer stop after loading a map.
- A warning when your map models differ from the official ones.
- Flagrun map grid: no empty space on the right.

## v0.3.7alpha

- Speedrun menu → keys: a key that shows or hides the ghosts (your PB's and the hub lobby players').
- Speedrun menu: a checkbox for showing hub lobby players as ghosts.
- Maps you don't have are downloaded from the hub when you load one offline, or with "get map" on /board.
- Flagruns tab: a map menu with previews, pages and search; races tab: a race map list like the game's map menu.
- The run timer, splits and speedometer stay visible over a busy console.
- Splits tab: split text size.
- The witness's verdict on an unfinished attempt goes to the log only instead of the console.
- crnsp1 ships in the version the witness uses.
- Website: admins can delay when new replays become public, separately for races, flagruns and campaigns.

## v0.3.6alpha

- Spectating someone no longer warns that you modified the map.
- Flagruns and races: leaving edit mode respawns you, so your next run isn't spoiled by the edit mode it would otherwise share a life with; after changing the map it tells you to load it again.
- Your runs list (board → all runs): filters for finished runs, flag and PB history, sorting by time, and your PB marked; its ghost button races your PB as "PB".
- /board: places shown as #1/#2/#3 in gold, silver and bronze, your name in green, and your place next to your PB.
- /board shows only the categories a map has: flagrun maps their ctf modes, other maps race, campaign maps their campaign.
- The speedrun menu's boards tab is gone; the stats tab opens this map's /board.
- /board: watch or race as a ghost the top runs' replays, downloaded from the hub into replays/downloaded.
- Legacy records: a board can show an older leaderboard's record (not witnessed) on the website, on /board and on the flag boards.
- Flag boards: places shown as #1/#2/#3 in gold, silver and bronze.
- Legacy records show their difference to the witnessed record (− faster, + slower) on the website, /board and the flag boards.
- Website: campaigns and races with only a legacy record are listed too.
- Global messages: "NEW RECORD!!" in red with whose record it took and the time gained in green, PBs with your place, a sound for records, and "LEGACY RECORD BEATEN!!" with the gap to the legacy time the first time a legacy record falls.
- New installs connect to the speedbraten hub (and through it the witness) out of the box, and walking back onto the flag restarts the flagrun timer by default.

## v0.3.5alpha

- wc-ng build: runs are witnessed again (the build announced itself to the local game server, which made the witness reject every flagrun life).
- Opening the server browser during a run no longer makes the witness reject it (the browser used the game's random numbers).
- wc-ng build: its network and script code no longer touch the game's random numbers, which could get a run rejected at random.
- When the witness stops watching an idle flagrun or race life, your next key press respawns you, so the run you then play is witnessed.

## v0.3.4alpha

- Windows: the vanilla and wc-ng builds load their speedrun menus (their file patches were never read on Windows).
- The default build keeps its menus after the vanilla or wc-ng build was used with the same home folder.
- Speedbraten also comes built on plain Sauerbraten and on wc-ng.
- The macOS app runs on macOS 11 and newer again, not only 13.
- Replays from the replay list or the stats can be paused (P), moved back and forth (left/right), sped up (hold space), restarted (R) and left (Backspace), with their time and keys on screen; they stop on their last frame.
- Campaign door checkpoints: every door you open saves a state; practise from one with `nextdoor`, `prevdoor` or `doorcheckpoint <n>` (keys in the keys tab).
- `/hudedit` (or the button in the speedrun menu): move and resize the run timer, speedometer and frag messages with the mouse.
- The speedrun menu no longer drops frames when many replays are saved.
- A stats panel (speedrun menu, off by default) shows your PB, last run and run count for the map you're running.
- In flagruns the ghost is your fastest run from the flag you took (labelled "flag PB"), not from the other base.
- TAB in a local run shows the lobby's columns for you alone: time, session best and PB.
- Flag boards (flagruns tab, off by default): above each flag, the best run from that flag, the map PB, runs, and through the hub the world record and top 3; text size, height and range in the menu.
- The world record under the timer and on the flag boards updates by itself after new records.
- When the witness comes back while you're on a map, it says the map has to be loaded again for its runs to be witnessed.
- `/board <map>`: the map's world record and top 3, your place, PB and runs per flagrun mode or race, and a start button.
- The live difference to the ghost follows you closely (smoothed over 100 ms, was 300), so it matches the time you score with.
- Flagruns have no time limit any more, like races, and the game clock is hidden in them.

## v0.3.3alpha

- When spectating ends, you stay on the map you were watching instead of going back.
- The speedrun menu has a boards tab: the witnessed leaderboard of the map you play, and your place on it.
- The board's best time shows under the run timer (`runtimerrecord`).
- Lost, Meltdown, Missile Pass and Level 9 are called by their campaign names.

## v0.3.2alpha

- A spectator can play along with the player they watch, and leaving the lobby stops spectating.
- The lobby scoreboard shows every player's map, and its "best" column is called "session".
- The witness and hub tabs fit on one page.
- Runs on maps whose cfg has Windows line endings (crnsp1, skrsp1, level9) verify again.
- No more short stutter once a minute while playing a run map.
- A finished single player run starts over on its first map instead of going to the next map.
- A life started right after loading a state is no longer rejected as paused.

## v0.3.1alpha

- Spectating a player puts you in their lobby: you see its chat and finishes, and talk to it.
- In a lobby, the scoreboard lists its players with live run time, lobby best and PB, and its spectators.
- Spectating no longer reloads the map when the player loads a state.
- Lobbies say who joined, left or is spectating.
- Replays recorded on Windows no longer warn about map files when played on Mac or Linux.

## v0.3.0alpha

- Replays are written in a new format while you play. Older replays still play.
- Keys typed into the console or chat are no longer stored in replays.
- In races, an item you just took can be taken again after a respawn.
- The speedrun menu has a witness tab: enter the server's address and its keys are fetched and saved.
- The replay browser marks runs a witness verified. Fewer witness messages in the console.
- The speedrun menu has a hub tab: see who is online, play along with others and chat.
- Lobby members see each other finish, and verified PBs and records are announced to everyone.
- See the other members of your lobby as ghosts, and spectate other players' runs from the hub tab.
- Campaigns that go on from map to map are timed as one run; each map's exit is a split.
- A slow or stalling connection no longer gets a witnessed run rejected.
- Switching team during a flagrun no longer breaks the life's replay.
- Leaving a campaign map no longer leaves its monsters behind.

## v0.2.1

- Races finish the way racing servers detect it. Older race replays no longer verify.

## v0.2.0

### Replays and statistics
- New replay format with integrity checks. Replays from v0.1.0 can't be read any more.
- `replayverify <file>` checks a replay for leaderboard use.
- `statsexporthistory <file>` exports your attempt history.
- `tools/sbr2.py` reads and checks replays outside the game.
- Runs with a changed game speed, `slowmosp`, a pause or `fixedframe` don't count as PBs.
- Finishing after a load, even into an earlier life, saves just that life.
- When a replay ends, the player no longer keeps its last inputs.

### Ghosts and splits
- Choose the ghost per map and mode: your PB, your segmented PB or any replay.
- Splits and the finish also show the difference to a chosen ghost replay.
- `ghostdiffwindow` sets how far from the ghost the live difference still shows.
- The live ghost difference is smoothed (`ghostdiffsmooth`).
- The ghost is hidden while you watch its own replay.

### Flagruns and races
- Flagrun and race rules are on by default and remembered.
- New flagrun option: stepping back onto the flag restarts the timer.
- Setting a flagrun spawn starts a one-second countdown.
- Weaponless flagruns keep the pistol selected.
- Races: all items are there from the start, without an announcement.
- Races: an item can only be picked up again after you leave it.

### Menus
- The speedrun menu has tabs for general, singleplayer, flagruns, races and keys.
- Replay browser: filter by kind, flagrun mode, result, segmented and kept.
- Replay browser: total size next to the count.
- Replay browser: PB replays are marked, with a PBs-only filter.
- Replay browser: assisted runs are marked, with a filter for them.
- Stats: filter by kind, flagrun mode or PB, sort by map, runs or time played, and a PB date column.

### HUD
- Speedometer colour bands by speed.
- Run timer colours: running, before the start, and on finish for a new PB, faster than the ghost or slower.
- Colour picker with RGB sliders and presets for the HUD colours.
- Menu background images from `backgrounds/`, picked from thumbnails: a chosen one or a random rotation with a fade, optionally dimmed.
- Matching your PB or the ghost's time counts as beating it.

### Fixes
- The first spawn after a CTF game could be in the middle of the map.
- Frag messages from the previous map no longer stay on screen.
- Loading a state clears effects from before the load.
- The launch message shows the speedbraten version.

## v0.1.0

The first speedbraten release, on top of p1xbraten. Offline games are deterministic: the same
map and inputs give exactly the same run on every supported system.

### Timing and rules
- Run timer with millisecond precision, timed by the game simulation, for single-player, DMSP
  and multi-map runs.
- Flagruns in offline CTF in three categories:
  - effic (effic ctf) and insta (insta ctf);
  - weaponless (plain ctf): no pickups, no ammo, no attacks.

  Flags return and players respawn instantly, either flag scores, and there is no capture limit.
- Race rules for offline ffa and coop edit:
  - the timer starts at every spawn and stops at any flag;
  - items respawn at once, and your own shots push you without damage.

### Practice
- Save states with a key, with an adjustable pause before play resumes; step back to
  automatic states.
- Segmented runs: load states mid-run and finish with one complete run. The replay marks
  every splice.
- Custom flagrun spawn: stand still for a second and press a key. It's saved per map and mode.
- Fixed race start: pick one of the map's playerstarts. Switching respawns you there at once.
- Restart run and suicide + respawn keys, plus a speedometer.

### Splits and ghosts
- PB ghost with a live time difference, optionally against your segmented PB, or against any
  replay you pick.
- Splits per map, triggered by:
  - zones marked in edit mode;
  - item pickups and teleports;
  - map-script conditions.

  The HUD shows each split against your PB and your best segment, plus the sum of best and the
  PB difference at the finish.

### Replays and statistics
- Replays of every run, saved automatically; flagrun and race replays hold just the life of the
  run.
- Replay browser: list, filter, sort, rename, keep and play. A replay reports when it no
  longer matches its recording.
- Run statistics per map and mode: PB, average of the last 10, finished/started, time played,
  and a segmented PB.
- Replay cleanup rules (short or idle runs, runs that never started, outdated or old replays,
  all but the fastest N) with a preview before deleting.

### Map fixes
- Fixed versions of map files (the missile path script) ship with speedbraten and take priority
  over your own copies. Replays warn when they were recorded with a different map script.
