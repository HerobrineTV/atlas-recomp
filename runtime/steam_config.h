/* steam_config.h - the ONE place that says which Steam app the multiplayer runs under and how our lobbies are told
 * apart from everyone else's. Nothing else hardcodes the AppID.
 *
 * Multiplayer uses Valve's public Steamworks test app (AppID 480, "Spacewar") for lobbies and networking. This project
 * has no Steam app of its own and is not affiliated with or endorsed by Valve. Steam will show players as playing
 * "Spacewar". This will be removed upon request by Valve. There are no Steam store plans.
 *
 * Switching it off or to another app: change STEAM_APP_ID here (0 = no Steam at all), or at run time with the
 * environment variable SMO_STEAM_APPID (a number; 0 turns the multiplayer off).
 *
 * Lobby filter: every lobby we create carries the metadata
 *     STEAM_LOBBY_KEY_PROJECT  = STEAM_LOBBY_PROJECT       (this project, not some other Spacewar user)
 *     STEAM_LOBBY_KEY_VERSION  = "<protocol>-<game build id>" (same net protocol and the same game version)
 * and every lobby search adds a string filter "equal" on both keys (ISteamMatchmaking::AddRequestLobbyListStringFilter)
 * before RequestLobbyList. Lobbies without our keys never show up, and other Spacewar programs do not see ours unless
 * they ask for exactly these values. A joined lobby is checked once more (GetLobbyData) before anything is sent.
 */
#ifndef STEAM_CONFIG_H
#define STEAM_CONFIG_H

#define STEAM_APP_ID            480u                 /* Valve's public Steamworks test app "Spacewar"; 0 = off */
#define STEAM_APP_ID_ENV        "SMO_STEAM_APPID"    /* run-time override (0 = off) */

#define STEAM_LOBBY_KEY_PROJECT "smorc_project"
#define STEAM_LOBBY_PROJECT     "smo-recomp-coop-7f3a9c"  /* our project key: random suffix so no other program has it */
#define STEAM_LOBBY_KEY_VERSION "smorc_version"
#define STEAM_NET_PROTOCOL      1                    /* raise on every change of what the players send each other */

#endif
