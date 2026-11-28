/*
 * The players' Sputniks of an instance (whose they are) and a client's place of the hangar's ships, see
 * include/scrap/sputniks.h. Not in the original.
 */
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "scrap/console.h"
#include "scrap/coop.h"
#include "scrap/coord.h"
#include "scrap/crt.h"
#include "scrap/faction.h"
#include "scrap/game.h"
#include "scrap/global.h"
#include "scrap/instance.h"
#include "scrap/net2.h"
#include "scrap/netrep.h"
#include "scrap/places.h"
#include "scrap/play.h"
#include "scrap/players.h"
#include "scrap/replicate.h"
#include "scrap/scrap.h"
#include "scrap/scriptmodes.h"
#include "scrap/scriptnative.h"
#include "scrap/sputniks.h"
#include "scrap/travel.h"
#include "scrap/vehicleentity.h"
#include "scrap/world.h"

#define SPK_OWNER_CACHE 128			/* the owners of the players' Sputniks found last (Spk_SpOwner) */


/* ---- instance ---- */

byte Sputniks_Outdoor(void) {
	return g_pWorld->weapons.count && Mode_ModGetI("Init", "Outdoor", 0);
}

/* e is player i's own Sputnik (its Sputnik.spt) */
static byte Spk_IsOwnSpt(int i, cEntity *e) {
	nativeVal_t s;
	int was = Players_Enter(i);
	Native_SetNone(&s);
	cEntity *spt = Mode_ModGet("Sputnik", "spt", &s) && s.type == NV_ENT ? Native_Ent(&s) : NULL;
	Native_Free(&s);
	Native_ErrClear();
	Players_Leave(was);
	return spt == e;
}

/* the player whose own Sputnik (its Sputnik.spt) e is, -1 */
static int Spk_SpOwner(cEntity *e) {
	cActCtrl *a = Entity_IsType(e, TYEN_WALKCHAR) ? WLife(e)->actCtrl : NULL;
	if (!a || !a->cls || !a->cls->name || strcmp(a->cls->name, "Sputnik")) {
		return -1;
	}
	/* the player found for it the last time first (the frame loop asks for every Sputnik of 64 players each frame) */
	static struct {
		const cEntity *e;
		int pl;
	} last[SPK_OWNER_CACHE];
	int c = (int)(((uintptr_t)e >> 4) % SPK_OWNER_CACHE);
	if (last[c].e == e && Players_InUse(last[c].pl) && Spk_IsOwnSpt(last[c].pl, e)) {
		return last[c].pl;
	}
	for (int i = 0; i < PLAYERS_MAX; i++) {
		if (Players_InUse(i) && Spk_IsOwnSpt(i, e)) {
			last[c].e = e;
			last[c].pl = i;
			return i;
		}
	}
	return -1;
}

int Sputniks_User(cEntity *e) {
	return e && Rep_SpFlows() ? Spk_SpOwner(e) : -1;
}

/* ---- client ---- */

/* the hangar's ships are made (hidden) at ShipEdit.editShipPosDummy, which single player's Parking sets at the level's
 * start to the parking of the player's ship; a client's level start has none: the own entity's place */
void Sputniks_ClientDummy(void) {
	nativeVal_t d, c[3], pos, ang, name, zero;
	cEntity *e = Players_Local();
	Native_SetNone(&d);
	byte have = Mode_ModGet("ShipEdit", "editShipPosDummy", &d) && d.type != NV_NONE;
	Native_Free(&d);
	Native_ErrClear();
	if (have || !g_pWorld) {
		return;
	}
	/* the player is hidden while Sputnik's interface animation plays (no own entity): the camera's place */
	const vec3_t *at = e ? &e->pos : &g_pWorld->camPos[0];
	Native_SetFloat(&c[0], at->x);
	Native_SetFloat(&c[1], at->y);
	Native_SetFloat(&c[2], at->z);
	Mode_Tuple3(&pos, &c[0], &c[1], &c[2]);
	Native_SetFloat(&zero, 0.0);
	Mode_Tuple3(&ang, &zero, &zero, &zero);
	Native_SetStr(&name, "Sputnik");
	Mode_Tuple3(&d, &name, &pos, &ang);
	if (!Mode_SetModVar("ShipEdit", "editShipPosDummy", &d)) {
		Native_ErrPrint();
	}
	Native_Free(&d);
	Native_Free(&name);
	Native_Free(&ang);
	Native_Free(&pos);
}

