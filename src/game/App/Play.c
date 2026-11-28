/*
 * The client's own player: input, prediction and correction of its entity, its camera, see include/scrap/play.h.
 * Not in the original.
 *
 * The entity is stepped once per tick (NetPl_Step) with the input of that tick: the moves of the last frame before
 * each of its two slots, the turns of the frames since the tick before averaged. The ticks come by a clock that
 * follows the input tick time evenly (NetRepFollow), so they fall on the frames in a steady rhythm; a tick runs in its
 * PLAY_STEPS slots as the clock passes them (the input with the first, the second slot's moves with the second), as
 * a single player's slots run. The drawn position runs one slot
 * behind the stepped one: every frame the slot of the entity is set to the part of the slot the clock is in, so
 * cObjEntity_Update draws between the position of the slot before and the new one at that part; a correction adds an offset that fades out (NetRepSmooth). The true
 * predicted position is kept apart and put back before each step.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "scrap/arena.h"
#include "scrap/camcontrol.h"
#include "scrap/chartype.h"
#include "scrap/console.h"
#include "scrap/coop.h"
#include "scrap/crt.h"
#include "scrap/faction.h"
#include "scrap/global.h"
#include "scrap/input.h"
#include "scrap/netaudit.h"
#include "scrap/netscene.h"
#include "scrap/platform.h"
#include "scrap/play.h"
#include "scrap/players.h"
#include "scrap/replicate.h"
#include "scrap/repent.h"
#include "scrap/scorer.h"
#include "scrap/scrapcollision.h"
#include "scrap/script.h"
#include "scrap/scriptmodes.h"
#include "scrap/scriptnative.h"
#include "scrap/texts.h"
#include "scrap/uichan.h"
#include "scrap/vehicleentity.h"
#include "scrap/walkcharentity.h"
#include "scrap/weapons.h"
#include "scrap/weaps2.h"
#include "scrap/world.h"

#define PLAY_CAM "PlayCam"
#define PLAY_FLOW_SECS 12.0				/* s it waits for the server's hand-over of such a flow, then gives it up */
#define PLAY_WRECK_NS 1000000000ull	/* how long the own entity that died is kept for the records of its death */
#define PLAY_DEATH_CAM "PlayDeathCam"
#define PLAY_DEATH_DIST 1800.0f			/* units of the death camera from the place of the death */
#define PLAY_DEATH_HIGH 900.0f
#define PLAY_DEATH_TURN 0.35f			/* radians a second it goes round */
#define PLAY_NAME "Me%u"
#define PLAY_CLOCK_JUMP 0.25			/* s: the input tick time further off is taken at once */
#define PLAY_MAX_CATCHUP 8				/* ticks stepped in one frame at most; more ahead is a jump */
#define PLAY_BOT_NPC 2					/* the bot hunts ships of no player */
#define PLAY_BOT_TARGET 3				/* the bot takes a ship and stays in the air (the weapon tests) */
#define PLAY_BOT_WALK 4					/* the bot walks around and stays on foot (collisions of characters) */
#define PLAY_BOT_IDLE 5					/* the bot gives no input (the tests drive it from the instance) */
#define PLAY_BOT_USE 6					/* the bot stands and presses use every few seconds (doors) */
#define PLAY_BOT_FACE 7					/* the bot stands and turns to the nearest other player (screenshots) */
#define PLAY_BOT_KEEP 2500.0f			/* units the fighting bot keeps from its target */
#define PLAY_BOT_FACE_SIDE 0.45f		/* radians it looks past it: the camera behind the own character is on the
										   line to the other one, which the own character would hide */
#define PLAY_ERRS 16384					/* errors kept for the percentiles of the status */
#define PLAY_HINTS 3					/* times the switch key's hint shows for each kind of own entity */
#define PLAY_HINT_SECS 8.0				/* s a hint stays on the message line */

/* what the prediction collides with at the predicted tick (SCRAP_PLAYAHEAD=0: nothing; the players, the default,
 * and -mp2 the ships of no player near it (the fights); =players: only the players; =all: the characters near it too,
 * which made the error of characters in a crowd larger: p95 5.6 to 9.0 with 32 bots) */
enum { PLAY_AHEAD_NONE, PLAY_AHEAD_PLAYERS, PLAY_AHEAD_ALL };

byte g_Play;
byte g_HeadlessPlay;
byte g_PlayReplaying;

typedef struct PlayStats {
	uint32_t states, corrections, unknown;
	uint32_t n;							/* errors kept */
	float err[PLAY_ERRS];				/* prediction error of each server state */
	float corr[PLAY_ERRS];				/* the size of each correction (the true position jumped) */
	uint32_t nc;
	uint32_t replayed;					/* ticks run again */
} PlayStats;

static struct {
	int player;
	int slot, kind;						/* the own replication slot, -1 none */
	uint32_t slotTick;
	float phys[NETREP_PHYS_MAX];		/* the movement constants of the own entity */
	int nphys;
	cEntity *e;
	uint32_t made;
	uint32_t tick;						/* the last tick stepped, 0 none */
	NetRepPredHist hist;
	NetPlMotion motion[NETREP_PRED];	/* the full motion state after each tick, by tick % NETREP_PRED */
	NetPlAccum acc;
	uint32_t corrTotal;					/* corrections since the start (the feel log) */
	uint16_t held;						/* buttons down since the own entity came, not yet released: not sent */
	NetRepInput input;					/* of the last tick */
	NetRepSmooth smooth;
	vec3_t truePos;						/* the predicted position; the entity stands at it plus the offset */
	vec3_t drawn;						/* where it was drawn at the end of the last tick */
	vec3_t prevDrawn, prevAng, prevView;	/* and at the end of the tick before (the start of the frames' lerp) */
	NetRepFollow clock;					/* the input tick time, s */
	byte half;							/* the first slot of tick tick + 1 ran (with input) */
	byte live;							/* that tick took the frames' input (its second slot takes the newest moves) */
	double clockNow;					/* the local time of its last step */
	double readNow;						/* of the last read of the controls */
	vec3_t lastServer;
	int pending;						/* ticks stepped since the last ack */
	byte catchup;						/* the new own entity steps up to the input tick with no input */
	uint32_t shownMs;
	double tickLocal;					/* local time of the last tick */
	cEntity *cam;
	byte started;
	byte dead;							/* the death camera looks at deathAt (the own entity died, no new one yet) */
	vec3_t deathAt;
	float deathYaw;
	float lastYaw;						/* of the own entity at its last tick */
	NetRepStatus status;				/* the newest status of the server */
	byte haveStatus;
	PlayStats st;
	FILE *log;
	byte bot;							/* 1, PLAY_BOT_NPC, PLAY_BOT_TARGET, PLAY_BOT_WALK, PLAY_BOT_IDLE, PLAY_BOT_USE */
	byte botCycle;
	byte botCm;							/* SCRAP_PLAYBOT_CM=1: also the countermeasure of the weapon now and then */
	byte botBoost;						/* SCRAP_PLAYBOT_BOOST=1: in a ship also the boost for 0.4 s every 12 s, from 3 s on */
	byte ahead;							/* SCRAP_PLAYAHEAD: PLAY_AHEAD_ */
	int aheadAlso;						/* and the WATCH_AT_ of Watch_ProxiesAt */
	double botNear;						/* s the bot aimed at its target from close by (the weapon turns) */
	double botStart;					/* local time the own entity of now came */
	uint32_t hintFor;					/* the own entity (made) whose hint showed */
	uint32_t flowMade;					/* -mp2: a boarding started for the eye with own entity made, 0 none */
	double flowAt;						/* local time it started */
	byte flowPark;						/* the flow is a parking (Play_ParkFlow), handed over by the server's path */
	uint16_t lastButtons;				/* of the input of the tick before */
	uint16_t testPress;					/* buttons of the test verb press, held testTicks ticks */
	int testTicks;
	byte hints[2];						/* hints shown on foot, in a ship */
	/* -mp2 (stage 3.5): the rollback state of each tick as the server sends it, its moves outside the step */
	NetRepOwn own[NETREP_PRED];
	uint8_t moved;
	byte haveMoved;						/* 0 for a new own entity: its first state hands it over (smoothed, no correction) */
	uint32_t jumps;						/* the server's moves taken as jumps */
	uint32_t handovers;
	uint32_t hits;						/* of the lives taken: with more than the life differing (the hit's push) */
	uint32_t touches;					/* states taken after a collision with another ship (NETPL_OF_TOUCHED) */
	uint32_t settles;					/* states taken within the tolerances (not the same, no correction) */
	uint32_t effects;					/* states taken with a cloud or EMI of the server's shots */
	cEntity *wreck;						/* -mp2: the own entity that died (inactive), Play_Wreck */
	char wreckName[128];				/* its instance's name */
	uint64_t wreckNs;
	uint32_t corrBy[NETPL_D_BITS];		/* corrections by NETPL_D_ bit */
} play = { .slot = -1, .player = -1 };

byte Play_Mute(const char *what, const char *site) {
	char key[96];
	if (!g_PlayReplaying || !g_Mp2) {
		return 0;
	}
	Str_PrintfQuiet(key, sizeof(key), "%s:%s", what, site ? site : "?");
	NetAudit_Name(NA_PREDICT, "pred.muted:", key);
	return 1;
}

byte Play_HeadlessDue(void) {
	static uint64_t next;
	uint64_t now = Plat_RealNs(), period = 1000000000ull / PLAY_HEADLESS_HZ;
	if (now < next) {
		Plat_WaitEvent((int)((next - now + 999999) / 1000000));
		return 0;
	}
	next = now - next > period ? now + period : next + period;
	return 1;
}

byte Play_ParseParam(const char *param, const char *ext) {
	(void)ext;
	return !crt_stricmp("play", param) && Watch_ParseParam("watch", ext);
}

int Play_OwnSlot(void) {
	return play.slot;
}

int Play_Player(void) {
	return play.player;
}

cEntity *Play_Entity(void) {
	return play.e;
}

byte Play_IsOwn(const cEntity *e) {
	return g_Mp2 && e && e == play.e;
}

void Play_ShotPush(cEntity *e, const vec3_t *vel) {
	if (Play_IsOwn(e)) {
		return;
	}
	Obj_SetVel(e, vel);
	Rep_OwnTouched(e);
}

cEntity *Play_Wreck(const char *name) {
	return play.wreck && !strcmp(play.wreckName, name) ? play.wreck : NULL;
}

static void Play_WreckDrop(void) {
	if (play.wreck && World_FindEntity(play.wreck->name) == play.wreck) {
		cEntity_Del(play.wreck);
	}
	play.wreck = NULL;
}

/* the own entity that died stays a moment, inactive as the server's goes, for the records of its death that name it
 * (the weapon change of its controls' reset): the snapshot without it and the player message of the death come
 * before them */
static void Play_KeepWreck(void) {
	Play_WreckDrop();
	if (!play.e) {
		return;
	}
	play.wreck = play.e;
	Str_Copy(play.wreckName, ReplicaEnt_SlotName(play.slot), sizeof(play.wreckName));
	play.wreckNs = Plat_RealNs();
	Entity_SetActive(play.wreck, 0);
	play.e = NULL;
	play.tick = 0;
}

double Play_OwnTime(void) {
	return play.e && play.tick ? (double)play.tick / NETREP_TICK_HZ : 0.0;
}

byte Play_DeathCamOn(void) {
	return play.dead && !play.e;
}

/* ---- the entity and its camera ---- */

/* the death camera: a camera of its own around the place of the death, no HUD, until the next own entity */
static void Play_DeathCam(float dt) {
	cEntity *cam = World_FindEntity(PLAY_DEATH_CAM);
	int one = 1;

	if (!cam) {
		cam = cWorld_CreateEntity(g_pWorld, PLAY_DEATH_CAM, play.deathAt.x, play.deathAt.y + PLAY_DEATH_HIGH,
			play.deathAt.z, TYEN_FCAM);
		if (!cam) {
			return;
		}
		Entity_VarI(cam, "FreeCam", &one, 1);
	}
	if (dt <= 0.0f) {
		cWorld_SetCam(g_pWorld, 0, PLAY_DEATH_CAM);
		cScorer *sc = Scorer_Get(0);
		if (sc) {
			cScorer_Clear(sc);
		}
	}
	play.deathYaw += PLAY_DEATH_TURN * dt;
	/* behind the place for the entity's yaw (its yaw 0 looks to -z), nearer when a wall is between; the camera's
	 * yaw 0 looks to +z, a positive pitch looks down */
	vec3_t at = { play.deathAt.x, play.deathAt.y + 100.0f, play.deathAt.z }, hit;
	vec3_t p = { at.x + sinf(play.deathYaw) * PLAY_DEATH_DIST, at.y + PLAY_DEATH_HIGH,
		at.z + cosf(play.deathYaw) * PLAY_DEATH_DIST };
	float k = 1.0f;
	if (Engine_TestLine(&at, &p, &hit, NULL)) {
		float dx = hit.x - at.x, dz = hit.z - at.z;
		k = sqrtf(dx * dx + dz * dz) / PLAY_DEATH_DIST * 0.85f;
		p = (vec3_t){ at.x + (p.x - at.x) * k, at.y + (p.y - at.y) * k, at.z + (p.z - at.z) * k };
	}
	CGameCamera *c = &((cCamControl *)cam)->cam;
	c->pos = p;
	c->rot = (vec3_t){ atan2f(PLAY_DEATH_HIGH, PLAY_DEATH_DIST), play.deathYaw + M_PI_F, 0.0f };
}

cEntity *Play_ViewCamera(float x, float y, float z) {
	cEntity *c = World_FindEntity(PLAY_CAM);
	if (!c) {
		c = cWorld_CreateEntity(g_pWorld, PLAY_CAM, x, y, z, TYEN_FCAM);
	}
	/* a camera path of the server keeps view 0 until its end (include/scrap/netscene.h) */
	if (c && !NetScene_ClientPathHolds()) {
		cWorld_SetCam(g_pWorld, 0, PLAY_CAM);
	}
	return c;
}

/* a started flow handed over or given up */
static void Play_FlowEnd(void) {
	if (play.flowMade) {
		NetScene_ClientOwnPathDone();
	}
	play.flowMade = 0;
	play.flowPark = 0;
}

static void Play_Camera(void) {
	cEntity *e = play.e;
	char *s;
	int zero = 0;

	if (!e) {
		return;
	}
	/* a boarding started for the eye keeps the camera on the ship until the server hands it over or it is given up */
	if (play.flowMade && play.flowMade == play.made) {
		return;
	}
	Play_FlowEnd();
	play.dead = 0;
	play.cam = Play_ViewCamera(e->pos.x, e->pos.y + 500.0f, e->pos.z);
	if (!play.cam) {
		return;
	}
	s = e->name;
	Entity_VarS(play.cam, "MainTarget", &s, 1);
	Entity_VarS(play.cam, "Target", &s, 1);
	Entity_VarI(play.cam, "FreeCam", &zero, 1);
	/* the ship's camera switches views with its button; a character's has nothing to switch */
	s = play.kind == NETREP_SHIP ? "Vehicles.SwitchView" : "";
	Entity_VarS(play.cam, "OnSwitch", &s, 1);
	/* a scene or a camera path of the server keeps its input and HUD until its end (Play_SceneEnd) */
	if (NetScene_ClientHolds() || NetScene_ClientPathHolds()) {
		return;
	}
	Input_SelectActionSetNamed(play.kind == NETREP_SHIP ? "Racer" : "Walk");
	/* the HUD of single player for the walker or the racer of view 0 */
	if (play.kind == NETREP_SHIP) {
		if (Mode_Import("RacerScorer")) {
			PORT_CALL(RacerScorer, Create, NULL, "i", 0L);
		}
	} else if (Mode_Import("CharScorer")) {
		PORT_CALL(CharScorer, Create, NULL, "i", 0L);
	}
}

void Play_SceneEnd(void) {
	Play_Camera();
}

void Play_OwnRemove(void) {
	if (play.e) {
		if (World_FindEntity(play.e->name) == play.e) {
			cEntity_Del(play.e);
		}
		play.e = NULL;
	}
	play.tick = 0;
}

void Play_OwnGone(void) {
	if (g_Mp2) {
		Play_KeepWreck();
	} else {
		Play_OwnRemove();
	}
}

void Play_SetOwn(int player, int slot, int kind, uint32_t tick, const float *phys, int nphys) {
	play.player = player;
	if (slot == NETREP_NO_SLOT) {
		slot = -1;
	}
	memcpy(play.phys, phys, (size_t)nphys * sizeof(float));
	play.nphys = nphys;
	if (slot == play.slot) {
		if (play.e) {
			NetPl_SetPhys(play.e, play.phys, play.nphys);
		}
		return;
	}
	/* after a death the death camera looks at the place until the new entity comes (the own slot may be gone
	 * already: the look of a wreck is another); the entity of the slot before stays as its proxy */
	if (slot < 0 && kind == NETREP_DEAD && play.started && !play.dead) {
		char *none = "";
		play.dead = 1;
		play.deathAt = play.truePos;
		play.deathYaw = play.lastYaw;
		if (play.cam) {
			Entity_VarS(play.cam, "OnSwitch", &none, 1);
		}
		Play_DeathCam(0.0f);
		Con_Printf("play: died at %.0f %.0f %.0f\n", (double)play.deathAt.x, (double)play.deathAt.y,
			(double)play.deathAt.z);
	}
	if (play.e && play.slot >= 0 && World_FindEntity(play.e->name) == play.e) {
		if (g_Mp2) {
			/* -mp2: the slot's replica is made again as the server's (its name, its journal with the variables the
			 * prediction left out: a wreck of the own ship showed the predicted entity's stale angles and move) */
			if (slot < 0 && kind == NETREP_DEAD) {
				Play_KeepWreck();
			} else {
				Play_OwnRemove();
			}
			ReplicaEnt_Want(play.slot);
		} else {
			play.e->pos = play.truePos;
			Watch_Adopt(play.slot, play.e, play.kind);
			play.e = NULL;
		}
	}
	if (slot < 0 && play.cam && Arena_ClientOn()) {
		/* the PvP modes take the ship without a death (the round's end, a spectator, a team change): the camera that
		 * loses it builds no ship's HUD over the scores */
		char *none = "";
		Entity_VarS(play.cam, "OnSwitch", &none, 1);
	}
	Play_OwnRemove();
	play.slot = slot;
	play.kind = kind;
	play.slotTick = tick;
	Con_Printf("play: player %d, slot %d, kind %d from tick %u\n", player, slot, kind, tick);
}

/* the ammo of the status into the own ship */
static void Play_ApplyAmmo(void) {
	cEntity *e = play.e;
	if (!play.haveStatus || !e || NetPl_Kind(e) != NETREP_SHIP || !Veh(e)->weapons.ammo) {
		return;
	}
	int n = play.status.nammo < g_pWorld->ammo.count ? play.status.nammo : g_pWorld->ammo.count;
	for (int k = 0; k < n; k++) {
		Veh(e)->weapons.ammo[k] = play.status.ammo[k];
	}
}

void Play_OwnStatus(const NetRepStatus *st) {
	if (play.haveStatus && (int32_t)(st->tick - play.status.tick) < 0) {
		return;			/* an older one that came late */
	}
	play.status = *st;
	play.haveStatus = 1;
	/* the money an interface of the instance spends here stays until its transaction (include/scrap/uichan.h) */
	if (!Ui_ClientMoney()) {
		*Players_CurMoney() = st->money;
	}
	/* the level held where the server has it: the client's alarm does not grow or fall by itself */
	Players_CurAlarm()->value = st->alarm / 255.0f;
	Players_CurAlarm()->on = (st->flags & NETREP_ST_ALARM) != 0;
	Players_CurAlarm()->grow = 0.0f;
	Play_ApplyAmmo();
}

/* the state of a record into the entity: position, velocity, angles, the view of a character */
static void Play_SetState(cEntity *e, const NetRepState *st) {
	vec3_t v;
	for (int k = 0; k < 3; k++) {
		(&v.x)[k] = NetRep_UPos(st->pos[k]);
	}
	e->pos = v;
	Obj(e)->vel = (vec3_t){ (float)st->vel[0], (float)st->vel[1], (float)st->vel[2] };
	Obj(e)->ang = (vec3_t){ NetRep_UAng(st->ang[0]), NetRep_UAng(st->ang[1]), NetRep_UAng(st->ang[2]) };
	WLife(e)->life = st->life;
	if (NetPl_Kind(e) == NETREP_CHAR) {
		cWalkCharEntity *w = WChar(e);
		w->view = (vec3_t){ NetRep_UAng(st->view[0]), NetRep_UAng(st->view[1]), 0.0f };
		w->falling = (st->flags & NETREP_FL_FALLING) != 0;
		w->walking = (st->flags & NETREP_FL_WALKING) != 0;
	}
}

void Play_OwnCreate(int kind, const char *look, uint32_t tick, const NetRepState *st) {
	char name[32];
	int zero = 0;

	Play_OwnRemove();
	Str_PrintfQuiet(name, sizeof(name), PLAY_NAME, ++play.made);
	play.e = Watch_Build(name, kind, look, st, 0);
	if (!play.e) {
		return;
	}
	cEntity *e = play.e;
	play.kind = kind;
	Entity_VarI(e, "UsrControl", &zero, 1);
	Obj(e)->netStep = 1;
	NetPl_SetPhys(e, play.phys, play.nphys);
	Play_SetState(e, st);
	Obj(e)->slotPos = e->pos;
	Obj(e)->renderPos = e->pos;
	play.truePos = e->pos;
	play.drawn = play.prevDrawn = e->pos;
	play.prevAng = Obj(e)->ang;
	play.prevView = NetPl_Kind(e) == NETREP_CHAR ? WChar(e)->view : Obj(e)->ang;
	NetRepPredHist_Init(&play.hist);
	NetRepSmooth_Init(&play.smooth, PLAY_SMOOTH_HALF, PLAY_SMOOTH_SNAP);
	memset(&play.acc, 0, sizeof(play.acc));
	memset(&play.input, 0, sizeof(play.input));
	/* a button held into the new entity (the click on the menu's Host button is the use button of a character, the
	 * switch that boarded) acts only after it was let go */
	play.held = UINT16_MAX;
	if (kind == NETREP_SHIP) {
		play.acc.weapon = play.input.weapon = (uint8_t)Veh(e)->controls.weapon;
		Play_ApplyAmmo();
	}
	/* the ticks from the record's on: the server ran them with no input since the switch (NetRepInBuf_Restart) */
	play.tick = tick;
	play.half = 0;
	play.catchup = 1;
	play.botStart = 0.0;
	play.haveMoved = 0;
	/* a possession started for the eye: the new character is the server's hand-over */
	PlayFlow_Took(PLAYFLOW_POSS, NULL);
	Con_Printf("play: own %s %s at %.0f %.0f %.0f (tick %u)\n", kind == NETREP_SHIP ? "ship" : "character", name,
		(double)e->pos.x, (double)e->pos.y, (double)e->pos.z, tick);
	if (play.started) {
		Play_Camera();
	}
}

/* -mp2 (stage 3.5): the events of the own entity's layers on the client. Its presentation plays at the prediction
 * and never in a replay; the events that change only its layers run in both; the rest (script calls, the logic of
 * the classes, the voices) is the server's, its results come replicated. Other entities fire all. */
static byte Play_LayerEvent(const cActEvent *ev) {
	static const char *const names[] = { "AnmSetAction", "AnmSetDefaultLoop", "AnmStopChan", "AnmChangeRandomAnm",
		"AnmSetDisplAng" };
	if (!(ev->func.flags & PYF_NATIVE)) {
		return 0;
	}
	const char *name = cPy_NativeFunc_Name((nativefunc_t)ev->func.func);
	for (size_t i = 0; name && i < sizeof(names) / sizeof(names[0]); i++) {
		if (!strcmp(name, names[i])) {
			return 1;
		}
	}
	return 0;
}

static byte Play_OwnEvent(cEntity *owner, const cActEvent *ev) {
	if (!owner || owner != play.e) {
		return 1;
	}
	if (Event_IsPresent(ev)) {
		if (g_PlayReplaying) {
			NetAudit_Name(NA_PREDICT, "pred.muted:event:", ev->name);
			return 0;
		}
		return 1;
	}
	if (Play_LayerEvent(ev)) {
		return 1;
	}
	if (!g_PlayReplaying) {
		NetAudit_Name(NA_PREDICT, "pred.server:", ev->name);
	}
	return 0;
}

void Play_Start(void) {
	const char *path = getenv("SCRAP_PLAYLOG");
	if (!play.clock.jump) {
		NetRepFollow_Init(&play.clock, PLAY_CLOCK_JUMP);
	}
	play.started = 1;
	if (g_Mp2) {
		g_ActOwnFilter = Play_OwnEvent;
	}
	if (path && *path && !play.log) {
		play.log = fopen(path, "w");
		if (play.log) {
			fputs("tick,kind,err,corr,replayed,sx,sy,sz,px,py,pz,as\n", play.log);
		}
	}
	const char *bot = getenv("SCRAP_PLAYBOT");
	play.bot = !bot || !*bot || *bot == '0' ? 0 : !crt_stricmp(bot, "npc") ? PLAY_BOT_NPC :
		!crt_stricmp(bot, "target") ? PLAY_BOT_TARGET : !crt_stricmp(bot, "walk") ? PLAY_BOT_WALK :
		!crt_stricmp(bot, "idle") ? PLAY_BOT_IDLE : !crt_stricmp(bot, "use") ? PLAY_BOT_USE : !crt_stricmp(bot, "face") ? PLAY_BOT_FACE : 1;
	const char *ahead = getenv("SCRAP_PLAYAHEAD");
	play.ahead = !ahead || !*ahead ? PLAY_AHEAD_PLAYERS : *ahead == '0' ? PLAY_AHEAD_NONE : *ahead == 'a' ?
		PLAY_AHEAD_ALL : PLAY_AHEAD_PLAYERS;
	play.aheadAlso = (play.ahead == PLAY_AHEAD_ALL ? WATCH_AT_CHARS : 0) |
		(g_Mp2 && (!ahead || !*ahead || *ahead == 'a' || *ahead == 's') ? WATCH_AT_SHIPS : 0);
	const char *cycle = getenv("SCRAP_PLAYBOT_WEAPONS");
	play.botCycle = cycle && *cycle && *cycle != '0';
	const char *cm = getenv("SCRAP_PLAYBOT_CM");
	play.botCm = cm && *cm == '1';
	const char *boost = getenv("SCRAP_PLAYBOT_BOOST");
	play.botBoost = boost && *boost == '1';
	/* the missile weapons fire as the client of the game's network mode: the launch effects, no missile */
	if (g_SwarmIDWeap >= 0 && g_SwarmIDWeap < g_pWorld->weapons.count) {
		cPy_Function_SetFunc(&TABLE_AT(g_pWorld->weapons, g_SwarmIDWeap)->onFire, "!SwarmClientFire");
	}
	if (g_InfernoIDWeap >= 0 && g_InfernoIDWeap < g_pWorld->weapons.count) {
		cPy_Function_SetFunc(&TABLE_AT(g_pWorld->weapons, g_InfernoIDWeap)->onFire, "!InfernoClientFire");
	}
	Play_Camera();
}

/* ---- prediction ---- */

static void Play_Record(uint32_t tick) {
	NetRepPred p;
	cEntity *e = play.e;

	memset(&p, 0, sizeof(p));
	p.tick = tick;
	p.pos[0] = e->pos.x;
	p.pos[1] = e->pos.y;
	p.pos[2] = e->pos.z;
	p.vel[0] = Obj(e)->vel.x;
	p.vel[1] = Obj(e)->vel.y;
	p.vel[2] = Obj(e)->vel.z;
	const vec3_t *a = NetPl_Kind(e) == NETREP_CHAR ? &WChar(e)->view : &Obj(e)->ang;
	p.ang[0] = a->x;
	p.ang[1] = a->y;
	p.ang[2] = a->z;
	NetRepPredHist_Put(&play.hist, &p, &play.input);
	NetPl_Save(e, &play.motion[tick % NETREP_PRED]);
	if (g_Mp2) {
		NetPl_OwnOf(e, tick, 0, &play.own[tick % NETREP_PRED]);
	}
}

/* the entity drawn from where it was to the true position plus the offset over the next tick */
static void Play_Draw(void) {
	cEntity *e = play.e;
	cObjEntity *o = Obj(e);
	vec3_t d = { play.truePos.x + play.smooth.off[0], play.truePos.y + play.smooth.off[1],
		play.truePos.z + play.smooth.off[2] };
	o->slotPos = play.drawn;
	e->pos = d;
	play.drawn = d;
	o->slot->interval = PLAY_SLOT;
	o->slot->time = o->slot->interval;
}

/* the frame's place in the slot: the lerp from the end of the slot before to the newest at part a of it */
static void Play_DrawAt(float a) {
	cEntity *e = play.e;
	cObjEntity *o = Obj(e);
	a = a < 0.0f ? 0.0f : a > 1.0f ? 1.0f : a;
	o->slotPos = play.prevDrawn;
	o->slotAng = play.prevAng;
	if (NetPl_Kind(e) == NETREP_CHAR) {
		WChar(e)->slotView = play.prevView;
	}
	o->slot->interval = PLAY_SLOT;
	o->slot->time = (1.0f - a) * o->slot->interval;
}

/* a slot of tick (part 0 takes the input, part 1 ends the tick); drawn from the end of the slot before */
static void Play_StepPart(uint32_t tick, int part) {
	cEntity *e = play.e;
	vec3_t view0 = NetPl_Kind(e) == NETREP_CHAR ? WChar(e)->view : Obj(e)->ang;
	vec3_t ang0 = Obj(e)->ang;

	e->pos = play.truePos;
	if (play.ahead != PLAY_AHEAD_NONE) {
		Watch_ProxiesAt(((double)tick - 0.5 * (1 - part)) / NETREP_TICK_HZ, play.aheadAlso);
	}
	if (part && play.live) {
		NetPl_InputSlot(&play.acc, &play.input);
		play.input.buttons &= (uint16_t)~NetRep_InLate(play.held);
	}
	NetPl_StepPart(e, &play.input, 1, 0, part);
	Watch_ProxiesBack();
	play.truePos = e->pos;
	play.prevDrawn = play.drawn;
	play.prevAng = ang0;
	play.prevView = view0;
	play.half = !part;
	if (part) {
		play.lastYaw = NetPl_Kind(e) == NETREP_CHAR ? WChar(e)->view.y : Obj(e)->ang.y;
		Play_Record(tick);
		play.tick = tick;
		play.pending++;
		NetRepSmooth_Step(&play.smooth, 1.0f / NETREP_TICK_HZ);
	}
	/* the view and angles drawn from the slot before */
	Obj(e)->slotAng = ang0;
	if (NetPl_Kind(e) == NETREP_CHAR) {
		WChar(e)->slotView = view0;
	}
	Play_Draw();
}

/* the ship the use of the own character boards: the parked ship its arrow is on, usable (ArrowCanUse, the option
 * of Parking's arrow: Sputnik.UseShip), else NULL */
static cEntity *Play_FlowShip(void) {
	cEntity *v = play.kind == NETREP_CHAR && play.e ? WChar_Victim(play.e) : NULL;
	int can = 0;
	char *opt = NULL;
	if (!v || NetPl_Kind(v) != NETREP_SHIP || !Entity_VarI(v, "ArrowCanUse", &can, 0) || !can ||
		!Entity_VarS(v, "ArrOpt0", &opt, 0) || !opt || strncmp(opt, "UseShip:", 8)) {
		return NULL;
	}
	return v;
}

/* -mp2: the boarding's visible part at once (plan's Own character: a flow of the scripts starts on the client for the
 * eye, the server hands over at a named tick): the camera path of Parking.UseShip from beside the ship to the camera
 * behind it, as the server's script makes it for single player, on the path entity of the server's camera paths
 * (NetScene_ClientOwnPath): the server's path of the boarding (PRES_O_CAMPATH), when it comes a round trip later, goes
 * on from where this one is; the camera stays on the ship until the server's hand-over (the own ship from the player
 * message's tick, Play_OwnCreate); without one in PLAY_FLOW_SECS the client gives it up (the server did not board: the
 * camera back on the own character) */
static void Play_FlowStart(cEntity *ship, double now) {
	nativeVal_t cp = { 0 }, v = { 0 }, pos = { 0 }, dist = { 0 };
	char *s = ship->name;

	cEntity *path = play.cam ? NetScene_ClientOwnPath() : NULL;
	if (!path) {
		return;
	}
	int two = 2, one = 1, zero = 0;
	double t = 1.0;
	char *cam = PLAY_CAM;
	Entity_VarI(path, "nWayPoint", &two, 1);
	Entity_VarS(path, "TgtCam01", &cam, 1);
	Entity_VarF(path, "Time00", &t, 1);
	Entity_VarI(path, "FadeIn00", &one, 1);
	Entity_VarI(path, "FadeOut00", &zero, 1);
	byte ok = Mode_Import("Parking") && Native_SetEnt(&cp, path->name) && Native_SetEnt(&v, ship->name) &&
		Mode_VObjRead(&v, "Pos", &pos) && PORT_CALL(Parking, SetCameraStart, NULL, "vvvii", &cp, &v, &pos, 1L, 1L);
	if (ok) {
		Entity_VarS(play.cam, "MainTarget", &s, 1);
		Entity_VarS(play.cam, "Target", &s, 1);
		if (Native_GVarGet("VehicleCamDist", &dist) && dist.type == NV_FLOAT) {
			double d = dist.f;
			Entity_VarF(play.cam, "CamDist", &d, 1);
		}
		cWorld_SetCam(g_pWorld, 0, path->name);
		play.flowMade = play.made;
		play.flowAt = now;
		NetAudit_Name(NA_PREDICT, "pred.flow:", "board");
	} else {
		/* the path ends at once (its length 0), the own camera again */
		int none = 0;
		Entity_VarI(path, "nWayPoint", &none, 1);
		NetScene_ClientOwnPathDone();
	}
	Native_Free(&cp);
	Native_Free(&v);
	Native_Free(&pos);
	Native_Free(&dist);
	Native_ErrClear();
}

void Play_ParkFlow(cEntity *ship, cEntity *box) {
	if (!g_Mp2 || ship != play.e || play.flowMade || !play.cam) {
		return;
	}
	cEntity *path = NetScene_ClientOwnPath();
	if (!path) {
		return;
	}
	if (Parking_PredictParkCam(path, box, ship)) {
			cWorld_SetCam(g_pWorld, 0, path->name);
		play.flowMade = play.made;
		play.flowAt = play.clockNow;
		play.flowPark = 1;
		NetAudit_Name(NA_PREDICT, "pred.flow:", "park");
		return;
	}
	int none = 0;
	Entity_VarI(path, "nWayPoint", &none, 1);
	NetScene_ClientOwnPathDone();
}

/* the input of tick (the frames' controls since the tick before, none: no input) and its first slot */
static void Play_Step(uint32_t tick, byte none) {
	if (!none) {
		NetPl_Input(&play.acc, &play.input);
		play.held &= play.input.buttons;
		play.input.buttons &= (uint16_t)~play.held;
	}
	play.live = !none && !Faction_OwnAsleep();
	/* asleep (include/scrap/faction.h): no input, as the server steps it */
	if (!play.live) {
		uint8_t weapon = play.input.weapon;
		memset(&play.input, 0, sizeof(play.input));
		play.input.weapon = weapon;
	}
	play.input.tick = tick;
	play.input.slot = (uint16_t)play.slot;
	/* the use pressed with the arrow on a parked ship: the boarding's camera at once */
	if (g_Mp2 && !play.flowMade && (play.input.buttons & NETREP_IN_ACT3) && !(play.lastButtons & NETREP_IN_ACT3)) {
		cEntity *ship = Play_FlowShip();
		if (ship) {
			Play_FlowStart(ship, play.clockNow);
		}
	}
	if (g_Mp2) {
		PlayFlow_Press(play.e, play.input.buttons & (uint16_t)~play.lastButtons, play.clockNow);
	}
	play.lastButtons = play.input.buttons;
	Play_StepPart(tick, 0);
}

/* the nearest proxy within 40000 units: a player's (player) or of no player, of a kind (0 any), standing still
 * (still 1) or moving (still 2) */
static cEntity *Play_BotNearest(cEntity *e, int kind, byte player, byte still) {
	cEntity *best = NULL;
	float bestD = 40000.0f * 40000.0f;
	for (cEntity *o = cWorld_GetFirstEntity(g_pWorld); o; o = cEntity_Next(o)) {
		if (o == e || !Obj(o)->replica || o->deadNode.target || Watch_IsPlayer(o) != player ||
			(kind && NetPl_Kind(o) != kind) ||
			(still && (still == 1) == (Obj(o)->vel.x != 0.0f || Obj(o)->vel.z != 0.0f))) {
			continue;
		}
		float dx = o->pos.x - e->pos.x, dy = o->pos.y - e->pos.y, dz = o->pos.z - e->pos.z;
		float d = dx * dx + dy * dy + dz * dz;
		if (d < bestD) {
			bestD = d;
			best = o;
		}
	}
	return best;
}

/* the weapon of the bot: the Vulcan, or with SCRAP_PLAYBOT_WEAPONS=1 (or a list of names) each weapon for 6 s of
 * aiming in turn */
static int Play_BotWeapon(void) {
	static const char *const names[] = { "Vulcan", "Laser", "Devastator", "Tesla", "ATPC", "Swarm", "Inferno" };
	const int w[] = { g_VulcanIDWeap, g_LaserIDWeap, g_DevastatorIDWeap, g_TeslaIDWeap, g_ATPCIDWeap, g_SwarmIDWeap,
		g_InfernoIDWeap };
	int pick[7], n = 0;
	if (!play.botCycle) {
		return g_VulcanIDWeap;
	}
	/* SCRAP_PLAYBOT_WEAPONS=1 all of them, else the names in it */
	const char *list = getenv("SCRAP_PLAYBOT_WEAPONS");
	for (int i = 0; i < 7; i++) {
		if (!strcmp(list, "1") || strstr(list, names[i])) {
			pick[n++] = w[i];
		}
	}
	return n ? pick[(int)(play.botNear / 6.0) % n] : g_VulcanIDWeap;
}

/* the bot of the tests: walks, takes a parked ship, flies, fires at the nearest other player, lands and gets out,
 * and so on */
static void Play_Bot(double now) {
	cEntity *e = play.e;
	double t;

	if (!play.botStart) {
		play.botStart = now;
	}
	t = now - play.botStart;
	memset(&play.acc, 0, sizeof(play.acc));
	play.acc.time = 1.0f;
	if (play.bot == PLAY_BOT_IDLE) {
		return;
	}
	if (play.bot == PLAY_BOT_FACE) {
		cEntity *o = play.kind == NETREP_CHAR ? Play_BotNearest(e, 0, 1, 0) : NULL;
		if (o) {
			float dyaw = remainderf(atan2f(-(o->pos.x - e->pos.x), -(o->pos.z - e->pos.z)) + PLAY_BOT_FACE_SIDE -
				WChar(e)->view.y, M_2PI_F);
			play.acc.rot[0] = dyaw > 0.5f ? 1.0f : dyaw < -0.5f ? -1.0f : dyaw * 2.0f;
		}
		return;
	}
	if (play.bot == PLAY_BOT_USE) {
		play.acc.buttons = play.kind == NETREP_CHAR && t > 10.0 && fmod(t, 3.0) < 0.2 ? NETREP_IN_ACT3 | NETREP_IN_SWITCH : 0;
		return;
	}
	if (play.kind == NETREP_CHAR) {
		/* a while around, then to the nearest ship that stands still and no player has, and into it */
		play.acc.move[0] = t < 6.0 ? 1.0f : 0.5f;
		play.acc.rot[0] = (float)sin(t * 0.7) * 0.6f;
		if (t < 8.0 || play.bot == PLAY_BOT_WALK) {
			return;
		}
		cEntity *ship = Play_BotNearest(e, NETREP_SHIP, 0, 1);
		/* no free ship near after a while: the switch calls one (the sandbox) */
		if ((!ship || t > 20.0) && fmod(t, 2.0) < 0.2) {
			play.acc.buttons = NETREP_IN_ACT3 | NETREP_IN_SWITCH;
			return;
		}
		if (ship) {
			float dx = ship->pos.x - e->pos.x, dz = ship->pos.z - e->pos.z;
			float dyaw = remainderf(atan2f(-dx, -dz) - WChar(e)->view.y, M_2PI_F);
			play.acc.rot[0] = dyaw > 0.5f ? 1.0f : dyaw < -0.5f ? -1.0f : dyaw * 2.0f;
			play.acc.move[0] = fabsf(dyaw) < 0.6f ? 1.0f : 0.2f;
			if (dx * dx + dz * dz < PLAY_BOARD_RADIUS * PLAY_BOARD_RADIUS * 0.5f && fmod(t, 2.0) < 0.2) {
				play.acc.buttons = NETREP_IN_ACT3 | NETREP_IN_SWITCH;
			}
		}
		return;
	}
	/* the target of the weapon tests climbs a little and stays there */
	if (play.bot == PLAY_BOT_TARGET) {
		play.acc.move[2] = t < 4.0 ? 0.6f : 0.0f;
		play.acc.move[0] = Veh(e)->speed > 300.0f ? -1.0f : 0.0f;
		return;
	}
	/* after a while in the ship: slow down and get out (not while it tries all weapons, nor in the PvP modes) */
	if (t > 45.0 && !play.botCycle && !Arena_ClientOn()) {
		play.acc.move[0] = Veh(e)->speed > 500.0f ? -1.0f : 0.0f;
		if (Veh(e)->speed < PLAY_LEAVE_SPEED * 0.8f && fmod(t, 2.0) < 0.2) {
			play.acc.buttons = NETREP_IN_SWITCH;
		}
		return;
	}
	/* in the ship: fly up and around, turn to the nearest other player (SCRAP_PLAYBOT=npc: ship of no player) and
	 * fire when it is ahead */
	cEntity *best = Play_BotNearest(e, play.bot == PLAY_BOT_NPC ? NETREP_SHIP : 0, play.bot != PLAY_BOT_NPC,
		play.bot == PLAY_BOT_NPC ? 2 : 0);
	float bestD = best ? (best->pos.x - e->pos.x) * (best->pos.x - e->pos.x) + (best->pos.y - e->pos.y) *
		(best->pos.y - e->pos.y) + (best->pos.z - e->pos.z) * (best->pos.z - e->pos.z) : 0.0f;
	play.acc.move[0] = 0.6f;
	play.acc.move[2] = t < 6.0 ? 0.5f : 0.0f;
	/* the PvP modes: to the flag, the mail bag or its zone (include/scrap/arena.h); fire at a player ahead */
	float goal[3];
	if (Arena_BotGoal(goal)) {
		float gx = goal[0] - e->pos.x, gy = goal[1] + 600.0f - e->pos.y, gz = goal[2] - e->pos.z;
		float gyaw = remainderf(atan2f(-gx, -gz) - Obj(e)->ang.y, M_2PI_F);
		play.acc.rot[0] = gyaw > 0.6f ? 1.0f : gyaw < -0.6f ? -1.0f : gyaw / 0.6f;
		play.acc.move[2] = gy > 500.0f ? 0.8f : gy < -500.0f ? -0.8f : gy / 625.0f;
		play.acc.move[0] = fabsf(gyaw) < 0.5f ? 1.0f : 0.3f;
		if (best) {
			float byaw = remainderf(atan2f(-(best->pos.x - e->pos.x), -(best->pos.z - e->pos.z)) - Obj(e)->ang.y, M_2PI_F);
			play.acc.buttons = fabsf(byaw) < 0.15f && bestD < 8000.0f * 8000.0f ? NETREP_IN_ACT : 0;
		}
		play.acc.weapon = (uint8_t)Play_BotWeapon();
		return;
	}
	if (!best) {
		play.acc.rot[0] = 0.4f;
		return;
	}
	float dy = best->pos.y - e->pos.y;
	/* the pitch against the ship's own (an absolute one turned it on over the top) */
	float dyaw = NetPl_Aim(e, &best->pos, play.acc.rot, 1);
	/* closer than PLAY_BOT_KEEP it backs off (it crept on into its target and stayed pinned against it, bouncing:
	 * a fight of hundreds of collisions), not while it climbs from where it took off (back onto the parking box: it
	 * parked again) */
	play.acc.move[0] = bestD > 8000.0f * 8000.0f ? 0.8f : bestD < PLAY_BOT_KEEP * PLAY_BOT_KEEP && t > 8.0 ? -0.6f :
		0.1f;
	/* trying the weapons: stops about 4000 units away and fires in bursts of 1.5 s (the missiles fly at a release) */
	if (play.botCycle) {
		/* level with the target (the narrow aim cones of some weapons) */
		play.acc.move[2] = dy > 500.0f ? 0.8f : dy < -500.0f ? -0.8f : dy / 625.0f;
		if (bestD < 6000.0f * 6000.0f) {
			play.acc.move[0] = Veh(e)->speed > 200.0f ? -1.0f : 0.0f;
		}
	}
	if (fabsf(dyaw) < 0.15f && fmod(t, play.botCycle ? 2.0 : 3.0) < (play.botCycle ? 1.5 : 2.0)) {
		play.acc.buttons = NETREP_IN_ACT;
	}
	if (play.botCm && fabsf(dyaw) < 0.3f && fmod(t, 5.0) >= 3.5) {
		play.acc.buttons = NETREP_IN_ACT2;
	}
	if (fabsf(dyaw) < 0.3f && bestD < 8000.0f * 8000.0f) {
		play.botNear += 1.0 / NETREP_TICK_HZ;
	}
	play.acc.weapon = (uint8_t)Play_BotWeapon();
}

void Play_PreFrame(double now, double rtt, double rttVar, float loss) {
	if (play.wreck && (Plat_RealNs() - play.wreckNs > PLAY_WRECK_NS || World_FindEntity(play.wreckName))) {
		Play_WreckDrop();
	}
	if (play.dead && !play.e) {
		Play_DeathCam((float)(now - play.tickLocal));
		play.tickLocal = now;
	}
	PlayFlow_Frame(now);
	/* a parking's path of the server came: it plays on from the client's, the hand-over (the character) as without */
	if (play.flowPark && !NetScene_ClientOwnPathWaits()) {
		play.flowMade = 0;
		play.flowPark = 0;
	}
	if (play.flowMade && now - play.flowAt > PLAY_FLOW_SECS) {
		/* the server did not board (the use came to nothing there): the camera back */
		NetAudit_Name(NA_PREDICT, "pred.flow:", "cancel");
		Play_FlowEnd();
		Play_Camera();
	}
	if (!play.e || !Watch_ClockReady()) {
		return;
	}
	/* the controls of this frame's input (Watch_FrameInput runs this after the input update): read here, before the
	 * step, not in the entity's frame after it, so a press steps in the frame that saw it */
	float fdt = play.readNow > 0.0 && now > play.readNow ? (float)(now - play.readNow) : 0.0f;
	play.readNow = now;
	if (!play.bot && !g_HeadlessPlay && fdt > 0.0f) {
		if (play.kind == NETREP_SHIP) {
			cVehicleEntity_ReadControls(play.e, fdt);
		} else {
			cWalkCharEntity_ReadControls(play.e, fdt);
		}
		NetPl_Accumulate(play.e, &play.acc, fdt);
	}
	double want = Watch_InputTime(now, rtt, PLAY_LEAD + rttVar + (loss > 0.01f ? PLAY_LOSS_LEAD : 0.0));
	double tt = NetRepFollow_Step(&play.clock, want, play.clock.have ? now - play.clockNow : 0.0);
	play.clockNow = now;
	/* in slots (PLAY_STEPS a tick) */
	uint32_t slots = tt <= 0.0 ? 0 : (uint32_t)(tt * NETREP_TICK_HZ * PLAY_STEPS);
	uint32_t target = slots / PLAY_STEPS;
	if (!play.tick || target > play.tick + PLAY_MAX_CATCHUP * 4 || target + PLAY_MAX_CATCHUP * 4 < play.tick) {
		play.tick = target ? target - 1 : 0;
		play.half = 0;
	}
	for (int n = 0; play.tick * PLAY_STEPS + play.half < slots && (n < PLAY_MAX_CATCHUP * PLAY_STEPS || play.catchup);
		n++) {
		if (play.half) {
			Play_StepPart(play.tick + 1, 1);
			continue;
		}
		if (play.bot) {
			Play_Bot(now);
			if (play.botBoost && play.kind == NETREP_SHIP && fmod(now - play.botStart, 12.0) >= 3.0 &&
				fmod(now - play.botStart, 12.0) < 3.4) {
				play.acc.buttons |= NETREP_IN_BOOST;
			}
		}
		if (play.testTicks > 0) {
			play.acc.buttons |= play.testPress;
			play.testTicks--;
		}
		Play_Step(play.tick + 1, play.catchup && play.tick + 1 < target);
		play.tickLocal = now;
	}
	play.catchup = 0;
	play.shownMs = (uint32_t)(Watch_ShownTime() * 1000.0);
	if (play.e) {
		Play_DrawAt((float)(tt * NETREP_TICK_HZ * PLAY_STEPS - (double)(play.tick * PLAY_STEPS + play.half)));
	}
}

/* the hint of the switch key in the game's style (a language format with the key bound to it, on the message line):
 * on foot how to get into a ship, in a ship how to leave it; the first PLAY_HINTS times of each, not in the PvP
 * modes, where the key is the mode's help */
static void Play_Hint(void) {
	char text[256];
	nativeVal_t v;
	byte ship = play.kind == NETREP_SHIP;

	play.hintFor = play.made;
	if (g_HeadlessPlay || play.bot || Watch_ArenaWorld() || play.hints[ship] >= PLAY_HINTS) {
		return;
	}
	play.hints[ship]++;
	const char *key = Input_GetDefinedEntry(0, ship ? "Racer" : "Walk", "MissionInfo", "Kb", 0);
	Texts_Format(text, sizeof(text), ship ? "MP_HintLeave" : "MP_HintBoard", key ? key : "?");
	Native_SetStr(&v, text);
	Mode_MsgText(&v, Mode_Time() + PLAY_HINT_SECS);
	Native_Free(&v);
}

void Play_PostFrame(float dt) {
	(void)dt;
	if (play.e && play.started && play.hintFor != play.made) {
		Play_Hint();
	}
	Faction_ClientFrame();
	Coop_ClientFrame();
	Arena_ClientFrame();
}

int Play_TakeInputs(NetRepInput *in, int *n, uint32_t *shownMs) {
	if (!play.e || !play.pending || !play.tick) {
		return 0;
	}
	*n = 0;
	for (uint32_t t = play.tick; *n < NETREP_INPUT_REDUNDANCY && t > 0; t--) {
		const NetRepInput *x = NetRepPredHist_Input(&play.hist, t);
		if (!x) {
			break;
		}
		in[(*n)++] = *x;
	}
	*shownMs = play.shownMs;
	play.pending = 0;
	return *n > 0;
}

/* the weapon keys and the times of the next shots of a ship, kept across a replay: the replay fires nothing and
 * gives no presses or releases (WeaponManager.c sees no change of the keys) */
typedef struct PlayWeapKeep {
	byte fire, firePrev, cm, cmPrev;
	float fireStamp, cmStamp;
} PlayWeapKeep;

static void Play_KeepWeapons(cEntity *e, PlayWeapKeep *k, byte restore) {
	if (NetPl_Kind(e) != NETREP_SHIP) {
		return;
	}
	cVehicleControls *c = &Veh(e)->controls;
	cWeaponManager *w = &Veh(e)->weapons;
	if (restore) {
		c->fire = k->fire;
		c->firePrev = k->firePrev;
		c->cm = k->cm;
		c->cmPrev = k->cmPrev;
		w->fireStamp = k->fireStamp;
		w->cmStamp = k->cmStamp;
		return;
	}
	k->fire = c->fire;
	k->firePrev = c->firePrev;
	k->cm = c->cm;
	k->cmPrev = c->cmPrev;
	k->fireStamp = w->fireStamp;
	k->cmStamp = w->cmStamp;
	/* no key down and none before during the replay */
	c->firePrev = c->cmPrev = 0;
}

/* back to the state of tick with the server's (st: the snapshot's record of the first replication, own: the
 * rollback state of -mp2), then the inputs after it run again: actions and slots, the presentation off
 * (g_PlayReplaying), no weapon fires. A jump (the server moved the entity itself) is not smoothed. The size of the
 * correction of the present position */
static float Play_Rollback(uint32_t tick, const NetRepState *st, const NetRepOwn *own, byte jump, uint32_t *replayed) {
	cEntity *e = play.e;
	vec3_t before = play.truePos;
	NetRepInput part = play.input;
	PlayWeapKeep keep = { 0 };

	*replayed = 0;
	Play_KeepWeapons(e, &keep, 0);
	g_PlayReplaying = 1;
	NetPl_Restore(e, &play.motion[tick % NETREP_PRED]);
	if (own) {
		NetPl_OwnApply(e, own);
		play.own[tick % NETREP_PRED] = *own;
	} else {
		Play_SetState(e, st);
	}
	NetPl_Save(e, &play.motion[tick % NETREP_PRED]);
	for (uint32_t t = tick + 1; t <= play.tick; t++) {
		const NetRepInput *in = NetRepPredHist_Input(&play.hist, t);
		if (!in) {
			break;
		}
		NetRepInput x = *in;
		if (play.ahead != PLAY_AHEAD_NONE) {
			Watch_ProxiesAt((double)t / NETREP_TICK_HZ, play.aheadAlso);
		}
		NetPl_Step(e, &x, 1, 1);
		Watch_ProxiesBack();
		play.input = x;
		Play_Record(t);
		(*replayed)++;
	}
	/* and the first slot of the tick under way */
	if (play.half) {
		if (play.ahead != PLAY_AHEAD_NONE) {
			Watch_ProxiesAt(((double)play.tick + 0.5) / NETREP_TICK_HZ, play.aheadAlso);
		}
		NetPl_StepPart(e, &part, 1, 1, 0);
		Watch_ProxiesBack();
		play.input = part;
	} else {
		play.input.tick = play.tick;
	}
	g_PlayReplaying = 0;
	Play_KeepWeapons(e, &keep, 1);
	play.truePos = e->pos;
	float dx = before.x - play.truePos.x, dy = before.y - play.truePos.y, dz = before.z - play.truePos.z;
	if (!jump) {
		NetRepSmooth_Correct(&play.smooth, &before.x, &play.truePos.x);
	} else if (dx * dx + dy * dy + dz * dz > PLAY_CORRECT_MIN * PLAY_CORRECT_MIN) {
		/* a move of the server the prediction did not make: drawn there at once (one it made, a flow the client
		 * started itself, changes nothing drawn) */
		memset(play.smooth.off, 0, sizeof(play.smooth.off));
		play.drawn = play.prevDrawn = play.truePos;
	}
	e->pos = (vec3_t){ play.truePos.x + play.smooth.off[0], play.truePos.y + play.smooth.off[1],
		play.truePos.z + play.smooth.off[2] };
	return sqrtf(dx * dx + dy * dy + dz * dz);
}

/* a server state of the own entity: the error of the prediction of its tick, and the correction (-mp2: only the
 * error, the rollback state corrects, Play_OwnState) */
void Play_OwnUpdate(uint32_t tick, const NetRepState *st) {
	cEntity *e = play.e;
	float sp[3];

	if (!e) {
		return;
	}
	for (int k = 0; k < 3; k++) {
		sp[k] = NetRep_UPos(st->pos[k]);
	}
	play.lastServer = (vec3_t){ sp[0], sp[1], sp[2] };
	WLife(e)->life = st->life;
	Faction_EntityFlags(e, st->flags);
	float err = NetRepPredHist_Error(&play.hist, tick, sp);
	play.st.states++;
	if (err < 0.0f) {
		play.st.unknown++;
		return;
	}
	play.st.err[play.st.n++ % PLAY_ERRS] = err;
	if (g_Mp2) {
		return;
	}
	float corr = 0.0f;
	uint32_t replayed = 0;
	if (err > PLAY_CORRECT_MIN) {
		corr = Play_Rollback(tick, st, NULL, 0, &replayed);
		play.st.corr[play.st.nc++ % PLAY_ERRS] = corr;
		play.st.corrections++;
		play.corrTotal++;
		play.st.replayed += replayed;
	}
	if (play.log) {
		const NetRepPred *p = NetRepPredHist_Get(&play.hist, tick);
		fprintf(play.log, "%u,%d,%.2f,%.2f,%u,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%c\n", tick, play.kind, (double)err,
			(double)corr, replayed, (double)sp[0], (double)sp[1], (double)sp[2], p ? (double)p->pos[0] : 0.0,
			p ? (double)p->pos[1] : 0.0, p ? (double)p->pos[2] : 0.0, corr > 0.0f ? 'c' : '-');
	}
}

void Play_OwnState(const uint8_t *data, int size) {
	static const char *const why[NETPL_D_BITS] = { "pos", "vel", "ang", "act", "state", "move", "life" };
	NetRepOwn o;
	cEntity *e = play.e;

	if (!g_Mp2 || !e || !NetRep_ReadOwn(data, size, &o) || o.kind != NetPl_Kind(e)) {
		return;
	}
	const NetRepPred *p = NetRepPredHist_Get(&play.hist, o.tick);
	if (!p || o.tick > play.tick || play.own[o.tick % NETREP_PRED].tick != o.tick) {
		return;
	}
	/* the server moved the entity itself since the last state (a script, a test line): a jump, no correction; the
	 * first state of a new own entity hands it over from the snapshot it was made of (the flows of the scripts: a
	 * boarding, a possession, an arrival) */
	byte jump = play.haveMoved && o.moved != play.moved;
	byte handover = !play.haveMoved;
	play.moved = o.moved;
	play.haveMoved = 1;
	NetRepOwn mine = play.own[o.tick % NETREP_PRED];
	int d = jump ? 0 : NetPl_OwnDiff(&mine, &o);
	/* a state within the tolerances but not the same (the hand-over from the quantised snapshot, an angle the server
	 * keeps unwrapped): taken as well, not counted; the step is the same code on both sides, so the prediction stays
	 * equal after it (a difference left there grew in flight until it was a correction a few seconds later) */
	byte settle = !jump && !d && !NetPl_OwnSame(&mine, &o);
	if (!jump && !d && !settle) {
		return;
	}
	uint32_t replayed;
	float corr = Play_Rollback(o.tick, NULL, &o, jump, &replayed);
	/* what the state was taken as (the play log): jump, hand-over, life, effect, touch, correction */
	char as = 'c';
	play.st.replayed += replayed;
	if (settle) {
		play.settles++;
	} else if (jump) {
		as = 'j';
		play.jumps++;
		NetAudit_Name(NA_PREDICT, "pred.jump:", play.kind == NETREP_SHIP ? "ship" : "char");
	} else if (handover) {
		as = 'h';
		play.handovers++;
		NetAudit_Name(NA_PREDICT, "pred.handover:", play.kind == NETREP_SHIP ? "ship" : "char");
	} else {
		/* the server's damage is taken as it is (a hit the client could not know), not a correction, and with it what
		 * else differs in that tick (the hit's push), counted apart (pred.took:hit) */
		if (d & NETPL_D_LIFE) {
			as = 'l';
			play.corrBy[6]++;
			NetAudit_Name(NA_PREDICT, "pred.took:", d & ~NETPL_D_LIFE ? "hit" : "life");
			play.hits += (d & ~NETPL_D_LIFE) != 0;
		} else if (NetPl_OwnEffect(&mine, &o)) {
			/* a cloud or EMI the server's shot set (the own countermeasure's cloud the ship flies in): its effect, as a
			 * hit's, taken, counted apart */
			as = 'e';
			play.effects++;
			NetAudit_Name(NA_PREDICT, "pred.took:", "effect");
		} else if (o.flags & NETPL_OF_TOUCHED) {
			/* a collision with another ship, whose motion the server alone knows: its result taken (plan's Risks:
			 * the server confirms), counted apart */
			as = 't';
			play.touches++;
			NetAudit_Name(NA_PREDICT, "pred.took:", "touch");
		} else {
			play.st.corr[play.st.nc++ % PLAY_ERRS] = corr;
			play.st.corrections++;
			play.corrTotal++;
			for (int k = 0; k < NETPL_D_BITS; k++) {
				if (d & (1 << k)) {
					play.corrBy[k]++;
					NetAudit_Name(NA_PREDICT, "pred.corr:", why[k]);
				}
			}
		}
	}
	if (play.log && !settle) {
		fprintf(play.log, "%u,%d,%d,%.2f,%u,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%c\n", o.tick, play.kind, jump ? -1 : d,
			(double)corr, replayed, (double)o.f[0], (double)o.f[1], (double)o.f[2], (double)p->pos[0],
			(double)p->pos[1], (double)p->pos[2], as);
		/* the values that differ: index server/client, the flags and layers */
		fprintf(play.log, "#");
		for (int k = 0; k < o.nf && k < mine.nf; k++) {
			if (o.f[k] != mine.f[k]) {
				fprintf(play.log, " %d:%g/%g", k, (double)o.f[k], (double)mine.f[k]);
			}
		}
		fprintf(play.log, " flags %x/%x act %u.%u.%u.%u/%u.%u.%u.%u def %u/%u\n", o.flags, mine.flags, o.act[0], o.act[1],
			o.act[2], o.act[3], mine.act[0], mine.act[1], mine.act[2], mine.act[3], o.defLoop, mine.defLoop);
		fflush(play.log);
	}
}

static int Play_CmpF(const void *a, const void *b) {
	float x = *(const float *)a, y = *(const float *)b;
	return x < y ? -1 : x > y;
}

/* the percentiles 50, 95, 99 and the maximum of the first n of v */
static void Play_Pct(const float *v, uint32_t n, float *out) {
	static float tmp[PLAY_ERRS];
	n = n > PLAY_ERRS ? PLAY_ERRS : n;
	memcpy(tmp, v, n * sizeof(float));
	qsort(tmp, n, sizeof(float), Play_CmpF);
	out[0] = n ? tmp[n / 2] : 0.0f;
	out[1] = n ? tmp[n * 95 / 100] : 0.0f;
	out[2] = n ? tmp[n * 99 / 100] : 0.0f;
	out[3] = n ? tmp[n - 1] : 0.0f;
}

void Play_Switch(void) {
	if (play.e) {
		play.acc.buttons |= NETREP_IN_SWITCH;
	}
}

uint32_t Play_Corrections(void) {
	return play.corrTotal;
}

void Play_Status(void) {
	float e[4], c[4];
	if (play.slot < 0) {
		return;
	}
	Play_Pct(play.st.err, play.st.n, e);
	Play_Pct(play.st.corr, play.st.nc, c);
	Con_Printf("play: slot %d kind %d tick %u, %u states (%u without a prediction), error p50 %.2f p95 %.2f p99 %.2f "
		"max %.1f, %u corrections p50 %.2f p95 %.2f p99 %.2f max %.1f, %u ticks run again\n", play.slot, play.kind,
		play.tick, play.st.states, play.st.unknown, (double)e[0], (double)e[1], (double)e[2], (double)e[3],
		play.st.corrections, (double)c[0], (double)c[1], (double)c[2], (double)c[3], play.st.replayed);
	if (g_Mp2) {
		Con_Printf("play: -mp2 corrections by pos %u vel %u ang %u act %u state %u move %u, life taken %u (%u with a "
			"push), %u after a collision with a ship, %u with a cloud or EMI, %u jumps, %u handovers, %u settled\n",
			play.corrBy[0], play.corrBy[1], play.corrBy[2], play.corrBy[3], play.corrBy[4], play.corrBy[5], play.corrBy[6],
			play.hits, play.touches, play.effects, play.jumps, play.handovers, play.settles);
	}
}

byte Play_TestPress(const char *name, int ticks) {
	static const struct { const char *name; uint16_t b; } btn[] = { { "act", NETREP_IN_ACT }, { "act2", NETREP_IN_ACT2 },
		{ "act3", NETREP_IN_ACT3 }, { "use", NETREP_IN_ACT3 }, { "boost", NETREP_IN_BOOST } };
	for (size_t k = 0; k < sizeof(btn) / sizeof(btn[0]); k++) {
		if (!strcmp(name, btn[k].name)) {
			play.testPress = btn[k].b;
			play.testTicks = ticks > 0 ? ticks : 6;
			return 1;
		}
	}
	return 0;
}

void Play_Reset(void) {
	Play_WreckDrop();
	Play_OwnRemove();
	NetRepFollow_Init(&play.clock, PLAY_CLOCK_JUMP);
	play.half = 0;
	play.slot = -1;
	play.player = -1;
	play.started = 0;
	play.haveStatus = 0;
	play.pending = 0;
	play.cam = NULL;
	PlayFlow_Reset();
}

void Play_Close(void) {
	Play_Status();
	if (play.log) {
		fclose(play.log);
		play.log = NULL;
	}
}
