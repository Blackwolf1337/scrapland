/*
 * The state of the net layer: what this game is in the multiplayer. Private to src/net2, src/netrep, src/coord, the net
 * and replication files of src/game/App and src/game/World/Players.c and Viewers.c; the rest of the game asks Net_Side
 * (include/scrap/game.h). Not in the original.
 */
#ifndef SCRAP_APP_NETINT_H
#define SCRAP_APP_NETINT_H

#include "scrap/shared.h"

/* the headless instance of a level (-instance:<level>, include/scrap/instance.h) */
extern byte g_Instance;
/* a watcher or a player's game of an instance (-watch, -play, -join, include/scrap/replicate.h) */
extern byte g_Watch;
/* the instance's player table is in use (g_Instance; src/game/World/Players.c) */
byte Players_Net(void);

#endif
