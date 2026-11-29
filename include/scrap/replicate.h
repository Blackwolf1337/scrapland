/*
 * The replication of the instance's world to watching clients (stage M3a of the multiplayer plan, the engine side of
 * include/scrap/netrep.h): src/game/App/Replicate.c on the instance, src/game/App/Watch.c in the watcher. Not in the
 * original.
 *
 * Instance: the ships ("Car": traffic, police, parked, the startup player's) and the characters ("WalkChar": NPCs and
 * the player) get a slot; at NETREP_SNAP_HZ their states go into a snapshot and each watcher gets its messages. A
 * connection becomes a watcher with a hello on the reliable channel 0 and gets the welcome (level, tick, a view
 * point); its acks and view point come unreliable (channel 2), the snapshots go unreliable (channel 2).
 *
 * Watcher: ScrapC -watch:<IPv4> [-port:<n>] (or -watch:"<address>:<port>") [-watchrate:<bytes a second>], optional
 * -imap:Levels/<level> to load the
 * server's level at once (else the menu loads first and the level of the welcome after it). The level runs without
 * the single player setup (no player, traffic, police, startup characters; InitOutMap of OutMap.c); characters and
 * ships the level scripts still make are deleted, the replicated ones are replicas (cObjEntity.replica: only the
 * Present half of their update runs) that the snapshots place, behind the server's time by the interpolation delay
 * (NetRepDelay), interpolated. A free camera
 * ("WatchCam", an FCam with FreeCam on) flies with the input, starts above the view point of the welcome and takes
 * its camPos and camAng variables (the test channel: e = Scrap.GetEntity("WatchCam"); e.camPos = (x, y, z)). Its
 * position is the view point.
 *
 * Test hooks: SCRAP_REPLOG=<file> writes the positions of the replicated entities as CSV, on the instance every tick
 * (time of the sample, slot, x, y, z, the count of entities the slot had), in the watcher every frame from the first
 * sample of a proxy on (server time shown, slot, x, y, z).
 */
#ifndef SCRAP_REPLICATE_H
#define SCRAP_REPLICATE_H

#include "scrap/actions.h"
#include "scrap/mathlib.h"
#include "scrap/net2.h"
#include "scrap/netrep.h"
#include "scrap/shared.h"

#define REP_CH_RELIABLE 0
#define REP_CH_UNRELIABLE 2
/* the flags of the welcome (NetRep_WriteWelcome): the world has none of the single player setup (the PvP modes) */
#define REP_WELCOME_ARENA 0x01

/* ---- both ---- */

/* ---- instance (Replicate.c) ---- */

/* the Net2 events of a connection; Rep_Message returns 1 when the message was the replication's */
void Rep_Connect(Net2Host *host, int conn);
void Rep_Disconnect(int conn);
byte Rep_Message(Net2Host *host, int conn, int channel, const uint8_t *data, int size);
byte Rep_IsWatcher(int conn);
/* after the frame of tick: the snapshot when it is due, the messages to the watchers */
void Rep_Tick(Net2Host *host, uint64_t tick);
/* the status lines: per watcher bytes per second, snapshot sizes, records, interest; time spent */
void Rep_Status(double secs);
void Rep_Close(void);
/* the solo instance (-solo, include/scrap/inputtape.h): its one player, without a connection (conn -1), its input
 * from the input tape */
void Rep_SoloJoin(void);
/* the players of the instance for the travel (include/scrap/travel.h): the connection of player i (-1), the player
 * of a connection (-1), player i back at the players' spawn ring */
int Rep_PlayerConn(int i);
/* player i's client has the slot's entity (it is in its interest and was sent) */
byte Rep_PlayerHolds(int i, int slot);
/* player i died and has no new character yet */
byte Rep_PlayerDead(int i);
int Rep_ConnPlayer(int conn);
void Rep_Respawn(int i);
/* player i's character was put somewhere else (the test line goto, coop's placements): a drop from there is no fall
 * from its spawn point (REP_SPAWN_FALL); a client takes it as a jump of its prediction */
void Rep_Placed(int i);
/* player i's entity gone without a death (a ship of the PvP modes is deleted, include/scrap/arena.h): no new one
 * before the mode or the respawn time gives it */
void Rep_Remove(int i);
/* player i's character again (its class of now, include/scrap/faction.h) where it stands, or at pos (out of its ship
 * then; a dead player comes back there: a revive); pos NULL and the player in a ship or dead: nothing */
void Rep_Rebody(int i, const vec3_t *pos, float yaw);
/* the names of the players' characters on an instance */
#define REP_PLAYER_PREFIX "NetPlayer"
/* the name of the character a joining player's startup player gets (the player steps of the level's start,
 * include/scrap/initsteps.h; Chars.CreateMainChar) */
const char *Rep_EnterName(void);
/* the replication slot of an entity of the last snapshot, -1 */
int Rep_SlotOf(const struct cEntity *e);
/* a free place for a character around at (the place k of the rings around it on, 0 at itself): 1 with *out */
byte Rep_FreeSpot(const vec3_t *at, int first, vec3_t *out);
/* a free place for a parked ship around at (at itself first, then the rings around it): 1 with *out */
byte Rep_FreeShipSpot(const vec3_t *at, vec3_t *out);
/* test (the instance's test line "switch", the coop story's automatic test player): player i on foot boards a parked
 * ship by single player's use of its arrow (Sputnik.UseShip: it is put next to its own ship while healthy, else next
 * to the nearest healthy parked ship, else the nearest one), in a ship it is put at rest over the nearest free parking
 * box, whose OnTake parks it as single player's parking does; newBox: without a free box in a level with parkings
 * (the automatic player, not the test line) a box is made at a free place near goal (its target, may be NULL), the
 * ship or the nearest parkings. No player path reaches it */
void Rep_TestSwitch(int i, byte newBox, const vec3_t *goal);
/* test: a free parking box the test switch would park ship on (Parking.OnPark's) */
byte Rep_TestBoxFree(struct cEntity *ship);
/* test: player i next to the parked ship, facing it, and the use of its arrow (single player's boarding of it) */
void Rep_TestBoard(int i, struct cEntity *ship);
/* the faction's ship ability of free roam member i on foot (include/scrap/faction.h, Faction_CallShip): its rank's
 * ship parked in front of it; 1 when called */
byte Rep_CallFactionShip(int i);

/* ---- watcher (Watch.c) ---- */

/* -watch and -watchrate of the command line; 1 when param is one of them */
byte Watch_ParseParam(const char *param, const char *ext);
/* before and after App_Frame in the main loop of a watcher */
void Watch_PreFrame(void);
/* after the frame's input update (CApp_FrameRun): the own player's step of the frame, its controls read first
 * (Play_PreFrame); Watch_PostFrame runs it when the frame had none */
void Watch_FrameInput(void);
void Watch_PostFrame(void);
void Watch_Close(void);
/* the proxies at server time t for the own prediction of a tick (the players', and those of also within
 * WATCH_AHEAD_RADIUS of the own entity), then back where they are drawn */
#define WATCH_AT_CHARS 1			/* the other characters (and the objects) */
#define WATCH_AT_SHIPS 2			/* the ships of no player (the fights collide with them where they are then) */
void Watch_ProxiesAt(double t, int also);
void Watch_ProxiesBack(void);
/* the client's own entity of a slot it no longer drives becomes the proxy of that slot (a dead player's wreck stays
 * in view: the death camera follows it) */
void Watch_Adopt(int slot, struct cEntity *e, int kind);
/* the proxy is a player's entity in the world (not one it left: the character inside its ship) */
byte Watch_IsPlayer(struct cEntity *e);
/* the entity of a replication slot (the own entity or a proxy), NULL */
struct cEntity *Watch_SlotEntity(int slot);
/* the replication (include/scrap/repent.h): the newest state, kind, look and tick of a slot (NULL without); a replica
 * made for a slot becomes its proxy with st as its first sample; the proxy of a slot freed */
const NetRepState *Watch_SlotState(int slot, int *kind, const char **look, uint32_t *tick);
void Watch_Attach(int slot, struct cEntity *e, int kind, uint32_t tick, const NetRepState *st);
void Watch_FreeSlot(int slot);
/* a ship kept a moment after its slot left the snapshot (for the late records of its death) goes now: a new
 * replica of its name is made */
void Watch_GoneRelease(const char *name);
/* a message to the instance on the reliable channel while the level runs: 1 sent */
byte Watch_SendReliable(const uint8_t *data, int size);
/* the clock of the server (include/scrap/netrep.h, NetRepClock) runs; the time (s) of the tick an input of now is
 * for; the server time the proxies are drawn at (s) */
byte Watch_ClockReady(void);
double Watch_InputTime(double now, double rtt, double lead);
double Watch_ShownTime(void);
/* tests (SCRAP_SCENE_SHOTS): the first server time in (from, to] at which layer l of the proxy of e reaches action
 * time t (in the action it has at to) by its samples; to when it does not reach it by then, was past it at from or
 * e is no proxy */
double Watch_ActAt(const struct cEntity *e, int l, float t, double from, double to);
/* the interpolation delay of the others now, s (they are drawn that long behind the newest samples) */
double Watch_Delay(void);
/* the welcome said the world has no single player setup (REP_WELCOME_ARENA); 0 before the welcome */
byte Watch_ArenaWorld(void);

#endif
