/*
 * NetRep: the replication of the world from a headless instance to its clients (stage M3a of the multiplayer plan),
 * the pure part without the engine (src/netrep, unit tests in src/netrep/test). The instance (src/game/App/Replicate.c)
 * fills one snapshot of the replicated entities per NETREP_SNAP_HZ, this code picks per client what to send and
 * encodes it; the watcher (src/game/App/Watch.c) decodes it into its proxies. Not in the original.
 *
 * Entities have a slot (the net id, 0..NETREP_MAX_ENTS-1) and a look (a string of how the client builds its proxy,
 * sent once per client). Every entity state is quantised (NetRepState) and kept for the last NETREP_HIST snapshots.
 * Per client and slot the server keeps the state the client acked (the base): a record is a delta against it, or
 * the full state when there is none (a create, with the look string while the client has not acked it) or the base
 * is too old. A client acks every message it took (its newest message number and a bit for each of the 32 before)
 * in its ack message (unreliable); an entity that leaves the client's interest or dies gets a remove record until a
 * remove newer than everything else sent of it is acked, only then the slot may be reused.
 *
 * Snapshot messages fit one unreliable Net2 message (NETREP_MSG_MAX); a snapshot is split into several messages, each
 * of them complete on its own, so a lost one costs only its records. Per client the interest is the entities in grid
 * cells within a radius of its view point; the records are ordered by priority (distance, size of the change, how
 * long they waited) and written until the byte budget of the snapshot (the client's rate) is used.
 *
 * Players (stage M3b): a client that says so in its hello gets a player (an entity of its own, include/scrap/players.h)
 * and is told its slot with a player message whenever it changes (a ship taken, left). Its ack messages carry its
 * input at NETREP_TICK_HZ: the inputs of the last NETREP_INPUT_REDUNDANCY ticks (a lost message costs nothing while
 * the next one comes in time), each for the server tick it is meant for, and the server time the client shows the
 * other entities at (for the lag compensation of the hits). The server keeps the inputs by tick (NetRepInBuf) and
 * runs each on its tick; late ones are dropped, a missing one repeats the input before. The client predicts its own
 * entity with the same movement code, keeps its predicted states by tick (NetRepPredHist) and goes back to the
 * server's state when a snapshot shows it went elsewhere, with the inputs after that tick run again. Its clock
 * (NetRepClock) follows the server ticks plus half the round trip.
 *
 * Wire format: little endian, varints are LEB128 (7 bits a byte), signed ones zigzag. Messages start with a type byte:
 *   'H' hello, client to server, reliable: version u16, rate u32 (bytes per second the client takes), flags u8
 *       (NETREP_HELLO_PLAY)
 *   'W' welcome, server to client, reliable: version u16, tick Hz u8, snapshot Hz u8, tick u32, view point 3 x i32,
 *       level (u8 length + text)
 *   'P' player, server to client, reliable: player u8, slot u16 (NETREP_NO_SLOT none), kind u8, tick u32 (the first
 *       tick of the slot as the player's), the movement constants of the entity the client's copy needs for the same
 *       movement (a ship's thrust, speed, friction, mass, radius; set by the scripts that made it): count u8, floats
 *       (u32 bits)
 *   'A' ack, client to server, unreliable: newest message u16, bits u32, view point 3 x i32 (whole units); a player
 *       adds: inputs u8, then with inputs the tick of the newest u32, the shown server time u32 (ms) and the inputs,
 *       newest first, each: ticks back from the one before u8 (0 for the newest), move 3 x i8, rot 2 x i16,
 *       buttons u16, weapon u8, slot u16 (the own slot it was made for: the server drops an input of another)
 *   'S' snapshot, server to client, unreliable: message u16, snapshot u32, tick u32, records u16, records
 *   'Q' status of a player, server to its client, unreliable, with a snapshot when it changed (at least once a
 *       second): tick u32, money svarint, alarm level u8 (255 = 1), flags u8 (NETREP_ST_*), ammo count u8 and the
 *       ammo of the own ship by kind, u16 each (stage M4a)
 * A record: slot varint, op u8 (NETREP_OP_* in bits 0-1, NETREP_REC_LOOK bit 2), then for a remove nothing; else for a
 * delta the age of its base in snapshots (varint), for a create kind u8 and look varint (+ u8 length and the text with
 * NETREP_REC_LOOK), then the field mask (varint) and the fields of the mask (delta: against the base, full: against
 * zero): pos 3 svarints, ang 3 svarints (16 bit wrap), vel 3 svarints, dt varint, life svarint, flags u8,
 * ctrl 2 x i8, act0 and act1 varint action + varint time, view 2 svarints (16 bit wrap), weapon u8, the class block:
 * a mask of its values (varint, bit i for x[i]) and those values (svarints, delta: against the base).
 *   'E' shots, server to client, unreliable, with a snapshot: tick u32, count u8, then each shot (NetRepShot): shooter
 *       slot varint, weapon u8, shots u8, target slot u16 (NETREP_NO_SLOT: a point), the point 3 svarints (positions'
 *       quantum), the point of the shot before 3 svarints (against the point) (stage M4a)
 */
#ifndef SCRAP_NETREP_H
#define SCRAP_NETREP_H

#include <stdint.h>

#define NETREP_VERSION 4
#define NETREP_TICK_HZ 30
#define NETREP_SNAP_HZ 20
#define NETREP_MAX_ENTS 8192		/* slots */
#define NETREP_MAX_LOOKS 1024
#define NETREP_LOOK_MAX 200			/* bytes of a look string without its zero */
#define NETREP_HIST 32				/* snapshots of states kept (server) and of bases (client) */
#define NETREP_FULL_AGE 24			/* a base this many snapshots old: full state instead of a delta */
#define NETREP_SENT 128				/* messages per client remembered for their acks */
#define NETREP_MSG_MAX 1159			/* NET2_MAX_UNRELIABLE */
#define NETREP_MSG_HEADER 13
#define NETREP_MAX_MSGS 8			/* per client and snapshot */
#define NETREP_MSG_OVERHEAD 40		/* bytes of a Net2 packet around a message: header, tag, chunk, acks */
#define NETREP_LAYERS 2				/* action layers of a character */
#define NETREP_X 24					/* values of the class block (NetRepState.x) */

#define NETREP_POS_SCALE 4.0f		/* steps per unit (cm) */
#define NETREP_ANG_SCALE 10430.378f	/* steps per radian: 65536 a turn */

#define NETREP_RATE_MIN 4096
#define NETREP_RATE_MAX (1 << 20)
#define NETREP_RATE_DEFAULT 49152
#define NETREP_RADIUS 60000.0f		/* default interest radius (units) */
#define NETREP_CELL 8000.0f			/* grid cell */
#define NETREP_KEEP 1.15f			/* an entity stays in the interest up to this times the radius */

/* entity kinds */
#define NETREP_SHIP 1
#define NETREP_CHAR 2
#define NETREP_MISSILE 3			/* the projectiles of the weapons */
#define NETREP_ITEM 4				/* the items made after the level's start (the money dead ships drop, ...) */
#define NETREP_DEAD 4				/* the kind of the player message without a slot: the player died */

/* record ops */
#define NETREP_OP_DELTA 0
#define NETREP_OP_FULL 1
#define NETREP_OP_CREATE 2
#define NETREP_OP_REMOVE 3
#define NETREP_REC_LOOK 4

/* fields of the mask */
#define NETREP_F_POS 0x001
#define NETREP_F_ANG 0x002
#define NETREP_F_VEL 0x004
#define NETREP_F_DT 0x008
#define NETREP_F_LIFE 0x010
#define NETREP_F_FLAGS 0x020
#define NETREP_F_CTRL 0x040
#define NETREP_F_ACT0 0x080
#define NETREP_F_ACT1 0x100
#define NETREP_F_VIEW 0x200
#define NETREP_F_WEAP 0x400
#define NETREP_F_X 0x800			/* the class block */
#define NETREP_F_ALL 0xfff

/* bits of NetRepState.flags */
#define NETREP_FL_ACTIVE 0x01
#define NETREP_FL_FALLING 0x02
#define NETREP_FL_INPLACE 0x02		/* ship: moved into its place by the scripts (cVehicleEntity_InPlace) */
#define NETREP_FL_WALKING 0x04
#define NETREP_FL_PLAYER 0x08		/* a player's entity */
#define NETREP_FL_FIRE 0x10			/* ship: the fire key is down */
#define NETREP_FL_SIREN 0x20		/* ship: its player's siren is on (include/scrap/faction.h) */
#define NETREP_FL_SLOW 0x40			/* a player's entity in a bullet time (its steps slower, include/scrap/faction.h) */
#define NETREP_FL_ASLEEP 0x80		/* a player's character asleep (no input) */

/* message types */
#define NETREP_MSG_HELLO 'H'
#define NETREP_MSG_WELCOME 'W'
#define NETREP_MSG_ACK 'A'
#define NETREP_MSG_SNAP 'S'
#define NETREP_MSG_PLAYER 'P'
#define NETREP_MSG_STATUS 'Q'
#define NETREP_MSG_SHOTS 'E'

#define NETREP_HELLO_PLAY 0x01		/* the client wants a player */
#define NETREP_NO_SLOT 0xffff
#define NETREP_PHYS_MAX 16			/* movement constants of a player message */

/* the quantised state of an entity */
typedef struct NetRepState {
	int32_t pos[3];					/* 1 / NETREP_POS_SCALE units */
	int32_t vel[3];					/* units per second */
	uint16_t ang[3];				/* euler angles, 65536 a turn */
	uint16_t view[2];				/* character: the view angles x, y */
	int16_t life;
	uint8_t flags;					/* NETREP_FL_ */
	int8_t ctrl[2];					/* ship: thrust and turn input, -127..127 */
	uint16_t dt;					/* ms of the sample after the tick of its snapshot */
	uint16_t act[NETREP_LAYERS];	/* character: action of the layer + 1, 0 none */
	uint32_t actTime[NETREP_LAYERS];	/* ms in the action */
	uint8_t weapon;					/* ship: the weapon in use */
	int32_t x[NETREP_X];			/* the class block: values whose meaning the kind gives (the replication v2 of
									   include/scrap/repent.h; all 0 in the first replication) */
} NetRepState;

/* byte writer and reader; a writer that ran out of room or a reader that ran past the end sets bad */
typedef struct NetRepBuf {
	uint8_t *p;
	int size, cap;
	int bad;
} NetRepBuf;

typedef struct NetRepReader {
	const uint8_t *p;
	int size, pos;
	int bad;
} NetRepReader;

void NetRepBuf_Init(NetRepBuf *w, uint8_t *p, int cap);
void NetRep_PutU8(NetRepBuf *w, uint32_t v);
void NetRep_PutU16(NetRepBuf *w, uint32_t v);
void NetRep_PutU32(NetRepBuf *w, uint32_t v);
void NetRep_PutVar(NetRepBuf *w, uint32_t v);
void NetRep_PutSVar(NetRepBuf *w, int32_t v);
void NetRep_PutStr(NetRepBuf *w, const char *s);	/* u8 length (<= 255) and the bytes */
void NetRepReader_Init(NetRepReader *r, const uint8_t *p, int size);
uint32_t NetRep_GetU8(NetRepReader *r);
uint32_t NetRep_GetU16(NetRepReader *r);
uint32_t NetRep_GetU32(NetRepReader *r);
uint32_t NetRep_GetVar(NetRepReader *r);
int32_t NetRep_GetSVar(NetRepReader *r);
void NetRep_GetStr(NetRepReader *r, char *out, int cap);	/* zero terminated, cut to cap */

/* quantisation */
int32_t NetRep_QPos(float v);
float NetRep_UPos(int32_t q);
uint16_t NetRep_QAng(float rad);
float NetRep_UAng(uint16_t q);		/* -pi..pi */
int32_t NetRep_QVel(float v);
int8_t NetRep_QCtrl(float v);		/* -1..1 */

/* the fields that differ between two states */
uint32_t NetRep_Diff(const NetRepState *a, const NetRepState *b);
/* the fields of mask of s against base */
void NetRep_WriteFields(NetRepBuf *w, const NetRepState *base, const NetRepState *s, uint32_t mask);
/* out = base with the fields of mask read; 0 for a bad record */
int NetRep_ReadFields(NetRepReader *r, const NetRepState *base, NetRepState *out, uint32_t mask);

/* the interest grid: the slots by cell of x, z, buckets of a hash of the cell */
#define NETREP_GRID_BUCKETS 1024
typedef struct NetRepGrid {
	float cell;
	int16_t head[NETREP_GRID_BUCKETS];
	int16_t next[NETREP_MAX_ENTS];
	int32_t cx[NETREP_MAX_ENTS], cz[NETREP_MAX_ENTS];
} NetRepGrid;

void NetRepGrid_Clear(NetRepGrid *g, float cell);
void NetRepGrid_Add(NetRepGrid *g, int slot, float x, float z);
/* the slots in the cells the square around the circle touches (each once), up to max; returns the count */
int NetRepGrid_Query(const NetRepGrid *g, float x, float z, float radius, uint16_t *out, int max);

/* priority of a record: d distance to the view point, err the change against the base (units), op NETREP_OP_ */
float NetRep_Priority(float d, float radius, float err, int op);

typedef struct NetRepCand {
	float prio;
	uint16_t slot;
	uint8_t op;
	uint32_t mask;					/* a delta's fields (NetRep_Diff against the client's base) */
} NetRepCand;
/* by priority, highest first, then by slot */
void NetRep_SortCands(NetRepCand *c, int n);

/* ---- server ---- */

typedef struct NetRepServer NetRepServer;
typedef struct NetRepClient NetRepClient;

typedef struct NetRepClientStats {
	uint64_t bytes;					/* snapshot messages incl. NETREP_MSG_OVERHEAD each */
	uint32_t snaps, msgs;
	uint32_t records, creates, removes, fulls;
	uint32_t maxSnapBytes, maxRecords;
	uint32_t skipped;				/* records that had to wait for the budget */
	uint32_t acked;					/* messages acked */
	uint32_t interest;				/* entities in the interest at the last snapshot */
} NetRepClientStats;

NetRepServer *NetRepSrv_Create(void);
void NetRepSrv_Destroy(NetRepServer *s);
/* the id of a look string (added when new), -1 when the table is full */
int NetRepSrv_Look(NetRepServer *s, const char *look);
/* a slot that no entity and no client holds, -1 when there is none */
int NetRepSrv_FreeSlot(const NetRepServer *s);
/* the slot was not in the last snapshot and no client holds it */
int NetRepSrv_SlotFree(const NetRepServer *s, int slot);
/* a new snapshot of tick: then NetRepSrv_Set for each live entity, then NetRepSrv_End */
uint32_t NetRepSrv_Begin(NetRepServer *s, uint32_t tick);
void NetRepSrv_Set(NetRepServer *s, int slot, int kind, int look, const NetRepState *st);
/* the same with flags: NETREP_SET_LEVEL puts the entity in the interest of every client (the level's static things),
 * not in the grid */
#define NETREP_SET_LEVEL 0x01
/* NETREP_SET_ONLY(tag) shows the entity only to the clients of that tag (NetRepSrv_SetTag; 1..255): one player's
 * private things */
#define NETREP_SET_ONLY(tag) (((tag) & 0xff) << 8)
void NetRepSrv_SetEx(NetRepServer *s, int slot, int kind, int look, const NetRepState *st, int flags);
void NetRepSrv_End(NetRepServer *s);
int NetRepSrv_Live(const NetRepServer *s);	/* entities of the last snapshot */
int NetRepSrv_NumLooks(const NetRepServer *s);

NetRepClient *NetRepSrv_AddClient(NetRepServer *s, uint32_t rate);
void NetRepSrv_RemoveClient(NetRepServer *s, NetRepClient *c);
void NetRepSrv_SetView(NetRepClient *c, float x, float y, float z, float radius);
/* the tag of the client (0 none): it gets the entities set with NETREP_SET_ONLY of its tag too */
void NetRepSrv_SetTag(NetRepClient *c, int tag);
/* the view point and the interest radius of the client */
float NetRepSrv_GetView(const NetRepClient *c, float *pos);
void NetRepSrv_Ack(NetRepServer *s, NetRepClient *c, uint16_t newest, uint32_t bits);
/* the messages of the snapshot for the client into msgs (each NETREP_MSG_MAX), their sizes in sizes; the count */
int NetRepSrv_Build(NetRepServer *s, NetRepClient *c, uint8_t msgs[][NETREP_MSG_MAX], int *sizes, int max);
const NetRepClientStats *NetRepSrv_Stats(const NetRepClient *c);
/* the slots the last NetRepSrv_Build of the client wrote a create record for (also the creates sent again after a
 * loss); their count */
int NetRepSrv_Created(const NetRepClient *c, const uint16_t **slots);
/* the client's own entity (a player's): sent first in every snapshot it changed in; NETREP_NO_SLOT none */
void NetRepSrv_SetOwn(NetRepClient *c, int slot);
/* the position of slot at server time t (s) from the snapshots kept, between the two samples around t as the
 * clients draw it (the oldest or newest sample outside them); 0 when the slot has no sample */
int NetRepSrv_PosAt(const NetRepServer *s, int slot, double t, float *pos);
/* the state the client acked of slot (NULL when it has none): tests */
const NetRepState *NetRepSrv_Base(const NetRepClient *c, int slot);

/* ---- client ---- */

typedef struct NetRepView NetRepView;

/* what a snapshot message does to the client's entities; tick and dt give the time of the sample */
typedef struct NetRepEvents {
	void *ctx;
	void (*create)(void *ctx, int slot, int kind, const char *look, uint32_t tick, const NetRepState *st);
	void (*update)(void *ctx, int slot, uint32_t tick, const NetRepState *st);
	void (*remove)(void *ctx, int slot);
} NetRepEvents;

NetRepView *NetRepCli_Create(void);
void NetRepCli_Destroy(NetRepView *v);
/* a snapshot message: 1 taken (acked), 0 bad or a record without its base (not acked) */
int NetRepCli_Message(NetRepView *v, const uint8_t *data, int size, const NetRepEvents *ev);
/* the ack to send: newest message taken and the bits of the 32 before it; 0 when nothing was taken yet */
int NetRepCli_Ack(const NetRepView *v, uint16_t *newest, uint32_t *bits);
/* the newest state of slot, NULL when the client has no such entity */
const NetRepState *NetRepCli_State(const NetRepView *v, int slot, int *kind, int *look);
const char *NetRepCli_LookString(const NetRepView *v, int look);
uint32_t NetRepCli_Tick(const NetRepView *v);	/* newest tick taken */

/* the small messages */
int NetRep_WriteHello(uint8_t *buf, int cap, uint32_t rate, int flags);
/* 0: not a hello of this version; flags NETREP_HELLO_ */
int NetRep_ReadHello(const uint8_t *data, int size, uint32_t *rate, int *flags);
int NetRep_WritePlayer(uint8_t *buf, int cap, int player, int slot, int kind, uint32_t tick, const float *phys,
	int nphys);
/* phys takes up to NETREP_PHYS_MAX constants, their count into *nphys */
int NetRep_ReadPlayer(const uint8_t *data, int size, int *player, int *slot, int *kind, uint32_t *tick, float *phys,
	int *nphys);
/* the game state of a player its HUD shows */
#define NETREP_AMMO_MAX 16
#define NETREP_ST_ALARM 0x01		/* the alarm is on */
typedef struct NetRepStatus {
	uint32_t tick;
	int32_t money;
	uint8_t alarm;					/* the alarm level, 255 = 1 */
	uint8_t flags;					/* NETREP_ST_ */
	uint8_t nammo;
	uint16_t ammo[NETREP_AMMO_MAX];	/* the own ship's ammo by kind */
} NetRepStatus;

int NetRep_WriteStatus(uint8_t *buf, int cap, const NetRepStatus *st);
int NetRep_ReadStatus(const uint8_t *data, int size, NetRepStatus *st);
/* the two differ in what the HUD shows (the tick aside) */
int NetRep_StatusDiffers(const NetRepStatus *a, const NetRepStatus *b);
/* the hits of a ship's weapon since the ones before (its cVehicleAttack), for the effects of the clients */
#define NETREP_SHOTS_MAX 32			/* per message (32 of the largest fit NETREP_MSG_MAX) */
typedef struct NetRepShot {
	uint16_t slot;					/* the shooter */
	uint8_t weapon;
	uint8_t count;					/* shots */
	uint16_t target;				/* NETREP_NO_SLOT: at the point */
	int32_t pos[3];					/* the point, 1 / NETREP_POS_SCALE units */
	int32_t from[3];				/* the point of the shot before: the effects of count shots lie between */
} NetRepShot;

/* n shots (up to NETREP_SHOTS_MAX), 0 when they do not fit */
int NetRep_WriteShots(uint8_t *buf, int cap, uint32_t tick, const NetRepShot *shots, int n);
int NetRep_ReadShots(const uint8_t *data, int size, uint32_t *tick, NetRepShot *shots, int max, int *n);
/* flags: the application's (include/scrap/replicate.h REP_WELCOME_) */
int NetRep_WriteWelcome(uint8_t *buf, int cap, uint32_t tick, const float *view, const char *level, int flags);
int NetRep_ReadWelcome(const uint8_t *data, int size, uint32_t *tick, float *view, char *level, int cap, int *flags);
int NetRep_WriteAck(uint8_t *buf, int cap, uint16_t newest, uint32_t bits, const float *view);
int NetRep_ReadAck(const uint8_t *data, int size, uint16_t *newest, uint32_t *bits, float *view);

/* ---- input and prediction (stage M3b) ---- */

#define NETREP_INPUT_REDUNDANCY 4	/* inputs per ack message: the newest and the ones of the ticks before */
/* the bytes of an ack with the most inputs (NetRep_WriteAckInput): the ack 19, the count, tick and shown time 9, the
 * camera's pose 7, per input 16 */
#define NETREP_ACKINPUT_MAX (35 + NETREP_INPUT_REDUNDANCY * 16)
#define NETREP_DIR_SCALE 32767.0f	/* a camera direction's components in an ack */
#define NETREP_INBUF 64				/* ticks of input the server keeps per player */
#define NETREP_INPUT_AHEAD 32		/* input more ticks ahead of the server than this is dropped */
#define NETREP_PRED 64				/* ticks of predicted states the client keeps */
#define NETREP_MOVE_SCALE 127.0f	/* steps of move for 1 */
#define NETREP_ROT_SCALE 1024.0f	/* steps of rot for 1 */

/* buttons of NetRepInput */
#define NETREP_IN_ACT 0x0001		/* character: the action; ship: fire */
#define NETREP_IN_ACT2 0x0002		/* character: possession; ship: countermeasure */
#define NETREP_IN_ACT3 0x0004		/* character: use */
#define NETREP_IN_LOCK 0x0008		/* character: the lock on the selection */
#define NETREP_IN_BOOST 0x0010		/* ship: boost */
#define NETREP_IN_SWITCH 0x0020		/* get into the nearest parked ship, out of the ship (on its press) */
#define NETREP_IN_FULL 0x0040		/* ship: the full thrust (its second accelerate key) */
/* character: the presses of the next and the previous option of the arrow it listens to (the answers of a talk), each
 * a counter of 2 bits: the server takes one press when a counter is one more than in the input before */
#define NETREP_IN_OPTNEXT_SHIFT 7
#define NETREP_IN_OPTPREV_SHIFT 9
#define NETREP_IN_OPTS 0x0780
/* -mp2: the buttons a client runs itself (action or fire, lock, boost, full thrust) first pressed after the tick's
 * first slot was taken, one bit each: the tick's second slot takes them too (as single player's slot takes the
 * controls of its frame) */
#define NETREP_IN_LATE_ACT 0x0800
#define NETREP_IN_LATE_LOCK 0x1000
#define NETREP_IN_LATE_BOOST 0x2000
#define NETREP_IN_LATE_FULL 0x4000
#define NETREP_IN_LATES 0x7800

/* the late bits of the presses p */
static inline uint16_t NetRep_InLate(uint16_t p) {
	return (uint16_t)((p & NETREP_IN_ACT ? NETREP_IN_LATE_ACT : 0) | (p & NETREP_IN_LOCK ? NETREP_IN_LATE_LOCK : 0) |
		(p & NETREP_IN_BOOST ? NETREP_IN_LATE_BOOST : 0) | (p & NETREP_IN_FULL ? NETREP_IN_LATE_FULL : 0));
}

/* the buttons slot part of a tick takes from its input's buttons b */
static inline uint16_t NetRep_InSlot(uint16_t b, int part) {
	uint16_t s = (uint16_t)(b & ~NETREP_IN_LATES);
	if (part) {
		s |= (uint16_t)((b & NETREP_IN_LATE_ACT ? NETREP_IN_ACT : 0) | (b & NETREP_IN_LATE_LOCK ? NETREP_IN_LOCK : 0) |
			(b & NETREP_IN_LATE_BOOST ? NETREP_IN_BOOST : 0) | (b & NETREP_IN_LATE_FULL ? NETREP_IN_FULL : 0));
	}
	return s;
}

/* the input of one tick: the controls of a character (walk, strafe, jump; the view turn) or a ship (acceleration,
 * strafe, vertical strafe; the turn) */
typedef struct NetRepInput {
	uint32_t tick;					/* the server tick it is meant for */
	int8_t move[3];					/* of the tick's first slot */
	int8_t move2[3];				/* of its second slot (the moves of the frame before it, as a single player's
									   slot takes the controls of now) */
	int16_t rot[2];
	uint16_t buttons;
	uint8_t weapon;
	uint16_t slot;					/* the own entity's slot it was made for */
} NetRepInput;

int8_t NetRep_QMove(float v);		/* -1..1 */
int16_t NetRep_QRot(float v);
/* an ack with the client's inputs, newest first (n <= NETREP_INPUT_REDUNDANCY), and the server time it shows the
 * other entities at (ms); with dir (not NULL) the pose of the client's camera: view its place and dir its direction
 * (length 1; a -mp2 player without an entity, include/scrap/viewers.h) */
int NetRep_WriteAckInput(uint8_t *buf, int cap, uint16_t newest, uint32_t bits, const float *view,
	const NetRepInput *in, int n, uint32_t shownMs, const float *dir);
/* the inputs of an ack (0 in *n for an ack without), up to max, and the camera's direction into dir (*posed 1) when it
 * came; 0 for a bad message */
int NetRep_ReadAckInput(const uint8_t *data, int size, uint16_t *newest, uint32_t *bits, float *view,
	NetRepInput *in, int max, int *n, uint32_t *shownMs, float *dir, uint8_t *posed);

/* the server's input of a player by tick */
typedef struct NetRepInBuf {
	NetRepInput in[NETREP_INBUF];	/* by tick % NETREP_INBUF */
	uint8_t have[NETREP_INBUF];		/* 1 waiting, 2 run with it */
	NetRepInput last;				/* the input of the last tick run */
	uint32_t ran;					/* the last tick run, 0 none */
	uint32_t got, late, dup, ahead, missed;	/* counters: taken, after their tick (that ran without it), again (a copy
											   of one taken), too far ahead, ticks run with the input before */
	int32_t leadSum;				/* ticks the inputs came early (sum and count of the taken ones) */
	uint32_t leadN;
} NetRepInBuf;

void NetRepInBuf_Init(NetRepInBuf *b);
/* an input that came while the server is at tick now (the last tick run): 1 taken, 0 late, again or too far ahead */
int NetRepInBuf_Put(NetRepInBuf *b, const NetRepInput *in, uint32_t now);
/* the input for tick: the one of that tick (1), else the last one again with its tick set (0); it is the last
 * input then */
int NetRepInBuf_Take(NetRepInBuf *b, uint32_t tick, NetRepInput *out);
/* the player got another entity: the waiting inputs are dropped and a missing input is no input (counters kept) */
void NetRepInBuf_Restart(NetRepInBuf *b);

/* the client's estimate of the server time: the ticks of the snapshots plus half the round trip */
typedef struct NetRepClock {
	double offset;					/* server time minus local time, s */
	int have;
	double jump;					/* a sample further off than this is taken at once, s */
	double gain;					/* the part of the difference taken per sample */
} NetRepClock;

void NetRepClock_Init(NetRepClock *c);
/* a snapshot of tick came at local time now (s) with the round trip rtt (s) */
void NetRepClock_Sample(NetRepClock *c, uint32_t tick, double now, double rtt);
double NetRepClock_Server(const NetRepClock *c, double now);
/* the tick the client's input of now is for: the server time when it gets there (half the round trip) plus lead s */
uint32_t NetRepClock_InputTick(const NetRepClock *c, double now, double rtt, double lead);

/* a time that runs with the local clock and follows a target time that comes in steps (the server time of the
 * proxies, the tick time of the own input; stage M10): it runs at most NETREP_FOLLOW_RATE faster or slower and closes
 * a difference over NETREP_FOLLOW_TAU s, so what is drawn by it moves evenly; a difference above jump is taken at
 * once */
#define NETREP_FOLLOW_RATE 0.05
#define NETREP_FOLLOW_TAU 0.25

typedef struct NetRepFollow {
	double t;
	double jump;
	int have;
} NetRepFollow;

void NetRepFollow_Init(NetRepFollow *f, double jump);
/* dt s later with the target time now: the followed time */
double NetRepFollow_Step(NetRepFollow *f, double target, double dt);

/* the client's interpolation delay (stage M4a): how far behind the newest server time the other entities are
 * drawn. It must cover the longest gap between two snapshots (NETREP_DELAY_BASE) plus the jitter of their arrival
 * (the smoothed deviation of each snapshot from the clock), and one snapshot more under loss (a lost one leaves a
 * double gap); it moves towards that target by at most NETREP_DELAY_RATE s per s, so the drawn time never jumps */
#define NETREP_DELAY_BASE (2.0 / NETREP_TICK_HZ)	/* snapshots go on 2 ticks of 3 */
#define NETREP_DELAY_MIN 0.06
#define NETREP_DELAY_MAX 0.3
#define NETREP_DELAY_JITTER 2.5		/* deviations of margin */
#define NETREP_DELAY_RATE 0.05		/* s of change per s */
#define NETREP_DELAY_LOSS 0.01		/* above this loss one snapshot more */

typedef struct NetRepDelay {
	double dev;						/* smoothed absolute deviation of the arrivals from the clock, s */
	double target, delay;			/* s */
	int have;
} NetRepDelay;

void NetRepDelay_Init(NetRepDelay *d);
/* a snapshot of tick came at local time now, before NetRepClock_Sample takes it */
void NetRepDelay_Sample(NetRepDelay *d, const NetRepClock *c, uint32_t tick, double now, double rtt);
/* dt s later with the loss (0..1) of the link: the delay to draw at */
double NetRepDelay_Step(NetRepDelay *d, double dt, float loss);

/* the predicted states of the client's own entity by tick: position, velocity and the view (euler angles of the
 * view, characters) or the angles (ships) */
typedef struct NetRepPred {
	uint32_t tick;
	float pos[3];
	float vel[3];
	float ang[3];
} NetRepPred;

typedef struct NetRepPredHist {
	NetRepPred p[NETREP_PRED];		/* by tick % NETREP_PRED */
	NetRepInput in[NETREP_PRED];	/* the input run on that tick */
} NetRepPredHist;

void NetRepPredHist_Init(NetRepPredHist *h);
void NetRepPredHist_Put(NetRepPredHist *h, const NetRepPred *p, const NetRepInput *in);
const NetRepPred *NetRepPredHist_Get(const NetRepPredHist *h, uint32_t tick);
const NetRepInput *NetRepPredHist_Input(const NetRepPredHist *h, uint32_t tick);
/* the distance between the server's position of tick and the predicted one; -1 when that tick is not kept */
float NetRepPredHist_Error(const NetRepPredHist *h, uint32_t tick, const float *serverPos);

/* The rollback state of a player's own entity (stage 3.5 of the second design, -mp2): the server's state after its
 * step with the input of tick, sent to the player's client with each snapshot ('R', unreliable). The values are the
 * game's (include/scrap/play.h NETPL_O_*): f the floats of the kind, act the action layers (the action's index + 1,
 * 0 off) and the default loop. moved counts the moves of the entity outside its step (the scripts set its place:
 * the client takes them as a jump, not as a correction of its prediction).
 * Wire: 'R', tick u32, kind u8, moved u8, flags u8, count u8, the floats (u32 bits), layers u8, each act u16,
 * defLoop u16 */
#define NETREP_MSG_OWN 'R'
#define NETREP_OWN_F 64				/* floats at most */
#define NETREP_OWN_LAYERS 4
#define NETREP_OWN_MAX (10 + NETREP_OWN_F * 4 + 1 + NETREP_OWN_LAYERS * 2 + 2)	/* bytes of a message */

typedef struct NetRepOwn {
	uint32_t tick;
	uint8_t kind;					/* NETREP_CHAR, NETREP_SHIP */
	uint8_t moved;
	uint8_t flags;					/* the game's (NETPL_OF_*) */
	uint8_t nf;						/* floats in f */
	float f[NETREP_OWN_F];
	uint8_t layers;					/* in act */
	uint16_t act[NETREP_OWN_LAYERS];
	uint16_t defLoop;
} NetRepOwn;

int NetRep_WriteOwn(uint8_t *buf, int cap, const NetRepOwn *o);
/* 0 for a bad message */
int NetRep_ReadOwn(const uint8_t *data, int size, NetRepOwn *o);

/* the visual offset after a correction: added to the drawn position, it fades by half every halfLife s (an offset
 * above NETREP_SMOOTH_KNEE units slower, up to NETREP_SMOOTH_SLOW times); jumps larger than snap are not smoothed */
#define NETREP_SMOOTH_KNEE 200.0f
#define NETREP_SMOOTH_SLOW 3.0f
typedef struct NetRepSmooth {
	float off[3];
	float halfLife, snap;
} NetRepSmooth;

void NetRepSmooth_Init(NetRepSmooth *s, float halfLife, float snap);
/* the predicted position went from before to after: the offset keeps the drawn position where it was */
void NetRepSmooth_Correct(NetRepSmooth *s, const float *before, const float *after);
void NetRepSmooth_Step(NetRepSmooth *s, float dt);

/* ---- the entity variable journal (the replication v2, include/scrap/repent.h) ----
 * Per owner (an entity's slot) the last value of each variable set, in the order of the last sets: a variable set
 * again moves to the end. A replay of the journal in order gives the same values in the same order of last sets. */
#define NETREP_JNAME 40				/* bytes of a variable's name with its end (longer names are not journaled) */
#define NETREP_JSTR 128				/* of a text value with its end (longer ones are cut) */
#define NETREP_JI 1					/* an int */
#define NETREP_JF 2					/* a double */
#define NETREP_JV 3					/* three doubles */
#define NETREP_JS 4					/* a text */

typedef struct NetRepJVal {
	uint8_t type;					/* NETREP_J* */
	uint8_t mark;					/* the owner's own flag (not on the wire, not compared) */
	char name[NETREP_JNAME];
	union {
		int32_t i;
		double f;
		double v[3];
		char s[NETREP_JSTR];
	} u;
} NetRepJVal;

typedef struct NetRepJournal NetRepJournal;

NetRepJournal *NetRepJ_Create(int owners, int entries);
void NetRepJ_Destroy(NetRepJournal *j);
/* the value into the owner's journal (a new name at the end, a known one moved to the end): 1 when the journal
 * changed (the value, or the order), 0 when it is the newest entry already with that value, -1 when the pool is full
 * (counted in NetRepJ_Lost); a changed entry is dirty */
int NetRepJ_Set(NetRepJournal *j, int owner, const NetRepJVal *v);
void NetRepJ_Clear(NetRepJournal *j, int owner);
int NetRepJ_Count(const NetRepJournal *j, int owner);
/* the entries of an owner in order: for (k = NetRepJ_First(j, o); k >= 0; k = NetRepJ_Next(j, k)) */
int NetRepJ_First(const NetRepJournal *j, int owner);
int NetRepJ_Next(const NetRepJournal *j, int k);
const NetRepJVal *NetRepJ_Get(const NetRepJournal *j, int k);
/* the entry of a name, -1 */
int NetRepJ_Find(const NetRepJournal *j, int owner, const char *name);
int NetRepJ_IsDirty(const NetRepJournal *j, int k);
void NetRepJ_Clean(NetRepJournal *j, int owner);
int NetRepJ_Used(const NetRepJournal *j);		/* entries in use */
uint32_t NetRepJ_Lost(const NetRepJournal *j);	/* sets that found the pool full */
int NetRepJ_Equal(const NetRepJVal *a, const NetRepJVal *b);
/* a value on the wire: name (u8 length + text), type u8, then an int svarint, a double as u32 low and high word of
 * its bits, three doubles so, or a text (u8 length + text) */
void NetRep_PutJVal(NetRepBuf *w, const NetRepJVal *v);
int NetRep_GetJVal(NetRepReader *r, NetRepJVal *v);	/* 0: bad */

#endif
