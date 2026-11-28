/*
 * Logic/IntPolice.cpp of the game: cAICtrl (include/scrap/logic.h), the AI control of the indoor police at
 * &g_pWorld->logic.aiCtrl ("cIntPoliceLogic" in its debug texts). Every 0.5 s it updates the sentinels and the gears: the
 * first sentinel that sees the player accuses it, the others go back; a sentinel watches a place, the nearest
 * free gear attacks a target in view (else the nearer police fuses into a gear: the action Fusion, the script
 * CreateGear makes the gear "Gear" + the number of the police). Without the alarm two visible police fuse and the
 * gears fight each other (PoliceLogicBelligerant in percent). The lists "Sentinel" and "Gear" make the logics.
 */
#include <string.h>

#include "scrap/chartype.h"
#include "scrap/game.h"
#include "scrap/scrapcollision.h"
#include "scrap/scrapmodel.h"
#include "scrap/viewers.h"
#include "scrap/weapons.h"
#include "scrap/staticinit.h"
#include "scrap/faction.h"
#include "scrap/players.h"

#define g_CreatePolice (((cPy_Function *)&GVar_CreatePolice.func))	/* (name, x, y, z) */
#define g_CreateGear (((cPy_Function *)&GVar_CreateGear.func))	/* (name, x, y, z) */
#define g_PoliceLogicBelligerant (GVar_PoliceLogicBelligerant.value.i)
#define g_SentinelNextGotoTime (GVar_SentinelNextGotoTime.value.f)
static cGVar GVar_SentinelNextGotoTime;
static cGVar GVar_PoliceLogicBelligerant;
static cGVarFunction GVar_CreatePolice;
static cGVarFunction GVar_CreateGear;

/* defined further down or in another file without a header */
static void *AICtrl_MakeGearLogic(cEntity *e);
static void *AICtrl_MakeSentinelLogic(cEntity *e);
static void AICtrl_SentinelDeath(cAbstractFile *params);


/* the AI of the character may act */
static inline byte AICtrl_AIActive(cAIChar *ai) {
	return AIChar_GetRepos(ai);
}

/* the sentinel logic: the accuse (no other sentinel accuses) and the think */
static inline byte AICtrl_SentinelAccuses(cBaseLocalLogic *l) {
	return cSentinelLocalLogic_Seen((cSentinelLocalLogic *)l);
}

static inline void AICtrl_SentinelUpdate(cBaseLocalLogic *l, float dt, byte other) {
	cSentinelLocalLogic_Think((cSentinelLocalLogic *)l, dt, other);
}

/* prefix and the rest of a name, like "Gear" and the number of "Police01" (the original copies unbounded) */
static void AICtrl_Rename(char *buf, const char *prefix, const char *rest) {
	int i = 0;

	for (; prefix[i]; i++) {
		buf[i] = prefix[i];
	}
	for (; *rest && i < 0x7f; rest++) {
		buf[i++] = *rest;
	}
	buf[i] = 0;
}

static inline cEntity *AICtrl_Model(cEntity *e) {
	return (cEntity *)Obj_GetModel(e);
}

void *AICtrl_ctor(void *ctrl) {
	cAICtrl *self = ctrl;

	self->watch.target = NULL;
	self->watch.data = NULL;
	self->watch.next = &self->watch;
	self->watch.prev = &self->watch;
	self->sentinels = NULL;
	self->gears = NULL;
	self->alarm = 0;
	self->lastUsr = NULL;
	self->timer = 0.0f;
	self->sameChar = 0;
	self->notDefChar = 0;
	self->alerted = 0;
	self->accusing = 0;
	self->alarmOn = 0;
	self->usr = NULL;
	self->watch.data = self;
	self->watchTime = 0.0f;
	self->attacking = 0;
	self->level = -1;
	cPy_Function_Clear(g_CreateGear);
	cPy_Function_Clear(g_CreatePolice);
	g_PoliceLogicBelligerant = 0;
	self->chased = 0;
	return self;
}

void AICtrl_dtor(void *ctrl) {
	Nto1Node_Done(&((cAICtrl *)ctrl)->watch);
}

/* two visible police of the second GenChar list fuse into gears that fight each other, else two free visible
 * gears fight */
static byte AICtrl_CanFuse(void *ctrl, cEntity *e);
static byte AICtrl_Fuse(void *ctrl, cEntity *police, cEntity **out);
static void AICtrl_Belligerant(void *ctrl) {
	cAICtrl *self = ctrl;
	cEntity *first = NULL, *second = NULL;
	Nto1Node *n;

	for (n = Logic_ListFirst(g_pWorld->logic.genChars.police); n; n = Logic_ListNext(n)) {
		cEntity *e = n->data;
		if (Viewers_SeesModel((CGameModel *)AICtrl_Model(e))) {
			if (first) {
				second = e;
			} else {
				first = e;
			}
		}
	}
	if (first && second && AICtrl_CanFuse(self, first) && AICtrl_CanFuse(self, second)) {
		cEntity *g1 = NULL, *g2 = NULL;
		AICtrl_Fuse(self, first, &g1);
		AICtrl_Fuse(self, second, &g2);
		if (g1 && g2) {
			cLocalLogic *l1 = g1->lLogic, *l2 = g2->lLogic;
			if (l1 && l2) {
				Logic_SetState(l1, GENCHAR_ACCUSE, g2);
				Logic_SetState(l2, GENCHAR_ACCUSE, g1);
				return;
			}
		}
	}
	cBaseLocalLogic *fl = NULL, *sl = NULL;
	first = NULL;
	second = NULL;
	for (n = Logic_ListFirst(self->gears); n; n = Logic_ListNext(n)) {
		cEntity *e = n->data;
		if (!Viewers_SeesModel((CGameModel *)AICtrl_Model(e))) {
			continue;
		}
		cBaseLocalLogic *l = e->lLogic;
		if (l->idle || l->alwaysLock || l->busy || Obj(e)->radarShow || l->state == 1 || l->state == 2) {
			continue;
		}
		if (first) {
			second = e;
			sl = l;
		} else {
			first = e;
			fl = l;
		}
	}
	if (first && second) {
		Logic_SetState(fl, GENCHAR_ACCUSE, second);
		Logic_SetState(sl, GENCHAR_ACCUSE, first);
	}
}

/* the police e may become a gear (the gear "Gear" + the name after "Police" does not exist) */
static byte AICtrl_CanFuse(void *ctrl, cEntity *e) {
	char name[0x80];
	vec3_t t, c;
	cEntity *hit;

	(void)ctrl;
	if (!e || !Entity_IsType(e, TYEN_WALKCHAR) || WChar(e)->wl.life <= 0 || strcmp(Logic_TypeName(e),
		"Police")) {
		return 0;
	}
	cBaseLocalLogic *l = (cBaseLocalLogic *)Logic_GetLocalLogic(e);
	if (!l || !AICtrl_AIActive(Entity_GetAI(e)) || l->busy) {
		return 0;
	}
	int st = l->state;
	if (st < 0 || (st > 2 && st != 6)) {
		return 0;
	}
	AICtrl_Rename(name, "Gear", e->name + 6);
	if (World_FindEntity(name)) {
		return 0;
	}
	const vec3_t *p = Entity_GetPos(e, &t);
	c.x = p->x + 0.0f;
	c.y = p->y + 145.0f;
	c.z = p->z + 0.0f;
	if (Engine_TestSphere(&c, &c, 180.0f, NULL, NULL)) {
		return 0;
	}
	return !cWorld_TestSphereEntities(g_pWorld, e, 0x10, &c, 180.0f, &hit, 1, 0);
}

/* the gear may become a police again: no police of its number */
static byte AICtrl_CanBePolice(void *ctrl, cEntity *e) {
	char name[0x80];

	(void)ctrl;
	if (!e || !Entity_IsType(e, TYEN_WALKCHAR) || WChar(e)->wl.life <= 0 || strcmp(Logic_TypeName(e),
		"Gear")) {
		return 0;
	}
	AICtrl_Rename(name, "Police", e->name + 4);
	return !World_FindEntity(name);
}

/* the script CreatePolice (name, position) makes the police, the gear goes */
byte AICtrl_GearToPolice(void *ctrl, cEntity *gear) {
	char name[0x80];
	vec3_t t;

	if (!AICtrl_CanBePolice(ctrl, gear)) {
		return 0;
	}
	AICtrl_Rename(name, "Police", gear->name + 4);
	cPy_Function_AddParamS(g_CreatePolice, name);
	cPy_Function_AddParamF(g_CreatePolice, Entity_GetPos(gear, &t)->x);
	cPy_Function_AddParamF(g_CreatePolice, Entity_GetPos(gear, &t)->y);
	cPy_Function_AddParamF(g_CreatePolice, Entity_GetPos(gear, &t)->z);
	cPy_Function_Execute(g_CreatePolice, 0);
	(void)World_FindEntity(name);
	cEntity_Del(gear);
	return 1;
}

static void AICtrl_UpdateSentinels(void *ctrl);
static void AICtrl_UpdateGears(void *ctrl);

/* the alarm state of the current player and the voices of the gear nearest to it ("Chase" at random with the alarm,
 * "Abort" after it); alarm and chased: that player's flags of the think before. 0 without a player */
static byte AICtrl_Voices(cAICtrl *self, byte *alarm, byte *chased) {
	vec3_t t;

	self->alarmOn = Players_CurAlarm()->on;
	self->usr = Players_Any();
	self->sameChar = self->alarmOn && !strcmp(Players_CurAlarm()->lastChars, Players_CurAlarm()->chars);
	self->notDefChar = cString_CmpStr(g_UsrDefChar, Players_CurAlarm()->chars) != 0 && !Faction_Uniform(Players_CurAlarm()->chars);
	if (!self->usr) {
		return 0;
	}
	if (!self->alarmOn) {
		if (*alarm) {
			*chased = 1;
		}
	} else {
		if ((float)(Weap_Rand01() * 4.5 - 3.5) > 0.0f) {
			cEntity *g = cEntityList_Nearest(self->gears, Entity_GetPos(self->usr, &t), NULL, NULL);
			if (g) {
				Sound_PlayVoice(g->name, "Chase", NULL, 1);
			}
		}
		*chased = 0;
	}
	if (*chased) {
		cEntity *g = cEntityList_Nearest(self->gears, Entity_GetPos(self->usr, &t), NULL, NULL);
		if (!g) {
			g = cEntityList_Nearest(g_pWorld->logic.genChars.police, Entity_GetPos(self->usr, &t), NULL,
				NULL);
		}
		if (g && Sound_PlayVoice(g->name, "Abort", NULL, 1)) {
			*chased = 0;
		}
	}
	return 1;
}

/* the instance: the alarm flags of AICtrl_Voices per player */
static byte g_AICtrlAlarm[PLAYERS_MAX], g_AICtrlChased[PLAYERS_MAX];

/* the alarm state and the voices (on the instance for each player in turn), the sentinels and the gears */
static void AICtrl_Think(void *ctrl) {
	cAICtrl *self = ctrl;

	self->level = -1;
	Players_LevelReset(PLAYERS_LV_AI);
	if (Net_Side() == NET_INSTANCE) {
		for (int i = 0; i < PLAYERS_MAX; i++) {
			if (Players_Get(i)) {
				int was = Players_Enter(i);
				AICtrl_Voices(self, &g_AICtrlAlarm[i], &g_AICtrlChased[i]);
				g_AICtrlAlarm[i] = self->alarmOn;
				Players_Leave(was);
			}
		}
		AICtrl_UpdateSentinels(self);
		AICtrl_UpdateGears(self);
		return;
	}
	if (!AICtrl_Voices(self, &self->alarm, &self->chased)) {
		return;
	}
	AICtrl_UpdateSentinels(self);
	AICtrl_UpdateGears(self);
	self->alarm = self->alarmOn;
	self->lastUsr = self->usr;
}

/* the police becomes a gear (into *gear, may be NULL); 0 if it may not */
static byte AICtrl_Fuse(void *ctrl, cEntity *police, cEntity **out) {
	char name[0x80];
	vec3_t t;
	cObjEntity *o = (cObjEntity *)police;

	if (out) {
		*out = NULL;
	}
	if (!AICtrl_CanFuse(ctrl, police)) {
		return 0;
	}
	cActCtrl_Play(ChType_ActCtrl(police), "Fusion", 1, 1.0f);
	o->move.movePos = *Entity_GetPos(police, &t);
	o->move.moveAng = *Obj_GetAng(police, &t);
	cObjMove_SetTime(&o->move, 0.01f);
	cEntity_CollisionOff(police);
	cPrimitive_SetSize(&WChar(police)->wl.prim, 0.0f);
	*(uint16_t *)&WChar(police)->wl.arrow.canUse = 0;
	WChar(police)->wl.god = 1;
	AICtrl_Rename(name, "Gear", police->name + 6);
	cPy_Function_AddParamS(g_CreateGear, name);
	cPy_Function_AddParamF(g_CreateGear, Entity_GetPos(police, &t)->x);
	cPy_Function_AddParamF(g_CreateGear, Entity_GetPos(police, &t)->y);
	cPy_Function_AddParamF(g_CreateGear, Entity_GetPos(police, &t)->z);
	cPy_Function_Execute(g_CreateGear, 0);
	cEntity *gear = World_FindEntity(name);
	CHECK(gear);
	CHECK(Entity_IsType(gear, TYEN_WALKCHAR));
	Obj_SetEffect(gear, MODEL_EFFECT_FADE);
	Obj_SetEffectParam(gear, 0, 1.0f);
	Obj_SetAng(gear, Obj_GetAng(police, &t));
	cActCtrl_Play(ChType_ActCtrl(gear), "PostFusion", 1, 1.0f);
	cTimer_SetSpeedChecked(&Obj(gear)->timer, 0.001f);
	WChar(gear)->wl.god = 1;
	if (out) {
		*out = gear;
	}
	return 1;
}

/* the nearest gear with a free line attacks the visible target (not with seen 1 behind a wall); a nearer police
 * fuses into a gear instead; the bishops of the third list attack a player near them (BishopAttackOnAlarm) */
void AICtrl_GearAttack(void *ctrl, cEntity *target, int seen) {
	cAICtrl *self = ctrl;
	vec3_t t1, t2, t3;
	float d1, d2, d;

	if (self->attacking < 2 && AICtrl_Model(target) && Viewers_SeesModel((CGameModel *)AICtrl_Model(target))) {
		cEntity *gear = cEntityList_Nearest(self->gears, Entity_GetPos(target, &t1), target, &d1);
		byte free = 0;
		if (gear) {
			const vec3_t *tp = Entity_GetPos(target, &t2);
			if (!Engine_TestLine(Entity_GetPos(gear, &t3), tp, NULL, NULL)) {
				free = 1;
				goto call;
			}
		}
		cEntity *police = cEntityList_Nearest(g_pWorld->logic.genChars.police, Entity_GetPos(target, &t3),
			target, &d2);
		if (d1 > d2) {
			if (police) {
				AICtrl_Fuse(self, police, NULL);
			}
			goto bishops;
		}
call:
		if (gear && (!(byte)seen || free) && cGearLocalLogic_Call(gear->lLogic, target)) {
			Con_Debugf("cIntPoliceLogic : Gear:'%s' Attack '%s'\n", gear->name, target->name);
		}
	}
bishops:
	if (g_BishopAttackOnAlarm && target && Players_Is(target)) {
		cEntity *b = cEntityList_Nearest(g_pWorld->logic.genChars.bishops, Entity_GetPos(target, &t1),
			target, &d);
		cBaseLocalLogic *l;
		if (b && (l = (cBaseLocalLogic *)Logic_GetLocalLogic(b)) && l->state != GENCHAR_ATTACK && 3000.0f > d) {
			Logic_SetState(l, GENCHAR_ATTACK, target);
		}
	}
}

/* the gears update with 0.5 s, then the ones in state 1 or 2 are counted */
static void AICtrl_UpdateGears(void *ctrl) {
	cAICtrl *self = ctrl;
	Nto1Node *n;
	cEntity *run = Players_Run(NULL);

	for (n = Logic_ListFirst(self->gears); n; n = Logic_ListNext(n)) {
		cLocalLogic *l = Logic_GetLocalLogic(n->data);
		/* the instance: each gear for the player it reacts to (the resolver of include/scrap/players.h) */
		Players_Run(n->data);
		Logic_Update(l, 0.5f);
	}
	Players_Run(run);
	self->attacking = 0;
	for (n = Logic_ListFirst(self->gears); n; n = Logic_ListNext(n)) {
		cBaseLocalLogic *l = (cBaseLocalLogic *)Logic_GetLocalLogic(n->data);
		if ((unsigned)(l->state - 1) < 2) {
			self->attacking++;
		}
	}
}

void AICtrl_Init(void *ctrl) {
	cAICtrl *self = ctrl;

	self->sentinels = cWorld_NewEntityList(g_pWorld, "Sentinel");
	self->sentinels->func = (int (*)(void))(void *)AICtrl_MakeSentinelLogic;
	cPy_Function_SetNative(&self->sentinels->onDeath, (nativefunc_t)AICtrl_SentinelDeath);
	self->gears = cWorld_NewEntityList(g_pWorld, "Gear");
	self->gears->func = (int (*)(void))(void *)AICtrl_MakeGearLogic;
}

/* the script C function Police2GearEnd (name, event, float): the gear of the police is done, the police goes */
static void AICtrl_Police2GearEnd(cAbstractFile *params) {
	char name[0x80], event[0x80], gname[0x80];
	float f;

	cAbstractFile_ReadString(params, name, sizeof(name));
	cAbstractFile_ReadString(params, event, sizeof(event));
	VFile_Read(params, &f, 4);
	cEntity *poli = World_FindEntity(name);
	if (!poli) {
		Con_Bluef("ERROR!:Police2GearEnd('%s','%s',%f):\n\tEntity Not found!\n", name, event, (double)f);
		return;
	}
	CHECK(Entity_IsType(poli, TYEN_WALKCHAR));
	AICtrl_Rename(gname, "Gear", poli->name + 6);
	cEntity *gear = World_FindEntity(gname);
	CHECK(gear);
	Obj_SetEffect(gear, MODEL_EFFECT_NONE);
	Obj_SetEffectParam(gear, 0, 0.0f);
	cTimer_SetSpeedChecked(&Obj(gear)->timer, 1.0f);
	WChar(gear)->wl.god = 0;
	cEntity_Del(poli);
}

/* the watching sentinel, else the one nearest to pos, goes to watch it (not while it accuses or attacks);
 * SentinelNextGotoTime before the next */
void AICtrl_SendSentinelToWatch(void *ctrl, const vec3_t *pos) {
	cAICtrl *self = ctrl;

	if (!(0.0f >= self->watchTime)) {
		return;
	}
	cEntity *s = self->watch.target;
	if (!s) {
		s = cEntityList_Nearest(self->sentinels, pos, NULL, NULL);
	}
	cBaseLocalLogic *l = (cBaseLocalLogic *)Logic_GetLocalLogic(s);
	if (l && (l->state < 2 || l->state > 4)) {
		Con_Debugf("Sending %s to search the area.\n", l->parent->name);
		self->watchTime = g_SentinelNextGotoTime;
		cSentinelLocalLogic_Watch(l, pos);
	}
}

/* the sentinels update with 0.5 s; the watch link goes to the one in state 5, the first that accuses sends the
 * others back */
static void AICtrl_UpdateSentinels(void *ctrl) {
	cAICtrl *self = ctrl;
	cBaseLocalLogic *found = NULL;
	Nto1Node *n;
	Nto1Node *w = &self->watch;
	cEntity *run = Players_Run(NULL);

	self->alerted = 0;
	self->accusing = 0;
	CHECK(w->data);
	Nto1Node_Unlink(w);
	for (n = Logic_ListFirst(self->sentinels); n; n = Logic_ListNext(n)) {
		cBaseLocalLogic *l = (cBaseLocalLogic *)Logic_GetLocalLogic(n->data);
		Players_Run(n->data);
		AICtrl_SentinelUpdate(l, 0.5f, found != NULL);
		if (l->state == SENTINEL_WATCH) {
			cEntity *e = n->data;
			CHECK(w->data);
			Nto1Node_Unlink(w);
			Nto1Node *h = &e->links;
			w->target = h->target;
			w->next = h->next;
			w->prev = h;
			h->next->prev = w;
			h->next = w;
		} else if (l->state == SENTINEL_ACCUSE_NPC) {
			self->alerted = 1;
		}
		if (AICtrl_SentinelAccuses(l) && !found) {
			self->accusing = 1;
			found = l;
		}
	}
	Players_Run(run);
	float wt = self->watchTime - 0.5f;
	self->watchTime = wt;
	if (0.0f >= wt) {
		self->watchTime = 0.0f;
	}
	if (!found) {
		return;
	}
	self->watchTime = g_SentinelNextGotoTime;
	cBaseLocalLogic *lw = (cBaseLocalLogic *)Logic_GetLocalLogic(w->target);
	if (lw && lw != found) {
		cSentinelLocalLogic_Return(lw);
		Nto1Node_UnlinkChecked(w);
	}
	for (n = Logic_ListFirst(self->sentinels); n; n = Logic_ListNext(n)) {
		cBaseLocalLogic *l = (cBaseLocalLogic *)Logic_GetLocalLogic(n->data);
		if (found != l && (unsigned)(l->state - 2) <= 2) {
			cSentinelLocalLogic_Return(l);
		}
	}
}

/* with the alarm the sentinel nearest to the player accuses it (check: with a free line only) */
byte AICtrl_SendAccuser(void *ctrl, byte check) {
	cAICtrl *self = ctrl;
	vec3_t t, t2, t3;

	if (!Players_CurAlarm()->on) {
		return 0;
	}
	cEntity *usr = Players_Any();
	if (!usr || !Entity_IsType(usr, TYEN_WALKCHAR)) {
		return 0;
	}
	cBaseLocalLogic *l = (cBaseLocalLogic *)Logic_GetLocalLogic(
		cEntityList_Nearest(self->sentinels, Entity_GetPos(usr, &t), NULL, NULL));
	if (!l) {
		return 0;
	}
	if (check) {
		cEntity *s = l->parent;
		const vec3_t *up = Entity_GetPos(usr, &t2);
		if (Engine_TestLine(Entity_GetPos(s, &t3), up, NULL, NULL)) {
			return 0;
		}
	}
	if (l->state == GENCHAR_ACCUSE || self->accusing) {
		return 0;
	}
	Con_Debugf("Sending %s to acuse the main character.\n", l->parent->name);
	Logic_SetState(l, GENCHAR_ACCUSE, usr);
	return 1;
}

void AICtrl_SendSentinelToNPC(void *ctrl, cEntity *e) {
	cAICtrl *self = ctrl;
	vec3_t t, t2, t3;

	if (!cEntityList_GetFirst((cEntityList *)self->sentinels) || self->alerted || Players_CurAlarm()->on) {
		return;
	}
	if (Entity_IsType(e, TYEN_WALKCHAR) &&
		(!strcmp(Logic_TypeName(e), "Gear") || !strcmp(Logic_TypeName(e), "Sentinel"))) {
		return;
	}
	if (!Logic_GetLocalLogic(e)) {
		return;
	}
	float d = Viewers_MinDistSq(Entity_GetPos(e, &t));
	if (!(g_SentinelAbortyNPCAttDist * g_SentinelAbortyNPCAttDist > d)) {
		return;
	}
	cBaseLocalLogic *s = (cBaseLocalLogic *)Logic_GetLocalLogic(
		cEntityList_Nearest(self->sentinels, Entity_GetPos(e, &t), e, NULL));
	if (s->state == 6) {
		return;
	}
	cEntity *sp = s->parent;
	const vec3_t *ep = Entity_GetPos(e, &t2);
	if (!Engine_TestLine(Entity_GetPos(sp, &t3), ep, NULL, NULL)) {
		Logic_SetState(s, SENTINEL_ACCUSE_NPC, e);
	}
}

void AICtrl_RaiseLevel(void *ctrl, int level) {
	cAICtrl *self = ctrl;

	Players_LevelRaise(PLAYERS_LV_AI, level);
	if (self->level < level) {
		self->level = level;
	}
}

/* every 0.5 s the think; without the alarm the fights (PoliceLogicBelligerant percent) */
void AICtrl_Update(void *ctrl, float dt) {
	cAICtrl *self = ctrl;
	float t = dt + self->timer;

	self->timer = t;
	if (0.5f >= t) {
		return;
	}
	self->timer = 0.0f;
	AICtrl_Think(self);
	/* the instance: no fights while some player is wanted */
	if (!(Net_Side() == NET_INSTANCE ? Players_SomeWanted() : Players_CurAlarm()->on)) {
		float r = (float)(Weap_Rand01() * 99.0 + 1.0);
		if ((float)g_PoliceLogicBelligerant > r) {
			AICtrl_Belligerant(self);
		}
	}
}

void AICtrl_GearsChase(void *ctrl, cEntity *e) {
	cAICtrl *self = ctrl;
	byte found = 0;

	for (Nto1Node *n = Logic_ListFirst(self->gears); n; n = Logic_ListNext(n)) {
		if (n->data == e) {
			continue;
		}
		cBaseLocalLogic *l = (cBaseLocalLogic *)Logic_GetLocalLogic(n->data);
		if (l->state != 1 && l->state != 2) {
			continue;
		}
		cEntity *t = l->target.target;
		if (Players_Is(t)) {
			Logic_SetState(l, l->state, e);
			found = 1;
		}
	}
	if (!found) {
		AICtrl_GearAttack(self, e, 0);
	}
}

/* the makers of the logics of the lists "Gear" and "Sentinel" (cEntityListData.func) */
static void *AICtrl_MakeGearLogic(cEntity *e) {
	void *m = operator_new(sizeof(cGearLocalLogic));

	return m ? cGearLocalLogic_ctor(m, e) : NULL;
}

static void *AICtrl_MakeSentinelLogic(cEntity *e) {
	void *m = operator_new(sizeof(cSentinelLocalLogic));

	return m ? cSentinelLocalLogic_ctor(m, e) : NULL;
}

/* the death native of the list "Sentinel": it leaves the list, a sentinel goes to watch the place at once */
static void AICtrl_SentinelDeath(cAbstractFile *params) {
	char name[0x80];
	vec3_t t;

	cAbstractFile_ReadString(params, name, sizeof(name));
	cEntity *v = ChType_CheckChar(name);
	cEntity_SetList(v, NULL);
	const vec3_t *p = Entity_GetPos(v, &t);
	g_pWorld->logic.aiCtrl.watchTime = 0.0f;
	AICtrl_SendSentinelToWatch(&g_pWorld->logic.aiCtrl, p);
}

static cGVarFunction GVar_CreatePolice;
static cGVar GVar_PoliceLogicBelligerant;
static cGVarFunction GVar_CreateGear;
static cGVar GVar_SentinelNextGotoTime;
cGVar GVar_SentinelAbortyNPCAttDist;
static cPy_NativeFunc NativeFunc_Police2GearEnd;

/* the dynamic initializers of the globals here, run in the order of src/standalone/crtxc.inc */
FINI_CALL(Fini_GVar_CreateGear, &GVar_CreateGear.func, cPy_Function_dtor)
INIT_GVAR_FUNCTION(Init_GVar_CreateGear, Fini_GVar_CreateGear, &GVar_CreateGear, "CreateGear", 0, "This function is called if we need a Gear", "")
FINI_CALL(Fini_GVar_CreatePolice, &GVar_CreatePolice.func, cPy_Function_dtor)
INIT_GVAR_FUNCTION(Init_GVar_CreatePolice, Fini_GVar_CreatePolice, &GVar_CreatePolice, "CreatePolice", 0, "This function is called if we need a Police", "")
INIT_GVAR_INT(Init_GVar_PoliceLogicBelligerant, &GVar_PoliceLogicBelligerant, "PoliceLogicBelligerant", 0, "Must Be Initialized as 1 if Police Map", 0)
INIT_GVAR_FLOAT(Init_GVar_SentinelNextGotoTime, &GVar_SentinelNextGotoTime, "SentinelNextGotoTime", 0, "Sentinel time between goto orders.", 5.0f)
INIT_GVAR_FLOAT(Init_GVar_SentinelAbortyNPCAttDist, &GVar_SentinelAbortyNPCAttDist, "SentinelAbortyNPCAttDist", 0, "At this distance, if not seen will abort the NPC attack", 4000.0f)
INIT_NATIVE_FUNC(Init_NativeFunc_Police2GearEnd, &NativeFunc_Police2GearEnd, "Police2GearEnd", AICtrl_Police2GearEnd)
