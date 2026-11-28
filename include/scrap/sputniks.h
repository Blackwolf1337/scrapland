/*
 * The players' Sputniks (stage M12 of the multiplayer plan, single player's own since stage 3.6 of the second design).
 * Not in the original.
 *
 * Single player's Sputnik stands beside the player's own ship (Parking.PlayerShip) and is the way into its hangar
 * (SputnikInterface: the ships of Hangar.HangarShip1-9 and HangarShipAux, a destroyed one rebuilt for money). On an
 * instance with single player's flows (include/scrap/play.h, Rep_SpFlows: every world but the PvP modes, the coop
 * story too) every player has its own: the module variable Sputnik.spt is kept per player (src/game/Script/ModVars.c),
 * single player's Parking.PlayerJoin makes it with the player's own ship at its join, and the scripts' Sputnik acts in
 * its player's context (the world's entity loop, Sputniks_User). Its hangar screen opens on the player's client by
 * the UI channel (include/scrap/uichan.h); the hangar is the player's Hangar.* save variables (a coop member's: the
 * party's story).
 */
#ifndef SCRAP_SPUTNIKS_H
#define SCRAP_SPUTNIKS_H

#include "scrap/shared.h"

struct cEntity;

/* ---- instance ---- */

/* an outdoor level of the city (Init.Outdoor: ships, parkings; not the indoor levels, whatever weapons they load) */
byte Sputniks_Outdoor(void);
/* the player whose own Sputnik e is (its Sputnik.spt; the scripts' Sputnik acts for it), -1 */
int Sputniks_User(struct cEntity *e);

/* ---- client ---- */

/* the place of the hangar's ships of a client's screen (ShipEdit.editShipPosDummy): the own entity's, when the
 * client's level start set none (also the hangar screen of include/scrap/uichan.h) */
void Sputniks_ClientDummy(void);

#endif
