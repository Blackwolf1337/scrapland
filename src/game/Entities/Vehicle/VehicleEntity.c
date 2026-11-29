/*
 * cVehicleEntity, the ships and the traffic, see include/scrap/vehicleentity.h.
 */
#include <string.h>

#include "scrap/aivehicle.h"
#include "scrap/game.h"
#include "scrap/gvar.h"
#include "scrap/ai.h"
#include "scrap/autoaim.h"
#include "scrap/camcontrol.h"
#include "scrap/console.h"
#include "scrap/coop.h"
#include "scrap/crt.h"
#include "scrap/doors.h"
#include "scrap/embeddedfxvehicle.h"
#include "scrap/global.h"
#include "scrap/mathlib.h"
#include "scrap/primitive.h"
#include "scrap/scoreritems.h"
#include "scrap/missileentity.h"
#include "scrap/play.h"
#include "scrap/repent.h"
#include "scrap/players.h"
#include "scrap/vehiclemotors.h"
#include "scrap/vehicletraffic.h"
#include "scrap/vehicleentity.h"
#include "scrap/viewers.h"
#include "scrap/weapons.h"
#include "scrap/weaps2.h"
#include "scrap/world.h"
#include "scrap/staticinit.h"

#define CVEHICLEENTITY_VFTABLE (&cVehicleEntity_vftable.base.base)
static const cWithLifeEntityVtbl cVehicleEntity_vftable;
#define VEH_CLASSNAME "Car"
#define CAIVEHICLE_SIZE sizeof(cAIVehicle)
#define CEMBEDDEDFXVEHICLE_SIZE 0x1b0

#define VEH_DEG_PER_RAD_NUM 180.0				/* the doubles 0x3a3700 */
#define VEH_DEG_PER_RAD_DEN 3.141592653589793

CGameModel *CGameModel_ctorDefault(CGameModel *self) {
	return CGameModel_ctor(self, NULL);
}

/* the names of the pilot animations by index ("Left", "Right", "Go", "Back", "Relax") */

static cGVar GVar_ShipPathFmt;

/* the engine variables */
#define g_ShipPathFmt (GVar_ShipPathFmt.value.s)
static cGVar GVar_VeCharsPathFmt;
#define g_VeCharsPathFmt (GVar_VeCharsPathFmt.value.s)
static cGVar GVar_AmorPieceWeight;
#define g_AmorPieceWeight (GVar_AmorPieceWeight.value.f)
static cGVar GVar_MotorDownFactor;
#define g_MotorDownFactor (GVar_MotorDownFactor.value.f)
static cGVar GVar_VehicleCrashMinTime;
#define g_VehicleCrashMinTime (GVar_VehicleCrashMinTime.value.f)
static cGVar GVar_VehicleCrashAccLo;
#define g_VehicleCrashAccLo (GVar_VehicleCrashAccLo.value.f)
static cGVar GVar_VehicleCrashAccMed;
#define g_VehicleCrashAccMed (GVar_VehicleCrashAccMed.value.f)
static cGVar GVar_VehicleCrashAccHi;
#define g_VehicleCrashAccHi (GVar_VehicleCrashAccHi.value.f)
static cGVar GVar_VehicleCrashAccHev;
#define g_VehicleCrashAccHev (GVar_VehicleCrashAccHev.value.f)
static cGVar GVar_FxSpeedVariation;
#define g_FxSpeedVariation (GVar_FxSpeedVariation.value.f)
static cGVar GVar_FxAngVariation;
#define g_FxAngVariation (GVar_FxAngVariation.value.f)
static cGVar GVar_FxVelVariation;
#define g_FxVelVariation (GVar_FxVelVariation.value.f)
static cGVar GVar_FxAccVariation;
#define g_FxAccVariation (GVar_FxAccVariation.value.f)
static cGVar GVar_FxBoostTimeDuration;
#define g_FxBoostTimeDuration (GVar_FxBoostTimeDuration.value.f)
cGVar GVar_VehicleEditingMode;

#define g_VehicleEditingMode (GVar_VehicleEditingMode.value.i)
static cGVar GVar_NPCSndMotorVolFactor;
#define g_NPCSndMotorVolFactor (GVar_NPCSndMotorVolFactor.value.f)

/* the camera data of a player ship (vehicle + 0xf0) */

/* the pilot slots: only slot 0 has storage, the original indexes by slot anyway */
#define VEH_PILOT_AT(v, field, off) ((byte *)(v) + offsetof(cVehicleEntity, field) + (off))

static inline CGameModel *Veh_PilotModel(cVehicleEntity *v, int slot) {
	return (CGameModel *)VEH_PILOT_AT(v, pilot, slot * (int)sizeof(CGameModel));
}

static inline int *Veh_PilotNode(cVehicleEntity *v, int slot) {
	return (int *)VEH_PILOT_AT(v, pilotNode, slot * (int)sizeof(int));
}

static inline char *Veh_PilotName(cVehicleEntity *v, int slot) {
	return (char *)VEH_PILOT_AT(v, pilotName, slot * (int)sizeof(v->pilotName));
}

static inline int *Veh_PilotAnim(cVehicleEntity *v, int slot, int i) {
	return (int *)VEH_PILOT_AT(v, pilotAnims, (slot * VEH_PILOT_ANIMS + i) * (int)sizeof(int));
}

static inline float *Veh_PilotAnimLen(cVehicleEntity *v, int slot, int i) {
	return (float *)VEH_PILOT_AT(v, pilotAnimLen, (slot * VEH_PILOT_ANIMS + i) * (int)sizeof(float));
}

static inline byte Veh_IsServer(void) {
	return (g_pApp->flags >> 1) & 1;
}

static inline byte Veh_IsPlayerSlot(int slot) {
	return slot >= 0 && slot < 4;
}

static inline float Veh_Len(const vec3_t *v) {
	return (float)__builtin_sqrt((double)(v->x * v->x + v->y * v->y + v->z * v->z));
}

/* the speed and the speed history from the velocity */
static void Veh_ResetHistory(cVehicleEntity *self) {
	self->histSpeed = Veh_Len(&self->wl.obj.vel);
	self->histVel = self->wl.obj.vel;
	self->histAcc.x = 0.0f;
	self->histAcc.y = 0.0f;
	self->histAcc.z = 0.0f;
	self->histAccLen = 0.0f;
}

/* ---- construction and destruction ---- */

static void cVehicleEntity_UpdateTrust(cVehicleEntity *self);
cEntity *cVehicleEntity_ctor(void *mem, const char *name, float x, float y, float z) {
	cVehicleEntity *self = mem;

	cWithLifeEntity_ctor(mem, name, x, y, z);
	self->wl.obj.base.vftable = CVEHICLEENTITY_VFTABLE;
	*(int *)(self->collision + 0) = 0;
	*(int *)(self->collision + 4) = 0;
	Controls_ctor(&self->controls);
	crt_eh_vector_ctor(&self->pilot, sizeof(CGameModel), 1, (void *)CGameModel_ctorDefault, (void *)CGameModel_Reset);
	cVehicleTraffic_ctor(&self->traffic);
	cWeaponManager_ctor(&self->weapons);
	cVehicleO648_ctor(&self->o648);
	cAutoAim_ctor(&self->autoAim);
	cVehicleMotors_ctor(&self->motors);
	cVehicleEffects_ctor(&self->effects);
	self->wl.obj.base.mask |= 1;
	self->thrust = 0.0f;
	self->turnSpeedX = 0.0f;
	self->turnSpeedY = 0.0f;
	self->roll = 0.0f;
	self->speed = 0.0f;
	self->money = 0;
	self->trustTime = 0.5f;
	self->wl.mass = 2800.0f;
	self->style = 2800.0f;
	self->engine = 2800.0f;
	/* differs from the original: UpdateTrust reads these before the constructor sets them (MinLife 100, slot -1,
	 * cloud 0 below); the values of a zeroed block */
	self->minLife = 0;
	self->cloud = 0.0f;
	self->slot = 0;
	cVehicleEntity_UpdateTrust(self);
	self->wRadius = 150.0f;
	cPrimitive_SetSize(&self->wl.prim, 130.0f);
	self->slot = -1;
	cVehicleMotors_SetOwner(&self->motors, Veh_Ent(self));
	cWeaponManager_Init(&self->weapons, Veh_Ent(self));
	self->netCtrl = NULL;
	if (Veh_Net(self)) {
		operator_delete(self->wl.obj.net);
		void *n = operator_new(sizeof(cNetVController));
		self->wl.obj.net = n ? (cNetController *)cNetVController_ctor(n, Veh_Ent(self)) : NULL;
	}
	self->pilotNode = -1;
	/* the loop of the original runs over the animations of all slots with the stride of a slot (0x14): it also
	 * sets the first length, typeName + 0x0 and + 0x14 and cloud */
	for (int i = 0; i < VEH_PILOT_ANIMS; i++) {
		*Veh_PilotAnim(self, i, 0) = -1;
	}
	self->o648.owner = (cEntity *)self;
	self->minLife = 100;
	self->maxLife = 150;
	self->acMass = self->wl.mass;
	self->noFire = 0.0f;
	self->boostTime = 10.0f;
	self->boost = 0.0f;
	self->cloud = 0.0f;
	self->cloudOn = 0;
	self->launchTaunts = 1;
	self->smoothTurnX = 0.0f;
	self->smoothThrust = 0.0f;
	self->fxEngineTime = 0.5f;
	self->fxBoostEngineTime = 0.25f;
	self->smoothSpeed = 0.0f;
	self->localVel.x = 0.0f;
	self->localVel.y = 0.0f;
	self->localVel.z = 0.0f;
	self->localAcc.x = 0.0f;
	self->localAcc.y = 0.0f;
	self->localAcc.z = 0.0f;
	self->smoothAng.x = 0.0f;
	self->smoothAng.y = 0.0f;
	self->smoothAng.z = 0.0f;
	self->smoothRotVel.x = 0.0f;
	self->smoothRotVel.y = 0.0f;
	self->smoothRotVel.z = 0.0f;
	self->inAtmosphere = 1.0f;
	self->active = 0.0f;
	self->shake = 0.0f;
	self->pushTime = 0.0f;
	self->push.x = 0.0f;
	self->push.y = 0.0f;
	self->push.z = 0.0f;
	self->rendering = 0;
	self->isInit = 0;
	self->emi = 0.0f;
	self->vertBalance = 1.0f;
	self->histTime = 0.0f;
	self->histSpeed = 0.0f;
	self->histVel.x = 0.0f;
	self->histVel.y = 0.0f;
	self->histVel.z = 0.0f;
	self->histAcc.x = 0.0f;
	self->histAcc.y = 0.0f;
	self->histAcc.z = 0.0f;
	self->histAccLen = 0.0f;
	self->hitTime = 0.0f;
	self->timeOfs = (float)((double)(crt_rand() & 0x7fff) * RAND_SCALE * 100.0 + 0.0);
	cVehicleEffects_SetOwner(&self->effects, Veh_Ent(self));
	cVehicleTraffic_SetParent(&self->traffic, Veh_Ent(self));
	self->wl.arrow.alwaysUse = 1;
	self->fixedModel = 0;
	self->typeName[0] = 0;
	return Veh_Ent(self);
}

/* the destructor of the cAutoAim at 0x6d0 (only its target link) */
static void cAutoAim_dtor(void *self) {
	Nto1Node_Done(&((cAutoAim *)self)->target);
}

/* VehicleEntity.c; the constructor is declared in world.h */
static void cVehicleEntity_dtor(cVehicleEntity *self) {
	self->wl.obj.base.vftable = CVEHICLEENTITY_VFTABLE;
	if (self->netCtrl) {
		operator_delete(self->netCtrl);
		self->netCtrl = NULL;
	}
	if (self->wl.obj.base.ai) {
		AI_Free(self->wl.obj.base.ai);
	}
	self->wl.obj.base.ai = NULL;
	cVehicleEffects_dtor(&self->effects);
	cVehicleMotors_dtor(&self->motors);
	cAutoAim_dtor(&self->autoAim);
	cVehicleO648_dtor(&self->o648);
	cWeaponManager_dtor(&self->weapons);
	crt_eh_vector_dtor(&self->pilot, sizeof(CGameModel), 1, (void *)CGameModel_Reset);
	cWithLifeEntity_dtor(&self->wl.obj.base);
}

static void cVehicleEntity_Free(cEntity *base) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	cVehicleEntity_dtor(self);
	operator_delete(self);
}

/* ---- the collision ---- */

/* the push of two vehicles that touch: bounced by their masses, pushed apart when they are inside each other */
static void cVehicleEntity_Touch(cEntity *elem, cEntity *e, const vec3_t *point, const vec3_t *normal) {
	cVehicleEntity *self = (cVehicleEntity *)elem;
	vec3_t tmp1, tmp2, out;

	(void)point;
	if (!(e->mask & 1)) {
		return;
	}
	self->hitTime = Timer_GetTime(&self->wl.obj.timer);
	CHECK(Entity_IsType(e, TYEN_VEHICLE));
	cVehicleEntity *o = Veh(e);
	/* not in the original: a player's client takes the result of a collision with another ship (play.h) */
	if (Net_Side() == NET_INSTANCE) {
		Rep_OwnTouched(elem);
		Rep_OwnTouched(e);
	} else {
		Play_OwnTouch(elem);
		Play_OwnTouch(e);
	}
	vec3_t selfVel = self->wl.obj.vel;
	vec3_t otherVel = o->wl.obj.vel;
	float dvx = self->wl.obj.vel.x - o->wl.obj.vel.x;
	float dvy = self->wl.obj.vel.y - o->wl.obj.vel.y;
	float dvz = self->wl.obj.vel.z - o->wl.obj.vel.z;
	vec3_t *po = Entity_GetPos(e, &tmp1);
	vec3_t *ps = Entity_GetPos(Veh_Ent(self), &tmp2);
	float py = ps->y - po->y, px = ps->x - po->x, pz = ps->z - po->z;
	float dist = (float)__builtin_sqrt((double)(py * py + px * px + pz * pz));
	float dot = py * dvy + px * dvx + pz * dvz;
	if ((dot > 0.0f || 1.0f > dvy * dvy + dvx * dvx + dvz * dvz || 10.0f > dist) && !self->wl.obj.move.active && !o->wl.obj.move.active) {
		/* inside each other: pushed apart along the line of the centers */
		float nx, ny, nz;
		Con_Debugf("LOW LEVEL WARNING : Problematic Collision between %s %s\n", e->name, self->wl.obj.base.name);
		if (!(0.0f >= dist)) {
			vec3_t *s = Entity_GetPos(Veh_Ent(self), &tmp2);
			vec3_t *p = Entity_GetPos(e, &out);
			float inv = 1.0f / dist;
			nz = (p->z - s->z) * inv;
			nx = (p->x - s->x) * inv;
			ny = (p->y - s->y) * inv;
		} else {
			nx = 1.0f;
			ny = 0.0f;
			nz = 0.0f;
		}
		float pen = (o->wl.prim.radius + self->wl.prim.radius) - dist;
		float k = pen / self->wl.obj.slot->interval + 10.0f;
		self->wl.obj.vel.x = self->wl.obj.vel.x + nx * k;
		self->wl.obj.vel.y = self->wl.obj.vel.y + ny * k;
		self->wl.obj.vel.z = self->wl.obj.vel.z + nz * k;
		k = pen / self->wl.obj.slot->interval + 10.0f;
		out.x = o->wl.obj.vel.x - nx * k;
		out.y = o->wl.obj.vel.y - ny * k;
		out.z = o->wl.obj.vel.z - nz * k;
	} else {
		out = o->wl.obj.vel;
		Vec3_Bounce(normal, self->wl.mass, o->wl.mass, &self->wl.obj.vel, &out);
	}
	Obj_SetVel(Veh_Ent(o), &out);
	if (Net_IsNetEntity(Veh_Ent(self))) {
		if (o->netCtrl) {
			o->netCtrl->bumpSends = 3;
		} else {
			o->wl.obj.vel = otherVel;
		}
		if (self->netCtrl) {
			self->netCtrl->bumpSends = 3;
		} else {
			self->wl.obj.vel = selfVel;
		}
	}
	if (Veh_IsServer()) {
		if (self->netCtrl) {
			self->netCtrl->hit = 2;
		}
		if (o->netCtrl) {
			o->netCtrl->hit = 2;
		}
	}
}

/* ---- the flight values ---- */

/* MaxSpeed, Fric, AcMass and the trusts from the mass, life, engine and style */
static void cVehicleEntity_UpdateTrust(cVehicleEntity *self) {
	self->acMass = self->wl.mass;
	if (self->wl.life > self->minLife) {
		self->acMass = (float)(self->wl.life - self->minLife) * g_AmorPieceWeight + self->wl.mass;
	}
	float engine = self->engine;
	if (self->cloud > 0.0f) {
		engine = engine * g_MotorDownFactor;
	}
	float acMass = self->acMass;
	self->maxSpeed = self->style + engine;
	float frw = engine * 14000.0f / acMass;
	self->friction = 2800.0f / acMass;
	self->frwTrust = frw;
	if (g_VehicleCenterPadLock != 0.0f && self->slot != -1) {
		self->strTrust = frw * 0.5f;
		self->backTrust = frw * 0.35714287f;
		return;
	}
	self->strTrust = frw * 0.35714287f;
	self->backTrust = frw * 0.21428572f;
}

void cVehicleEntity_UpdateFlight(cEntity *self) {
	cVehicleEntity_UpdateTrust(Veh(self));
}

void cVehicleEntity_UpdateSpeed(cEntity *self) {
	Veh_ResetHistory(Veh(self));
}

byte cVehicleEntity_GetLaunchTaunts(cVehicleEntity *self) {
	return self->launchTaunts;
}

/* the boost sound and the speed history restarted (the sound and the camera's shake not in a replay of a
 * client: they played at its prediction) */
static void cVehicleEntity_StartBoost(cVehicleEntity *self) {
	Vehicle_StartSnd(Veh_Ent(self), 4);
	Veh_ResetHistory(self);
	if (!g_PlayReplaying) {
		self->shake = 1.0f;
	}
}

static void cVehicleEntity_NoFireTick(cVehicleEntity *self, float dt) {
	if (0.0f > self->weapons.fireStamp || self->speed > 400.0f) {
		self->noFire = 1.0f;
		return;
	}
	if (self->noFire > 0.0f) {
		self->noFire = self->noFire - dt;
		return;
	}
	self->noFire = 0.0f;
}

static void cVehicleEntity_SetMass(cEntity *base, float mass) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	CHECK(mass > 0.0f);
	self->wl.mass = mass;
	cVehicleEntity_UpdateTrust(self);
}

void cVehicleEntity_SetCloud(cEntity *self, float time, byte on) {
	Veh(self)->cloud = time;
	Veh(self)->cloudOn = on;
}

void cVehicleEntity_SetNetFlag(cEntity *self, byte on) {
	cVehicleEntity *v = Veh(self);
	if (Veh_IsServer() && v->netCtrl) {
		v->netCtrl->hit = on ? 2 : 0;
	}
}

static byte cVehicleEntity_IsBoostReady(cVehicleEntity *self) {
	return self->boost == 0.0f;
}

static byte cVehicleEntity_IsEMIed(cEntity *base) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	return self->emi > 0.0f;
}

int cVehicleEntity_CanFire(cVehicleEntity *self) {
	if (Net_IsNetEntity(Veh_Ent(self))) {
		return (Veh_Net(self)->keys >> 2) & 1;
	}
	return 0.0f >= self->noFire;
}

static void cVehicleEntity_Crash(cVehicleEntity *self, const vec3_t *acc, float force);

/* the speed and the acceleration from the history, the crash sounds at a sudden change */
static void cVehicleEntity_UpdateHistory(cVehicleEntity *self) {
	vec3_t acc, jerk;

	float dt = (float)((Timer_GetTime(&self->wl.obj.timer)) - self->histTime);
	if (0.001 >= (double)dt) {
		return;
	}
	self->speed = Veh_Len(&self->wl.obj.vel);
	float inv = 1.0f / dt;
	acc.x = (self->histVel.x - self->wl.obj.vel.x) * inv;
	acc.y = (self->histVel.y - self->wl.obj.vel.y) * inv;
	acc.z = (self->histVel.z - self->wl.obj.vel.z) * inv;
	jerk.x = self->histAcc.x + acc.x;
	jerk.y = self->histAcc.y + acc.y;
	jerk.z = self->histAcc.z + acc.z;
	float accLen = (float)__builtin_sqrt((double)(acc.y * acc.y + acc.x * acc.x + acc.z * acc.z));
	float jerkLen = (float)__builtin_sqrt((double)(jerk.y * jerk.y + jerk.x * jerk.x + jerk.z * jerk.z));
	float since = (float)((Timer_GetTime(&self->wl.obj.timer)) - self->hitTime);
	if (g_VehicleCrashMinTime > since && self->histAccLen > g_VehicleCrashAccLo) {
		cVehicleEntity_Crash(self, &jerk, jerkLen);
		self->histAcc.x = 0.0f;
		accLen = 0.0f;
		self->histAcc.y = 0.0f;
		self->histAcc.z = 0.0f;
	}
	self->histTime = self->histTime + dt;
	self->histVel = self->wl.obj.vel;
	self->histSpeed = self->speed;
	self->histAcc = acc;
	self->histAccLen = accLen;
}

static void cVehicleEntity_Crash(cVehicleEntity *self, const vec3_t *acc, float force) {
	(void)acc;
	cFollowCamEntity *cam = (cFollowCamEntity *)self->wl.obj.cam;
	int snd;
	float shake;

	if (g_PlayReplaying) {
		return;
	}
	if (cam) {
		cam->quakeTime = 0.2f;
	}
	if (g_VehicleCrashAccMed > force) {
		snd = 0x1b;
		shake = 0x1.1df46ap-7f;	/* 0.5 degrees */
	} else if (g_VehicleCrashAccHi > force) {
		snd = 0x1c;
		shake = 0x1.7d45e2p-7f;	/* 2/3 degrees */
	} else if (g_VehicleCrashAccHev > force) {
		snd = 0x1d;
		shake = 0x1.1df46ap-6f;	/* 1 degree */
	} else {
		snd = 0x1e;
		shake = 0x1.7d45e2p-6f;	/* 4/3 degrees */
	}
	if (cam) {
		cam->quakeFactor = shake;
	}
	Vehicle_StartSnd(Veh_Ent(self), snd);
}

/* the smooth values the effects, the camera and the sounds read */
static void cVehicleEntity_Smooth(cVehicleEntity *self, float dt) {
	vec3_t d, n, ang, local;

	float thrust = self->controls.acc;
	if (!(thrust > 0.0f)) {
		thrust = thrust * 0.5f;
	}
	float f = Float_MinSS(1.0f, self->speed / 16800.0f);
	float k = dt / ((1.0f - f) * self->fxEngineTime + self->fxBoostEngineTime * f);
	Float_Approach(&self->smoothTurnX, self->controls.str * 0.5f, k);
	Float_Approach(&self->smoothThrust, thrust, k);
	Float_Approach(&self->smoothSpeed, self->speed,
		(float)__builtin_fabs((double)(self->speed - self->smoothSpeed)) * dt * g_FxSpeedVariation);
	float step = dt * 12.566371f;
	Float_Approach(&self->smoothRotVel.x, self->wl.obj.rotVel.x, step);
	Float_Approach(&self->smoothRotVel.y, self->wl.obj.rotVel.y, step);
	Float_Approach(&self->smoothRotVel.z, self->wl.obj.rotVel.z, step);
	d.x = self->wl.obj.ang.x - self->smoothAng.x;
	d.y = self->wl.obj.ang.y - self->smoothAng.y;
	d.z = self->wl.obj.ang.z - self->smoothAng.z;
	vec3_t *na = Vec3_NormAng(&n, &d);
	step = g_FxAngVariation * dt;
	float ty = self->smoothAng.y + na->y;
	float tz = self->smoothAng.z + na->z;
	float tx = na->x + self->smoothAng.x;
	Float_Approach(&self->smoothAng.x, tx, (float)__builtin_fabs((double)(tx - self->smoothAng.x)) * step);
	Float_Approach(&self->smoothAng.y, ty, (float)__builtin_fabs((double)(ty - self->smoothAng.y)) * step);
	Float_Approach(&self->smoothAng.z, tz, (float)__builtin_fabs((double)(tz - self->smoothAng.z)) * step);
	ang.x = self->smoothAng.x;
	ang.y = self->smoothAng.y;
	ang.z = 0.0f;
	Vec3_RotateInv(&local, &self->wl.obj.vel, &ang);
	vec3_t last = self->localVel;
	step = g_FxVelVariation * dt;
	Float_Approach(&self->localVel.x, local.x, (float)__builtin_fabs((double)(local.x - self->localVel.x)) * step);
	Float_Approach(&self->localVel.y, local.y, (float)__builtin_fabs((double)(local.y - self->localVel.y)) * step);
	Float_Approach(&self->localVel.z, local.z, (float)__builtin_fabs((double)(local.z - self->localVel.z)) * step);
	if ((double)dt > 0.001) {
		float inv = 1.0f / dt;
		float ax = (self->localVel.x - last.x) * inv;
		float ay = (self->localVel.y - last.y) * inv;
		float az = (self->localVel.z - last.z) * inv;
		step = g_FxAccVariation * dt;
		Float_Approach(&self->localAcc.x, ax, (float)__builtin_fabs((double)(ax - self->localAcc.x)) * step);
		Float_Approach(&self->localAcc.y, ay, (float)__builtin_fabs((double)(ay - self->localAcc.y)) * step);
		Float_Approach(&self->localAcc.z, az, (float)__builtin_fabs((double)(az - self->localAcc.z)) * step);
	}
	Float_Approach(&self->inAtmosphere, self->wl.obj.base.pos.y > g_AtmosphereLimit ? 0.0f : 1.0f, dt + dt);
	float on = 1.0f;
	if (!self->wl.obj.base.active ||
		(!(g_pApp->flags & APPF_CLIENT) && self->wl.obj.move.active && self->wl.obj.move.time >= self->wl.obj.move.moveTime)) {
		on = 0.0f;
	}
	Float_Approach(&self->active, on, dt);
	self->shake = self->shake - dt / g_FxBoostTimeDuration;
	if (0.0f > self->shake) {
		self->shake = 0.0f;
	}
}

/* ---- the moves ---- */

/* from (the position before the step) to the position: collisions with the world and the entities */
static void cVehicleEntity_Collide(cVehicleEntity *self, vec3_t *from, float dt) {
	vec3_t *pos = &self->wl.obj.base.pos;
	vec3_t to = *pos;

	float speed = Veh_Len(&self->wl.obj.vel);
	self->speed = speed;
	if (to.y > g_SpaceLimit) {
		to.y = g_SpaceLimit;
	}
	if (from->x != to.x || from->y != to.y || from->z != to.z) {
		if (cVehicleTraffic_Move(&self->traffic, from, &to, self->wRadius, pos, speed, (CSphereBox *)self->collision)) {
			self->hitTime = Timer_GetTime(&self->wl.obj.timer);
			float inv = 1.0f / dt;
			vec3_t v;
			v.x = (pos->x - from->x) * inv;
			v.y = (pos->y - from->y) * inv;
			v.z = (pos->z - from->z) * inv;
			float len = (float)__builtin_sqrt((double)(v.y * v.y + v.x * v.x + v.z * v.z));
			if (self->speed > len) {
				self->wl.obj.vel = v;
				self->speed = len;
			}
		}
	}
	if (cVehicleTraffic_CollideEntities(&self->traffic) &&
		cWorld_TestSphereEntities(g_pWorld, Veh_Ent(self), 1, from, self->wl.prim.radius, NULL, 0,
			pos)) {
		self->hitTime = Timer_GetTime(&self->wl.obj.timer);
		to.x = from->x + self->wl.obj.vel.x * dt;
		to.y = from->y + self->wl.obj.vel.y * dt;
		to.z = from->z + self->wl.obj.vel.z * dt;
		cVehicleTraffic_Move(&self->traffic, from, &to, self->wRadius, pos, self->speed, (CSphereBox *)self->collision);
		if (cWorld_TestSphereEntities(g_pWorld, Veh_Ent(self), 1, pos, self->wl.prim.radius, NULL, 1, 0)) {
			*pos = *from;
		}
	}
	if (self->wl.obj.base.pos.y > g_SpaceLimit) {
		*pos = *from;
	}
}

/* the moves of a ship of a client player, of a client copy, on the server and of the others */
static void cVehicleEntity_Step(cVehicleEntity *self, float dt);
static void cVehicleEntity_NetMove(cVehicleEntity *self, float dt) {
	vec3_t from = self->wl.obj.base.pos;

	cVehicleEntity_Step(self, dt);
	cVehicleEntity_Collide(self, &from, dt);
	cNetVController *net = Veh_Net(self);
	if (net->force) {
		net->force = 0;
		Veh_Net(self)->hit = 0;
		self->netCtrl->bumpSends = 0;
		self->wl.obj.vel = Veh_Net(self)->base.vel;
		self->wl.obj.base.pos = Veh_Net(self)->base.pos;
		self->wl.obj.ang.x = Veh_Net(self)->base.ang.x;
		self->wl.obj.ang.y = Veh_Net(self)->base.ang.y;
		if (self->wl.obj.cam) {
			((cFollowCamEntity *)self->wl.obj.cam)->slowFrames = 10;
		}
	} else if (net->hit) {
		net->hit = 0;
		self->netCtrl->bumpSends = 0;
		self->wl.obj.vel = Veh_Net(self)->base.vel;
	}
}

static void cVehicleEntity_ClientMove(cVehicleEntity *self, float dt) {
	cNetVController *net = Veh_Net(self);

	if (net->base.age == 0.5f) {
		NetCtl_Apply(net, Veh_Ent(self), dt, 1);
		return;
	}
	vec3_t from = self->wl.obj.base.pos;
	NetCtl_Apply(net, Veh_Ent(self), dt, 1);
	if (!(Veh_Net(self)->base.flags & 0x40)) {
		self->wl.obj.rotVel.z = 0.0f;
	}
	cVehicleEntity_Collide(self, &from, dt);
}

static void cVehicleEntity_ServerMove(cVehicleEntity *self, float dt) {
	vec3_t *pos = &self->wl.obj.base.pos;
	vec3_t start = *pos;
	cNetVController *net = Veh_Net(self);

	if (net->base.age == 0.5f) {
		if (cWorld_TestSphereEntities(g_pWorld, Veh_Ent(self), 1, &net->base.pos, self->wl.prim.radius, NULL, 1, 0)) {
			self->netCtrl->force = 2;
		}
		cNetVController *nc = self->netCtrl;
		if (!nc->force) {
			if (nc->hit) {
				Veh_Net(self)->base.flags &= 0xef;
			}
			NetCtl_Apply(Veh_Net(self), Veh_Ent(self), dt, 1);
			cAutoAim_Update(&self->autoAim, Veh_Ent(self), dt);
		} else {
			Veh_Net(self)->base.age = Veh_Net(self)->base.age - dt;
		}
	} else {
		pos->x = pos->x + self->wl.obj.vel.x * dt;
		pos->y = self->wl.obj.vel.y * dt + pos->y;
		pos->z = self->wl.obj.vel.z * dt + pos->z;
		float wait = net->base.age;
		if (wait > 0.0f) {
			net->base.age = wait - dt;
		} else if (wait == -10000.0f) {
			float fr = self->friction;
			self->wl.obj.vel.x = self->wl.obj.vel.x - self->wl.obj.vel.x * dt * fr;
			self->wl.obj.vel.y = self->wl.obj.vel.y - self->wl.obj.vel.y * dt * fr;
			self->wl.obj.vel.z = self->wl.obj.vel.z - self->wl.obj.vel.z * dt * fr;
		} else {
			net->base.age = -10000.0f;
			self->wl.obj.vel.x = 0.0f;
			self->wl.obj.vel.y = 0.0f;
			self->wl.obj.vel.z = 0.0f;
			self->wl.obj.rotVel.x = 0.0f;
			self->wl.obj.rotVel.y = 0.0f;
			self->wl.obj.rotVel.z = 0.0f;
		}
	}
	if (start.x != pos->x || start.y != pos->y || start.z != pos->z) {
		vec3_t moved = *pos;
		cVehicleEntity_Collide(self, &start, dt);
		if (pos->x == start.x && pos->y == start.y && pos->z == start.z) {
			float dx = moved.x - start.x, dy = moved.y - start.y, dz = moved.z - start.z;
			float d = (float)__builtin_sqrt((double)(dy * dy + dx * dx + dz * dz));
			if (d > 20000.0f) {
				*pos = moved;
			}
		}
	}
}

/* Present: the EMI sound stays on while the ship is EMIed */
static void Veh_EmiSound(cVehicleEntity *self) {
	if (!(0.0f >= self->emi)) {
		cWithLifeEntity_SetSndTime(Veh_Ent(self), 0.25f, 3);
	}
}

/* the slot step (the halves in include/scrap/vehicleentity.h) */
static void cVehicleEntity_Tick(cEntity *elem, float dt) {
	cVehicleEntity *self = (cVehicleEntity *)elem;
	if (!Obj_Advances(elem)) {
		Veh_EmiSound(self);
		cWithLifeEntity_Tick(elem, dt);
		return;
	}
	if ((Net_IsNetEntity(Veh_Ent(self)) && !Veh_IsPlayerSlot(self->slot)) || (Veh_IsServer() && self->netCtrl)) {
		Controls_FromNet(&self->controls, Veh_Ent(self), dt);
		if (self->boost == 0.0f && !(Veh_Net(self)->keys & 0x1000)) {
			cVehicleEntity_StartBoost(self);
			self->boost = self->boostTime + 0.1f;
		}
	}
	if (Net_IsNetEntity(Veh_Ent(self))) {
		if (Veh_IsPlayerSlot(self->slot)) {
			cVehicleEntity_NetMove(self, dt);
		} else {
			cVehicleEntity_ClientMove(self, dt);
		}
	} else if (Veh_IsServer() && self->netCtrl) {
		cVehicleEntity_ServerMove(self, dt);
	} else {
		vec3_t from = self->wl.obj.base.pos;
		cVehicleEntity_Step(self, dt);
		cVehicleEntity_Collide(self, &from, dt);
	}
	self->cloud = self->cloud - dt;
	if (0.0f >= self->cloud) {
		self->cloud = 0.0f;
		self->cloudOn = 0;
	}
	self->emi = self->emi - dt;
	if (0.0f >= self->emi) {
		self->emi = 0.0f;
	}
	Veh_EmiSound(self);
	cVehicleEntity_NoFireTick(self, dt);
	cVehicleEntity_UpdateTrust(self);
	cWeaponManager_Update(&self->weapons, dt);
	if (self->slot != -1) {
		cVehicleO648_Update(&self->o648, dt);
	}
	self->boost = self->boost - dt;
	if (0.0f >= self->boost) {
		self->boost = 0.0f;
	}
	self->wl.fireAtt = self->smoothSpeed / 16800.0f;
	cWithLifeEntity_Tick(Veh_Ent(self), dt);
	cVehicleEntity_UpdateHistory(self);
}

static void cVehicleEntity_UpdateSounds(cVehicleEntity *self, float dt);

void cVehicleEntity_ReadControls(cEntity *base, float dt) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	if (Veh_IsPlayerSlot(self->slot) && Obj_Advances(base)) {
		cVehicleControls_Tick(&self->controls, Veh_Ent(self), dt);
	}
}

/* not in the original: a rail traffic ship on an instance with several viewers runs no presentation (Obj_SetLean); the
 * solo instance and single player run all of it */
static byte cVehicleEntity_Lean(cVehicleEntity *self) {
	if (Net_Side() != NET_INSTANCE || self->wl.obj.cam || Viewers_Count() < 2) {
		return 0;
	}
	cAIVehicle *ai = Entity_GetAI(Veh_Ent(self));
	int st = ai ? cAIVehicle_GetState(ai) : -1;
	return st == AIV_TRAFFIC || st == AIV_TRAFFIC_INDOOR;
}

static void cVehicleEntity_Update(cEntity *base) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	cObjEntity_UpdateTimer(Veh_Ent(self));
	float dt = cTimer_GetDelta(&self->wl.obj.timer);
	if (1e-06f >= dt) {
		return;
	}
	byte lean = cVehicleEntity_Lean(self);
	if (!lean) {
		cVehicleEffects_UpdateState(&self->effects, dt);
	}
	/* not in the original: a client's own ship read them before its step (Play_PreFrame) */
	if (!(g_Play && self->wl.obj.netStep)) {
		cVehicleEntity_ReadControls(base, dt);
	}
	Obj_SetLean(lean ? base : NULL);
	cWithLifeEntity_Update(Veh_Ent(self));
	Obj_SetLean(NULL);
	if (!lean) {
		cVehicleEntity_UpdateSounds(self, dt);
	}
	cVehicleEntity_Smooth(self, dt);
}

static void cVehicleEntity_SetVel(cEntity *base, const vec3_t *vel) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	if (self->wl.obj.move.active) {
		return;
	}
	cObjEntity_SetVel(Veh_Ent(self), vel);
	float speed = Veh_Len(&self->wl.obj.vel);
	self->speed = speed;
	if (speed > 42000.0f) {
		float k = 42000.0f / speed;
		self->wl.obj.vel.x = self->wl.obj.vel.x * k;
		self->wl.obj.vel.y = self->wl.obj.vel.y * k;
		self->wl.obj.vel.z = self->wl.obj.vel.z * k;
		self->speed = 42000.0f;
	}
}

/* ---- the sounds of the motors ---- */

/* the cross fade of the motor sound a into b */
static void Vehicle_SndCrossFade(cSndItem *a, cSndItem *b) {
	if (!b) {
		return;
	}
	float f = 1.0f;
	if (a->times[0] > 0.0f) {
		f = Float_MinSS(1.0f, a->time / a->times[0]);
	}
	float g = 1.0f - f;
	if (0.0f > a->time) {
		b->vols[4] = b->volume;
		a->time = 0.0f;
	}
	b->volume = b->vols[4] * g;
	a->volume = f * a->volume;
	b->time = -1.0f;
}

/* pitch and volume from the low and high values by t, the high ones blended to the top ones by f above MaxSpeed */
static void Veh_MotorSnd(cSndItem *s, float t, float f, byte fast) {
	float u = 1.0f - t;

	if (fast) {
		float g = 1.0f - f;
		s->pitches[3] = s->pitches[1] * g + s->pitches[2] * f;
		s->vols[3] = s->vols[1] * g + s->vols[2] * f;
		s->pitch = s->pitches[0] * u + s->pitches[3] * t;
		s->volume = s->vols[0] * u + s->vols[3] * t;
		return;
	}
	s->pitch = s->pitches[0] * u + s->pitches[1] * t;
	s->volume = s->vols[0] * u + s->vols[1] * t;
}

byte cVehicleEntity_InPlace(cEntity *e) {
	const cObjEntity *o = Obj(e);
	return (o->move.active && o->move.time >= o->move.moveTime) || o->proxyIdle;
}

static void cVehicleEntity_UpdateSounds(cVehicleEntity *self, float dt) {
	cSndInterface *snd = &self->wl.obj.snd;
	cSndItem *a, *b, *c, *d;
	byte alt;

	alt = PtrArray_Get(snd, 8) == NULL;
	if (!alt) {
		alt = self->wl.obj.cam || cVehicleEntity_InPlace(Veh_Ent(self));
		((cSndItem *)PtrArray_Get(snd, alt ? 8 : 0))->volume = 0.0f;
	}
	if (!self->cloudOn && !(self->cloud > 0.0f)) {
		a = PtrArray_Get(snd, 2);
		b = PtrArray_Get(snd, alt ? 0 : 8);
		c = PtrArray_Get(snd, 3);
		d = PtrArray_Get(snd, 1);
	} else {
		a = PtrArray_Get(snd, alt ? 0 : 8);
		b = PtrArray_Get(snd, 2);
		c = PtrArray_Get(snd, 1);
		d = PtrArray_Get(snd, 3);
	}
	if (b && d && a && c) {
		if (g_VehicleEditingMode) {
			b->volume = 0.0f;
			d->volume = 0.0f;
			a->volume = 0.0f;
			c->volume = 0.0f;
			return;
		}
		cEntity *cam = self->wl.obj.cam;
		if (!cam) {
			d->volume = 0.0f;
		}
		float t = Float_MinSS(1.0f, self->smoothTurnX * self->smoothTurnX + self->smoothThrust * self->smoothThrust);
		float max = self->maxSpeed;
		byte fast = !(max >= self->speed);
		float f = 0.0f;
		if (fast) {
			f = (self->speed - max) / (28000.0f - max);
		}
		Veh_MotorSnd(b, t, f, fast);
		if (cam) {
			Veh_MotorSnd(d, t, f, fast);
		}
		Vehicle_SndCrossFade(b, a);
		Vehicle_SndCrossFade(d, c);
		if (Entity_GetAI(Veh_Ent(self)) || Net_IsNetEntity(Veh_Ent(self))) {
			b->volume = b->volume * g_NPCSndMotorVolFactor;
			d->volume = d->volume * g_NPCSndMotorVolFactor;
			a->volume = a->volume * g_NPCSndMotorVolFactor;
			c->volume = c->volume * g_NPCSndMotorVolFactor;
		}
	}
	int bits;
	memcpy(&bits, &dt, sizeof(bits));
	cWeaponManager_NextWeapSnd(&self->weapons, bits);
}

/* ---- the network ---- */

void cVehicleEntity_NetCreate(cVehicleEntity *self) {
	if (!self->netCtrl) {
		void *mem = operator_new(sizeof(cNetVController));
		self->netCtrl = mem ? cNetVController_ctor(mem, Veh_Ent(self)) : NULL;
	}
}

static void cVehicleEntity_NetDelete(cVehicleEntity *self) {
	if (self->netCtrl) {
		operator_delete(self->netCtrl);
		self->netCtrl = NULL;
	}
}

static void cVehicleEntity_NetRead(cEntity *elem, void *msg, int unused) {
	cVehicleEntity *self = (cVehicleEntity *)elem;
	(void)unused;
	NetCtl_Read(Veh_Net(self), msg);
}

static void cVehicleEntity_NetWrite(cEntity *elem, float dist2, void *msg, int full) {
	cVehicleEntity *self = (cVehicleEntity *)elem;
	byte kind = 6;
	if (12099999744.0f >= dist2) {
		kind = 0x7e;
	}
	if (Veh_IsServer() && dist2 == 0.0f) {
		kind |= 0x80;
	}
	if (100000000.0f >= dist2) {
		kind |= 1;
	}
	/* the kind replaces the low byte of the argument slot, the rest keeps the bits of dist2 */
	uint32_t bits;
	memcpy(&bits, &dist2, sizeof(bits));
	bits = (bits & ~0xffu) | kind;
	cNetVController *net = self->netCtrl ? self->netCtrl : Veh_Net(self);
	NetCtl_Write(net, (int)bits, Veh_Ent(self), msg, full);
}

static void cVehicleEntity_SetUsrControl(cVehicleEntity *self, int slot) {
	/* not in the original: Coop_UsrSlot (include/scrap/coop.h) */
	slot = Coop_UsrSlot(Veh_Ent(self), self->slot, slot);
	if (slot >= 0) {
		self->money = -1;
	}
	if (Veh_IsPlayerSlot(self->slot)) {
		Controls_Reset(&self->controls);
	}
	int old = self->slot;
	cSlotController *sc = self->wl.obj.slot;
	self->slot = slot;
	if (slot == -1) {
		sc->minDiff = 0.05f;
		if ((uint32_t)old <= 3 && cWorld_GetUsrEntity(g_pWorld, old) == Veh_Ent(self)) {
			g_pWorld->owners[old] = NULL;
		} else if (Net_Side() == NET_INSTANCE && old >= PLAYERS_NET_SLOT && Players_Get(old - PLAYERS_NET_SLOT) == Veh_Ent(self)) {
			Players_SetOwner(old, NULL);
		}
	} else {
		sc->minDiff = 0x1.111112p-6f;	/* 1 / 60 */
		Players_SetOwner(self->slot, Veh_Ent(self));
	}
	cVehicleO648_SetSlot(&self->o648, slot);
	if (Net_IsNetEntity(Veh_Ent(self)) && Veh_IsPlayerSlot(self->slot)) {
		cVehicleEntity_NetCreate(self);
		return;
	}
	cVehicleEntity_NetDelete(self);
}

void cVehicleEntity_EnableAI(cVehicleEntity *self, byte enable, void *p1, void *p2, void *p3) {
	if (!enable) {
		if (self->wl.obj.base.ai) {
			AI_Free(self->wl.obj.base.ai);
		}
		self->wl.obj.base.ai = NULL;
		return;
	}
	if (!self->wl.obj.base.ai) {
		void *mem = operator_new(sizeof(cAIVehicle));
		self->wl.obj.base.ai = mem ? cAIVehicle_ctor(mem, Veh_Ent(self), p1, p2, p3) : NULL;
	}
}

/* ---- the pilot ---- */

const char * cVehicleEntity_GetPilot(cVehicleEntity *self, int slot) {
	if (slot == 0 && *Veh_PilotNode(self, slot) != -1) {
		return Veh_PilotName(self, 0);
	}
	return str_Empty;
}

static byte cVehicleEntity_GetPilotPos(cVehicleEntity *self, int slot, vec3_t *pos, vec3_t *ang) {
	matrix_t m;
	vec3_t e;

	if (slot != 0 || *Veh_PilotNode(self, slot) == -1) {
		return 0;
	}
	CGameModel_NodeMatrix(&self->wl.obj.model, &m, (uint32_t)*Veh_PilotNode(self, slot), 0, NULL, 0);
	if (pos) {
		pos->x = m.m[12];
		pos->y = m.m[13];
		pos->z = m.m[14];
	}
	if (ang) {
		*ang = *Matrix_GetEuler(&m, &e);
	}
	return 1;
}

byte cVehicleEntity_SetPilot(cVehicleEntity *self, int slot, const char *name, float sx, float sy, float sz) {
	char node[16];
	char path[0x200];
	vec3_t scale;

	if (slot != 0) {
		return 0;
	}
	if (!*name) {
		CGameModel *m = Veh_PilotModel(self, slot);
		if (CGameModel_IsLoaded(m)) {
			CGameModel_Disable(m);
		}
		*Veh_PilotNode(self, slot) = -1;
		return 1;
	}
	memcpy(node, "DC_Player_01", 13);
	node[11] = (char)(node[11] + slot);
	int n = CGameModel_FindRenderNode(&self->wl.obj.model, node);
	*Veh_PilotNode(self, slot) = n;
	if (n == -1) {
		return 0;
	}
	Str_Copy(Veh_PilotName(self, slot), name, 0x20);
	*Veh_PilotAnim(self, slot, 0) = -1;
	*Veh_PilotAnim(self, slot, 1) = -1;
	*Veh_PilotAnim(self, slot, 2) = -1;
	*Veh_PilotAnim(self, slot, 3) = -1;
	*Veh_PilotAnim(self, slot, 4) = -1;
	Str_Printf(path, 0x200, g_VeCharsPathFmt, name, name);
	scale.x = sx;
	scale.y = sy;
	scale.z = sz;
	CGameModel *m = Veh_PilotModel(self, slot);
	CGameModel_LoadScaled(m, path, &scale);
	CGameModel_SetPivotNode(m, "DC_Ship_Link");
	CGameModel_SetPos(m, &self->wl.obj.base.pos);
	CGameModel_SetRot(m, &self->wl.obj.ang);
	if (!self->wl.obj.base.active) {
		CGameModel_Disable(m);
	}
	return 1;
}

static const char str_Left[];
static const char str_Right[];
static const char str_Relax[];
static const char str_Back[];
static const char str_Go[];
static const char *g_PilotAnimNames[6] = { (void *)str_Left, (void *)str_Right, (void *)str_Go, (void *)str_Back, (void *)str_Relax };

byte cVehicleEntity_PilotAnimFile(cVehicleEntity *self, int anim, char *out, int size) {
	if (anim < 0 || anim >= VEH_PILOT_ANIMS || !CGameModel_IsLoaded(Veh_PilotModel(self, 0))) {
		return 0;
	}
	Str_PrintfQuiet(out, size, g_VeCharsPathFmt, Veh_PilotName(self, 0), g_PilotAnimNames[anim]);
	return 1;
}

static byte cVehicleEntity_SetPilotAnim(cVehicleEntity *self, int slot, int anim) {
	char path[0x200];

	CGameModel *m = Veh_PilotModel(self, slot);
	if (!CGameModel_IsLoaded(m)) {
		Con_Warnf("Warning : Animation '%s' cannot be added because no pilot found", g_PilotAnimNames[anim]);
		return 0;
	}
	int *a = Veh_PilotAnim(self, slot, anim);
	if (*a != -1) {
		Con_Warnf("Warning : Animation '%s' cannot be added because already exist", g_PilotAnimNames[anim]);
		return 0;
	}
	Str_Printf(path, 0x200, g_VeCharsPathFmt, Veh_PilotName(self, slot), g_PilotAnimNames[anim]);
	*a = CGameModel_AddAnim(m, path);
	CGameModel_AnimInfo(m, *a, Veh_PilotAnimLen(self, slot, anim), NULL);
	return 1;
}

/* the lean of the pilot from the turn (anims 0, 1) and the vertical acceleration (2, 3), else the relax loop */
static void cVehicleEntity_UpdatePilot(cVehicleEntity *self, int slot, float dt) {
	(void)dt;
	CGameModel *m = Veh_PilotModel(self, slot);
	float roll = self->wl.obj.renderAng.z;
	float t;

	int a2 = *Veh_PilotAnim(self, slot, 2), a3 = *Veh_PilotAnim(self, slot, 3);
	if (a2 != -1 && a3 != -1 && __builtin_fabs((double)self->localAcc.z) > 1000.0 &&
		0.13089969754219055 > __builtin_fabs((double)roll)) {
		float f = self->localAcc.z;
		if (f > 0.0f) {
			f = f - 1000.0f;
		} else {
			f = f + 1000.0f;
		}
		f = f / 30000.0f;
		float k = 1.0f;
		if (!(f > 1.0f)) {
			k = Float_MaxSS(-1.0f, f);
			if (!(k > 0.0f)) {
				CGameModel_SetAnim(m, a2, 0, 0);
				t = -(*Veh_PilotAnimLen(self, slot, 2) * k);
				CGameModel_AnimDelta(m, 0, t, NULL);
				return;
			}
		}
		CGameModel_SetAnim(m, a3, 0, 0);
		t = *Veh_PilotAnimLen(self, slot, 3) * k;
		CGameModel_AnimDelta(m, 0, t, NULL);
		return;
	}
	int a0 = *Veh_PilotAnim(self, slot, 0), a1 = *Veh_PilotAnim(self, slot, 1);
	if (a0 != -1 && a1 != -1 && __builtin_fabs((double)roll) > 0.13089969754219055) {
		float f = roll;
		if (f > 0.0f) {
			f = f - 0.1308997f;
		} else {
			f = f + 0.1308997f;
		}
		f = f * 1.5707964f;
		float k = 1.0f;
		if (!(f > 1.0f)) {
			k = Float_MaxSS(-1.0f, f);
			if (!(k > 0.0f)) {
				CGameModel_SetAnim(m, a1, 0, 0);
				t = -(*Veh_PilotAnimLen(self, slot, 0) * k);
				CGameModel_AnimDelta(m, 0, t, NULL);
				return;
			}
		}
		CGameModel_SetAnim(m, a0, 0, 0);
		t = *Veh_PilotAnimLen(self, slot, 0) * k;
		CGameModel_AnimDelta(m, 0, t, NULL);
		return;
	}
	int *relax = Veh_PilotAnim(self, slot, 4);
	if (*relax != -1) {
		float len = *Veh_PilotAnimLen(self, slot, 4);
		float loops = (float)((Timer_GetTime(&self->wl.obj.timer)) / len);
		/* the relax animation plays in 5 of every 10 loops (the jump table of the original) */
		switch ((int)loops % 10) {
		case 0:
		case 2:
		case 4:
		case 7:
		case 9:
			t = (float)fmod((double)Timer_GetTime(&self->wl.obj.timer), (double)len);
			CGameModel_SetAnim(m, *relax, 0, 0);
			CGameModel_AnimDelta(m, 0, t, NULL);
			return;
		default:
			break;
		}
	}
	CGameModel_StopAnim(m, 0);
}

void cVehicleEntity_UpdatePilotPos(cVehicleEntity *self, byte on) {
	matrix_t m;
	vec3_t e, pos;

	float dt = cTimer_GetDelta(&self->wl.obj.timer);
	if (self->pilotNode == -1) {
		return;
	}
	CGameModel *pm = &self->pilot;
	if (on) {
		CGameModel_Enable(pm);
	} else {
		CGameModel_Disable(pm);
	}
	CGameModel_NodeMatrix(&self->wl.obj.model, &m, (uint32_t)self->pilotNode, 0, NULL, 0);
	CGameModel_SetRot(pm, Matrix_GetEuler(&m, &e));
	pos.x = m.m[12];
	pos.y = m.m[13];
	pos.z = m.m[14];
	CGameModel_SetPos(pm, &pos);
	cVehicleEntity_UpdatePilot(self, 0, dt);
}

/* ---- the model ---- */

static void cVehicleEntity_SetModel(cEntity *base, const char *file, float sx, float sy, float sz, int inDir) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	char path[0x200];
	char node[256];
	vec3_t tmp;

	cVehicleEffects_Reset(&self->effects);
	cVehicleMotors_ClearEffects(&self->motors);
	if (CGameModel_IsLoaded(&self->pilot)) {
		CGameModel_Disable(&self->pilot);
	}
	self->pilotNode = -1;
	cVehicleMotors_Reset(&self->motors);
	if (!file || !*file) {
		cObjEntity_SetModel(Veh_Ent(self), NULL, sx, sy, sz, 1);
		return;
	}
	if (inDir) {
		Str_Copy(self->typeName, file, 0x20);
		Str_Printf(path, 0x200, g_ShipPathFmt, self->typeName, self->typeName);
	} else {
		Path_Split(file, self->typeName, NULL, NULL);
		Str_Copy(path, file, 0x200);
	}
	cObjEntity_SetModel(Veh_Ent(self), path, sx, sy, sz, 1);
	CGameModel *model = &self->wl.obj.model;
	vec3_t root = *CGameModel_NodePos(model, &tmp, (uint32_t)CGameModel_FindRenderNode(model, "DC_Root"), 0);
	vec3_t w = *CGameModel_NodePos(model, &tmp, (uint32_t)CGameModel_FindRenderNode(model, "DC_WRadius"), 0);
	vec3_t v = *CGameModel_NodePos(model, &tmp, (uint32_t)CGameModel_FindRenderNode(model, "DC_VRadius"), 0);
	float dx = root.x - w.x, dy = root.y - w.y, dz = root.z - w.z;
	self->wRadius = (float)__builtin_sqrt((double)(dy * dy + dx * dx + dz * dz));
	dx = root.x - v.x;
	dy = root.y - v.y;
	dz = root.z - v.z;
	cPrimitive_SetSize(&self->wl.prim, (float)__builtin_sqrt((double)(dy * dy + dx * dx + dz * dz)));
	for (int i = 0; i < g_pWorld->ammo.count; i++) {
		for (int j = 0; j < 4; j++) {
			cWorld *wd = g_pWorld;
			if (!wd->ammo.items || (uint32_t)i >= (uint32_t)wd->ammo.count) {
				__asm__ volatile("int3");	/* the bounds check of Global/Table.h */
			}
			Str_PrintfQuiet(node, 0xff, "DC_%s_%02d", wd->ammo.items[i].name, j + 1);
			self->weapons.nodes[i][j] = CGameModel_FindRenderNode(model, node);
		}
	}
	cWeaponManager_ClearWeaps(&self->weapons);
	cWeaponManager_ClearAmmo(&self->weapons);
	cVehicleEffects_Init(&self->effects);
	cVehicleMotors_InitEffects(&self->motors);
	Entity_SetEmbeddedFX(Veh_Ent(self), "EmbeddedFX");
}

static void cVehicleEntity_SetEmbeddedFX(cEntity *base, const char *fxType) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	if (!strcmp(fxType, "EmbeddedFX")) {
		cEmbeddedFXVehicle *fx = Veh_FX(self);
		if (fx) {
			EFXVeh_Done(fx);
			if (Veh_FX(self)) {
				EFXVeh_Free(Veh_FX(self));
				self->wl.obj.fx = NULL;
			}
		}
		void *mem = operator_new(sizeof(cEmbeddedFXVehicle));
		fx = mem ? cEmbeddedFXVehicle_ctor(mem) : NULL;
		self->wl.obj.fx = (struct cEmbeddedFX *)fx;
		cEmbeddedFXVehicle_SetTraffic(fx, self->typeName[0] == 'T');
		EFXVeh_Init(Veh_FX(self));
		cEmbeddedFXVehicle_SetOwner(Veh_FX(self), Veh_Ent(self));
	}
	cVehicleEffects_Start(&self->effects, fxType);
	cObjEntity_SetEmbeddedFX(Veh_Ent(self), fxType);
}

void cVehicleEntity_StartFade(cVehicleEntity *self) {
	if (Veh_FX(self)) {
		cEmbeddedFXVehicle_StartFade(Veh_FX(self));
	}
}

static void cVehicleEntity_SetFX(cEntity *base, uint32_t fx) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	cObjEntity_SetEffect(Veh_Ent(self), fx);
	if (CGameModel_IsLoaded(&self->pilot)) {
		CGameModel_SetEffect(&self->pilot, (uint32_t)fx);
	}
	cVehicleMotors_SetEffect(&self->motors, fx);
}

static void cVehicleEntity_SetFXParam(cEntity *base, int i, float v) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	cObjEntity_SetEffectParam(Veh_Ent(self), i, v);
	if (CGameModel_IsLoaded(&self->pilot)) {
		uint32_t bits;
		memcpy(&bits, &v, sizeof(bits));
		CGameModel_SetEffectParam(&self->pilot, i, bits);
	}
	cVehicleMotors_SetEffectParam(&self->motors, i, v);
}

static void cVehicleEntity_SetActive(cEntity *elem, byte on) {
	cVehicleEntity *self = (cVehicleEntity *)elem;
	if (on == self->wl.obj.base.active) {
		return;
	}
	if (!on && self->wl.obj.base.active) {
		Controls_Reset(&self->controls);
		cWeaponManager_Update(&self->weapons, 0.005f);
		self->active = 0.0f;
	}
	cWithLifeEntity_SetActive(Veh_Ent(self), on);
	if (CGameModel_IsLoaded(&self->wl.obj.model) && self->pilotNode != -1) {
		if (self->wl.obj.base.active) {
			CGameModel_Enable(&self->pilot);
		} else {
			CGameModel_Disable(&self->pilot);
		}
	}
	cVehicleEffects_SetActive(&self->effects, on);
	cVehicleMotors_SetEnabled(&self->motors, on);
	if (self->slot != -1 && self->wl.obj.base.active) {
		Players_SetOwner(self->slot, Veh_Ent(self));
	}
}

/* the model drawn once with the angles and position of its model (the render pos and rot kept) */
static void cVehicleEntity_RenderNow(cEntity *base) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	vec3_t tmp;

	if (!Obj_GetModel(Veh_Ent(self)) || !CGameModel_IsLoaded(Obj_GetModel(Veh_Ent(self)))) {
		return;
	}
	vec3_t pos = self->wl.obj.renderPos;
	vec3_t rot = self->wl.obj.renderAng;
	self->wl.obj.renderPos = *CGameModel_GetPos(Obj_GetModel(Veh_Ent(self)), &tmp);
	self->wl.obj.renderAng = *CGameModel_GetRot(Obj_GetModel(Veh_Ent(self)), &tmp);
	self->rendering = 1;
	Obj_UpdateModel(Veh_Ent(self));
	uint32_t fx = CGameModel_GetEffect(&self->wl.obj.model, NULL);
	if (fx == 3) {
		Obj_SetEffect(Veh_Ent(self), MODEL_EFFECT_NONE);
	}
	cWithLifeEntity_RenderNow(Veh_Ent(self));
	if (self->pilotNode != -1) {
		CGameModel_RenderNow(&self->pilot, 1);
	}
	cVehicleMotors_Render(&self->motors);
	if (fx == 3) {
		Obj_SetEffect(Veh_Ent(self), MODEL_EFFECT_FADE);
	}
	if (Veh_FX(self)) {
		cEmbeddedFXVehicle_Render(Veh_FX(self));
	}
	self->wl.obj.renderPos = pos;
	self->wl.obj.renderAng = rot;
	Obj_UpdateModel(Veh_Ent(self));
	self->rendering = 0;
}

static void cVehicleEntity_GetCamPoint(cEntity *elem, vec3_t *pos, vec3_t *ang) {
	cVehicleEntity *self = (cVehicleEntity *)elem;
	vec3_t v, r;

	if (!Veh_IsServer() || !self->netCtrl) {
		cObjEntity_GetCamera(Veh_Ent(self), pos, ang);
		return;
	}
	cNetVController *net = Veh_Net(self);
	ang->x = -net->base.ang.x;
	ang->y = net->base.ang.y + 3.1415927f;
	ang->z = 0.0f;
	v.x = self->wl.obj.camOff.x + 0.0f;
	v.y = self->wl.obj.camOff.y + Veh_Net(self)->height;
	v.z = self->wl.obj.camOff.z + 0.0f;
	vec3_t *rp = Vec3_Rotate(&r, &v, ang);
	net = Veh_Net(self);
	pos->x = net->base.pos.x + rp->x;
	pos->y = net->base.pos.y + rp->y;
	pos->z = net->base.pos.z + rp->z;
}

/* ---- the small vtable slots ---- */

static const char *cVehicleEntity_GetClassName(cEntity *base) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	(void)self;
	return VEH_CLASSNAME;
}

int cVehicleEntity_GetOwnerSlot(cEntity *e) {
	return Veh(e)->slot;
}

static float cVehicleEntity_GetWRadius(cEntity *base) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	return self->wRadius;
}

static void cVehicleEntity_UpdateOff(cEntity *base) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	if (Obj_Advances(base)) {
		self->boost = 0.0f;
	}
	cWithLifeEntity_UpdateOff(Veh_Ent(self));
}

static byte cVehicleEntity_IsType(cEntity *base, const char *type) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	if (!strcmp(type, TYEN_CAR)) {
		return 1;
	}
	return cWithLifeEntity_IsType(Veh_Ent(self), type);
}

/* ---- the script variables ---- */

static inline byte Veh_VarFloat(float *f, double *d, int set) {
	if ((byte)set) {
		*f = (float)*d;
	} else {
		*d = *f;
	}
	return 1;
}

static inline byte Veh_VarInt(int *v, int *i, int set) {
	if ((byte)set) {
		*v = *i;
	} else {
		*i = *v;
	}
	return 1;
}

static inline byte Veh_VarFlag(byte *v, int *i, int set) {
	if ((byte)set) {
		*v = *i != 0;
	} else {
		*i = *v != 0;
	}
	return 1;
}

static byte cVehicleEntity_VarF(cEntity *base, const char *name, double *d, int set) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	if (!*name) {
		return 0;
	}
	if (!crt_strncmp("InCtrl_", name, 7) && Controls_VarF(&self->controls, name + 7, d, set)) {
		return 1;
	}
	if (!strncmp(name, "Traf_", 5)) {
		return cVehicleTraffic_VarF(&self->traffic, name + 5, d, set);
	}
	if (cWeaponManager_VarF(&self->weapons, name, d, (byte)set) ||
		cVehicleMotors_VarF(&self->motors, name, d, set)) {
		return 1;
	}
	if (!strcmp(name, "FxBoostEngineTime")) {
		return Veh_VarFloat(&self->fxBoostEngineTime, d, set);
	}
	if (!strcmp(name, "VerticalBalance")) {
		return Veh_VarFloat(&self->vertBalance, d, set);
	}
	if (!strcmp(name, "BoostTime")) {
		if (!(byte)set) {
			*d = self->boostTime;
		} else if (*d >= 2.0 || !Net_IsNetEntity(Veh_Ent(self)) || !g_pApp->flags) {
			self->boostTime = (float)*d;
		}
		return 1;
	}
	if (!strcmp(name, "FxEngineTime")) {
		return Veh_VarFloat(&self->fxEngineTime, d, set);
	}
	if (!strcmp(name, "EMICounter")) {
		return Veh_VarFloat(&self->emi, d, set);
	}
	if (!strcmp(name, "MotorDCnt")) {
		return Veh_VarFloat(&self->cloud, d, set);
	}
	if (!strcmp(name, "MaxSpeed")) {
		if (!(byte)set) {
			cVehicleEntity_UpdateTrust(self);
		}
		return Veh_VarFloat(&self->maxSpeed, d, set);
	}
	if (!strcmp(name, "Fric")) {
		if (!(byte)set) {
			cVehicleEntity_UpdateTrust(self);
		}
		return Veh_VarFloat(&self->friction, d, set);
	}
	if (!strcmp(name, "TrustTime")) {
		return Veh_VarFloat(&self->trustTime, d, set);
	}
	if (!crt_strncmp("Can_", name, 4) && cAutoAim_VarF(&self->autoAim, name + 4, d, set)) {
		return 1;
	}
	if (!(byte)set) {
		if (!strcmp(name, "StrTrust")) {
			cVehicleEntity_UpdateTrust(self);
			*d = self->strTrust;
			return 1;
		}
		if (!strcmp(name, "BackTrust")) {
			cVehicleEntity_UpdateTrust(self);
			*d = self->backTrust;
			return 1;
		}
		if (!strcmp(name, "FrwTrust")) {
			cVehicleEntity_UpdateTrust(self);
			*d = self->frwTrust;
			return 1;
		}
		if (!strcmp(name, "Speed")) {
			*d = self->speed;
			return 1;
		}
	}
	if (!strcmp(name, "WRadius")) {
		return Veh_VarFloat(&self->wRadius, d, set);
	}
	if (!(byte)set && !strcmp(name, "AcMass")) {
		cVehicleEntity_UpdateTrust(self);
		*d = self->acMass;
		return 1;
	}
	if (!strcmp(name, "Style")) {
		Veh_VarFloat(&self->style, d, set);
		if ((byte)set) {
			cVehicleEntity_UpdateTrust(self);
		}
		return 1;
	}
	if (!strcmp(name, "Engine")) {
		Veh_VarFloat(&self->engine, d, set);
		if ((byte)set) {
			cVehicleEntity_UpdateTrust(self);
		}
		return 1;
	}
	return cWithLifeEntity_VarF(Veh_Ent(self), name, d, set);
}

static byte cVehicleEntity_VarI(cEntity *base, const char *name, int *i, int set) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	if (!*name) {
		return 0;
	}
	size_t len = strlen(name);
	if (!strncmp(name, "Traf_", 5)) {
		return cVehicleTraffic_VarI(&self->traffic, name + 5, i, set);
	}
	if (cWeaponManager_VarI(&self->weapons, name, i, (byte)set) ||
		cVehicleMotors_VarI(&self->motors, name, i, set)) {
		return 1;
	}
	if ((byte)set && len == 5 && name[4] == '0' && !strncmp(name, "AnmP", 4)) {
		cVehicleEntity_SetPilotAnim(self, 0, *i);
		return 1;
	}
	if (!strcmp(name, "FixedModel")) {
		return Veh_VarFlag(&self->fixedModel, i, set);
	}
	if (!strcmp(name, "Money")) {
		return Veh_VarInt(&self->money, i, set);
	}
	if (!(byte)set) {
		if (!strcmp(name, "SpeedKmH")) {
			*i = (int)(self->speed / 28.0f);
			return 1;
		}
	} else if (*i && !strcmp(name, "AvoidCrash")) {
		cVehicleEntity_UpdateSpeed(Veh_Ent(self));
		return 1;
	}
	if (!strcmp(name, "isInit")) {
		return Veh_VarFlag(&self->isInit, i, set);
	}
	if (!strcmp(name, "LaunchTaunts")) {
		if ((byte)set) {
			self->launchTaunts = *i > 0;
		} else {
			*i = self->launchTaunts != 0;
		}
		return 1;
	}
	if ((byte)set && !strcmp(name, "ForceVel")) {
		cVehicleEntity_SetNetFlag(Veh_Ent(self), (byte)*i);
		return 1;
	}
	if ((byte)set && !strcmp(name, "ForceAll")) {
		if (Veh_IsServer() && self->netCtrl) {
			self->netCtrl->force = *i ? 2 : 0;
		}
		return 1;
	}
	if (!strcmp(name, "MinLife")) {
		return Veh_VarInt(&self->minLife, i, set);
	}
	if (!strcmp(name, "MaxLife")) {
		return Veh_VarInt(&self->maxLife, i, set);
	}
	if (!strcmp(name, "UsrControl")) {
		if ((byte)set) {
			cVehicleEntity_SetUsrControl(self, *i);
		} else {
			/* not in the original: Coop_UsrRead (include/scrap/coop.h) */
			*i = Coop_UsrRead(self->slot);
		}
		return 1;
	}
	if (!strcmp(name, "isBoost")) {
		if (!(byte)set) {
			*i = cVehicleEntity_IsBoostReady(self);
		} else if (!Net_IsNetEntity(Veh_Ent(self)) || !g_pApp->flags) {
			self->boost = *i ? 0.0f : self->boostTime;
		}
		return 1;
	}
	if (!strcmp(name, "BoostDeact")) {
		if (!(byte)set) {
			*i = self->cloudOn != 0;
		} else if (!Net_IsNetEntity(Veh_Ent(self)) || !g_pApp->flags) {
			self->cloudOn = *i != 0;
		}
		return 1;
	}
	return cWithLifeEntity_VarI(Veh_Ent(self), name, i, set);
}

static byte cVehicleEntity_VarS(cEntity *base, const char *name, char **s, int set) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	if (!*name) {
		return 0;
	}
	size_t len = strlen(name);
	if (!strncmp(name, "Traf_", 5)) {
		return cVehicleTraffic_VarS(&self->traffic, name + 5, s, set);
	}
	if (cWeaponManager_VarS(&self->weapons, name, s, (byte)set) ||
		cVehicleMotors_VarS(&self->motors, name, s, set)) {
		return 1;
	}
	if (!(byte)set && !strcmp(name, "Model")) {
		*s = self->typeName;
		return 1;
	}
	if (len == 5 && name[4] == '0' && !strncmp(name, "MPil", 4)) {
		if ((byte)set) {
			cVehicleEntity_SetPilot(self, 0, *s, 1.0f, 1.0f, 1.0f);
			return 1;
		}
		*s = (char *)cVehicleEntity_GetPilot(self, 0);
		return *s != NULL;
	}
	if (!strcmp(name, "Target")) {
		if ((byte)set) {
			Str_Copy(self->target, *s, 0x80);
		} else {
			*s = self->target;
		}
		return 1;
	}
	if (!crt_strncmp("Can_", name, 4) && cAutoAim_VarS(&self->autoAim, name + 4, s, set)) {
		return 1;
	}
	return cWithLifeEntity_VarS(Veh_Ent(self), name, s, set);
}

static byte cVehicleEntity_VarV(cEntity *base, const char *name, double *x, double *y, double *z, int set) {
	cVehicleEntity *self = (cVehicleEntity *)base;
	vec3_t pos, ang;

	if (!*name) {
		return 0;
	}
	size_t len = strlen(name);
	if (!strncmp(name, "Traf_", 5)) {
		return cVehicleTraffic_VarV(&self->traffic, name + 5, x, y, z, set);
	}
	if (cWeaponManager_VarV(&self->weapons, name, x, y, z, (byte)set) ||
		cVehicleMotors_VarV(&self->motors, name, x, y, z, set)) {
		return 1;
	}
	if (!(byte)set && len == 5 && name[4] <= '3' && name[4] >= '0') {
		if (!strncmp(name, "PPil", 4)) {
			byte r = cVehicleEntity_GetPilotPos(self, name[4] - '0', &pos, &ang);
			if (r) {
				*x = pos.x;
				*y = pos.y;
				*z = pos.z;
			}
			return r;
		}
		if (!strncmp(name, "APil", 4)) {
			byte r = cVehicleEntity_GetPilotPos(self, name[4] - '0', &pos, &ang);
			if (r) {
				*x = (double)ang.x * VEH_DEG_PER_RAD_NUM / VEH_DEG_PER_RAD_DEN;
				*y = (double)ang.y * VEH_DEG_PER_RAD_NUM / VEH_DEG_PER_RAD_DEN;
				*z = (double)ang.z * VEH_DEG_PER_RAD_NUM / VEH_DEG_PER_RAD_DEN;
			}
			return r;
		}
	}
	return cWithLifeEntity_VarV(Veh_Ent(self), name, x, y, z, set);
}

/* ---- the flight ---- */

static cGVar GVar_FreeSpaceMagnetCenterX;

/* the magnet that pulls the ships back to the center in the free space */
#define g_FreeSpaceMagnetCenterX (GVar_FreeSpaceMagnetCenterX.value.f)
static cGVar GVar_FreeSpaceMagnetCenterY;
#define g_FreeSpaceMagnetCenterY (GVar_FreeSpaceMagnetCenterY.value.f)
static cGVar GVar_FreeSpaceMagnetCenterZ;
#define g_FreeSpaceMagnetCenterZ (GVar_FreeSpaceMagnetCenterZ.value.f)
static cGVar GVar_FreeSpaceMagnetLoRadius;
#define g_FreeSpaceMagnetLoRadius (GVar_FreeSpaceMagnetLoRadius.value.f)
static cGVar GVar_FreeSpaceMagnetHiRadius;
#define g_FreeSpaceMagnetHiRadius (GVar_FreeSpaceMagnetHiRadius.value.f)
static cGVar GVar_FreeSpaceMagnetAccel;
#define g_FreeSpaceMagnetAccel (GVar_FreeSpaceMagnetAccel.value.f)

#define VEH_PI_F 0x1.921fb6p+1f
#define VEH_PI_2_F 0x1.921fb6p+0f		/* the limits of the pitch */
#define VEH_TOP_SPEED 28000.0f
#define VEH_BOOST_SPEED 16800.0f		/* at least after a boost */

/* Vehicle_TurnCurve inlined, all in SSE */
static inline float Veh_StepCurve(float x) {
	if (!(__builtin_fabs((double)x) > 1.0)) {
		return x;
	}
	if (x > 0.0f) {
		return (float)__builtin_sqrt((double)x - 0.75) + 0.5f;
	}
	float s = (float)__builtin_sqrt((double)-x - 0.75);
	return -s - 0.5f;
}

/* the thrust towards frwTrust * thrustIn within trustTime, or at once (full thrust or backwards) */
static inline void Veh_StepThrust(cVehicleEntity *self, float dt) {
	float th = self->thrust;

	if (th >= 0.0f) {
		if (self->controls.fullThrust) {
			self->thrust = self->frwTrust * self->controls.acc;
			return;
		}
		float frw = self->frwTrust;
		float t = frw * dt / self->trustTime * self->controls.acc + th;
		self->thrust = t;
		if (t > frw) {
			self->thrust = frw;
		}
		return;
	}
	if (0.0f > self->controls.acc) {
		self->thrust = self->backTrust * self->controls.acc;
	} else {
		self->thrust = 0.0f;
	}
}

/* below the atmosphere: the thrust, the turn, the friction and the speed limit */
static void Veh_StepFly(cVehicleEntity *self, float dt, float ax, float ay) {
	vec3_t in, out;
	float vx = self->wl.obj.vel.x;
	float vy = self->wl.obj.vel.y;
	float vz = self->wl.obj.vel.z;
	float before = (float)__builtin_sqrt((double)(vx * vx + vy * vy + vz * vz));

	in.x = 0.0f;
	in.y = 0.0f;
	in.z = self->thrust * dt;
	const vec3_t *r = Vec3_RotateXY(&out, &in, ax, ay);
	self->wl.obj.vel.x = self->wl.obj.vel.x - r->x;
	self->wl.obj.vel.y = self->wl.obj.vel.y - r->y;
	self->wl.obj.vel.z = self->wl.obj.vel.z - r->z;
	in.x = 0.0f;
	in.z = 0.0f;
	in.y = self->turnSpeedY * dt;
	r = Vec3_RotateXY(&out, &in, self->wl.obj.ang.x, self->wl.obj.ang.y);
	self->wl.obj.vel.x = self->wl.obj.vel.x - r->x;
	self->wl.obj.vel.y = self->wl.obj.vel.y - r->y;
	self->wl.obj.vel.z = self->wl.obj.vel.z - r->z;
	/* the side push of the turn */
	float k = self->turnSpeedX * dt;
	double a = (double)self->wl.obj.ang.y + 1.5707963267948966;
	self->wl.obj.vel.x = (float)sin(a) * k + self->wl.obj.vel.x;
	self->wl.obj.vel.z = (float)cos(a) * k + self->wl.obj.vel.z;
	float fx = self->wl.obj.vel.x * dt;
	float fy = self->wl.obj.vel.y * dt;
	float fz = self->wl.obj.vel.z * dt;
	float fr = self->friction;
	fx = fx * fr;
	fy = fy * fr;
	fz = fz * fr;
	self->wl.obj.vel.x = self->wl.obj.vel.x - fx;
	self->wl.obj.vel.y = self->wl.obj.vel.y - fy;
	self->wl.obj.vel.z = self->wl.obj.vel.z - fz;
	vx = self->wl.obj.vel.x;
	vy = self->wl.obj.vel.y;
	vz = self->wl.obj.vel.z;
	float sp = (float)__builtin_sqrt((double)(vx * vx + vy * vy + vz * vz));
	float ms = self->maxSpeed;
	self->speed = sp;
	/* above MaxSpeed it does not get faster than it was */
	if (sp > ms && sp >= before) {
		float lim = Float_MaxSS(ms, before);
		float f = lim / sp;
		self->wl.obj.vel.x = f * self->wl.obj.vel.x;
		self->wl.obj.vel.y = self->wl.obj.vel.y * f;
		self->wl.obj.vel.z = self->wl.obj.vel.z * f;
		self->speed = lim;
	}
}

static void Veh_StepMagnet(cVehicleEntity *self, float dt) {
	float dy = g_FreeSpaceMagnetCenterY - self->wl.obj.base.pos.y;
	float dx = g_FreeSpaceMagnetCenterX - self->wl.obj.base.pos.x;
	float dz = g_FreeSpaceMagnetCenterZ - self->wl.obj.base.pos.z;
	float d = (float)__builtin_sqrt((double)(dy * dy + dx * dx + dz * dz));
	float lo = g_FreeSpaceMagnetLoRadius;

	if (!(d > lo)) {
		return;
	}
	float hi = g_FreeSpaceMagnetHiRadius;
	float m = Float_MinSS(hi, d);
	float f = (m - lo) / (hi - lo) * g_FreeSpaceMagnetAccel / m;
	float px = dx * dt;
	float py = dy * dt;
	float pz = dz * dt;
	self->wl.obj.vel.x = f * px + self->wl.obj.vel.x;
	self->wl.obj.vel.y = f * py + self->wl.obj.vel.y;
	self->wl.obj.vel.z = f * pz + self->wl.obj.vel.z;
}

/* the flight of dt: thrust, turn, boost, friction, the fall above the atmosphere and the free space magnet */
static void cVehicleEntity_Step(cVehicleEntity *self, float dt) {
	vec3_t in, out;
	byte high = self->wl.obj.base.pos.y > g_AtmosphereLimit;
	float sx = Veh_StepCurve(self->controls.hRot);
	float sy = Veh_StepCurve(self->controls.vRot);

	if (self->pushTime > 0.0f) {
		self->pushTime = self->pushTime - dt;
		float k = dt * 1000.0f / self->wl.mass;
		self->wl.obj.vel.x = k * self->push.x + self->wl.obj.vel.x;
		self->wl.obj.vel.y = self->wl.obj.vel.y + self->push.y * k;
		self->wl.obj.vel.z = self->wl.obj.vel.z + self->push.z * k;
	}
	Veh_StepThrust(self, dt);
	float tx = self->controls.str;
	float ay = self->wl.obj.ang.y - tx * VEH_PI_F * 0.125f;
	self->turnSpeedX = tx * self->strTrust;
	float ty = self->controls.vStr;
	float ax = self->wl.obj.ang.x - ty * VEH_PI_F * 0.125f;
	self->turnSpeedY = ty * self->strTrust;
	/* the boost: forward at the boost speed */
	if (!self->traffic.active && !self->cloudOn && self->controls.boostKey && 0.0f >= self->boost &&
		self->thrust > self->frwTrust * 0.5f) {
		float s = self->speed;
		self->cloud = 0.0f;
		self->boost = self->boostTime;
		if (15400.0f > s) {
			self->speed = VEH_BOOST_SPEED;
		} else {
			self->speed = s + 1400.0f;
		}
		in.x = 0.0f;
		in.y = 0.0f;
		in.z = -self->speed;
		self->wl.obj.vel = *Vec3_RotateXY(&out, &in, ax, ay);
		cVehicleEntity_StartBoost(self);
	}
	if (high) {
		/* above the atmosphere the ship falls back, slower towards the space limit */
		float lim = (g_SpaceLimit - self->wl.obj.base.pos.y) * VEH_BOOST_SPEED / (g_SpaceLimit - g_AtmosphereLimit);
		float vy = self->wl.obj.vel.y - g_DebrisDefault * dt;
		self->wl.obj.vel.y = vy;
		if (vy > lim) {
			self->wl.obj.vel.y = lim;
		}
		float pitch = self->wl.obj.ang.x;
		self->thrust = 0.0f;
		if (pitch > 0.0f) {
			self->wl.obj.ang.x = pitch - dt;
		}
	} else {
		Veh_StepFly(self, dt, ax, ay);
	}
	if (g_FreeSpaceMagnet) {
		Veh_StepMagnet(self, dt);
	}
	float sp = self->speed;
	if (sp > VEH_TOP_SPEED) {
		float f = VEH_TOP_SPEED / sp;
		self->wl.obj.vel.x = f * self->wl.obj.vel.x;
		self->wl.obj.vel.y = self->wl.obj.vel.y * f;
		self->wl.obj.vel.z = self->wl.obj.vel.z * f;
		self->speed = VEH_TOP_SPEED;
	}
	self->wl.obj.base.pos.x = self->wl.obj.base.pos.x + self->wl.obj.vel.x * dt;
	self->wl.obj.base.pos.y = self->wl.obj.vel.y * dt + self->wl.obj.base.pos.y;
	self->wl.obj.base.pos.z = self->wl.obj.vel.z * dt + self->wl.obj.base.pos.z;
	/* the turn gets slower with the speed */
	float ms = self->maxSpeed;
	float g = (ms + ms) / (self->speed + ms);
	float rx = g * sy;
	self->wl.obj.rotVel.x = rx;
	float pitch = rx * dt + self->wl.obj.ang.x;
	self->wl.obj.ang.x = pitch;
	if (pitch > VEH_PI_2_F) {
		self->wl.obj.ang.x = VEH_PI_2_F;
	} else if (-VEH_PI_2_F > pitch) {
		self->wl.obj.ang.x = -VEH_PI_2_F;
	}
	float s2 = sx + sx;
	float roll = (float)atan((double)(s2 - self->controls.str)) * 0.5f;
	self->roll = roll;
	float az = self->wl.obj.ang.z;
	float rz = (roll - az) * 4.0f;
	self->wl.obj.rotVel.z = rz;
	float ry = s2 * g;
	self->wl.obj.rotVel.y = ry;
	self->wl.obj.ang.z = rz * dt + az;
	self->wl.obj.ang.y = ry * dt + self->wl.obj.ang.y;
}

static cGVar GVar_HiRacerFov;

/* ---- the model and the camera of a slot ---- */

#define g_HiRacerFov (GVar_HiRacerFov.value.f)		/* degrees at top speed */
static cGVar GVar_LoRacerFov;
#define g_LoRacerFov (GVar_LoRacerFov.value.f)
static cGVar GVar_MotorTrustRotationX;
#define g_MotorTrustRotationX (GVar_MotorTrustRotationX.value.f)
static cGVar GVar_MotorTrustRotationY;
#define g_MotorTrustRotationY (GVar_MotorTrustRotationY.value.f)
static cGVar GVar_PilotViewDist;
#define g_PilotViewDist (GVar_PilotViewDist.value.f)	/* the pilot is drawn nearer to the camera */

#define VEH_CAM_PITCH -0x1.0c1524p-2f			/* -15 degrees */
#define VEH_FLOAT_PERIOD 25.132741228718345		/* 8 pi */

/* the camera of a player ship: the shake, the field of view by the speed, the distance and the motion blur */
static void Veh_UpdateCamera(cVehicleEntity *self) {
	cFollowCamEntity *cam = (cFollowCamEntity *)self->wl.obj.cam;
	float sh = self->shake;
	float lo = -sh;
	double range = (double)(sh - Float_Keep(lo));
	float r = (float)((double)(crt_rand() & 0x7fff) * 3.051850947599719e-05 * range + (double)lo);

	cam->camRot = r * 0x1.99999ap-7f;
	float fov = (g_HiRacerFov - g_LoRacerFov) * self->smoothSpeed / VEH_TOP_SPEED + g_LoRacerFov;
	cam->base.cam.fov = (float)((double)fov * M_PI_D / 180.0);
	cam->camDist = self->slot == 1 ? g_VehicleCamDist2 : g_VehicleCamDist;
	cam->camAng = VEH_CAM_PITCH;
	float m = cam->quakeTime * 4.0f;
	float c = 0x1.666666p-2f;
	float lim = c > m ? m : c;
	float q = self->shake * 0x1.99999ap-1f;
	float blur = lim > q ? Float_MinSS(m, c) : q;
	g_MotionBlurFactorBegin = 0.0f;
	g_MotionBlurFactorEnd = blur;
	g_MotionBlurOffVar = 0.0f;
	g_MotionBlurTime = 0.0f;
	g_MotionBlurEndTime = 0.0f;
}

/* the floating of the model and its tilt by the acceleration */
static void Veh_UpdateFloating(cVehicleEntity *self, float t, vec3_t *rot, vec3_t *pos) {
	float k = Float_MaxSS(0.5f, 1.0f - self->speed / VEH_BOOST_SPEED);
	float amp = (g_VehicleEditingMode ? 0x1.99999ap-3f : g_FXVehicleFloatingFactor) * k;

	pos->x = (float)(sin((double)t * 0.9) * 10.0) * amp + pos->x;
	pos->y = (float)(sin((double)t) * 10.0) * amp + pos->y;
	pos->z = (float)(sin((double)t * 1.1) * 10.0) * amp + pos->z;
	float rz = (float)(sin((double)(t + t)) / VEH_FLOAT_PERIOD) * amp + rot->z;
	float rx = (float)(sin((double)(t * 0x1.b33334p+0f)) / VEH_FLOAT_PERIOD) * amp + rot->x;
	rot->y = (float)(sin((double)(t * 0x1.266666p+1f)) / VEH_FLOAT_PERIOD) * amp + rot->y;
	rot->x = (float)atan((double)(self->localAcc.z / VEH_BOOST_SPEED)) * g_MotorTrustRotationY *
		self->vertBalance + rx;
	rot->z = (float)atan((double)(self->localAcc.x / -VEH_BOOST_SPEED)) * g_MotorTrustRotationX *
		self->vertBalance + rz;
}

/* the pilot model at its node when the camera is near or the ship is the target of player 0 */
static void Veh_UpdatePilotModel(cVehicleEntity *self, const vec3_t *pos, float dt) {
	vec3_t cam, ang, ppos;
	matrix_t mtx;
	byte near = 0;

	if (g_SplitScreenGame || self->wl.obj.base.active) {
		cam = g_pWorld->camPos[g_pWorld->curCam];
		float dy = pos->y - cam.y;
		float dx = pos->x - cam.x;
		float dz = pos->z - cam.z;
		float r = g_PilotViewDist;
		near = r * r > dy * dy + dx * dx + dz * dz;
	}
	byte target = 0;
	if (!near) {
		cEntity *u = cWorld_GetUsrEntity(g_pWorld, 0);
		if (u && Entity_IsType(u, TYEN_CAR) && Veh(u)->target[0]) {
			/* the first two bytes as a short, then the rest */
			uint16_t a, b;
			memcpy(&a, self->wl.obj.base.name, 2);
			memcpy(&b, Veh(u)->target, 2);
			target = a == b && !strcmp(self->wl.obj.base.name + 2, Veh(u)->target + 2);
		}
	}
	if (!self->wl.obj.base.active || (!near && !target)) {
		if (self->pilotNode != -1 && CGameModel_IsEnabled(&self->pilot)) {
			CGameModel_Disable(&self->pilot);
		}
		return;
	}
	if (self->pilotNode == -1) {
		return;
	}
	if (near) {
		CGameModel_Enable(&self->pilot);
	} else {
		CGameModel_Disable(&self->pilot);
	}
	CGameModel_NodeMatrix(&self->wl.obj.model, &mtx, (uint32_t)self->pilotNode, 0, NULL, 0);
	CGameModel_SetRot(&self->pilot, Matrix_GetEuler(&mtx, &ang));
	ppos.x = mtx.m[12];
	ppos.y = mtx.m[13];
	ppos.z = mtx.m[14];
	CGameModel_SetPos(&self->pilot, &ppos);
	cVehicleEntity_UpdatePilot(self, 0, dt);
}

/* the model of the slot (the wobble above the atmosphere, the floating, the tilt), the player camera, the
 * pilot, the motors and the effects */
static void cVehicleEntity_UpdateModel(cEntity *elem) {
	cVehicleEntity *self = (cVehicleEntity *)elem;
	vec3_t rot, pos;
	float h = (self->wl.obj.base.pos.y - g_AtmosphereLimit) / (g_SpaceLimit - g_AtmosphereLimit);
	float t = Timer_GetTime(&self->wl.obj.timer) + self->timeOfs;

	rot = self->wl.obj.renderAng;
	pos = self->wl.obj.renderPos;
	if (self->fixedModel) {
		rot.x = 0.0f;
		rot.y = 0.0f;
		rot.z = 0.0f;
	}
	/* the wobble above the atmosphere */
	h = Float_MinSS(1.0f, h);
	if (h > 0.0f) {
		double s = sin((double)(t * 0x1.333334p-1f)) * (double)h;
		rot.x = (float)(s + s) + rot.x;
		rot.y = (float)(sin((double)(t * 0.5f)) * (double)h * 1.600000023841858) + rot.y;
		rot.z = (float)(sin((double)(t * 0x1.666666p-1f)) * (double)h * 1.100000023841858) + rot.z;
	}
	if (self->wl.obj.cam && self->slot != -1) {
		Veh_UpdateCamera(self);
	}
	if (self->fixedModel || self->wl.obj.cam ||
		(self->wl.obj.move.active && self->wl.obj.move.time >= self->wl.obj.move.moveTime && CGameModel_IsVisible(&self->wl.obj.model))) {
		Veh_UpdateFloating(self, t, &rot, &pos);
	}
	if (CGameModel_IsLoaded(&self->wl.obj.model)) {
		float dt = cTimer_GetDelta(&self->wl.obj.timer);
		CGameModel_SetRot(&self->wl.obj.model, &rot);
		CGameModel_SetPos(&self->wl.obj.model, &pos);
		Veh_UpdatePilotModel(self, &pos, dt);
		cVehicleMotors_Update(Vehicle_Motors(self));
		if (!self->rendering) {
			cVehicleEffects_Update(&self->effects, dt);
		}
	}
	if (Veh_FX(self) && !self->rendering) {
		EFXVeh_Update(Veh_FX(self));
	}
}

/* the vtable of cVehicleEntity */
static const cWithLifeEntityVtbl cVehicleEntity_vftable = {
	.base.base.Update = cVehicleEntity_Update,
	.base.base.Render = cEntity_Render,
	.base.base.UpdateOff = cVehicleEntity_UpdateOff,
	.base.base.Free = cVehicleEntity_Free,
	.base.base.GetClassName = cVehicleEntity_GetClassName,
	.base.base.IsType = cVehicleEntity_IsType,
	.base.base.GetPos = cObjEntity_GetPos,
	.base.base.SetPos = cWithLifeEntity_SetPos,
	.base.base.SetActive = cVehicleEntity_SetActive,
	.base.base.TestLine = cWithLifeEntity_TestLine,
	.base.base.TestSphere = cWithLifeEntity_TestSphere,
	.base.base.Touch = cVehicleEntity_Touch,
	.base.base.SetModel = cVehicleEntity_SetModel,
	.base.base.GetTargetAngle = cObjEntity_GetTargetAngle,
	.base.base.AimWeapon = cEntity_AimWeapon,
	.base.base.SetEmbeddedFX = cVehicleEntity_SetEmbeddedFX,
	.base.base.VarI = cVehicleEntity_VarI,
	.base.base.VarF = cVehicleEntity_VarF,
	.base.base.VarS = cVehicleEntity_VarS,
	.base.base.VarV = cVehicleEntity_VarV,
	.base.base.Unused20 = cEntity_Unused20,
	.base.base.Unused21 = cEntity_Unused21,
	.base.base.GetAI = cEntity_GetAI,
	.base.Tick = cVehicleEntity_Tick,
	.base.UpdateModel = cVehicleEntity_UpdateModel,
	.base.GetNodeSlot = cWithLifeEntity_GetNodeSlot,
	.base.GetRenderPos = cObjEntity_GetRenderPos,
	.base.GetRenderAng = cObjEntity_GetRenderAng,
	.base.GetSndAng = cObjEntity_GetSndAng,
	.base.GetViewPos = cObjEntity_GetRenderPos,
	.base.GetViewAng = cObjEntity_GetRenderAng,
	.base.GetSndPos = cWithLifeEntity_GetSndPos,
	.base.GetAng = cObjEntity_GetAng,
	.base.SetAng = cObjEntity_SetAng,
	.base.GetVel = cObjEntity_GetVel,
	.base.SetVel = cVehicleEntity_SetVel,
	.base.GetRotVel = cObjEntity_GetRotVel,
	.base.SetRotVel = cObjEntity_SetRotVel,
	.base.GetModel = cObjEntity_GetModel,
	.base.GetCamera = cVehicleEntity_GetCamPoint,
	.base.GetRadius = cVehicleEntity_GetWRadius,
	.base.NetWrite = cVehicleEntity_NetWrite,
	.base.NetNeedsSend = cEntity_NetNeedsSendTrue,
	.base.NetRead = cVehicleEntity_NetRead,
	.base.SetEffect = cVehicleEntity_SetFX,
	.base.SetEffectParam = cVehicleEntity_SetFXParam,
	.base.Render = cVehicleEntity_RenderNow,
	.CheckLife = cWithLifeEntity_CheckLife,
	.UnlinkListen = cWithLifeEntity_Vf48,
	.OnDeath = cWithLifeEntity_OnDeath,
	.OnDamage = cWithLifeEntity_OnDamage,
	.SetMass = cVehicleEntity_SetMass,
	.GetAction = cWithLifeEntity_GetAction,
	.GetActCtrl = cWithLifeEntity_GetActCtrl,
	.SetActCtrl = cWithLifeEntity_SetActCtrl,
	.IsEMIed = cVehicleEntity_IsEMIed,
};

static const char str_Go[] = "Go";
static const char str_Left[] = "Left";
static const char str_Right[] = "Right";
static const char str_Relax[] = "Relax";
static const char str_Back[] = "Back";
cGVar GVar_TopLimit;
cGVar GVar_AtmosphereLimit;

/* the dynamic initializers of the globals here, run in the order of src/standalone/crtxc.inc */
INIT_GVAR_FLOAT(Init_GVar_AmorPieceWeight, &GVar_AmorPieceWeight, "AmorPieceWeight", 0, "Weight that minds 1 armor value", 10.0f)
INIT_GVAR_FLOAT(Init_GVar_MotorDownFactor, &GVar_MotorDownFactor, "MotorDownFactor", 0, "When the ship engines are hacked, factor used to replace de real engine values", 0.25f)
INIT_GVAR_FLOAT(Init_GVar_LoRacerFov, &GVar_LoRacerFov, "LoRacerFov", 2, "Camera Field of view in racing conditions. (stoped)", 80.0f)
INIT_GVAR_FLOAT(Init_GVar_HiRacerFov, &GVar_HiRacerFov, "HiRacerFov", 2, "Camera Field of view in racing conditions. (terminal velocity)", 105.0f)
INIT_GVAR_FLOAT(Init_GVar_NPCSndMotorVolFactor, &GVar_NPCSndMotorVolFactor, "NPCSndMotorVolFactor", 0, "Indicates the extra factor for NPC ship motor engines", 3.0f)
INIT_GVAR_INT(Init_GVar_VehicleEditingMode, &GVar_VehicleEditingMode, "VehicleEditingMode", 0, "1 to set the vehicle entities in editing mode.", 0)
FINI_GVAR_STRING(Fini_GVar_ShipPathFmt, &GVar_ShipPathFmt)
INIT_GVAR_STRING(Init_GVar_ShipPathFmt, Fini_GVar_ShipPathFmt, &GVar_ShipPathFmt, "ShipPathFmt", 0, "The full path of the Ships", "Models/Vehicles/Ships/%s/%s.m3d")
FINI_GVAR_STRING(Fini_GVar_VeCharsPathFmt, &GVar_VeCharsPathFmt)
INIT_GVAR_STRING(Init_GVar_VeCharsPathFmt, Fini_GVar_VeCharsPathFmt, &GVar_VeCharsPathFmt, "VeCharsPathFmt", 0, "The full path of the Vehicle Characters.", "Models/Vehicles/Characters/%s/%s.m3d")
INIT_GVAR_FLOAT(Init_GVar_FreeSpaceMagnetLoRadius, &GVar_FreeSpaceMagnetLoRadius, "FreeSpaceMagnetLoRadius", 0, "Small radius for the freespacemagnet", 90000.0f)
INIT_GVAR_FLOAT(Init_GVar_FreeSpaceMagnetHiRadius, &GVar_FreeSpaceMagnetHiRadius, "FreeSpaceMagnetHiRadius", 0, "Big   radius for the freespacemagnet", 95000.0f)
INIT_GVAR_FLOAT(Init_GVar_FreeSpaceMagnetAccel, &GVar_FreeSpaceMagnetAccel, "FreeSpaceMagnetAccel", 0, "Big   radius for the freespacemagnet", 56000.0f)
INIT_GVAR_FLOAT(Init_GVar_FreeSpaceMagnetCenterX, &GVar_FreeSpaceMagnetCenterX, "FreeSpaceMagnetCenterX", 0, "Center of the sphere freespacemagnet", 0.0f)
INIT_GVAR_FLOAT(Init_GVar_FreeSpaceMagnetCenterY, &GVar_FreeSpaceMagnetCenterY, "FreeSpaceMagnetCenterY", 0, "Center of the sphere freespacemagnet", 0.0f)
INIT_GVAR_FLOAT(Init_GVar_FreeSpaceMagnetCenterZ, &GVar_FreeSpaceMagnetCenterZ, "FreeSpaceMagnetCenterZ", 0, "Center of the sphere freespacemagnet", 0.0f)
INIT_GVAR_FLOAT(Init_GVar_VehicleCrashAccLo, &GVar_VehicleCrashAccLo, "VehicleCrashAccLo", 0, "Maximun SpeedChange to detect crash in cm/seg^2", 168000.0f)
INIT_GVAR_FLOAT(Init_GVar_VehicleCrashAccMed, &GVar_VehicleCrashAccMed, "VehicleCrashAccMed", 0, "Beyond this value, is a medium crash cm/seg^2", 336000.0f)
INIT_GVAR_FLOAT(Init_GVar_VehicleCrashAccHi, &GVar_VehicleCrashAccHi, "VehicleCrashAccHi", 0, "Beyond this value, is a serious crash cm/seg^2", 504000.0f)
INIT_GVAR_FLOAT(Init_GVar_VehicleCrashAccHev, &GVar_VehicleCrashAccHev, "VehicleCrashAccHev", 0, "Beyond this value, is a Heavy crash cm/seg^2", 672000.0f)
INIT_GVAR_FLOAT(Init_GVar_VehicleCrashMinTime, &GVar_VehicleCrashMinTime, "VehicleCrashMinTime", 0, "Safe Last crash time detector.", 1.0f)
INIT_GVAR_FLOAT(Init_GVar_FxSpeedVariation, &GVar_FxSpeedVariation, "FxSpeedVariation", 0, "Speed of variation of Speed FX", 4.0f)
INIT_GVAR_FLOAT(Init_GVar_FxAngVariation, &GVar_FxAngVariation, "FxAngVariation", 0, "Speed of variation of Angle FX", 4.0f)
INIT_GVAR_FLOAT(Init_GVar_FxVelVariation, &GVar_FxVelVariation, "FxVelVariation", 0, "Speed of variation of Velocity FX", 6.0f)
INIT_GVAR_FLOAT(Init_GVar_FxAccVariation, &GVar_FxAccVariation, "FxAccVariation", 0, "Speed of variation of Acceleration FX", 6.0f)
INIT_GVAR_FLOAT(Init_GVar_FxBoostTimeDuration, &GVar_FxBoostTimeDuration, "FxBoostTimeDuration", 0, "Time of the boost FX", 2.0f)
INIT_GVAR_FLOAT(Init_GVar_MotorTrustRotationX, &GVar_MotorTrustRotationX, "MotorTrustRotationX", 0, "Rotation X Speed produced by the motor trust", 0.25f)
INIT_GVAR_FLOAT(Init_GVar_MotorTrustRotationY, &GVar_MotorTrustRotationY, "MotorTrustRotationY", 0, "Rotation Y Speed produced by the motor trust", 0.25f)
INIT_GVAR_FLOAT(Init_GVar_PilotViewDist, &GVar_PilotViewDist, "PilotViewDist", 0, "Maximun Distance for show the Ship Pilot", 22000.0f)
INIT_GVAR_FLOAT(Init_GVar_AtmosphereLimit, &GVar_AtmosphereLimit, "AtmosphereLimit", 0, "The atmosphere end", 6726.0f)
INIT_GVAR_FLOAT(Init_GVar_TopLimit, &GVar_TopLimit, "TopLimit", 0, "The hi map limit, after the atmosphere", 9000.0f)
