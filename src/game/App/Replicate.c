/*
 * The replication of the instance's world to its watchers and players, see include/scrap/replicate.h,
 * include/scrap/play.h and include/scrap/netrep.h. Not in the original.
 *
 * Every snapshot walks the world's entities: the ships and characters that are not deleted get the slot of the last
 * snapshot back (found by pointer and name, with the same look), else a free one. The sample time of an object is
 * the end of its current slot (cObjEntity.slot): its render position reaches pos there (cObjEntity_Update lerps from
 * slotPos to pos over the slot), so a watcher that draws the samples at their times draws what this world draws.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "scrap/alarm.h"
#include "scrap/arena.h"
#include "scrap/app.h"
#include "scrap/console.h"
#include "scrap/coop.h"
#include "scrap/crt.h"
#include "scrap/faction.h"
#include "scrap/global.h"
#include "scrap/initsteps.h"
#include "scrap/inputtape.h"
#include "scrap/instance.h"
#include "scrap/itementity.h"
#include "scrap/model.h"
#include "scrap/node3d.h"
#include "scrap/netaudit.h"
#include "scrap/netrep.h"
#include "scrap/places.h"
#include "scrap/platform.h"
#include "scrap/play.h"
#include "scrap/players.h"
#include "scrap/pyfunction.h"
#include "scrap/replicate.h"
#include "scrap/pres.h"
#include "scrap/repent.h"
#include "scrap/scrap.h"
#include "scrap/scrapcollision.h"
#include "scrap/arrowindicator.h"
#include "scrap/chartype.h"
#include "scrap/travel.h"
#include "scrap/script.h"
#include "scrap/scriptmodes.h"
#include "scrap/scriptnative.h"
#include "scrap/sputniks.h"
#include "scrap/vehicleentity.h"
#include "scrap/viewers.h"
#include "scrap/walkcharentity.h"
#include "scrap/weaps2.h"
#include "scrap/world.h"
#include "game/App/NetInt.h"

#define REP_CONNS 1024				/* NET2_MAX_CONNS */
#define REP_NAME 64
#define REP_REWIND_MAX 0.5					/* s of the client's view a shot counts at most (the status line) */
#define REP_PARK_HEIGHT 1500.0f			/* units above the floor a ship left by its player is parked at most */
#define REP_PARK_ABOVE 150.0f			/* test: units above a parking box the test switch puts a ship to park */
#define REP_NEWBOX_PARKINGS 4			/* test: parkings a new box is tried beside after the ship's own place */
#define REP_PARK_RETRY 60.0			/* test: s a box the switch parked on is left out while the ship stays in use */
#define REP_SPAWNS 32					/* spawn points of a level kept */
#define REP_SPAWN_CROWD 2500.0f			/* units around a spawn point its players are counted in */
#define REP_SPOT_STEP 350.0f			/* units between the places tried around a spawn point */
#define REP_SPOT_TRIES 33				/* the point and four rings of eight */
#define REP_SPAWN_DROP 1500.0f			/* units below a spawn point its floor must be */
#define REP_SPAWN_FALL 2500.0f			/* a new character that falls further in its first seconds stood over a
										   shaft (an elevator's, which the instance does not make): that spawn
										   point is not used again */
#define REP_TOUCHED 3					/* rollback states that carry a collision with another ship: its own and two after
										 * (the push of the contact goes on while the ships come apart) */
#define REP_SPAWN_CHECK (4 * NETREP_TICK_HZ)
#define REP_CALL_DROP 3000.0f			/* units below the place of a faction's called ship */
#define REP_INTEREST 100000.0f			/* units of a client's interest: what single player keeps around the camera
										   (TrafficRemovalDist, MaxDistReposAI) */
#define REP_CHAR_CLEAR 120.0f			/* units a character's place keeps from walls and others */
#define REP_SHIP_CLEAR 450.0f			/* and a called ship's */
#define REP_PARK_DROP 6000.0f			/* units below a parking (its dummy stands high) its floor may be */
#define REP_PARK_STEP 900.0f			/* units between the places tried around a parking for a ship */

typedef struct RepConn {
	NetRepClient *c;
	int player;						/* its player, -1 for a watcher */
	NetRepClientStats last;			/* at the last status line */
} RepConn;

typedef struct RepPlayer {
	byte used;
	int conn;
	cEntity *own;					/* the character or ship it was given (maybe freed: compared, read only
									   while World_FindEntity(ownName) is it) */
	char ownName[REP_NAME];
	int told, toldKind;				/* the replication slot and kind of it the client was told, -1 */
	NetRepInBuf in;
	uint32_t shown[NETREP_INBUF];	/* by tick: the server time (ms) the client showed the others at */
	uint32_t shownNow;				/* of the input of this tick */
	uint16_t buttons;				/* of the input of the last tick */
	uint64_t lost;					/* the tick its entity went missing, 0 */
	uint32_t shots, hits, boards, leaves, spawns, calls, deaths;
	cEntity *called;				/* the faction ship it called last (compared, read while World_FindEntity(calledName)
									   is it) */
	char calledName[REP_NAME];
	int lives;						/* lives left (-lives), 0 with infinite lives */
	byte dead;						/* died, no new character yet (the player message says so) */
	byte wreckGoes;					/* coop: a ship it died in that is not its own goes with its death (Rep_DropOwn) */
	byte dealDead;					/* its ship died in a super deal's session: the deal gives it back (Rep_PreFrame) */
	cEntity *corpse;				/* its dead character (compared, read while World_FindEntity(corpseName) is it) */
	char corpseName[REP_NAME];
	int spawnAt;					/* the spawn point of its character, -1 */
	uint64_t spawnTick;
	float spawnY;
	uint32_t stale;					/* inputs for an entity it no longer has */
	NetRepStatus status;			/* the last status sent */
	uint32_t statusSnap;			/* the snapshot it went with */
	double rewindSum;
	uint32_t rewindN;
	NetRepInBuf last;				/* the counters at the last status line */
	NetRepInput stepIn;				/* the input its entity steps with in this frame (Rep_OwnFrame) */
	byte step;						/* that step is due */
	uint64_t stepTick;				/* the tick of its entity's last step */
	uint8_t moved;					/* the scripts' moves of its entity (its rollback state says so) */
	byte touched;					/* rollback states left that carry a collision with another ship (REP_TOUCHED) */
	char parkBox[REP_NAME];			/* test: the parking box its switch put its ship parkShip on last, at parkAt */
	char parkShip[REP_NAME];
	double parkAt;
} RepPlayer;

typedef struct RepShot {
	cEntity *shooter, *target;		/* compared only: read while World_FindEntity of the name is them */
	char shooterName[REP_NAME], targetName[REP_NAME];
	uint8_t weapon, count;
	vec3_t from, to;
} RepShot;

#define REP_SHOTS 512				/* hits of the weapons kept between two snapshots */

static struct {
	NetRepServer *srv;
	RepConn conn[REP_CONNS];
	RepPlayer pl[PLAYERS_MAX];
	int watchers, players;
	uint64_t tick;					/* of the frame run or running */
	byte haveSpawn;
	vec3_t spawn[REP_SPAWNS];		/* the players' spawn points and their yaws (radians) */
	float spawnYaw[REP_SPAWNS];
	byte spawnBad[REP_SPAWNS];		/* a character fell from there (REP_SPAWN_FALL) */
	int nspawns, spawnNext;
	RepShot shots[REP_SHOTS];
	int nshots;
	uint32_t shotsLost;				/* more than REP_SHOTS between two snapshots */
	NetRepShot wire[REP_SHOTS];		/* the shots of the snapshot with their slots */
	float wirePos[REP_SHOTS][3];	/* where the shooter is */
	uint32_t snapTick;				/* snapshots so far: tick * SNAP_HZ / TICK_HZ */
	uint64_t gatherNs, buildNs, gatherMax, buildMax;
	uint32_t snaps;
	uint8_t msgs[NETREP_MAX_MSGS][NETREP_MSG_MAX];
} rep;

/* the sandbox options of the command line (Rep_ParseParam) */
static struct {
	int respawnTicks;				/* -respawn: s from a death to the new character */
	int lives;						/* -lives: 0 infinite */
	int spawn;						/* -spawn: all at that spawn point, -1 spread */
} sand = { PLAY_RESPAWN_SECS * NETREP_TICK_HZ, 0, -1 };

byte Rep_ParseParam(const char *param, const char *ext) {
	int n = crt_atoi(ext);
	if (!crt_stricmp("respawn", param)) {
		sand.respawnTicks = (n < 1 ? 1 : n > 60 ? 60 : n) * NETREP_TICK_HZ;
		return 1;
	}
	if (!crt_stricmp("lives", param)) {
		sand.lives = n < 0 ? 0 : n;
		return 1;
	}
	if (!crt_stricmp("spawn", param)) {
		sand.spawn = n < 0 ? -1 : n;
		return 1;
	}
	return 0;
}

/* ---- the entities ---- */

int Rep_SlotOf(const cEntity *e) {
	return e && rep.srv ? RepEnt_Slot(e) : -1;
}


/* ---- the players ---- */

static cEntity *Rep_Own(const RepPlayer *pl);

/* the players' spawn points: the "DM_Player_Spawn*" dummies, else "DM_Spawn*", else the origin */
static void Rep_FindSpawns(void) {
	static const char *const names[] = { "DM_Player_Spawn*", "DM_Spawn*" };
	char name[64];
	vec3_t p, ang;

	rep.haveSpawn = 1;
	rep.nspawns = Places_Spawns(rep.spawn, rep.spawnYaw, REP_SPAWNS);
	for (int k = 0; k < rep.nspawns; k++) {
		/* the yaw a dummy has (the spawn faces away from it, as below) */
		rep.spawnYaw[k] += M_PI_F;
		Con_Printf("instance: players spawn at %.0f %.0f %.0f (places)\n", (double)rep.spawn[k].x,
			(double)rep.spawn[k].y, (double)rep.spawn[k].z);
	}
	for (int i = 0; i < 2 && !rep.nspawns; i++) {
		DummySearch_Start(names[i], 1);
		while (rep.nspawns < REP_SPAWNS && DummySearch_NextEuler(name, sizeof(name), &p, &ang)) {
			rep.spawn[rep.nspawns] = p;
			rep.spawnYaw[rep.nspawns] = ang.y + M_PI_F;
			rep.nspawns++;
			Con_Printf("instance: players spawn at %s (%.0f %.0f %.0f)\n", name, (double)p.x, (double)p.y,
				(double)p.z);
		}
	}
	if (!rep.nspawns) {
		rep.spawn[0] = (vec3_t){ 0.0f, 0.0f, 0.0f };
		rep.spawnYaw[0] = 0.0f;
		rep.nspawns = 1;
	}
}

/* no ship or character (but skip) nearer to p than clear */
static byte Rep_Clear(const vec3_t *p, float clear, const cEntity *skip) {
	for (cEntity *e = cWorld_GetFirstEntity(g_pWorld); e; e = cEntity_Next(e)) {
		if (e == skip || e->deadNode.target || (!Entity_IsType(e, TYEN_CAR) && !Entity_IsType(e, TYEN_WALKCHAR))) {
			continue;
		}
		float dx = e->pos.x - p->x, dy = e->pos.y - p->y, dz = e->pos.z - p->z;
		float r = clear + WLife(e)->prim.radius;
		if (dx * dx + dy * dy + dz * dz < r * r) {
			return 0;
		}
	}
	return 1;
}

/* place k around at (0: at itself, then rings of eight step apart): on a floor at most drop below, clear of walls and
 * of others by clear (less than height), at height above the floor: 1 with *out */
static byte Rep_SpotStep(const vec3_t *at, int k, float step, float drop, float clear, float height, const cEntity *skip,
	vec3_t *out) {
	vec3_t p = *at, hit;
	if (k > 0) {
		float r = step * (float)(1 + (k - 1) / 8);
		float a = (float)((k - 1) % 8) * (M_2PI_F / 8.0f) + (float)((k - 1) / 8) * 0.4f;
		p.x += r * sinf(a);
		p.z += r * cosf(a);
	}
	vec3_t top = { p.x, p.y + height, p.z }, down = { p.x, p.y - drop, p.z };
	/* the way from the point at to the place must be free too (no place behind a wall) */
	vec3_t from = { at->x, at->y + height, at->z };
	if ((k > 0 && Engine_TestLine(&from, &top, NULL, NULL)) || !Engine_TestLine(&top, &down, &hit, NULL)) {
		return 0;
	}
	vec3_t c = { hit.x, hit.y + height, hit.z };
	if (Engine_TestSphere(&c, &c, clear, NULL, NULL) || !Rep_Clear(&c, clear, skip)) {
		return 0;
	}
	*out = c;
	return 1;
}

/* place k around at in rings of eight REP_SPOT_STEP apart (Rep_SpotStep) */
static byte Rep_Spot(const vec3_t *at, int k, float drop, float clear, float height, const cEntity *skip, vec3_t *out) {
	return Rep_SpotStep(at, k, REP_SPOT_STEP, drop, clear, height, skip, out);
}

/* the spawn point for a new character: the one with the fewest players near it (in turn among equals), and a
 * free place there; 0 when no spawn point has one */
static byte Rep_PickSpawn(vec3_t *pos, float *yaw, int *at) {
	int count[REP_SPAWNS];

	if (!rep.haveSpawn) {
		Rep_FindSpawns();
	}
	for (int s = 0; s < rep.nspawns; s++) {
		count[s] = 0;
		for (int i = 0; i < PLAYERS_MAX; i++) {
			cEntity *e = rep.pl[i].used ? Rep_Own(&rep.pl[i]) : NULL;
			float dx = e ? e->pos.x - rep.spawn[s].x : 0.0f, dz = e ? e->pos.z - rep.spawn[s].z : 0.0f;
			count[s] += e && dx * dx + dz * dz < REP_SPAWN_CROWD * REP_SPAWN_CROWD;
		}
	}
	for (int least = 0; least <= PLAYERS_MAX; least++) {
		for (int n = 0; n < rep.nspawns; n++) {
			int s = sand.spawn >= 0 ? sand.spawn % rep.nspawns : (rep.spawnNext + n) % rep.nspawns;
			if (count[s] != least && sand.spawn < 0) {
				continue;
			}
			for (int k = 0; k < REP_SPOT_TRIES; k++) {
				if (!rep.spawnBad[s] && Rep_Spot(&rep.spawn[s], k, REP_SPAWN_DROP, REP_CHAR_CLEAR, 200.0f, NULL, pos)) {
					*yaw = rep.spawnYaw[s];
					*at = s;
					rep.spawnNext = s + 1;
					return 1;
				}
			}
		}
	}
	return 0;
}

byte Rep_FreeSpot(const vec3_t *at, int first, vec3_t *out) {
	for (int k = first; k < REP_SPOT_TRIES; k++) {
		if (Rep_Spot(at, k, REP_SPAWN_DROP, REP_CHAR_CLEAR, 200.0f, NULL, out)) {
			return 1;
		}
	}
	return 0;
}

/* no ship nearer to p than clear on the ground's plane (the floor test of a place may hit a ship's roof) */
static byte Rep_ClearOfShips(const vec3_t *p, float clear) {
	for (cEntity *e = cWorld_GetFirstEntity(g_pWorld); e; e = cEntity_Next(e)) {
		if (e->deadNode.target || !Entity_IsType(e, TYEN_CAR)) {
			continue;
		}
		float dx = e->pos.x - p->x, dz = e->pos.z - p->z, r = clear + WLife(e)->prim.radius;
		if (dx * dx + dz * dz < r * r) {
			return 0;
		}
	}
	return 1;
}

byte Rep_FreeShipSpot(const vec3_t *at, vec3_t *out) {
	/* rings REP_PARK_STEP apart, then half as far apart between them (a small landing place) */
	for (int pass = 0; pass < 2; pass++) {
		for (int k = pass; k < REP_SPOT_TRIES; k++) {
			if (Rep_SpotStep(at, k, pass ? REP_PARK_STEP * 0.5f : REP_PARK_STEP, REP_PARK_DROP, REP_SHIP_CLEAR, 600.0f, NULL, out) &&
				Rep_ClearOfShips(out, REP_SHIP_CLEAR)) {
				return 1;
			}
		}
	}
	return 0;
}

static void Rep_SetSlot(cEntity *e, int slot) {
	Entity_VarI(e, "UsrControl", &slot, 1);
}

static void Rep_SetVarS(cEntity *e, const char *var, const char *value) {
	char *v = (char *)value;
	Entity_VarS(e, var, &v, 1);
}

static void Rep_SetOwn(RepPlayer *pl, cEntity *e) {
	pl->own = e;
	Str_Copy(pl->ownName, e ? e->name : "", sizeof(pl->ownName));
	/* the player's follow camera (its viewer, include/scrap/viewers.h) follows its new entity, as single player's
	 * scripts point it at a new character or ship; a character the instance made itself (a rebody of the factions, a
	 * respawn) or a switch of the instance left it on the old one */
	cPlayer *c = Players_Ctx((int)(pl - rep.pl));
	cEntity *cam = c && e && c->camName[0] ? World_FindEntity(c->camName) : NULL;
	if (cam && Entity_IsType(cam, FCAM_CLASSNAME) && cCamEntity_GetTarget(cam) != e) {
		cCamEntity_SetTarget(cam, e);
	}
}

/* the entity the player was given while it is still in the world, else NULL */
static cEntity *Rep_Own(const RepPlayer *pl) {
	cEntity *e = pl->own && pl->ownName[0] ? World_FindEntity(pl->ownName) : NULL;
	return e && e == pl->own && !e->deadNode.target ? e : NULL;
}

/* the dead character the player left, away */
static void Rep_DropCorpse(RepPlayer *pl) {
	cEntity *c = pl->corpse ? World_FindEntity(pl->corpseName) : NULL;
	if (c && c == pl->corpse && !c->deadNode.target) {
		cEntity_Del(c);
	}
	pl->corpse = NULL;
}

/* the player's character at pos (a spawn point when pos is NULL): its class of the faction or the state
 * (include/scrap/faction.h), Dtritus by default */
/* the place of player i's new character: pos, else its faction's jail, else a spawn point of the level */
static void Rep_SpawnPlace(int i, const vec3_t *pos, vec3_t *p, float *yaw) {
	RepPlayer *pl = &rep.pl[i];
	if (pos) {
		*p = *pos;
	} else if (Faction_SpawnPlace(i, p, yaw)) {
		/* a member that died in its office level: its jail dummy */
	} else if (!Rep_PickSpawn(p, yaw, &pl->spawnAt)) {
		*p = rep.spawn[0];
		*yaw = rep.spawnYaw[0];
	}
}

/* e as player i's character: its faction's class, the instance's death, the heading yaw */
static void Rep_CharAt(int i, cEntity *e, float yaw) {
	/* a level that loads no character scripts of its own (GDB) has not even the default class */
	const char *cls = Faction_CharClass(i);
	Faction_EnsureClass(cls);
	if (!WLife(e)->actCtrl || !WLife(e)->actCtrl->cls || strcmp(WLife(e)->actCtrl->cls->name, cls)) {
		/* as a set of the scripts: the entity's journal carries the class (a joining client's own character had the
		 * class of the startup step, Char of the save game) */
		Rep_SetVarS(e, "ActCtrl", cls);
	}
	Rep_SetVarS(e, "TgType", "Green");
	/* its death is the instance's (Rep_Death), not an NPC's of the scripts (CharAct: respawn from CharsNPC) nor single
	 * player's (the list Players of the startup player: Chars.MainCharDeath) */
	Rep_SetVarS(e, "OnDeath", "");
	Rep_SetVarS(e, "EntityList", "");
	vec3_t ang = { 0.0f, yaw, 0.0f };
	Obj_SetAng(e, &ang);
}

/* player i's entity e is its own now: its slot, the replication of its steps, the state of a new character */
static cEntity *Rep_OwnNew(int i, cEntity *e, const vec3_t *p);

static cEntity *Rep_SpawnChar(int i, const vec3_t *pos, float yaw) {
	char name[REP_NAME];
	vec3_t p;

	RepPlayer *pl = &rep.pl[i];
	pl->spawnAt = -1;
	Str_PrintfQuiet(name, sizeof(name), REP_PLAYER_PREFIX "%d_%u", i, ++pl->spawns);
	cEntity *e;
	if (Arena_On()) {
		/* the PvP modes: its garage ship at a free spawn point of the ships */
		if ((e = Arena_MakeShip(i, name)) == NULL) {
			return NULL;
		}
		p = e->pos;
	} else {
		Rep_SpawnPlace(i, pos, &p, &yaw);
		if ((e = cWorld_CreateEntity(g_pWorld, name, p.x, p.y, p.z, TYEN_WALKCHAR)) == NULL) {
			return NULL;
		}
		Rep_CharAt(i, e, yaw);
	}
	return Rep_OwnNew(i, e, &p);
}

/* the name Rep_EnterChar gives the startup player's character */
static char rep_enterName[REP_NAME];

const char *Rep_EnterName(void) {
	return rep_enterName;
}

/* player i's character of the level's start: single player's startup player, made by the player steps of the level
 * (include/scrap/initsteps.h) in its context, at the place of the instance's spawn rules; the instance's own where
 * the level made none (the PvP modes, a level without the steps) */
static cEntity *Rep_EnterChar(int i, const vec3_t *pos, float yaw) {
	RepPlayer *pl = &rep.pl[i];
	if (Arena_On()) {
		return Rep_SpawnChar(i, pos, yaw);
	}
	pl->spawnAt = -1;
	Str_PrintfQuiet(rep_enterName, sizeof(rep_enterName), REP_PLAYER_PREFIX "%d_%u", i, ++pl->spawns);
	Coop_EnterChar(i);
	cEntity *e = InitSteps_Enter(i) ? World_FindEntity(rep_enterName) : NULL;
	if (!e || !Entity_IsType(e, TYEN_WALKCHAR)) {
		return Rep_SpawnChar(i, pos, yaw);
	}
	vec3_t p;
	Rep_SpawnPlace(i, pos, &p, &yaw);
	/* another member that came in at the same entrance stands there: a free place around it (the two stood on each
	 * other and fell together, the fall scene played twice) */
	if (pos && !Rep_Clear(&p, REP_CHAR_CLEAR, e) && !Rep_FreeSpot(pos, 1, &p)) {
		p = *pos;
	}
	Entity_SetPos(e, &p);
	Rep_CharAt(i, e, yaw);
	Con_Printf("instance: player %d's startup player %s\n", i, e->name);
	return Rep_OwnNew(i, e, &p);
}

static cEntity *Rep_OwnNew(int i, cEntity *e, const vec3_t *p) {
	RepPlayer *pl = &rep.pl[i];
	Rep_SetSlot(e, PLAYERS_NET_SLOT + i);
	Obj(e)->netStep = 1;
	Rep_DropCorpse(pl);
	Rep_SetOwn(pl, e);
	/* a use held from before (the menu's click that started the world, the fire of a death) is no press for the new
	 * character: only a press after a release */
	pl->buttons = NETREP_IN_ACT3;
	pl->lost = 0;
	pl->dead = 0;
	pl->spawnTick = rep.tick;
	pl->spawnY = p->y;
	Faction_Spawned(i, e);
	Coop_Spawned(e);
	return e;
}

/* the faction ship player i called last while it is in the world, NULL */
static cEntity *Rep_Called(const RepPlayer *pl) {
	cEntity *e = pl->called ? World_FindEntity(pl->calledName) : NULL;
	return e && e == pl->called && !e->deadNode.target ? e : NULL;
}

/* the faction's ship ability of a free roam member on foot (character ch, include/scrap/faction.h): its rank's ship
 * (Faction_CallShip) on a free place in front of it, else around that; the one it called before goes while no one sits
 * in it. The member boards it by single player's use of its arrow */
static cEntity *Rep_FactionShip(int i, cEntity *ch) {
	RepPlayer *pl = &rep.pl[i];
	vec3_t p;
	float yaw = WChar(ch)->view.y;
	/* in front of the character (yaw 0 looks to -z) */
	vec3_t at = { ch->pos.x - sinf(yaw) * 900.0f, ch->pos.y, ch->pos.z - cosf(yaw) * 900.0f };
	int k = 0;
	while (k < REP_SPOT_TRIES && !Rep_Spot(&at, k, REP_CALL_DROP, REP_SHIP_CLEAR, 600.0f, ch, &p)) {
		k++;
	}
	if (k == REP_SPOT_TRIES) {
		return NULL;
	}
	cEntity *ship = Faction_CallShip(i, &p, yaw);
	if (!ship) {
		return NULL;
	}
	cEntity *old = Rep_Called(pl);
	if (old && cVehicleEntity_GetOwnerSlot(old) == -1) {
		cEntity_Del(old);
	}
	pl->called = ship;
	Str_Copy(pl->calledName, ship->name, REP_NAME);
	pl->calls++;
	Players_SetShip(i, ship);
	Con_Printf("instance: player %d called %s\n", i, ship->name);
	return ship;
}

/* test (the switch): a parked ship player i may board by single player's use of its arrow (Sputnik.UseShip): no one
 * in it, alive, not another player's own ship */
static byte Rep_Boardable(int i, cEntity *v) {
	if (!Entity_IsType(v, TYEN_CAR) || !v->active || v->deadNode.target || Obj(v)->replica || cVehicleEntity_GetOwnerSlot(v) != -1 ||
		WLife(v)->life <= 0 || !WLife(v)->arrow.canUse || strcmp(cPy_Function_Name(&WLife(v)->arrow.onUse), "UseShip")) {
		return 0;
	}
	int was = Players_Enter(i);
	byte other = Players_OthersOwn(v->name);
	Players_Leave(was);
	return !other;
}

/* test: the ship the test switch boards for player i on foot (character e): its own ship (Parking.PlayerShip, the
 * hangar's) while healthy, as single player flies its own, else the nearest healthy parked one, else the nearest one
 * at all, not one with the mission arrow (FindDtritusMatrix's lonely mercenary ship: the member that plays the
 * mission's targets boards it by its own target step, CoopTest.c); NULL */
static cEntity *Rep_TestBoardShip(int i, cEntity *e) {
	cEntity *best[2] = { NULL, NULL };
	float bestD[2] = { 0.0f, 0.0f };
	cEntity *own = Players_Ship(i);
	for (cEntity *v = cWorld_GetFirstEntity(g_pWorld); v; v = cEntity_Next(v)) {
		if (!Rep_Boardable(i, v) || WLife(v)->arrow.canMission) {
			continue;
		}
		int most = 0;
		byte low = Entity_VarI(v, "MaxLife", &most, 0) && WLife(v)->life * 2.0f < (float)most;
		float dx = v->pos.x - e->pos.x, dy = v->pos.y - e->pos.y, dz = v->pos.z - e->pos.z;
		float d = dx * dx + dy * dy + dz * dz;
		if (!best[low] || d < bestD[low]) {
			best[low] = v;
			bestD[low] = d;
		}
	}
	if (own && Rep_Boardable(i, own)) {
		int most = 0;
		if (!(Entity_VarI(own, "MaxLife", &most, 0) && WLife(own)->life * 2.0f < (float)most)) {
			return own;
		}
	}
	return best[0] ? best[0] : best[1];
}

/* a box of a parking place of the level: its own (ParkParking_*, of the DM_Parking dummies) or the one the engine's
 * parking callback put on the place a parked ship left (Parking.OnParkingOccupied: "Parking" and a number), not
 * Sputnik's where he took a ship away ("Parkingson": the own ship may have stood beside a full parking) */
static byte Rep_ParkingBoxName(const char *name) {
	return !strncmp(name, "ParkParking", 11) || (!strncmp(name, "Parking", 7) && (!name[7] || (name[7] >= '0' && name[7] <= '9')));
}

/* test: the parking box nearest to ship v that no ship stands on and that is not waiting for its respawn (the box of
 * the place a ship left lately), NULL; only a box of a parking place (Rep_ParkingBoxName; a box the boarding left where
 * the ship stood may lie out of the parking zones, Parking.isValidToPark) and of single player's parking
 * (Parking.OnPark: the junkyard's box takes the player to the junkyard). Before stage 12e only the level's own boxes
 * counted: once a parking place had been used the engine's box there did not, and with eight players DownTown ran out
 * of boxes. skip: a box left out */
static cEntity *Rep_TestBox(cEntity *v, const char *skip) {
	cEntity *best = NULL;
	float bestD = 0.0f;
	for (cEntity *b = cWorld_GetFirstEntity(g_pWorld); b; b = cEntity_Next(b)) {
		char *list = NULL;
		if (!Entity_IsType(b, "item") || b->deadNode.target || !b->active || (skip && !strcmp(b->name, skip)) ||
			!Entity_VarS(b, "EntityList", &list, 0) ||
			!list || strcmp(list, "ParkingBox") || !Rep_ParkingBoxName(b->name) || ((cItemEntity *)b)->respawn > 0.0f ||
			strcmp(cPy_Function_Name(&((cItemEntity *)b)->onTake), "OnPark")) {
			continue;
		}
		byte taken = 0;
		for (cEntity *o = cWorld_GetFirstEntity(g_pWorld); o && !taken; o = cEntity_Next(o)) {
			float ox = o->pos.x - b->pos.x, oz = o->pos.z - b->pos.z;
			taken = o != v && Entity_IsType(o, TYEN_CAR) && !o->deadNode.target && ox * ox + oz * oz < 600.0f * 600.0f;
		}
		float dx = b->pos.x - v->pos.x, dy = b->pos.y - v->pos.y, dz = b->pos.z - v->pos.z;
		float d = dx * dx + dy * dy + dz * dz;
		if (!taken && (!best || d < bestD)) {
			best = b;
			bestD = d;
		}
	}
	return best;
}

/* the ship stands near enough above the floor for a parking box under it (Parking.SetShipAsParked) */
static byte Rep_NearFloor(cEntity *v) {
	vec3_t down = { v->pos.x, v->pos.y - REP_PARK_HEIGHT, v->pos.z }, hit;
	return Engine_TestLine(&v->pos, &down, &hit, NULL) != 0;
}

/* the player's entity gone: a character away, a ship parked when it is near the floor, else left empty (a dead one
 * left to the game: its wreck); the scripts run for that player */
static void Rep_DropOwn(int i) {
	RepPlayer *pl = &rep.pl[i];
	cEntity *e = Rep_Own(pl);

	Rep_SetOwn(pl, NULL);
	if (!e) {
		return;
	}
	int was = Players_Enter(i);
	Obj(e)->netStep = 0;
	if (NetPl_Kind(e) == NETREP_SHIP) {
		Rep_SetSlot(e, -1);
		if ((WLife(e)->life > 0 && Arena_On()) || (WLife(e)->life <= 0 && pl->wreckGoes)) {
			cEntity_Del(e);
		} else if (WLife(e)->life > 0 && Rep_NearFloor(e)) {
			PORT_CALL(Parking, SetShipAsParked, NULL, "s", e->name);
			Native_ErrPrint();
		}
	} else {
		Rep_SetSlot(e, -1);
		if (WLife(e)->life > 0) {
			cEntity_Del(e);
		} else {
			/* a dead character lies there until the player's next one */
			pl->corpse = e;
			Str_Copy(pl->corpseName, e->name, sizeof(pl->corpseName));
		}
	}
	Players_Leave(was);
}

/* the game's cost of a death (MissionsFuncs.SinglePlayerDeath of single player): the alarm off, a life less (-lives;
 * at none left the player starts again: single player's jail is another level); the loss of its own ship is single
 * player's Vehicles.OnDeath */
static void Rep_Death(int i, cEntity *e) {
	RepPlayer *pl = &rep.pl[i];

	pl->deaths++;
	pl->dead = 1;
	int was = Players_Enter(i);
	Alarm_Set(Players_CurAlarm(), 0.0f);
	Faction_Died(i);
	Arena_Died(i, e);
	/* a free world: SinglePlayerDeath's life less of the player's GDB (Player.NumLives, a PLAYER save
	 * variable) unless its lives are infinite; none left: single player's jail of the Police level (a coordinator's
	 * world), else the next character here */
	if (Rep_FreeWorld() && SaveVar_Get("Player.InfiniteLives") && !strcmp(SaveVar_Get("Player.InfiniteLives"), "0")) {
		char v[16];
		const char *n = SaveVar_Get("Player.NumLives");
		int lives = (n ? crt_atoi(n) : 0) - 1;
		Str_PrintfQuiet(v, sizeof(v), "%d", lives);
		SaveVar_Set("Player.NumLives", v);
		Con_Printf("instance: player %d has %d lives left\n", i, lives);
		if (lives < 0 && Travel_SendAt(i, "Police", "DM_Player_Spawn_Jail")) {
			Con_Printf("instance: player %d goes to the jail\n", i);
		}
	}
	if (sand.lives && --pl->lives <= 0) {
		pl->lives = sand.lives;
		*Players_CurMoney() = Instance_StartMoney();
		Con_Printf("instance: player %d has no lives left: starts again\n", i);
	}
	/* the last attacker (cVehicleAttack.hitBy) for the logs of the tests */
	const cEntity *by = Entity_IsType(e, TYEN_WITH_LIFE) ? WLife(e)->attack.hitBy.target : NULL;
	Con_Printf("instance: player %d died in %s (%d lives left), hit last by %s, as %s\n", i, e->name,
		sand.lives ? pl->lives : -1, by && by->name ? by->name : "-", Arena_On() ? "-" : Faction_CharClass(i));
	/* coop: a ship it died in that is not its own (a parked one it took, StealMayorShip's mayor's ship) goes, as single
	 * player's death loads the level again; the mission makes its ship again where it looks for it gone */
	pl->wreckGoes = Coop_On() && NetPl_Kind(e) == NETREP_SHIP && e != Players_Ship(i);
	/* coop: its own ship it died in is its own no more (Parking.PlayerShip would name the wreck, which the game deletes:
	 * the boarding and the next own ship read it); its next one comes with its new character (single player's death
	 * loads the level again) */
	if (Coop_On() && e == Players_Ship(i)) {
		nativeVal_t none;
		Native_SetNone(&none);
		if (!Mode_SetModVar("Parking", "PlayerShip", &none)) {
			Native_ErrPrint();
		}
	}
	Coop_Died(i, e);
	Players_Leave(was);
}

void Rep_OwnDied(int i) {
	RepPlayer *pl = i >= 0 && i < PLAYERS_MAX ? &rep.pl[i] : NULL;
	cEntity *e = pl && pl->used ? Players_Get(i) : NULL;
	if (e && e == pl->own && !pl->dead && !pl->lost) {
		Rep_Death(i, e);
		Rep_DropOwn(i);
	}
}

byte Rep_PlayerDead(int i) {
	return i >= 0 && i < PLAYERS_MAX && rep.pl[i].dead;
}

byte Rep_SpFlows(void) {
	return g_Instance && !Arena_On();
}

byte Rep_FreeWorld(void) {
	return g_Instance && !Coop_On() && !Arena_On();
}

/* player i's own ship and Sputnik as single player's at the level's start: at the parking nearest to its character
 * (Parking.PlayerJoin), its own ship from then on */
static void Rep_SpShip(int i) {
	nativeVal_t v;
	int was = Players_Enter(i);
	Native_SetNone(&v);
	if (!Parking_PlayerJoin()) {
		Native_ErrPrint();
	} else if (Mode_ModGet("Parking", "PlayerShip", &v) && v.type == NV_ENT && Native_Ent(&v)) {
		Players_SetShip(i, Native_Ent(&v));
		Con_Printf("instance: player %d's own ship %s\n", i, Native_Ent(&v)->name);
	}
	Native_Free(&v);
	Native_ErrClear();
	Players_Leave(was);
}

static void Rep_SpChallenge(int i);

static int Rep_Join(int conn) {
	for (int i = 0; i < PLAYERS_MAX; i++) {
		RepPlayer *pl = &rep.pl[i];
		if (pl->used) {
			continue;
		}
		uint32_t spawns = pl->spawns;	/* the names stay unique while a deleted entity waits */
		memset(pl, 0, sizeof(*pl));
		pl->conn = conn;
		pl->told = -1;
		pl->spawns = spawns;
		pl->lives = sand.lives;
		NetRepInBuf_Init(&pl->in);
		/* the ticket of a coordinator's world: the player's state and its entrance (include/scrap/travel.h) */
		TravelSpawn sp;
		if (!Travel_Admit(conn, i, &sp)) {
			return -1;
		}
		/* the solo instance's player (conn -1) starts where and with the money single player's did on its input tape */
		if (conn < 0) {
			float pos[3];
			sp.have = InputTape_SoloStart(pos, &sp.yaw, &sp.money);
			sp.pos = (vec3_t){ pos[0], pos[1], pos[2] };
		}
		Players_Join(i, sp.money);
		if (Arena_On()) {
			/* the PvP modes: no ship before its join and its first spawn (Arena_SpawnDue) */
			pl->lost = rep.tick ? rep.tick : 1;
			Arena_Joined(i);
		} else if (!Rep_EnterChar(i, sp.have ? &sp.pos : NULL, sp.yaw)) {
			Players_Part(i);
			Travel_Left(i);
			return -1;
		}
		pl->used = 1;
		rep.players++;
		Con_Printf("instance: player %d on connection %d (%s)\n", i, conn, pl->ownName);
		Travel_Joined(i);
		Coop_Joined(i);
		Pres_Joined(i);
		/* single player's own ship and Sputnik at the parking (a coop member's of the party's hangar) */
		if (Rep_SpFlows()) {
			if (Sputniks_Outdoor() && NetPl_Kind(Rep_Own(pl)) == NETREP_CHAR) {
				Rep_SpShip(i);
			}
			if (conn >= 0 && Rep_FreeWorld()) {
				Rep_SpChallenge(i);
			}
		}
		return i;
	}
	return -1;
}

void Rep_SoloJoin(void) {
	if (Rep_Join(-1) < 0) {
		Con_Printf("instance: no solo player\n");
	}
}

/* single player's flows: the challenge or the revenge player i took starts in the outdoor level it arrives in, as
 * single player's level start (MissionsFuncs.Init) starts it, in its context */
static void Rep_SpChallenge(int i) {
	nativeVal_t out;
	int was = Players_Enter(i);
	Native_SetNone(&out);
	if (Mode_ModGet("Init", "Outdoor", &out) && out.type == NV_INT && out.i == 1 &&
		(!Mode_Import("Challenge") || !PORT_CALL(Challenge, Init, NULL, ""))) {
		Native_ErrPrint();
	}
	Native_ErrClear();
	Native_Free(&out);
	Players_Leave(was);
}

/* single player's flows: player i leaves, its own ship (when no one sits in it) and its Sputnik go with it */
static void Rep_SpLeave(int i) {
	nativeVal_t v;
	/* its race's or combat's ships and things (single player's go with the level) */
	Players_OwnedDel(i);
	cEntity *ship = Players_Ship(i);
	if (ship && Entity_IsType(ship, TYEN_CAR) && cVehicleEntity_GetOwnerSlot(ship) == -1 && !ship->deadNode.target) {
		cEntity_Del(ship);
	}
	int was = Players_Enter(i);
	Native_SetNone(&v);
	if (Mode_ModGet("Sputnik", "spt", &v) && v.type == NV_ENT && Native_Ent(&v) && !Native_Ent(&v)->deadNode.target) {
		cEntity_Del(Native_Ent(&v));
	}
	Native_Free(&v);
	/* the plate of its ship (its own Parking.DtritusPlate, Parking.PlayerJoin) */
	Native_SetNone(&v);
	if (Mode_ModGet("Parking", "DtritusPlate", &v) && v.type == NV_ENT && Native_Ent(&v) && !Native_Ent(&v)->deadNode.target) {
		cEntity_Del(Native_Ent(&v));
	}
	Native_Free(&v);
	Native_ErrClear();
	Players_Leave(was);
	Players_SetShip(i, NULL);
}

static void Rep_Leave(int i) {
	RepPlayer *pl = &rep.pl[i];
	Con_Printf("instance: player %d left (%u inputs, %u late, %u missed, %u shots, %u hits)\n", i, pl->in.got,
		pl->in.late, pl->in.missed, pl->shots, pl->hits);
	Travel_Left(i);
	Faction_Left(i);
	Arena_Left(i);
	Viewers_SetFree(i, NULL, NULL);
	Rep_DropOwn(i);
	Rep_DropCorpse(pl);
	if (Rep_SpFlows()) {
		Rep_SpLeave(i);
	}
	/* the faction ship it called goes with it while no one sits in it */
	cEntity *called = Rep_Called(pl);
	if (called && cVehicleEntity_GetOwnerSlot(called) == -1) {
		cEntity_Del(called);
	}
	pl->called = NULL;
	Players_Part(i);
	pl->used = 0;
	rep.players--;
}

byte Rep_TestBoxFree(cEntity *ship) {
	return ship && Rep_TestBox(ship, NULL) != NULL;
}

/* test: the automatic player finds no free parking box in the level (DistractHumphrey with eight: the members' own
 * ships and the ships they took stand on every box of DownTown and the switch never got out of the ship): a box of single player's parking made at a
 * free place for a ship near the ship e (Parking.CreateBox, as Sputnik makes one where he takes a ship away); NULL
 * without a place */
/* the level has parking boxes (Rep_ParkingBoxName) */
static byte Rep_HasParkings(void) {
	for (cEntity *b = cWorld_GetFirstEntity(g_pWorld); b; b = cEntity_Next(b)) {
		if (Entity_IsType(b, "item") && !b->deadNode.target && Rep_ParkingBoxName(b->name) && strcmp(b->name, "ParkParking_Test")) {
			return 1;
		}
	}
	return 0;
}

static cEntity *Rep_TestNewBox(int i, cEntity *e, const vec3_t *goal) {
	vec3_t at;
	nativeVal_t v = { 0 };
	/* only where the level has parkings (an arena or GDB has none: its ship stays the player's, as before); the place
	 * near the goal, else near the ship, else beside the nearest parkings (open ground the level made for ships: the
	 * ship over a phone cab of DistractHumphrey between the buildings had no free place around it) */
	const cEntity *tried[REP_NEWBOX_PARKINGS];
	int ntried = 0;
	byte found = 0;
	if (!Rep_HasParkings()) {
		return NULL;
	}
	/* first beside the goal (a phone cab on a platform has room around it; the street far below has none for a box
	 * that is to take the walker up to it) */
	found = goal && Rep_FreeShipSpot(goal, &at);
	for (int k = 0; k <= REP_NEWBOX_PARKINGS && !found; k++) {
		const cEntity *near = NULL;
		float nearD = 0.0f;
		for (cEntity *b = k ? cWorld_GetFirstEntity(g_pWorld) : NULL; b; b = cEntity_Next(b)) {
			if (!Entity_IsType(b, "item") || b->deadNode.target || !Rep_ParkingBoxName(b->name) ||
				!strcmp(b->name, "ParkParking_Test")) {
				continue;
			}
			byte seen = 0;
			for (int t = 0; t < ntried; t++) {
				seen |= tried[t] == b;
			}
			float dx = b->pos.x - e->pos.x, dz = b->pos.z - e->pos.z, d = dx * dx + dz * dz;
			if (!seen && (!near || d < nearD)) {
				near = b;
				nearD = d;
			}
		}
		if (k && !near) {
			break;
		}
		if (k) {
			tried[ntried++] = near;
		}
		found = Rep_FreeShipSpot(k ? &near->pos : &e->pos, &at);
	}
	if (!found) {
		return NULL;
	}
	cEntity *box = Mode_Import("Parking") && PORT_CALL(Parking, CreateBox, &v, "sddd", "ParkParking_Test", (double)at.x,
		(double)at.y, (double)at.z) ? Native_Ent(&v) : NULL;
	Native_Free(&v);
	Native_ErrPrint();
	if (box) {
		Con_Printf("instance: switch: no free parking box for player %d: a new one at %.0f %.0f %.0f (%s)\n", i,
			(double)box->pos.x, (double)box->pos.y, (double)box->pos.z, box->name);
	}
	return box;
}

/* test: player i's entity e is in a flow of single player (hidden: Sputnik sucks the own ship in before a boarding;
 * a move of the scripts carries it) or a scene of the coop story plays (its camera is the world's, a boarding's camera
 * path would end on it): the test switch waits */
static byte Rep_TestBusy(int i, cEntity *e) {
	if (!e->active || cObjMove_Runs(&Obj(e)->move) || Coop_SceneHolds()) {
		Con_Printf("instance: switch: player %d is in a flow\n", i);
		return 1;
	}
	return 0;
}

void Rep_TestBoard(int i, cEntity *ship) {
	cEntity *e = i >= 0 && i < PLAYERS_MAX && rep.pl[i].used ? Rep_Own(&rep.pl[i]) : NULL;
	if (!e || Rep_TestBusy(i, e)) {
		return;
	}
	/* a parked ship's arrow is used on foot (the test line board after StealMayorShip's death came when the member
	 * had boarded its own ship: Sputnik's take of that ship began and it never parked again) */
	if (NetPl_Kind(e) != NETREP_CHAR) {
		Con_Printf("instance: switch: player %d is in %s: it boards %s on foot only\n", i, e->name, ship->name);
		return;
	}
	float yaw = Obj(ship)->ang.y + (float)M_PI_2, r = WLife(ship)->prim.radius + 250.0f;
	Travel_TestGoto(i, ship->name, -sinf(yaw) * r, -cosf(yaw) * r);
	Travel_TestUse(i, ship->name, "UseShip");
}

void Rep_TestSwitch(int i, byte newBox, const vec3_t *goal) {
	cEntity *e = i >= 0 && i < PLAYERS_MAX && rep.pl[i].used ? Rep_Own(&rep.pl[i]) : NULL;
	if (!e || !NetPl_Kind(e)) {
		Con_Printf("instance: no player %d\n", i);
		return;
	}
	if (Rep_TestBusy(i, e)) {
		return;
	}
	if (NetPl_Kind(e) == NETREP_CHAR) {
		/* next to the ship, facing it, and the use of its arrow (Sputnik.UseShip in the player's context) */
		cEntity *ship = Rep_TestBoardShip(i, e);
		if (!ship) {
			Con_Printf("instance: switch: no parked ship for player %d\n", i);
			return;
		}
		Rep_TestBoard(i, ship);
		return;
	}
	/* over the nearest free parking box, at rest: single player's parking (the box's OnTake, Parking.OnPark); not the
	 * box of its last switch when it is still in the ship REP_PARK_RETRY s after it (StealMayorShip with eight: a box
	 * by three parked ships of the level never took the ship, the switch put it there again and again) */
	RepPlayer *pl = &rep.pl[i];
	double now = Instance_Time();
	const char *skip = pl->parkBox[0] && now - pl->parkAt < REP_PARK_RETRY && !strcmp(pl->parkShip, e->name) ? pl->parkBox : NULL;
	cEntity *box = Rep_TestBox(e, skip);
	if (!box && !(newBox && (box = Rep_TestNewBox(i, e, goal)))) {
		Con_Printf("instance: switch: no free parking box for player %d\n", i);
		return;
	}
	if (skip) {
		Con_Printf("instance: switch: player %d is still in %s after its park at %s: another box\n", i, e->name, skip);
	}
	Str_Copy(pl->parkBox, box->name, sizeof(pl->parkBox));
	Str_Copy(pl->parkShip, e->name, sizeof(pl->parkShip));
	pl->parkAt = now;
	e->pos = (vec3_t){ box->pos.x, box->pos.y + REP_PARK_ABOVE, box->pos.z };
	Obj(e)->ang.x = Obj(e)->ang.z = 0.0f;
	Obj(e)->vel = (vec3_t){ 0.0f, 0.0f, 0.0f };
	Obj(e)->rotVel = (vec3_t){ 0.0f, 0.0f, 0.0f };
	Veh(e)->speed = Veh(e)->thrust = 0.0f;
	Rep_Placed(i);
	Con_Printf("instance: player %d parks %s at %s\n", i, e->name, box->name);
}

byte Rep_CallFactionShip(int i) {
	cEntity *e = i >= 0 && i < PLAYERS_MAX && rep.pl[i].used ? Rep_Own(&rep.pl[i]) : NULL;
	if (!e || NetPl_Kind(e) != NETREP_CHAR) {
		return 0;
	}
	int was = Players_Enter(i);
	cEntity *ship = Rep_FactionShip(i, e);
	Players_Leave(was);
	return ship != NULL;
}

int Rep_PlayerConn(int i) {
	return i >= 0 && i < PLAYERS_MAX && rep.pl[i].used ? rep.pl[i].conn : -1;
}

byte Rep_PlayerHolds(int i, int slot) {
	int c = Rep_PlayerConn(i);
	return c >= 0 && c < REP_CONNS && rep.conn[c].c && slot >= 0 && NetRepSrv_Base(rep.conn[c].c, slot) != NULL;
}

int Rep_ConnPlayer(int conn) {
	return conn >= 0 && conn < REP_CONNS && rep.conn[conn].c ? rep.conn[conn].player : -1;
}

void Rep_Respawn(int i) {
	RepPlayer *pl = &rep.pl[i];
	if (i < 0 || i >= PLAYERS_MAX || !pl->used) {
		return;
	}
	Rep_DropOwn(i);
	Rep_SpawnChar(i, NULL, 0.0f);
	NetRepInBuf_Restart(&pl->in);
	pl->told = -2;
}

void Rep_Placed(int i) {
	if (i >= 0 && i < PLAYERS_MAX) {
		rep.pl[i].spawnAt = -1;
		/* its client takes the next rollback state as a jump, not a correction */
		rep.pl[i].moved++;
	}
}

void Rep_Remove(int i) {
	RepPlayer *pl = i >= 0 && i < PLAYERS_MAX && rep.pl[i].used ? &rep.pl[i] : NULL;
	if (!pl) {
		return;
	}
	Rep_DropOwn(i);
	pl->lost = rep.tick ? rep.tick : 1;
	pl->dead = 0;
	NetRepInBuf_Restart(&pl->in);
	pl->told = -2;
}

void Rep_Rebody(int i, const vec3_t *pos, float yaw) {
	RepPlayer *pl = i >= 0 && i < PLAYERS_MAX && rep.pl[i].used ? &rep.pl[i] : NULL;
	cEntity *e = pl ? Rep_Own(pl) : NULL;
	/* a dead player only at a place (a revive) */
	if (!pl || (!e && (!pos || !pl->dead)) || (e && !pos && NetPl_Kind(e) != NETREP_CHAR)) {
		return;
	}
	vec3_t p = pos ? *pos : e->pos;
	if (!pos) {
		yaw = WChar(e)->view.y;
	}
	Rep_DropOwn(i);
	Rep_SpawnChar(i, &p, yaw);
	NetRepInBuf_Restart(&pl->in);
	pl->told = -2;
}

/* the presses of the arrow's next and previous option in a character's input (the answers of a talk): its listener's
 * arrow moves as single player's input moves it (WalkCharControl.c), as many presses as the counter went up since the
 * input before (an input lost on the way leaves no press out) */
static void Rep_InputOptions(cEntity *e, const NetRepInput *in, uint16_t before) {
	int next = ((in->buttons >> NETREP_IN_OPTNEXT_SHIFT) - (before >> NETREP_IN_OPTNEXT_SHIFT)) & 3;
	int prev = ((in->buttons >> NETREP_IN_OPTPREV_SHIFT) - (before >> NETREP_IN_OPTPREV_SHIFT)) & 3;
	if (!next && !prev) {
		return;
	}
	cEntity *l = NetPl_Kind(e) == NETREP_CHAR && WChar(e)->listenOn ? WChar_Listen(e) : NULL;
	if (!l || !Entity_IsType(l, TYEN_WITH_LIFE)) {
		NetAudit_Talk("opt", "- %d %d", next, -prev);
		return;
	}
	for (int k = 0; k < next; k++) {
		cArrowIndicator_NextOpt(&WLife(l)->arrow);
	}
	for (int k = 0; k < prev; k++) {
		cArrowIndicator_PrevOpt(&WLife(l)->arrow);
	}
	NetAudit_Talk("opt", "%s %d %d", l->name ? l->name : "", next, -prev);
}

/* the keys the scripts bound in player i's context (Players_Bind): a ship's fire and countermeasure of the Racer set on
 * their press call the function in its context with the id 0, as single player's bound keys do (cInputAction_Fire) */
static void Rep_BoundKeys(int i, cEntity *e, uint16_t buttons, uint16_t before) {
	static const struct { uint16_t b; const char *action; } keys[] = { { NETREP_IN_ACT, "Fire" }, { NETREP_IN_ACT2, "CM" } };
	if (NetPl_Kind(e) != NETREP_SHIP) {
		return;
	}
	for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
		const char *f = (buttons & keys[k].b) && !(before & keys[k].b) ? Players_Bound(i, "Racer", keys[k].action) : NULL;
		if (f) {
			Con_Printf("instance: player %d key %s calls %s\n", i, keys[k].action, f);
			cPy_Function fn;
			cPy_Function_ctor(&fn);
			if (cPy_Function_SetFunc(&fn, f)) {
				cPy_Function_AddParamI(&fn, 0);
				cPy_Function_Execute(&fn, 0);
			}
			cPy_Function_dtor(&fn);
		}
	}
}

void Rep_PreFrame(uint64_t tick) {
	NetRepInput in;

	rep.tick = tick;
	InputTape_SoloTick();
	int prev = Players_Current();
	for (int i = 0; i < PLAYERS_MAX; i++) {
		RepPlayer *pl = &rep.pl[i];
		if (!pl->used) {
			continue;
		}
		/* its death, its new character, its input and its use in its context: the money, the alarm, the module
		 * variables and the scripts' player are its own */
		Players_Enter(i);
		cEntity *e = Players_Get(i);
		if (!e && pl->own && !pl->lost && !pl->dead) {
			/* single player's flows let go of a ship that died in this frame before this step saw it (a crash; the
			 * scripts' death of the player): its death all the same, else the player waits for no new character */
			cEntity *o = World_FindEntity(pl->ownName);
			if (o == pl->own && WLife(o)->life <= 0) {
				e = o;
			}
		}
		if (e && e == pl->own && WLife(e)->life <= 0 && !pl->lost && Instance_Deal() && NetPl_Kind(e) == NETREP_SHIP) {
			/* a super deal's session: the death is the deal's (its mission's Chars.OnMainCharDeath, Versus.OnPlayerDeath)
			 * that gives the ship back where it died (RespawnPlayer) or ends the deal, as in single player; the
			 * player keeps the ship and waits */
			if (!pl->dealDead) {
				pl->dealDead = 1;
				Con_Printf("instance: player %d died in %s in the super deal, the deal gives it back\n", i, e->name);
			}
			continue;
		}
		if (pl->dealDead && e && e == pl->own) {
			pl->dealDead = 0;
			Con_Printf("instance: player %d has %s again\n", i, e->name);
		}
		if (e && e == pl->own && WLife(e)->life <= 0 && !pl->lost) {
			/* dead: the game's death runs on (the effects, the wreck) without the player */
			Rep_Death(i, e);
			Rep_DropOwn(i);
			e = NULL;
		}
		if (!e && Coop_Holds(i)) {
			continue;		/* hidden by a scene of the coop story or in its ship editor (include/scrap/coop.h) */
		}
		if (!e && Rep_SpFlows() && !pl->dead) {
			continue;		/* between two entities of single player's flows (the parking's camera path) */
		}
		if (e && e != pl->own && Coop_Adopts(i, e)) {
			/* a character or ship the scripts gave the player (single player's boarding and parking, a possession, a
			 * conversor) is its own now */
			int before = pl->own && pl->own == World_FindEntity(pl->ownName) ? NetPl_Kind(pl->own) : 0;
			if (NetPl_Kind(e) == NETREP_SHIP && before != NETREP_SHIP) {
				pl->boards++;
				Con_Printf("instance: player %d into %s\n", i, e->name);
			} else if (NetPl_Kind(e) == NETREP_CHAR && before == NETREP_SHIP) {
				pl->leaves++;
				Con_Printf("instance: player %d out of %s\n", i, pl->ownName);
			}
			Rep_DropCorpse(pl);
			Rep_SetOwn(pl, e);
			Obj(e)->netStep = 1;
			NetRepInBuf_Restart(&pl->in);
			pl->buttons = NETREP_IN_ACT3 | NETREP_IN_ACT2;
			pl->told = -2;
		}
		if (e != pl->own || !e) {
			/* dead or deleted by the game: a new Dtritus after a while */
			if (!pl->lost) {
				pl->lost = tick;
			}
			if (Arena_On() ? Arena_SpawnDue(i, tick - pl->lost) :
				tick - pl->lost >= (uint64_t)sand.respawnTicks + Faction_DownedTicks(i)) {
				byte died = pl->dead;
				Rep_DropOwn(i);
				cEntity *n = Rep_SpawnChar(i, NULL, 0.0f);
				if (died && n) {
					Con_Printf("instance: player %d comes back as %s (%s)\n", i, n->name, Faction_CharClass(i));
				}
				NetRepInBuf_Restart(&pl->in);
				pl->told = -2;
				/* single player's restart after a death: its own ship and Sputnik at the parking nearest to it */
				if (died && Rep_SpFlows() && Sputniks_Outdoor() && NetPl_Kind(Rep_Own(pl)) == NETREP_CHAR) {
					Rep_SpShip(i);
				}
			}
			continue;
		}
		pl->lost = 0;
		if (pl->spawnAt >= 0 && tick - pl->spawnTick < REP_SPAWN_CHECK && e->pos.y < pl->spawnY - REP_SPAWN_FALL) {
			Con_Printf("instance: player %d fell from spawn point %d: not used again\n", i, pl->spawnAt);
			rep.spawnBad[pl->spawnAt] = 1;
			Rep_DropOwn(i);
			Rep_SpawnChar(i, NULL, 0.0f);
			NetRepInBuf_Restart(&pl->in);
			pl->told = -2;
			continue;
		}
		if (pl->conn < 0) {
			/* the solo instance's player: the input of its tape (include/scrap/inputtape.h) */
			InputTape_SoloInput(e, &in);
		} else {
			NetRepInBuf_Take(&pl->in, (uint32_t)tick, &in);
		}
		Players_Cur()->input = &in;
		pl->shownNow = pl->shown[tick % NETREP_INBUF];
		Coop_TestInput(i, &in, (double)tick / NETREP_TICK_HZ - pl->shownNow / 1000.0);
		Faction_Input(i, e, &in);
		Places_Input(i, e, &in);
		Rep_BoundKeys(i, e, in.buttons, pl->buttons);
		Rep_InputOptions(e, &in, pl->buttons);
		pl->buttons = in.buttons;
		/* the step runs in the entity's own update, where single player steps its player (Rep_OwnFrame) */
		pl->stepIn = in;
		pl->step = 1;
		Players_Cur()->input = NULL;
	}
	Players_Leave(prev);
}

void Rep_OwnFrame(cEntity *e, float dt) {
	for (int i = 0; i < PLAYERS_MAX; i++) {
		RepPlayer *pl = &rep.pl[i];
		if (!pl->used || pl->own != e || !pl->step) {
			continue;
		}
		pl->step = 0;
		/* its client steps its own entity too: what the step presents is not sent to it (include/scrap/pres.h); the
		 * death of a dead one (its explosion, the scripts' OnDeath) is the server's alone */
		Pres_OwnStep(WLife(e)->life > 0 ? i : -1);
		if (pl->conn < 0 && InputTape_SoloFrames()) {
			/* the solo instance on single player's frames: the actions of the frame, its slots (none, one or two) */
			NetPl_Actions(e, dt);
			for (int k = 0, n = InputTape_SoloSlots(); k < n; k++) {
				NetPl_Slot(e, &pl->stepIn, 0, 0, k, PLAY_SLOT);
			}
		} else {
			NetPl_Step(e, &pl->stepIn, 0, 0);
		}
		Pres_OwnStep(-1);
		pl->stepTick = rep.tick;
		return;
	}
	/* a player's entity without a step in this frame (the scripts gave it to the player a moment ago, the input step
	 * adopts it next frame, or its first input has not come: the fall of a new character): the actions of its frame,
	 * as single player's; what they present is its own player's client's own too */
	int owner = -1;
	for (int i = 0; i < PLAYERS_MAX && owner < 0; i++) {
		if (rep.pl[i].used && rep.pl[i].own == e) {
			owner = i;
		}
	}
	Pres_OwnStep(owner >= 0 && WLife(e)->life > 0 ? owner : -1);
	NetPl_Actions(e, dt);
	Pres_OwnStep(-1);
}

byte Rep_Command(const char *line) {
	int i, life;
	if (sscanf(line, "life %d %d", &i, &life) != 2) {
		return 0;
	}
	cEntity *e = i >= 0 && i < PLAYERS_MAX && rep.pl[i].used ? Rep_Own(&rep.pl[i]) : NULL;
	if (e) {
		WLife(e)->life = life;
	}
	Con_Printf("instance: life of player %d (%s) %d\n", i, e ? e->name : "-", life);
	return 1;
}

void Rep_PlayerShot(cEntity *v) {
	int i = g_Instance && rep.srv ? Players_Of(v) : -1;
	if (i < 0 || !rep.pl[i].used) {
		return;
	}
	RepPlayer *pl = &rep.pl[i];
	double now = (double)rep.tick / NETREP_TICK_HZ;
	double t = pl->shownNow / 1000.0;
	t = t < now - REP_REWIND_MAX ? now - REP_REWIND_MAX : t > now ? now : t;
	pl->shots++;
	pl->rewindSum += now - t;
	pl->rewindN++;
}

byte Rep_Hurt(cEntity *attacker, cEntity *victim, const char *weapon) {
	if (g_Watch && strcmp(weapon, "Punch")) {
		/* a client: the damage of the weapons is the server's (its replicas take the server's life) */
		NetAudit_Name(NA_CREATE, "client.damage:", weapon);
		return 0;
	}
	if (!g_Instance) {
		return 1;
	}
	if (!Players_MayHurt(attacker, victim)) {
		return 0;
	}
	int i = Players_Of(attacker), j = Players_Of(victim);
	if (i < 0 || !rep.pl[i].used || attacker == victim) {
		return 1;
	}
	RepPlayer *pl = &rep.pl[i];
	pl->hits++;
	Con_Printf("instance: hit by player %d (%s) with %s on %s%s%d, life %d, shown %.0f ms back\n", i, attacker->name,
		weapon, victim->name, j >= 0 ? " = player " : " ", j, WLife(victim)->life,
		(double)rep.tick * 1000.0 / NETREP_TICK_HZ - pl->shownNow);
	return 1;
}

/* the money, the alarm and the ammo of the player for its HUD, when they changed or a second after the last */
static void Rep_SendStatus(Net2Host *host, int i, cEntity *e) {
	RepPlayer *pl = &rep.pl[i];
	NetRepStatus st;
	uint8_t buf[16 + 2 * NETREP_AMMO_MAX];

	memset(&st, 0, sizeof(st));
	st.tick = (uint32_t)rep.tick;
	st.money = Players_Money(i);
	const cAlarm *a = Players_Alarm(i);
	float v = a->value < 0.0f ? 0.0f : a->value > 1.0f ? 1.0f : a->value;
	st.alarm = (uint8_t)(v * 255.0f + 0.5f);
	st.flags = a->on ? NETREP_ST_ALARM : 0;
	if (e && NetPl_Kind(e) == NETREP_SHIP && Veh(e)->weapons.ammo) {
		int n = g_pWorld->ammo.count < NETREP_AMMO_MAX ? g_pWorld->ammo.count : NETREP_AMMO_MAX;
		for (int k = 0; k < n; k++) {
			float x = Veh(e)->weapons.ammo[k];
			st.ammo[k] = (uint16_t)(x <= 0.0f ? 0.0f : x >= 65535.0f ? 65535.0f : x + 0.5f);
		}
		st.nammo = (uint8_t)n;
	}
	if (!NetRep_StatusDiffers(&st, &pl->status) && rep.snapTick - pl->statusSnap < NETREP_SNAP_HZ && pl->statusSnap) {
		return;
	}
	int n = NetRep_WriteStatus(buf, sizeof(buf), &st);
	if (n > 0) {
		Net2_Send(host, pl->conn, REP_CH_UNRELIABLE, buf, n);
		pl->status = st;
		pl->statusSnap = rep.snapTick ? rep.snapTick : 1;
	}
}

/* the rollback state of the player's entity after its step of this tick and the rest of the frame (stage
 * 3.5): its client compares its prediction of the tick with it */
static void Rep_SendOwn(Net2Host *host, RepPlayer *pl, cEntity *e) {
	NetRepOwn o;
	uint8_t buf[NETREP_OWN_MAX];

	NetPl_OwnOf(e, (uint32_t)rep.tick, pl->moved, &o);
	if (pl->touched) {
		o.flags |= NETPL_OF_TOUCHED;
		pl->touched--;
	}
	int n = NetRep_WriteOwn(buf, sizeof(buf), &o);
	if (n > 0) {
		Net2_Send(host, pl->conn, REP_CH_UNRELIABLE, buf, n);
	}
}

void Rep_OwnTouched(cEntity *e) {
	for (int i = 0; i < PLAYERS_MAX; i++) {
		if (rep.pl[i].used && rep.pl[i].own == e) {
			rep.pl[i].touched = REP_TOUCHED;
		}
	}
}

void Rep_OwnMoved(cEntity *e) {
	for (int i = 0; i < PLAYERS_MAX; i++) {
		if (rep.pl[i].used && rep.pl[i].own == e) {
			rep.pl[i].moved++;
		}
	}
}

/* the players' entities in their slots after a snapshot: a slot that changed goes to the client */
static void Rep_TellSlots(Net2Host *host) {
	uint8_t buf[16 + 4 * NETREP_PHYS_MAX];
	float phys[NETREP_PHYS_MAX];

	for (int i = 0; i < PLAYERS_MAX; i++) {
		RepPlayer *pl = &rep.pl[i];
		if (!pl->used || !rep.conn[pl->conn].c) {
			continue;
		}
		cEntity *e = pl->own && Players_Get(i) == pl->own ? pl->own : NULL;
		int slot = e ? Rep_SlotOf(e) : -1;
		int kind = e ? NetPl_Kind(e) : pl->dead ? NETREP_DEAD : 0;
		if (e) {
			NetRepSrv_SetView(rep.conn[pl->conn].c, e->pos.x, e->pos.y, e->pos.z, 0.0f);
		}
		Rep_SendStatus(host, i, e);
		if (e && slot == pl->told && pl->stepTick == rep.tick) {
			Rep_SendOwn(host, pl, e);
		}
		if (slot == pl->told) {
			continue;
		}
		pl->told = slot;
		pl->toldKind = kind;
		NetRepSrv_SetOwn(rep.conn[pl->conn].c, slot);
		int np = e ? NetPl_GetPhys(e, phys) : 0;
		int n = NetRep_WritePlayer(buf, sizeof(buf), i, slot < 0 ? NETREP_NO_SLOT : slot, kind, (uint32_t)rep.tick, phys,
			np);
		if (n > 0) {
			Net2_Send(host, pl->conn, REP_CH_RELIABLE, buf, n);
		}
	}
}

/* ---- the shots ---- */

void Rep_Shot(cEntity *shooter, int weapon, int count, const vec3_t *from, const vec3_t *to, cEntity *target) {
	if (!rep.watchers || count <= 0) {
		return;
	}
	if (rep.nshots >= REP_SHOTS) {
		rep.shotsLost++;
		return;
	}
	RepShot *x = &rep.shots[rep.nshots++];
	x->shooter = shooter;
	x->target = target;
	Str_Copy(x->shooterName, shooter->name, REP_NAME);
	Str_Copy(x->targetName, target ? target->name : "", REP_NAME);
	x->weapon = (uint8_t)weapon;
	x->count = (uint8_t)(count > 255 ? 255 : count);
	x->from = *from;
	x->to = *to;
}

/* the shots since the last snapshot to each client that sees the shooter; a player does not get the shots of its
 * own ship that its client shows itself (NetPl_LocalWeapon) */
static void Rep_SendShots(Net2Host *host) {
	uint8_t buf[NETREP_MSG_MAX];
	NetRepShot out[NETREP_SHOTS_MAX];
	int n = 0;

	for (int i = 0; i < rep.nshots; i++) {
		RepShot *x = &rep.shots[i];
		/* the entities may be gone since their shot */
		int slot = World_FindEntity(x->shooterName) == x->shooter ? Rep_SlotOf(x->shooter) : -1;
		if (slot < 0) {
			continue;
		}
		NetRepShot *w = &rep.wire[n];
		int t = x->target && World_FindEntity(x->targetName) == x->target ? Rep_SlotOf(x->target) : -1;
		w->slot = (uint16_t)slot;
		w->weapon = x->weapon;
		w->count = x->count;
		w->target = t < 0 ? NETREP_NO_SLOT : (uint16_t)t;
		for (int k = 0; k < 3; k++) {
			w->pos[k] = NetRep_QPos((&x->to.x)[k]);
			w->from[k] = NetRep_QPos((&x->from.x)[k]);
			rep.wirePos[n][k] = (&x->shooter->pos.x)[k];
		}
		n++;
	}
	rep.nshots = 0;
	if (!n) {
		return;
	}
	for (int c = 0; c < REP_CONNS; c++) {
		if (!rep.conn[c].c) {
			continue;
		}
		float view[3];
		float r = NetRepSrv_GetView(rep.conn[c].c, view) * NETREP_KEEP;
		int pi = rep.conn[c].player;
		int own = pi >= 0 ? rep.pl[pi].told : -1;
		int m = 0;
		for (int i = 0; i < n; i++) {
			const NetRepShot *w = &rep.wire[i];
			float dx = rep.wirePos[i][0] - view[0], dy = rep.wirePos[i][1] - view[1], dz = rep.wirePos[i][2] - view[2];
			if (dx * dx + dy * dy + dz * dz > r * r || (w->slot == own && NetPl_LocalWeapon(w->weapon))) {
				continue;
			}
			out[m++] = *w;
			if (m == NETREP_SHOTS_MAX) {
				int size = NetRep_WriteShots(buf, sizeof(buf), (uint32_t)rep.tick, out, m);
				if (size > 0) {
					Net2_Send(host, c, REP_CH_UNRELIABLE, buf, size);
				}
				m = 0;
			}
		}
		if (m) {
			int size = NetRep_WriteShots(buf, sizeof(buf), (uint32_t)rep.tick, out, m);
			if (size > 0) {
				Net2_Send(host, c, REP_CH_UNRELIABLE, buf, size);
			}
		}
	}
}

/* ---- the watchers ---- */

void Rep_Connect(Net2Host *host, int conn) {
	(void)host;
	(void)conn;
}

void Rep_Disconnect(int conn) {
	if (conn < 0 || conn >= REP_CONNS || !rep.conn[conn].c) {
		return;
	}
	if (rep.conn[conn].player >= 0) {
		Rep_Leave(rep.conn[conn].player);
	}
	NetRepSrv_RemoveClient(rep.srv, rep.conn[conn].c);
	RepEnt_Drop(conn);
	rep.conn[conn].c = NULL;
	rep.watchers--;
}

byte Rep_IsWatcher(int conn) {
	return conn >= 0 && conn < REP_CONNS && rep.conn[conn].c;
}

static void Rep_Hello(Net2Host *host, int conn, uint32_t rate, int flags) {
	uint8_t buf[300];
	float view[3] = { 0.0f, 0.0f, 0.0f };

	if (!rep.srv) {
		rep.srv = NetRepSrv_Create();
	}
	if (!rep.srv) {
		return;
	}
	if (!rep.conn[conn].c) {
		rep.conn[conn].c = NetRepSrv_AddClient(rep.srv, rate ? rate : NETREP_RATE_DEFAULT);
		if (!rep.conn[conn].c) {
			return;
		}
		memset(&rep.conn[conn].last, 0, sizeof(rep.conn[conn].last));
		rep.conn[conn].player = (flags & NETREP_HELLO_PLAY) ? Rep_Join(conn) : -1;
		NetRepSrv_SetTag(rep.conn[conn].c, rep.conn[conn].player + 1);
		rep.watchers++;
	}
	int i = rep.conn[conn].player;
	cEntity *p = i >= 0 ? Rep_Own(&rep.pl[i]) : Players_Any();
	if (p) {
		view[0] = p->pos.x;
		view[1] = p->pos.y;
		view[2] = p->pos.z;
	}
	NetRepSrv_SetView(rep.conn[conn].c, view[0], view[1], view[2], Arena_On() ? ARENA_INTEREST : REP_INTEREST);
	int n = NetRep_WriteWelcome(buf, sizeof(buf), (uint32_t)(Instance_Time() * INSTANCE_TICK_HZ + 0.5), view,
		g_pApp->levelPath ? g_pApp->levelPath : "", Arena_On() ? REP_WELCOME_ARENA : 0);
	if (n > 0) {
		Net2_Send(host, conn, REP_CH_RELIABLE, buf, n);
	}
	Con_Printf("instance: %s %d, rate %u bytes/s\n", i >= 0 ? "player" : "watcher", conn, rate);
}

/* the inputs of a player's ack into its buffer, with the server time its client showed; an input made for another
 * entity than the one the client was told last (before a switch reached it) is dropped */
static void Rep_Inputs(RepPlayer *pl, const NetRepInput *in, int n, uint32_t shownMs) {
	for (int k = 0; k < n; k++) {
		if (in[k].slot != pl->told) {
			pl->stale++;
			continue;
		}
		if (NetRepInBuf_Put(&pl->in, &in[k], (uint32_t)rep.tick)) {
			uint32_t back = (in[0].tick - in[k].tick) * 1000u / NETREP_TICK_HZ;
			pl->shown[in[k].tick % NETREP_INBUF] = shownMs > back ? shownMs - back : 0;
		}
	}
}

byte Rep_Message(Net2Host *host, int conn, int channel, const uint8_t *data, int size) {
	uint32_t rate, bits, shown;
	uint16_t newest;
	float view[3], dir[3];
	uint8_t posed;
	int flags, n;
	NetRepInput in[NETREP_INPUT_REDUNDANCY];

	if (conn < 0 || conn >= REP_CONNS || size < 1) {
		return 0;
	}
	if (channel == REP_CH_RELIABLE && data[0] == NETREP_MSG_HELLO) {
		if (NetRep_ReadHello(data, size, &rate, &flags)) {
			Rep_Hello(host, conn, rate, flags);
		} else {
			Net2_Disconnect(host, conn, NET2_DR_VERSION);
		}
		return 1;
	}
	if (!rep.conn[conn].c) {
		return 0;
	}
	if (data[0] == NETREP_MSG_ACK &&
		NetRep_ReadAckInput(data, size, &newest, &bits, view, in, NETREP_INPUT_REDUNDANCY, &n, &shown, dir, &posed)) {
		NetRepSrv_Ack(rep.srv, rep.conn[conn].c, newest, bits);
		int i = rep.conn[conn].player;
		if (i < 0) {
			NetRepSrv_SetView(rep.conn[conn].c, view[0], view[1], view[2], 0.0f);
		} else {
			Rep_Inputs(&rep.pl[i], in, n, shown);
			/* the camera of a player without an entity (a spectator, the dead, before the first entity): its viewer,
			 * the centre of what it gets */
			vec3_t p = { view[0], view[1], view[2] }, d = { dir[0], dir[1], dir[2] };
			Viewers_SetFree(i, posed ? &p : NULL, posed ? &d : NULL);
			if (posed && !Rep_Own(&rep.pl[i])) {
				NetRepSrv_SetView(rep.conn[conn].c, view[0], view[1], view[2], 0.0f);
			}
		}
	}
	return 1;
}

void Rep_Tick(Net2Host *host, uint64_t tick) {
	int sizes[NETREP_MAX_MSGS];

	uint32_t due = (uint32_t)(tick * NETREP_SNAP_HZ / NETREP_TICK_HZ);
	if (!rep.watchers || due == rep.snapTick) {
		rep.snapTick = due;
		return;
	}
	rep.snapTick = due;
	uint64_t t0 = Plat_RealNs();
	RepEnt_Gather(rep.srv, (uint32_t)tick);
	Rep_TellSlots(host);
	Rep_SendShots(host);
	uint64_t t1 = Plat_RealNs();
	RepEnt_Flush(host, REP_CONNS);
	Pres_Flush(host);
	for (int i = 0; i < REP_CONNS; i++) {
		if (!rep.conn[i].c) {
			continue;
		}
		int n = NetRepSrv_Build(rep.srv, rep.conn[i].c, rep.msgs, sizes, NETREP_MAX_MSGS);
		for (int m = 0; m < n; m++) {
			Net2_Send(host, i, REP_CH_UNRELIABLE, rep.msgs[m], sizes[m]);
		}
		RepEnt_Sent(host, i, rep.conn[i].c);
	}
	uint64_t t2 = Plat_RealNs();
	rep.gatherNs += t1 - t0;
	rep.buildNs += t2 - t1;
	rep.gatherMax = t1 - t0 > rep.gatherMax ? t1 - t0 : rep.gatherMax;
	rep.buildMax = t2 - t1 > rep.buildMax ? t2 - t1 : rep.buildMax;
	rep.snaps++;
}

static void Rep_PlayerStatus(int i) {
	RepPlayer *pl = &rep.pl[i];
	NetRepInBuf *b = &pl->in, *l = &pl->last;
	uint32_t got = b->got - l->got, leadN = b->leadN - l->leadN;
	cEntity *e = Rep_Own(pl);
	const cAlarm *a = Players_Alarm(i);
	Con_Printf("  player %d (%s): %u inputs, %u late, %u again, %u missed, %u stale, lead avg %.2f ticks, %u shots %u "
		"hits, shot view avg %.0f ms, %u boards %u leaves, money %d, alarm %.2f%s, at %.0f %.0f %.0f\n", i,
		e ? e->name : "-", got, b->late - l->late, b->dup - l->dup, b->missed - l->missed, pl->stale,
		leadN ? (double)(b->leadSum - l->leadSum) / leadN : 0.0, pl->shots, pl->hits,
		pl->rewindN ? pl->rewindSum * 1000.0 / pl->rewindN : 0.0, pl->boards, pl->leaves, Players_Money(i),
		(double)a->value, a->on ? " on" : "", e ? (double)e->pos.x : 0.0, e ? (double)e->pos.y : 0.0,
		e ? (double)e->pos.z : 0.0);
	*l = *b;
}

void Rep_Status(double secs) {
	if (!rep.srv || !rep.snaps) {
		return;
	}
	Con_Printf("replication: %d watchers (%d players), %d entities, %u snapshots, gather ms avg %.3f max %.3f, build "
		"ms avg %.3f max %.3f\n", rep.watchers, rep.players, NetRepSrv_Live(rep.srv), rep.snaps,
		(double)rep.gatherNs / rep.snaps / 1e6, (double)rep.gatherMax / 1e6, (double)rep.buildNs / rep.snaps / 1e6,
		(double)rep.buildMax / 1e6);
	rep.gatherNs = rep.buildNs = rep.gatherMax = rep.buildMax = 0;
	RepEnt_Status();
	rep.snaps = 0;
	for (int i = 0; i < REP_CONNS; i++) {
		if (!rep.conn[i].c) {
			continue;
		}
		const NetRepClientStats *st = NetRepSrv_Stats(rep.conn[i].c);
		NetRepClientStats *l = &rep.conn[i].last;
		uint32_t snaps = st->snaps - l->snaps;
		uint32_t msgs = st->msgs - l->msgs;
		double bytes = (double)(st->bytes - l->bytes);
		Con_Printf("  watcher %d: %.0f bytes/s, %u snapshots, %.1f bytes and %.1f records a snapshot (max %u bytes, %u "
			"records), %u messages, %u creates %u removes %u fulls, %u waited, %u acked, interest %u\n", i,
			secs > 0.0 ? bytes / secs : 0.0, snaps, snaps ? bytes / snaps : 0.0,
			snaps ? (double)(st->records - l->records) / snaps : 0.0, st->maxSnapBytes, st->maxRecords, msgs,
			st->creates - l->creates, st->removes - l->removes, st->fulls - l->fulls, st->skipped - l->skipped,
			st->acked - l->acked, st->interest);
		*l = *st;
		if (rep.conn[i].player >= 0) {
			Rep_PlayerStatus(rep.conn[i].player);
		}
	}
}

void Rep_Close(void) {
	NetRepSrv_Destroy(rep.srv);
	rep.srv = NULL;
}
