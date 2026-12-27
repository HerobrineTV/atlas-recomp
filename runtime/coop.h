/* coop.h - PC port: multiplayer sessions (docs/MULTIPLAYER.md).
 *
 * Layers:
 *   coop_net.c  the transports: Steam (lobbies, invites, SteamNetworkingMessages; steam_api64.dll loaded at run time,
 *               nothing of the Steamworks SDK is needed to build) and plain UDP (two games on one PC or a LAN, for
 *               tests and for playing without Steam). Both deliver whole messages between players named by a 64-bit id.
 *   coop.c      the session: who is in it, the host's settings and game mode, the handshake that keeps different game or
 *               protocol versions apart, keep-alive, and the console commands (`coop ...`).
 * Later stages plug in through the message type ranges below (save transfer, player state, world sync, mode events).
 *
 * The game mode is part of the session: the co-op playthrough, hide and seek, prop hunt, tag and free roam use the
 * same players, roles and settings; the rounds add their own messages in COOP_MSG_MODE_FIRST.. (coop_mode.c). */
#ifndef COOP_H
#define COOP_H
#include <stddef.h>
#include <stdint.h>

#define COOP_MAX_PLAYERS 8
#define COOP_NAME_MAX    32

/* ---- message types (the header's `type`); each range belongs to one stage / part */
enum {
    COOP_MSG_HELLO = 1,          /* client -> host: name, game id, protocol */
    COOP_MSG_WELCOME,            /* host -> client: your index, the settings, the players */
    COOP_MSG_REJECT,             /* host -> client: why not (text) */
    COOP_MSG_PLAYERS,            /* host -> all: the player list changed */
    COOP_MSG_SETTINGS,           /* host -> all: mode and settings changed */
    COOP_MSG_PING,               /* both ways, every second: keep-alive and round trip */
    COOP_MSG_PONG,
    COOP_MSG_BYE,                /* leaving (host: the session ends) */
    COOP_MSG_CHAT,               /* text to everyone (the host relays) */
    COOP_MSG_WISH,               /* client -> host: the role they want (uint32) */
    COOP_MSG_NEWS,               /* host -> the others: someone connected, left, lost the connection, is back */
    COOP_MSG_SAVE_FIRST   = 0x100,   /* stage 2: the host's save file and achievements */
    COOP_MSG_PLAYER_FIRST = 0x200,   /* stage 3: each player's Mario, cap and capture */
    COOP_MSG_PLAYER_STATE = 0x200,   /*   30 a second, unreliable (also when the host passes it on) */
    COOP_MSG_ENEMY_STATE,            /*   the enemies a game runs, 20 a second, unreliable (coop_enemy.c) */
    COOP_MSG_ENEMY_OWNERS,           /*   which game runs which enemy of the stage */
    COOP_MSG_ENEMY_CLAIM,            /*   a game took an enemy over (its Mario hit it) */
    COOP_MSG_ENEMY_DEAD,             /*   the enemies a game saw defeated in this stage, and how long it is there, every second */
    COOP_MSG_WORLD_FIRST  = 0x300,   /* stage 4: stage / kingdom changes, moons, world state */
    COOP_MSG_MOON         = 0x300,   /*   a moon a player got (coop_world.c), reliable */
    COOP_MSG_WORLD,                  /*   host: its kingdom and stage, for "follow the host" */
    COOP_MSG_COIN,                   /*   a purple coin (CoinCollect) a player got (coop_world.c), reliable */
    COOP_MSG_MOONS,                  /*   all moons a game has (a bit each), every 5 s: none is missed (coop_world.c) */
    COOP_MSG_BREAK,                  /*   an object broken in a stage (a brick, a rock, a crate ...): gone for all (coop_world.c) */
    COOP_MSG_COINS,                  /*   a change of the coin count (got, paid, lost): the same for all (coop_world.c), reliable */
    COOP_MSG_CHECKPOINT,             /*   a checkpoint flag a player reached: got for all (coop_world.c), reliable */
    COOP_MSG_HOME,                   /*   the Odyssey: status, level, unlocked kingdoms (coop_world.c), reliable */
    COOP_MSG_WARP,                   /*   host: everyone to this kingdom now (coop_world.c), reliable */
    COOP_MSG_STORY,                  /*   how far the story is in each kingdom (coop_world.c), reliable */
    COOP_MSG_ITEM,                   /*   a shop item a player bought (costume, cap, souvenir, sticker): bought for all, reliable */
    COOP_MSG_PURPLE_USE,             /*   purple coins a player paid in a shop: paid for all (coop_world.c), reliable */
    COOP_MSG_MODE_FIRST   = 0x400,   /* the rounds of hide and seek and tag (coop_mode.c): phase and time, what happened */
};

/* ---- game modes */
enum {
    COOP_MODE_COOP = 0,          /* the story together: one save, everyone in the same world */
    COOP_MODE_HIDE_AND_SEEK,     /* seekers find hiders; found hiders become seekers */
    COOP_MODE_TAG,               /* one is "it" and passes it on by touch */
    COOP_MODE_FREEROAM,          /* everyone on their own save, anywhere, no shared progress */
    COOP_MODE_PROP_HUNT,         /* hide and seek, the hiders as objects of the kingdom; Cappy finds them */
    COOP_MODE_COUNT
};
const char *coop_mode_name(int mode);
int coop_mode_available(int mode);   /* 1 once the mode is implemented */

/* Player roles (modes use them; the co-op playthrough has only PLAYER). */
enum { COOP_WISH_ANY = 0, COOP_WISH_HIDE, COOP_WISH_SEEK };     /* tag: not it, it */
enum { COOP_ROLE_PLAYER = 0, COOP_ROLE_HIDER, COOP_ROLE_SEEKER, COOP_ROLE_IT, COOP_ROLE_SPECTATOR };

/* The host's settings, sent to everyone (COOP_MSG_WELCOME / COOP_MSG_SETTINGS). Fixed layout, little endian. */
#pragma pack(push, 1)
typedef struct {
    uint8_t  mode;               /* COOP_MODE_* */
    uint8_t  follow_host_world;  /* 1: when the host changes kingdom, everyone follows; 0: everyone travels alone, and
                                    moons are only shared between players in the same kingdom */
    uint8_t  max_players;
    uint8_t  pvp;                /* players can bump / capture each other (modes) */
    uint16_t hns_hide_seconds;   /* hide and seek: time to hide */
    uint16_t hns_round_seconds;  /* hide and seek, tag: round length (0 = no limit) */
    uint8_t  hns_seekers;        /* hide and seek: seekers at the start */
    uint8_t  hns_found;          /* a found hider: 0 seeks too, 1 watches the ones still hidden */
    uint8_t  hns_count_up;       /* 0: the time runs down, then the hiders win; 1: it runs up until the last one is found, who wins */
    uint8_t  hns_roles;          /* 1: each player may say which role they want (CoopPlayer.wish) */
    uint8_t  hns_rerolls;        /* prop hunt: how often a hider may take another object in a round, COOP_REROLLS_ANY = no limit */
    uint8_t  hns_gone;           /* a hider who is gone (crash, lost connection): 0 still counts as hidden, 1 counts as found */
    uint8_t  cap_colors;         /* 1: a player with the default cap gets a cap of another colour, one per player (coop_player.c) */
    uint8_t  reserved[17];
} CoopSettings;
#define COOP_REROLLS_ANY 255

typedef struct {
    uint64_t id;                 /* Steam id, or a random id over UDP */
    char     name[COOP_NAME_MAX];
    uint8_t  index;              /* 0 = host */
    uint8_t  role;               /* COOP_ROLE_* */
    uint16_t ping_ms;
    uint32_t wish;               /* COOP_WISH_*: the role they want in the next rounds, when the host allows it */
} CoopPlayer;
#pragma pack(pop)

/* ---- the session (coop.c) */
void coop_init(void);                        /* boot: the console commands work from here on; nothing is opened */
int  coop_active(void);                      /* in a session (hosting or joined) */
int  coop_is_host(void);                     /* 1 when not in a session, or hosting */
const CoopSettings *coop_settings(void);
int  coop_players(CoopPlayer *out, int max); /* a copy of the list */
void coop_command(const char *args);         /* the console's `coop ...` */
/* Later stages: a message of their range to one player (to = 0: everyone; the host relays for clients). */
int  coop_send(uint64_t to, int type, const void *data, uint32_t size, int reliable);
typedef void (*CoopHandler)(uint64_t from, int type, const uint8_t *data, uint32_t size);
/* coop_save.c (stage 2): the session's events it acts on, and its work on the network thread */
enum { COOP_EV_PLAYER_NEW = 1 /* host: someone joined */, COOP_EV_JOINED /* client: in the host's game */, COOP_EV_ENDED };
void coop_save_event(int ev, uint64_t who);
void coop_save_tick(void);
void coop_save_peer_failed(uint64_t who);    /* the connection to who failed: a save on the way to or from it starts again */
void coop_save_install(void);                /* boot: restores a backup left by a crash, hooks the game's save code */
int  coop_save_backup_active(void);          /* a client's own save is backed up and not restored yet */
void coop_save_popup(const char *title, const char *text);   /* host: an achievement pop-up for everyone */
void coop_set_handler(int first_type, CoopHandler h);   /* the handler of the range starting at first_type */
uint64_t coop_save_holder(void);            /* the game's GameDataHolder (0 before the game made it) */
/* coop_player.c (stage 3): the other players' Marios in your stage */
void coop_player_install(void);              /* boot: hooks the player's code */
void coop_player_forget(uint64_t who);       /* someone left (0: the session ended) */

/* where a player is, as last heard (the own one too); 0 = never heard */
typedef struct { char stage[40]; float pos[3]; int captured; uint32_t age;      /* age: ms */
                 char prop[40];                        /* prop hunt: the object they are ("" = none) */
                 int kinds, room, made; } CoopWhere;   /* prop hunt: objects in their stage, for how many others, which stage (a counter) */
int  coop_player_where(uint64_t id, CoopWhere *out);
int  coop_player_playing(uint32_t ms);       /* the own player moved in a stage within the last ms (not paused, not loading) */
void coop_player_idle(void);                 /* network thread: a paused player stays where they are for the others */

/* ---- the rounds of hide and seek and tag (coop_mode.c) */
enum { COOP_ROUND_NONE = 0, COOP_ROUND_HIDE, COOP_ROUND_RUN, COOP_ROUND_RESULT };
void coop_mode_install(void);
void coop_mode_tick(void);                   /* network thread */
int  coop_mode_rounds(int mode);             /* the mode is played in rounds */
int  coop_mode_hides(int mode);              /* some hide, the others seek */
int  coop_mode_disguised(void);              /* this player is an object now (prop hunt) */
int  coop_mode_watches(void);                /* this player was found and watches the others */
void coop_mode_press(uint64_t pressed);      /* nnhid.c: buttons just pressed (bit 0 A, 2 X, 3 Y) */
void coop_mode_hit(uint64_t who);            /* this player's Cappy hit the object who hides as */
int  coop_round_phase(void);
void coop_round_start(void);                 /* host */
void coop_round_stop(void);
int  coop_role_of(uint64_t id);
int  coop_mode_line(char *out, size_t cap);  /* the line at the bottom of the picture */
int  coop_mode_tag(int role);                /* a name tag: 0 none, 1 the name, 2 marked as "it" */
int  coop_mode_unseen(void);                 /* this player does not see the others now */
int  coop_mode_hold(void);                   /* this player stands still now */
int  coop_mode_waits(void);                  /* this player seeks and waits in the Odyssey until the others are hidden */
int  coop_mode_hint(char *out, size_t cap);  /* a second line above coop_mode_line: the button for another object */
int  coop_mode_reroll(void);                 /* nnhid.c: that button was pressed */
int  coop_mode_hiding(void);                 /* this player hides now (the Odyssey is the seekers') */
int  coop_world_inside(void);                /* this player is inside the Odyssey */
/* someone who left or crashed and comes back goes on where they were (coop_mode.c keeps it, network thread) */
int  coop_mode_gone(const CoopPlayer *p, uint64_t key, int lost);   /* host: lost = without a goodbye; 1 = they count as found now */
int  coop_mode_back(uint64_t id, uint64_t key);                     /* host: they join again; 1 = they are known */
void coop_prop_take(const char *name);       /* coop_prop.c: the object to be again ("" = none) */
void coop_world_place(const char *stage, int world, const float *pos);   /* coop_world.c: there again, once in the game (NULL: no more) */
void coop_set_wish(uint32_t wish);           /* the role this player wants */
void coop_set_roles(const CoopPlayer *p, int n);          /* host: the roles of these players, told to everyone (coop.c) */
int  coop_follow(void);                      /* everyone follows the host to another kingdom (always in rounds, never in free roam) */
/* host: 0 = not possible now (free roam has other saves than the other modes: only while alone) */
int  coop_change_settings(const CoopSettings *s);
/* coop_prop.c: objects to hide as, watching */
int  coop_prop_kinds(void);
int  coop_prop_room(void);
int  coop_prop_stage(void);
void coop_prop_again(void);                  /* another object */
int  coop_watching(void);                    /* attached to one of the hidden players now */
int  coop_watch_name(char *out, size_t cap);
void coop_watch_next(void);
/* coop_world.c: everyone to a kingdom (host, any thread) */
#define COOP_WORLDS 64                       /* at most; the game's own list says how many there are (mods add some) */
int  coop_world_count(void);
void coop_warp_all(int world);
void coop_warp_home(void);                   /* everyone to the kingdom the host is in, its stage made anew */
int  coop_warp_waiting(void);                /* this game still has to go */
const char *coop_world_name(int world);      /* "Cap Kingdom" ... */
int  coop_world_open(int world);             /* unlocked in the save played */
int  coop_world_here(void);                  /* where this player is, -1 unknown */

/* ---- the transports (coop_net.c), used by coop.c only */
enum { NET_NONE = 0, NET_STEAM, NET_UDP };
typedef void (*NetRecv)(uint64_t from, const uint8_t *data, uint32_t size);
typedef void (*NetEvent)(int ev, uint64_t who, const char *text);
enum { NET_EV_HOSTING = 1, NET_EV_JOINED, NET_EV_LEFT, NET_EV_PEER_GONE, NET_EV_ERROR, NET_EV_JOIN_REQUEST, NET_EV_INFO };
int      net_open(int kind, NetRecv recv, NetEvent ev);     /* 0 = not possible (the reason is printed) */
void     net_close(void);
int      net_kind(void);
uint64_t net_self(void);
const char *net_self_name(void);
const char *net_peer_name(uint64_t id);      /* Steam persona name, or "" */
int      net_host(const char *how);           /* steam: "friends" | "public" | "private"; udp: port */
int      net_join(const char *where);         /* steam: lobby id (decimal); udp: host:port */
int      net_list(void);                      /* steam: our public lobbies (printed) */
int      net_invite(void);                    /* steam: the overlay's invite dialog */
int      net_send(uint64_t to, const void *data, uint32_t size, int reliable);
void     net_set_lobby_data(const char *key, const char *value);
void     net_shutdown(void);                  /* the process ends: Steam shut down */
void     net_poll(void);                      /* callbacks and received messages; from coop.c's thread */
uint64_t net_lobby(void);
void     net_set_version_key(const char *v);  /* the lobby filter's version value */
int      net_steam_ready(void);               /* Steam started (or could be started now) */

/* ---- the server browser: games one can join (coop_net.c gathers them, smo_online.c shows them) */
enum { GAME_INVITE = 0, GAME_FRIEND, GAME_PUBLIC, GAME_LAN };
typedef struct {
    int kind;                    /* GAME_*: an invitation, a friend's game (also friends-only lobbies), a public lobby, a LAN game */
    uint64_t lobby;              /* Steam lobby */
    char addr[48];               /* LAN: address:port */
    char host[48];               /* the host's name (UTF-8) */
    int mode, players, max, pw;  /* pw: a password is asked */
    int other;                   /* another game version or network protocol: it cannot be joined (shown dimmed) */
    char game[16], app[16];      /* the host's game version (1.0.0 / 1.4.1) and Atlas Recomp version ("" = older) */
    char mods[200];              /* the host's mods, "Name 1.2, Other" ("" = none) */
    uint32_t seen;               /* GetTickCount of the last news of it */
} CoopGame;
void net_browse_start(void);                  /* (again) ask Steam for lobbies, friends' games; listen for LAN games */
int  net_browse(CoopGame *out, int max);      /* what is known now, invitations first */
void net_browse_poll(void);                   /* coop.c's thread */
void net_lan_beacon(const char *host, int mode, int players, int max, int pw, int port);   /* a LAN host: once a second */

/* ---- for the online menu (coop.c) */
enum { COOP_LOBBY_FRIENDS = 0, COOP_LOBBY_PUBLIC, COOP_LOBBY_PRIVATE, COOP_LOBBY_LAN };
int  coop_host_game(int lobby_type, const char *password, int max_players, int mode, int follow);
int  coop_join_game(const CoopGame *g, const char *password);
void coop_leave(void);
int  coop_invite(void);
int  coop_state(void);                        /* 0 idle, 1 opening, 2 hosting, 3 joining, 4 joined */
const char *coop_note(uint32_t *when);        /* the last message of the session for the player (and its GetTickCount) */
const char *coop_note_detail(void);           /* a second line to it ("" = none): what differs when a join was refused */
/* What this game brings to a session: the versions and the mods (SMO_MOD_LIST from the launcher, "name|version;...") */
const char *coop_game_version(void);          /* GAME_VERSION: 1.0.0 / 1.4.1 */
const char *coop_app_version(void);           /* Atlas Recomp's version (launcher\version.txt), "" if not known */
const char *coop_mods_text(void);             /* "Name 1.2, Other" for people ("" = no mods) */

#endif
