# Multiplayer (in progress)

Co-op over Steam: invite friends, everyone controls their own character in the same level. Built in stages:

1. **Sessions (done):** Steam lobbies and invites, or a UDP port (LAN, or two games on one PC), a handshake that keeps
   different versions apart, the player list, the host's settings and game mode. `runtime/coop.c`, `runtime/coop_net.c`.
   The online menu on the title screen lists the games and opens one (below). `runtime/smo_online.c`.
2. **Save and achievements (done):** the host's save is the session's save; the client's own save is backed up and
   comes back (below). `runtime/coop_save.c`.
3. **The other players in the level (done):** Mario, cap, animation, costume and captures of every player, the
   enemies shared by all, each player's name above them (below). `runtime/coop_player.c`, `runtime/coop_enemy.c`.
4. **World sync (done):** moons (multi moons too), the story, purple coins, gold coins, broken objects, checkpoint flags, the
   Odyssey (status, level, unlocked kingdoms) and everyone following the host to another kingdom (below).
   `runtime/coop_world.c`. Moons and purple coins are shared in every kingdom.
5. **Mods and versions (done):** see "Versions and mods" below.
   - *Other mods:* when a joining player lacks a mod the host uses, has one the host doesn't, or has another version
     of one, the host refuses the join and both sides get a pop-up that names the mods, instead of the game going out
     of sync.
   - *Another version:* when the game version, the Atlas Recomp version or the net protocol differ, the pop-up says
     which versions the player and the host have.
   - *In the list:* the online menu shows every game's version and mods; a game of another version is dimmed and
     says why when chosen.

6. **Game modes (done):** besides the co-op playthrough: hide and seek, prop hunt, tag and free roam (below).
   `runtime/coop_mode.c`, `runtime/coop_prop.c`.

## The online menu

The title menu has one more row below Options: **Online** opens the online menu, drawn like the game's own menus. A line
in the corner says **ONLINE GAMES** and the button: X on the controller on the title screen, or F4 at any time, opens it as
well, also when a mod changes the title menu. `SMO_TITLE_ROW=0` leaves the title menu as the game has it.

How the row is made (`runtime/smo_online.c`): the title menu is the game's pause menu, whose sixth row (Save) the title
hides. The layout's title animation is given that row again, one place below Options, when the game loads it; the
title's sixth choice points to it; deciding it opens the online menu instead of saving. The in-game pause menu
has the same row below Options, made the same way: there it is the title's New Game, which the pause menu hides. The row's text box holds 9 characters (its size comes from the game), hence "Online".

- **Online games:** the games you can join, in sections: invitations to you, your Steam friends' games (friends-only
  lobbies included), public games, and games on your network (LAN). A game with a password shows `[locked]` and asks
  for it. X refreshes; the list also refreshes itself every two seconds.
- **Host an online game:** who can join (friends only, public, private = invited only, or LAN without Steam), a
  password, the number of players, the game mode and whether everyone follows the host to another kingdom. "Open the
  game" opens it and closes the menu: then choose your save file in the title menu as always (stage 2 shares it).
- **While in a game:** the players with their ping, "Invite friends" (Steam) and leaving. The host gets three tabs
  (L / R): **Players**, **Game mode** (the mode and its settings, start and stop a round) and **Kingdoms** (takes every
  player there). It also opens from the pause menu, with its row **Online** (on the tab
  *Game mode*) or with X; starting a round or a journey closes the pause menu.

Everyone sees a short pop-up when someone connects, disconnects, loses the connection or is back.

## Console (F9)

Everything is also in the console, `coop help` lists it:

| Command | |
| --- | --- |
| `coop host` | open a friends-only Steam lobby (`public` / `private` also) |
| `coop invite` | Steam's invite dialog; friends can also use "Join game" in Steam |
| `coop list` / `coop join <lobby>` | public lobbies of this game version / join one |
| `coop host udp [port]` / `coop join udp <address[:port]>` | without Steam (default port 27031) |
| `coop status`, `coop say <text>`, `coop leave` | |
| `coop mode ...`, `coop follow on\|off` | host only |
| `coop round start\|stop`, `coop round <hide s> <round s> [seekers]` | host only: a round, its times (0 = no limit) |
| `coop round up\|down`, `coop round seek\|watch`, `coop round gone hidden\|found` | host only: the timer's direction, what found players do |
| `coop round roles on\|off` | host only: everyone may choose their role |
| `coop role any\|hide\|seek` | the role you want, when the host allows it |
| `coop warp [number]` | host only: everyone to a kingdom; without a number the list |

Steam needs Valve's `steam_api64.dll` (Steamworks SDK). It is shipped in `third_party/steamworks/win64/` (Valve's file
under the Steamworks SDK license, see the README there); the build copies it next to the exe. `SMO_STEAM_DLL` names
another one, and a Steamworks SDK unpacked to `deps/steamworks/` is found too. It is loaded at run time; building needs
nothing of it. SDK 1.53 or newer; newer DLLs that only have
`SteamAPI_InitFlat` work too. Without it, UDP works. `SMO_COOP="<command>"` runs a `coop` command
at start (tests: two games on one PC, `host udp` and `join udp 127.0.0.1`).

## Steam app

Multiplayer uses Valve's public Steamworks test app (AppID 480, "Spacewar") for lobbies and networking. This project
has no Steam app of its own and is not affiliated with or endorsed by Valve. Steam will show you as playing
"Spacewar". This will be removed upon request by Valve.

There are no Steam store plans.

**Steam at start, overlay:** when the Steam client is running, the game opens Steam as it starts (`coop_net.c`,
`net_steam_at_start`), so Steam shows it while it runs, friends see you and can join, and the Steam overlay opens with
Shift+Tab. The overlay draws through Steam's Vulkan layer (`VK_LAYER_VALVE_steam_overlay`), which the Vulkan loader
enables only with `ENABLE_VK_LAYER_VALVE_steam_overlay_1=1` (Steam sets it for games it starts itself). The renderer, on
its thread before its first Vulkan call, sets it and opens Steam (`coop.c` `coop_steam_early`: the network thread starts
early and polls only the network until `coop_init`): Steam's overlay renderer (`gameoverlayrenderer64.dll`, loaded by
`SteamAPI_Init`) must be in the process before the instance, device and swapchain are made. When Steam opened only in
`coop_init`, after the swapchain, every part was loaded and Shift+Tab still did nothing. `SteamAPI_Init` also switches on
Steam's pipeline recorder (`VK_LAYER_VALVE_steam_fossilize`); opened before the renderer, it recorded every one of the
~15000 pipeline libraries the renderer builds at each start, and the game fell to 10 fps. It is kept off
(`DISABLE_VK_LAYER_VALVE_steam_fossilize_1=1`; the renderer has its own pipeline cache), `SMO_STEAM_FOSSILIZE=1` lets
Steam have it. Checked: Steam opens before the swapchain, no Fossilize layer, 60 fps as with Steam opened late; opening
the overlay by hand not yet checked. Without a running Steam client nothing is tried and the co-op menu opens Steam
later, as before. `SMO_STEAM_AT_START=0` leaves Steam to the co-op menu, `SMO_STEAM_EARLY=0` opens it in `coop_init`
as before (no overlay), `SMO_STEAM_OVERLAY=0` keeps the overlay's layer off; tests over UDP (`SMO_COOP=... udp`) do not
open Steam.

## Discord Rich Presence

`runtime/discord_rpc.c`, without Discord's SDK: the desktop client's local pipe (`\\.\pipe\discord-ipc-0`..`9`), a
handshake with the application id, then `SET_ACTIVITY`. Discord shows "Playing solo" / "Playing co-op" / "Hosting
co-op" with the number of players (party size), the kingdom the player is in or "In the menus", and the time since the
game started. The kingdom is the game's (`GameDataFunction::getCurrentWorldId`, every two seconds while Mario moves).
It is sent on every change, at most once in 4 s, and once a minute otherwise; without a Discord client it looks again
every 20 s. The application (its name, which Discord shows after "Playing", and an image with the key `logo`) is made
in Discord's developer portal by the project's owner; `runtime/discord_config.h` names its id (empty: off).
`SMO_DISCORD_CLIENTID=<id>` overrides it, `SMO_DISCORD=0` turns it off, `SMO_DISCORD_DEBUG=1` logs what is sent and
answered. Checked against a running Discord client with a placeholder id: the handshake goes through the pipe and the
client answers (`Invalid Client ID`, logged, no further tries). With the project's id the client takes the activity
("Atlas Recomp", "Playing solo", "In the menus", then "Cascade Kingdom" once in play); co-op party size not yet checked.

## One place for the configuration

`runtime/steam_config.h` is the only file that names the AppID (the notices in the launcher and docs only quote it).

- `STEAM_APP_ID`: 480 for now; 0 turns the multiplayer off.
- `SMO_STEAM_APPID`: an environment variable that overrides the AppID at run time (0 = off).

## Only our lobbies

Every lobby we create carries two metadata keys:

| Key | Value |
| --- | --- |
| `smorc_project` | the project key (`STEAM_LOBBY_PROJECT`) |
| `smorc_version` | `<net protocol>-<game build id>` |

| `smorc_game` | the game version (1.0.0, 1.4.1) |
| `smorc_app` | the Atlas Recomp version (`launcher/version.txt`) |
| `smorc_mods` | the host's mods for people: `Name 1.2, Other` |

The online menu's search filters on the project key with "equal". We never list other Spacewar lobbies, and other
programs don't see ours. Lobbies of another `smorc_version` are listed dimmed, with their versions, and cannot be
joined; `coop list` and joining filter on both keys, and a joined lobby is checked once more before any data is sent.

## Versions and mods

The launcher passes the mods that are on to the game, with their versions: `SMO_MOD_LIST=name|version;name|version`
(`launcher/server.py`, `Game.start`). A joining game's HELLO carries its game version, Atlas Recomp version and that
list; the host compares them with its own (`runtime/coop.c`). If the versions differ, or a mod is missing on one side or
has another version, the host refuses with a REJECT whose text names what differs, and shows the same as a pop-up
itself. A game of an older net protocol gets the refusal in its own protocol, so it can read it. LAN games announce the
same (beacon `SMOCLAN2`); the online menu shows a game's version and mods in its details.

## Host rights

Console commands that change the game for everyone (F9 console, `/` commands) are accepted only from the lobby host.

## Saves

- **The host's save is the session's save.** When someone joins, the host's game saves first (the game's own save,
  so the client gets the game as it is now) and then sends the save folder to the client, paced so that Steam drops
  nothing. A failed Steam connection loses the reliable messages still on the way in it: the client notices a missing
  part at once (the parts of a file come in order), a save that came incomplete, or one that stopped coming (nothing
  for 20 s), and asks for it again, as long as the session lasts (a pop-up after the third time); the host starts a
  save on the way to a player whose connection failed again from the start. A joining screen shows the progress.
  `SMO_COOP_TEST_DROP=<n>` (host, TEST) loses the n-th part once.
  On the title screen the client's game puts it in place and reads it again and says which file to choose. A client
  in a stage switches by itself after a three-second countdown: the save is put in place and the game loads the host's
  file directly (the game's own reload, `HakoniwaSequence` DestroyToReboot with the file to play). Everyone has the
  same progress: moons, kingdoms, coins and outfits.
- **The online menu in a stage:** the row **Online** of the pause menu opens it, X (keyboard C) or F4 there as well. In your own game or as host the game
  saves first and the menu opens once the save is on disk.
- **The client's own save is never at risk.** Before the host's save is loaded, the client's save folder is copied
  into a backup folder (`userdata/coop_backup/<time>/save`; `userdata/coop_backup/ACTIVE` names it). When the session
  ends (the host left, was disconnected or went silent, or the player left), the copy comes back: on the title screen
  at once; in a stage the player is told so, and three seconds later the own save folder is put back and the game loads
  the file the player played before joining (the game's own reload, as when joining; file 1 when the player joined
  from the title screen). Until the own file plays, nothing the game saves is written (the host's progress never lands
  on the own save). A session that ends before the host's save was loaded changes nothing: the player still plays the
  own file, and it is saved as usual. When the game closes, the copy comes
  back too. After a crash or a killed process, the next start of the game finds `ACTIVE` and restores the backup
  before anything else. The backup folders stay; they can be deleted by hand.

## Achievements in co-op

Achievements belong to a save: every save file has its own (`userdata/achievements/<save>.json`).

- **Host:** uses the achievements of the save they loaded, as in single player.
- **Clients:** while they play on the host's save, its achievements are kept under the save name `COOP`
  (`userdata/achievements/COOP.json`, the host's file that was written last). The first look records what the host's
  save already has, without pop-ups. The host's achievement pop-ups are sent to everyone and show for all players;
  clients show none of their own meanwhile. The host's save is shared again on every join, so `COOP` is one and the
  same across all co-op sessions.

## The other players

Each game sends its Mario about 30 times a second (`COOP_MSG_PLAYER_STATE`, unreliable; the host passes it on the same
way): stage, position, rotation, what the player's `PlayerAnimator` is told and has (animation, sub and upper body
animation, frame, speed, blend of the running animations, cap on or off), the thrown Cappy, the capture and the costume.
The other games show it as a puppet in the same stage:

- **Mario:** a model made as the game makes the player's (`PlayerFunction::initMarioModelActor`) with a
  `PlayerModelHolder` and its own `PlayerAnimator`, as Yoshi's Mario has one. The animator is told the same as the
  other player's; speed and blend are taken from what that animator has, since `startAnim` resets them without a call.
- **Cappy:** the cap model `HackCap` uses (`PlayerFunction::createCapModelName`), made as for a demo (the stage's update
  lists have no room for a second player cap) and moved, turned and spun by the puppet code.
- **How many:** puppets can only be made while a stage is made, so each stage makes enough for the session (the host's
  player count minus one; at least 3, also without a session, for one begun in this stage). Before, a stage made one per
  player there: a player who joined later, or a third and fourth one, stayed unseen until the next loading zone. A
  puppet whose player is in another stage goes to a player here who has none.
- **Costume:** each puppet is made in the costume its player had when the stage was made. A costume changed later shows
  from the next stage on: the game makes actors only while a stage is made.
- **Captures:** every enemy that can be captured registers itself while the stage is made
  (`PlayerHackStartShaderCtrl`); before the stage's update lists are built (`al::Scene::endInit`) each puppet gets a model
  of each, without hit sensors. A capturing player is shown as that model, with the captured enemy's position, rotation
  and action. Hidden models also stop their effects. The player's cap sits on it where the game puts it: while an enemy is
  captured the game hides Cappy and shows a cap of its own at the enemy's place, turn and size for it (`CapTargetInfo`);
  that is sent relative to the joint of the enemy that carries it (`ST_CAP_WORN`), so it follows every animation. Mario's moustache on the captured enemy is not shown yet.

A captured enemy that is shared (next section) is shown as that enemy itself, not as the puppet's model of it; the
capturing player's cap is shown on it the same way. While hiding (hide and seek, prop hunt) no cap is shown.

**Cappy colours** (on by default; the host turns them off and on in the online menu, *Cappy colours*, or with
`coop capcolors on|off`; `SMO_COOP_CAPCOLORS=0|1` for tests): a player who wears the usual cap gets a cap of another
colour, one of the game's own colour variants, chosen by the player's place in the session: the host keeps the red one,
then green (`MarioColorLuigi`), yellow (`MarioColorWario`), purple (`MarioColorWaluigi`) and gold (`MarioColorGold`),
from the sixth player on again from green. `rs::getInitCapTypeName`, which the player's model and Cappy are made with,
gives that cap (`coop_player.c`), and the costume sent to the others is read from it, so everyone sees the same colour,
the player too. A cap bought in a shop is worn as it is. Like a costume, a change shows from the next stage on.

Each puppet has its player's name (Steam name, or the name given over UDP) above its head: white letters with a dark
rim, nothing around them. `coop_player.c` puts it on screen with the camera's view and projection, `debug_menu.c` draws
the letters into a picture with alpha, `nvn_vk_draw.c` draws that into the swapchain image with blending (two small
shader stages made at run time with `smo_glslang.dll`); with frame interpolation on, the presenter thread draws them on
every picture it shows (before, only the render thread's own present did, so with interpolation there were none). It is
not hidden behind walls. In hide and seek there are none
(the seekers find the others by looking). `SMO_NAME_TAGS=0` turns them off.

## Game modes

The host chooses the mode when opening the game and can change it and its settings while playing. The host's game runs
the rounds (`runtime/coop_mode.c`); the others show them: a line at the bottom of the picture, pop-ups, name tags.

- **Hide and seek:** the seekers are drawn by lot. Until the hiding time is over they are inside the Odyssey, can walk
  about there but not leave it, and do not see the others; then they come out at its door. This also works in a kingdom
  where the Odyssey has not landed. A seeker finds a hider by touching them. Hiders have no name tag; a captured enemy is a good disguise.
- **Prop hunt:** the hiders become objects of the kingdom. The object is drawn by lot once the seekers are in the Odyssey; after that
  a button gives another one, as often as the host allows (*Other objects*), until the round ends. A line at the bottom of
  the picture shows the button and how many changes are left. The button is V on the keyboard and Y on a controller
  (the press that changes the object does not throw Cappy); the line shows the one for what was used last, the keyboard as the
  project's own key pictures (`launcher/web/img/keycaps`, `runtime/prompts.c`), and so do the game's own prompts; the
  launcher changes it (Settings, Controls; `controllers.ini`: `[hotkeys] prop_change`, `prop_change_pad`). The object has the collision
  of the real one: others bump into it and stand on it. Only Cappy thrown at it finds the player behind it. Up to 12
  objects per stage, of a fitting size, are chosen by a hash of their names, so every game has the same ones. They are made
  together with the stage: when a round starts in a stage that was loaded in another mode, everyone is taken there anew
  first.
- **Tag:** one player is "it" and passes it on by touch; who was just "it" cannot be touched for 3 seconds. Whoever is
  "it" when the time is up loses.
- **Free roam:** everyone plays their own save and goes where they like; no progress is shared. It can only be switched on
  or off while the host is alone.

Settings of hide and seek and prop hunt:

- **Timer:** *down*: whoever is still hidden when the time is up wins. *Up*: the round goes on until the last hider is
  found, and who was hidden the longest wins.
- **Found players:** *seek too*, or *watch* the ones still hidden (A: the next one).
- **Players who are gone:** a hider who crashed or lost the connection *stays hidden* until the time is up, or *counts as
  found* at once (then the round ends if they were the last one).
- **Other objects** (prop hunt): how often a hider may change the object in a round: off, 1, 2, 3 (the default), 5, 10, 20 or
  no limit.
- Time to hide, round length (timer down), number of seekers at the start.
- **Choosing roles** (also in tag): *allowed* gives everyone the row *My role* on the first page of the online menu: any,
  hide or seek (tag: any, run or be it). Who wants to seek comes first, then who does not mind, then the others; among
  equals, who has been it least often. With *off* the lot decides.

Whoever joins during a round plays along: as a hider while the others still hide, after that as a seeker.

**Back after a crash.** Whoever was in the round before and joins again goes on as what they were: the role, in prop hunt
the same object and the changes already used, and the place where they last stood on firm ground. Outside a round they get
their place back as well, as long as the host is still in that kingdom. The clock always runs on.
While they are missing, a hider who crashed or lost the connection still counts as hidden, or as found, as the host
chose (*Players who are gone*). When the last seeker is missing, in tag the second player, the round goes on for three
minutes, then a hider seeks or the round ends. Whoever leaves on purpose is out of the round at once. The host keeps all
this (`g_gone` in `runtime/coop_mode.c`, until the session ends) and sends it with `MSG_RESUME`; it recognises a player by
their Steam id, or without Steam by a random number in the player's user data folder (`coop_id.txt`), which only goes to the
host. A game that is started again before the old one is missed (15 s) takes its place in the player list.

**Kingdoms** takes every player to a kingdom. One the host's save has not reached yet asks a second time, because
the journey can skip parts of the story in that save.

**Kingdoms added by mods** work in every mode: the list is the game's own (`SystemData/WorldList.szs`, up to 64), with the name
from the game's messages (`WorldName_<name in the list>` in `StageMap.msbt`) or else the name in the list. Every player needs
the mod. A home stage that is not in the list works as the place of a round too, if the host is in it. The mod has to bring
what the game reads for each kingdom: the stage's files, its map data and picture (`ObjectData/Texture2dMap`, named as the stage)
and `ObjectData/TextureMapLayout<name in the list>`. Two lists the game reads without a check have a fallback here: without data for
a warp painting the painting leads nowhere, and without an entry in `ItemList` the regional coins look like the Sand Kingdom's.

For tests (environment): `SMO_COOP_MODE=hideandseek|prophunt|tag|freeroam`, `SMO_COOP_ROUND=<s>` starts a round that many
seconds after two play, `SMO_COOP_HIDE` and `SMO_COOP_TIME` (seconds), `SMO_COOP_TIMER=up`, `SMO_COOP_FOUND=watch`,
`SMO_COOP_GONE=found`,
`SMO_COOP_FIRST=<player>` the first seeker, `SMO_COOP_WARP=<s>:<kingdom>`, `SMO_COOP_STAGE=<s>:<stage>` takes
this player alone to a stage, `SMO_COOP_ROLES=1` roles can be chosen, `SMO_COOP_REROLLS=<n>` changes of the object (-1: no limit), `SMO_COOP_WATCH=1` the seeker watches,
`SMO_ONLINE_KEYS=<u d l r A B L R>` presses keys in the menu of a running game,
`SMO_PROP_DEBUG=1` lists the objects of the stage with their sizes, `SMO_TEST_CAP=1` gives Mario Cappy in a save without.

## The enemies

The enemies are shared by everyone in the stage (`runtime/coop_enemy.c`): every actor with a model that gets an enemy
sensor (`al::HitSensorKeeper::addSensor`, types Enemy, EnemyBody, EnemyAttack) while the stage is made, and every one that
can be captured. The blocks of the 2D sections have enemy sensors too and are left out. The stage lists them in the order
it makes them, the same in every game; a hash of the model names keeps different lists apart. Each enemy is run by one
game, its **owner**: there the game's own code moves it, thinks for it and hits with it. The owner sends its position,
rotation, action, nerve (the state its code is in; nerves are the game's static data, the same address everywhere) and
whether it lives, 20 times a second (`COOP_MSG_ENEMY_STATE`, unreliable). The other games skip its nerve and set what they
are told, so their copy stands where the owner's is, plays the same action, is in the same nerve and hits their Mario
there.

- **Who owns what:** the player with the lowest index in the stage gives each living enemy to the nearest player (5 m
  margin, at most once a second per enemy) and tells everyone (`COOP_MSG_ENEMY_OWNERS`). So an enemy chases the player
  nearest to it, as in a game alone.
- **Hits:** when a game's Mario, Cappy or capture hits an enemy another game owns and the hit changes its nerve (a
  stomp, a capture; a push does not), it takes the enemy at once
  (`COOP_MSG_ENEMY_CLAIM`) and its own code plays the stomp, the knock-back or the capture; the enemy stays with it for
  3 s. A captured enemy stays with the capturing game, and its copies elsewhere hit no one.
- **Off screen:** the game stops actors out of view. An enemy owned by a game runs there off screen too while others are
  in the stage (also when its own code turns that on, as the Chain Chomp's does with no player near), so they do not
  see it stand still in the middle of an attack. The copies of the other games' enemies are never stopped either: they are placed only
  while they move.
- **Nerves of a capture:** a captured enemy goes through nerves of its own (captured, let go, getting up) whose code
  needs the capturing player. Copied to another game and run there later, such a nerve waits forever: the enemy stood
  frozen and could not be captured again. Each game learns per stage which nerves only captured enemies have had; those
  are not copied, and an enemy taken over in one starts again in the nerve it had when the stage was made.
- **Bosses are not shared:** every game fights its own (names beginning with Boss, Koopa, Stacker, CapThrower,
  BombTail, Breeda, FireBlower, GiantWanderBoss, SmallWanderBoss, GolemClimb, Mofumofu, Kakku, Block). A boss copied
  from another game changed owner when another player came nearer, and its fight (demos, phases) broke: fights skipped,
  cutscenes that froze, bosses that fell through the floor. Its moon is shared as any moon. A Chain Chomp keeps its
  owner while that player is in the stage (handed over by distance it fell through the map).
- **Defeated, waiting to come back:** most enemies are not killed when defeated: they wait hidden and without sensors
  until they come back at their place (`EnemyStateReset`). That hiding is the owner's code, so the copies stood there as
  ghosts that could not be hit. The owner now tells it (`EF_HIDDEN`), and the copies hide their model and turn their
  sensors off until it shows again.
- **Dead stays dead:** a game that makes the stage again (its player died, or came back through a loading zone) has all
  enemies alive. Every game in the stage tells each second which enemies it saw defeated and how long it is in the stage
  (`COOP_MSG_ENEMY_DEAD`); an enemy alive in a game that came later, which a game there longer saw defeated, goes there
  too, and a copy does not come back for an owner that made the stage later (unless the owner's own code brought it
  back: `EF_BACK`). `SMO_TEST_KILL=<n>` / `SMO_TEST_HIDE=<n>` (TEST) kill or hide n enemies a game runs once two players
  are together for 600 frames; `SMO_TEST_DIE_AT=<stage frame>` lets Mario die then.
- **Captured by another player:** an enemy another game has captured takes no hits, captures or pushes from this game's
  Mario, Cappy or capture.
- **Not shared:** what an enemy drops (coins, hearts) appears in the game that defeated it, for that player; the
  effects an enemy's action plays come with the action everywhere, effects its code starts by itself only at the owner;
  enemies made later in the stage (shot, spawned) run in each game alone.

## Moons and kingdoms

`runtime/coop_world.c`. The save has a got flag for each of the game's 1024 moons, the same index in every game. Twice a
second each game looks for flags that came on and tells the others (`COOP_MSG_MOON`, reliable); they set the moon with
the game's own `GameDataFile::setGotShine(int)` (counts and the kingdom's list as when collected). A moon of the stage
that becomes got that way goes away; one this game's Mario is collecting stays his. Moons are taken over in every
kingdom, and every 5 s each game sends all its moons as bits (`COOP_MSG_MOONS`), so none is missed. A multi moon is one
moon there and counts 3 through the game's own path. The moon counter at the top left is written anew then (the game does
that only when a stage starts or this Mario gets one). A client still on its own save neither sends nor takes moons and
coins; that starts once it plays the host's file.

**The story:** the save has two numbers for each kingdom, its scenario (which objects, bosses and people its stages have)
and its main quest. The game raises the scenario with the stage change after a multi moon. Each game sends its numbers
when they change and every 5 s (`COOP_MSG_STORY`); the others take the one that is further on. The scenarios have an
order of their own (Cascade: 1, 2, 7 = main story done, 3 = after the ending, 4 = moon rock), read from the game's world
list (`story_rank`). A player in that kingdom's home stage goes there anew with the next scenario, once no cutscene or
talk is on and no round of a game mode runs; in any other stage only the number is set, and the kingdom is made after it
on the way back. Leaving a kingdom makes its story done in the save of who leaves, so a player takes the story of the
kingdom they are in only from players who are there too. A story moon of
another kingdom leaves the main quest and the start point of the kingdom one is in alone.
`SMO_WORLD_STORY_WALK=<kingdom>.<scenario>,...` (TEST) takes this game through these, waits at each until the other player
is there with the same scenario, and logs OK or FAILED.

**A kingdom's resources:** `WorldResourceLoader` keeps one kingdom loaded. On the first visit to the Cap Kingdom it loads
Cap and Cascade together and then refuses every other kingdom until the Odyssey's flight frees both. A direct change (the
host's travel menu, following the host) has no flight: the next kingdom did not fit into the memory left, and the game
aborted. `world_request_hook` (coop_world.c) frees them when a stage of another kingdom is loaded, and stops a load of the
old kingdom that still runs. It acts only inside `HakoniwaSequence::exeLoadStage`: elsewhere the game asks every frame
until a load is over.

**Coins:** one purse for everyone. Each game looks at its coin count every frame and tells the others any change (coins
got, paid in a shop, lost by a miss; `COOP_MSG_COINS`, reliable), and they add the same with the game's
`GameDataFile::addCoin`. `SMO_WORLD_COINS_AT=<frames>:<n>` (TEST) gives this game n coins (negative: takes them).
`SMO_WORLD_PICK_AT=<s>:gold|moon|grand:<n>` (TEST) puts the player on n gold coins, moons or multi moons, so that the game
collects them by itself, and logs the counts on both sides. A multi moon that hangs on its boss is given with
`Shine::getDirectWithDemo` after 200 frames (one placed with the stage: `appearPopupGrandByBoss`, then `Shine::get`).
`SMO_WORLD_BOSS_AT=<s>[:fire|:pot]` (TEST, 1.0.0) plays the Luncheon Kingdom's fights: without a word the big boss (its third hit
comes 25 s after the start, then the player is brought to the multi moon it leaves); `fire` the first boss, its moon, and
then the multi moon in the pot on the volcano; `pot` only that multi moon.

The log says when a game starts or stops sharing the progress, and why not (`this game shares / does not share the
session's progress`): a client shares it once it plays the host's file of the host's save.

**Purple coins:** `GameDataFile::addCoinCollect` is watched for the coin's stage and placement id; the others mark the
same coin in their save (count and save request as the game does) and a coin with that id in their stage goes away
(`COOP_MSG_COIN`), also on the 2D walls. `SMO_WORLD_PURPLE_AT=<s>:<first>:<n>` (TEST) lets this game collect n of them and
logs the count and the coins still there.

**Shops:** a costume, cap, souvenir or sticker bought in a game is bought in the others too
(`GameDataFile::buyItem`, `COOP_MSG_ITEM`: the item's type and name; the others buy it through the game's own
`buyItem`, so it is in their wardrobe, the Odyssey and the save). The coins come through the purse, a moon bought is a
moon. Purple coins paid in a shop (`GameDataFile::useCoinCollect`) are paid in the others too (`COOP_MSG_PURPLE_USE`: the
kingdom's index and how many), so nobody spends them twice. `SMO_WORLD_BUY_AT=<stage frames>:<list 0..3>[:<n>]` (TEST)
buys n items of one of the shops' four lists not bought yet, `SMO_WORLD_PURPLE_PAY_AT=<stage frames>:<n>` (TEST) pays n
purple coins of this kingdom.

**Broken objects:** rocks, walls and crates of the map (`BreakMapParts`), brick blocks (3D and 2D), crystals, cacti, the
wooden and cardboard boxes (`FrailBox`, `CardboardBox`), poles, breakable cars and walls, and the coin rings (`CoinRing`)
are listed with their placement id when made. One that dies in a game is told to the others (`COOP_MSG_BREAK`), where
the one with that id in the same stage goes away; what it held stays with the player who broke it. As in a game alone
they are back when the stage is made again.

**Gold coins:** placed coins and those of rings, rails and stacks (`Coin`, `Coin2D`, `Coin2DCity`, `CoinChameleon`) go
the same way: one collected in a game goes away in the others (its value comes through the shared purse, so it is
counted once). A group makes its coins with the group's placement id; the second, third ... with the same id get `#2`,
`#3` ... in the order they are made, the same in every game. Only coins made with the stage are listed: those an enemy
or a block lets fall are made later in the game where that happened. `SMO_WORLD_GOLD_AT=<stage frames>` (TEST) takes the first gold coin of the stage
away in this game.

**Checkpoint flags:** `GameDataFunction::setCheckpointId` (a flag reached) is watched; the others set the same flag (by
its placement id) in their save and raise it (`CheckpointFlag::setAfter`), so it is on everyone's map to warp to
(`COOP_MSG_CHECKPOINT`). A flag of a stage a game is not in waits until it goes there. `SMO_WORLD_CP_AT=<stage frames>`
(TEST) reaches the first flag of the stage not yet reached.

**The Odyssey:** its state in the save (`GameProgressData`) is a status that only goes up (activated, launched, Bowser
found, crashed, repaired, attacked by the boss, repaired by the crashed boss), its level (moons given to it, up to 9)
and the unlocked kingdoms. Each game sends it when it changes and every 5 s (`COOP_MSG_HOME`); the others take the
higher status and level and unlock the kingdoms they lack with the game's own `GameProgressData::unlockNextWorld`, so the
route chosen on the world map comes too. The Odyssey on screen asks for the status by itself every frame; its level and moon meter are set up again
(`rs::setupHomeMeter`, on the Odyssey found by `ShineTowerRocket::initAfterPlacement`, also out of view) when another
player changed them.
`SMO_WORLD_HOME_AT=<stage frames>` (TEST) raises the Odyssey's level by one in this game,
`SMO_WORLD_UNLOCK_AT=<stage frames>:<world id>` (TEST) unlocks that kingdom in this game.

**Capture models:** each puppet gets a model of each kind of object that can be captured in the stage. Yoshi (Mushroom
Kingdom) makes his pose in his own code, not from his archive: a plain model of him had none and the stage crashed while
it was made. `actor_srt_hook` (coop_player.c) gives our own models the usual pose then.

**Moons of other kingdoms:** a moon got in another kingdom counts in that kingdom's moon count, not in the counter of
the kingdom this game is in (`setGotShine` adds to the moon's own kingdom; if the count of the kingdom here changes
anyway it is set back, and the log says so). So with "Follow the host" off everyone can go to another kingdom, and the
moons come together in the shared save.

**Follow the host** (on by default): the host tells everyone its kingdom and stage (`COOP_MSG_WORLD`, every 3 s and
when it changes). A client in another kingdom goes there as soon as the host is in that kingdom's home stage (where the
Odyssey lands), with the game's own stage change (`GameDataFunction::tryChangeNextStage`, a `ChangeStageInfo` to the
stage's start), so loading and saving go as usual. Inside a kingdom everyone goes where they like.

Test aids (environment variables):

- `SMO_PUPPET_TEST=1`: without a session, one puppet copies your own Mario half a second later and 1.5 m to the side.
  `SMO_PUPPET_COSTUME=<body>,<cap>` dresses it in another costume (e.g. `MarioAloha,MarioAloha`).
  `SMO_PUPPET_DEBUG=1` prints the puppet's and the player's animation state.
- `SMO_TEST_GOOMBA=1`: a Goomba made with each stage and kept away; **F6** (or `SMO_TEST_GOOMBA_AT=<frames after the
  stage began>`) puts it 3 m in front of Mario; in a session the game that does it runs it.
- `SMO_ENEMY_DEBUG=1`: every 2 s how many enemies this game runs, and each taken over.
- `SMO_TAG_DEBUG=1`: every 2 s the name tags and where they are on screen (0..1). The frame screenshots
  (`SMO_SHOT_*`) are taken before the overlay, so they do not show the tags.
- `SMO_WORLD_DEBUG=1`: the moons and kingdoms told to the others. `SMO_WORLD_MOON_AT=<frames>:<index>` gives this game a
  moon, `SMO_WORLD_WARP_AT=<frames>:<stage>` sends it to a stage (e.g. `SandWorldHomeStage`); frames count while another
  player is in the same stage.
- Tests run silent with `SMO_VOLUME=0`.
