/* discord_config.h - the ONE place that names the Discord application the Rich Presence runs under.
 *
 * Discord shows "Playing <the application's name>" with what discord_rpc.c reports (the kingdom, solo or co-op, how many
 * players). The application is made by the project's owner in Discord's developer portal (name "Atlas Recomp"; an image
 * with the key "logo" under Rich Presence > Art Assets is shown when there is one) and only its id is needed here.
 * Empty = off. At run time SMO_DISCORD_CLIENTID=<id> overrides it, SMO_DISCORD=0 turns the presence off.
 */
#ifndef DISCORD_CONFIG_H
#define DISCORD_CONFIG_H

#define DISCORD_CLIENT_ID      "1577803196364095559" /* the application id (a number), "" = no Rich Presence */
#define DISCORD_CLIENT_ID_ENV  "SMO_DISCORD_CLIENTID"
#define DISCORD_LARGE_IMAGE    "logo"                /* art asset key of the application */

#endif
