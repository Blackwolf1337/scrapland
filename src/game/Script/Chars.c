/*
 * The Chars module of the game in C (issue #2, step 6a): the sound events of the animations (the character scripts
 * call ActSound and its kin a few thousand times while a level loads), the resources of the characters of a level
 * and the creation of the player. The module code (default values, the Players list) stays in the script.
 *
 * The module is native C (docs/objlib-plan.md, stage 2): its functions work on C values. The sound functions set the
 * events of SAct's current class and action in C. CharRes (the [class, discardable] pairs other scripts fill too),
 * CanDriveList and the hooks of the missions (OnCreateMainChar, OnMainCharDeath) stay variables of the module: they
 * are read where the port read them and lists are changed in place; Init walks the CharRes object itself,
 * as the script's loop, while the character scripts it starts append to it. The characters are handle values
 * (OBJLIB 7). The engine functions the port called by name go through their seams (GetEntity,
 * CreateEntity, GetNetFlags, the dummy search, the scheduler, SAct.GetClass/SetCls/DelClass, SInput.SetActionSet,
 * SLogic.SetOnFloor); the other ports (CharsNPC, CharScorer, MissionsFuncs) and the functions of the module the
 * script calls through its globals are called through their refs (PORT_CALL, PORT_OWN: the port seam, OBJLIB 5 (9c)),
 * the function given to the scheduler by name through its entry (Port_Scheduled). The exec of a character's Init keeps
 * the reader of the game's texts (OBJLIB 6); the eval of the saved batteries reads its literal natively
 * (Mode_EvalIn).
 */
#include <string.h>

#include "scrap/actions.h"
#include "scrap/console.h"
#include "scrap/coop.h"
#include "scrap/game.h"
#include "scrap/initsteps.h"
#include "scrap/players.h"
#include "scrap/pres.h"
#include "scrap/replicate.h"
#include "scrap/repent.h"
#include "scrap/play.h"
#include "scrap/scenelist.h"
#include "scrap/scrap.h"
#include "scrap/script.h"
#include "scrap/scriptmodes.h"
#include "game/Script/levels/Levels.h"

#define CH "Chars"

/*
 * SAct.GetClass(cls) and, when there is one, SAct.GetAction(action) as IntSetChar calls them: 1 when both exist, 0
 * when not, -1 with the error set. A cls or action that is no text raises the TypeError of SAct's parse, the action
 * only when the class exists (the script's "and").
 */
static int Ch_Select(const nativeVal_t *clsV, const nativeVal_t *actionV) {
	const char *cls, *action;
	if (!Native_ArgStr(clsV, 1, &cls)) {
		return -1;
	}
	CHECK(g_pActClassList);
	g_pAuxActClass = cActClassList_Get(g_pActClassList, cls);
	if (!g_pAuxActClass) {
		return 0;
	}
	if (!Native_ArgStr(actionV, 1, &action)) {
		return -1;
	}
	g_pAuxAction = cActClass_GetAction(g_pAuxActClass, action);
	return g_pAuxAction != NULL;
}

/* SAct.SetAct(name, text) */
static void Ch_SetActStr(const char *name, const char *text) {
	char *s = (char *)text;
	cAction_Var(g_pAuxAction, name, 1, &s, NULL, NULL);
}

/* the event of an animation sound at a frame: SAct.SetAct("AddEventAtTime", SAct.GetAct("TimeOfFrameN")), its name
 * and its function. 0 when the class or the action is not there, -1 with the error set */
static int Ch_AddEvent(const nativeVal_t *cls, const nativeVal_t *action, const nativeVal_t *frame, const char *name,
	const char *func) {
	char var[0x40], *s;
	double d;
	int i;
	int sel = Ch_Select(cls, action);
	if (sel <= 0) {
		return sel;
	}
	nativeVal_t r;
	Mode_Repr(frame, &r);
	Str_Printf(var, sizeof(var), "TimeOfFrame%s", Native_Text(&r));
	Native_Free(&r);
	switch (cAction_Var(g_pAuxAction, var, 0, &s, &d, &i)) {
	case ACTVAR_STRING:
		cAction_Var(g_pAuxAction, "AddEventAtTime", 1, &s, NULL, NULL);
		break;
	case ACTVAR_DOUBLE:
		i = (int)d;
		cAction_Var(g_pAuxAction, "AddEventAtTime", 1, NULL, &d, &i);
		break;
	case ACTVAR_INT:
		d = i;
		cAction_Var(g_pAuxAction, "AddEventAtTime", 1, NULL, &d, &i);
		break;
	default:
		/* the script set None: SAct.SetAct refused it */
		Con_Debugf("Caution: SAct.GetAct('%s'): element not found.\n", var);
		Con_Debugf("Caution: SAct.SetAct(): AuxActClass not defined.\n");
		break;
	}
	Ch_SetActStr("EventName", name);
	Ch_SetActStr("EventFunc", func);
	return 1;
}

/* "a:b:c" from three values, as the script joined them (the text of a, or its repr for reprA, and the reprs of the
 * others): 0 with the TypeError of a that is no text */
static byte Ch_Join(const nativeVal_t *a, const nativeVal_t *b, const nativeVal_t *c, byte reprA, char *out, int size) {
	nativeVal_t ra, rb, rc;
	if (!reprA && a->type != NV_STR) {
		return Native_Raise(NE_TYPE, "illegal argument type for built-in operation");
	}
	Native_SetNone(&ra);
	if (reprA) {
		Mode_Repr(a, &ra);
	}
	Mode_Repr(b, &rb);
	Mode_Repr(c, &rc);
	Str_Printf(out, size, "%s:%s:%s", Native_Text(reprA ? &ra : a), Native_Text(&rb), Native_Text(&rc));
	Native_Free(&ra);
	Native_Free(&rb);
	Native_Free(&rc);
	return 1;
}

/* a sound of an animation (ActSound, ActSoundLoop, StrSound): the event named "a:b:c" with the function func */
static byte Ch_Sound(const nativeVal_t *cls, const nativeVal_t *action, const nativeVal_t *frame, const nativeVal_t *a,
	const nativeVal_t *b, const nativeVal_t *c, byte reprA, const char *func) {
	char name[0x200];
	int sel = Ch_Select(cls, action);
	if (sel <= 0) {
		return sel == 0;
	}
	if (!Ch_Join(a, b, c, reprA, name, sizeof(name))) {
		return 0;
	}
	Ch_AddEvent(cls, action, frame, name, func);
	return 1;
}

/* ActSound(cls, action, frame, sound, vol[, pitch]): a sound of the animation; ActSoundLoop(cls, action, frame,
 * soundId, vol[, pitch]) */
static byte Ch_ActSound(const nativeVal_t *a, int n, byte loop) {
	nativeVal_t zero;
	Native_SetInt(&zero, 0);
	return Ch_Sound(&a[0], &a[1], &a[2], &a[3], &a[4], n > 5 ? &a[5] : &zero, loop, loop ? "!AnmSoundLoopEvent" : "!AnmSoundEvent");
}

MODE_FNOPT(Chars, ActSound, 5, 6, Ch_ActSound(a, n, 0))
MODE_FNOPT(Chars, ActSoundLoop, 5, 6, Ch_ActSound(a, n, 1))

/* StrSound(cls, action, frame, sound[, vol[, dist]]): a streamed voice */
static byte Ch_StrSound(const nativeVal_t *a, int n) {
	nativeVal_t vol, dist;
	Native_SetFloat(&vol, 1.0);
	Native_SetInt(&dist, 3000);
	return Ch_Sound(&a[0], &a[1], &a[2], &a[3], n > 4 ? &a[4] : &vol, n > 5 ? &a[5] : &dist, 0, "!StreamingVoice");
}

MODE_FNOPT(Chars, StrSound, 4, 6, Ch_StrSound(a, n))

/* StrSoundStop(cls, action, frame): the streamed voice stops, also when a new action jumps over the frame */
static byte Ch_StrSoundStop(const nativeVal_t *cls, const nativeVal_t *action, const nativeVal_t *frame) {
	int sel = Ch_AddEvent(cls, action, frame, "Stop", "!StopStreamingVoice");
	if (sel > 0) {
		double d = 0.0;
		int i = 0;
		cAction_Var(g_pAuxAction, "EventDiscardable", 1, NULL, &d, &i);
	}
	return sel >= 0;
}

/* IntSetChar(cls, action): 1 when the class or the action is missing (the name of the script) */
static byte Ch_IntSetChar(const nativeVal_t *cls, const nativeVal_t *action, nativeVal_t *out) {
	int sel = Ch_Select(cls, action);
	if (sel < 0) {
		return 0;
	}
	Native_SetInt(out, !sel);
	return 1;
}

/* ---- the resources: Chars.CharRes, a list of [class, discardable] that other scripts fill too ---- */

/* [cls, flag] */
static void Ch_Pair(nativeVal_t *out, const nativeVal_t *cls, const nativeVal_t *flag) {
	Native_SetEmpty(out, NV_LIST);
	Native_Copy(Native_Append(out), cls);
	Native_Copy(Native_Append(out), flag);
}

/* [cls, i] in Chars.CharRes (the global read at each test, its NameError): 1 or 0, -1 with the error set */
static int Ch_ResIn(const nativeVal_t *cls, long i) {
	nativeVal_t flag, x, list = { 0 };
	Native_SetInt(&flag, i);
	Ch_Pair(&x, cls, &flag);
	int r = Mode_G(CH, "CharRes", &list) ? Mode_In(&list, &x) : -1;
	Native_Free(&list);
	Native_Free(&x);
	return r;
}

/*
 * AddNewCharRes(cr, Discardable): [cr, Discardable] into Chars.CharRes unless [cr, 0] is there, or [cr, 1] is there
 * and Discardable is true (a lasting one replaces the discardable one): 1 when it goes in, 0 when not, -1 with the
 * error set
 */
static int Ch_AddRes(const nativeVal_t *cls, const nativeVal_t *disc) {
	int add = 0;
	int in0 = Ch_ResIn(cls, 0);
	if (in0 < 0) {
		return -1;
	}
	if (in0 == 0) {
		int in1 = Ch_ResIn(cls, 1);
		if (in1 < 0) {
			return -1;
		}
		if (in1 > 0 && !Native_True(disc)) {
			nativeVal_t one, x;
			Native_SetInt(&one, 1);
			Ch_Pair(&x, cls, &one);
			byte ok = Mode_Remove(CH, "CharRes", &x);
			Native_Free(&x);
			if (!ok) {
				return -1;
			}
			add = 1;
		} else if (in1 == 0) {
			add = 1;
		}
	}
	if (add) {
		nativeVal_t x;
		Ch_Pair(&x, cls, disc);
		byte ok = Mode_Append(CH, "CharRes", &x);
		Native_Free(&x);
		if (!ok) {
			return -1;
		}
	}
	return add;
}

/* AddNewCharRes(cls, disc=1): the result of Ch_AddRes */
static byte Ch_AddResArgs(const nativeVal_t *a, int n, nativeVal_t *out) {
	nativeVal_t one;
	Native_SetInt(&one, 1);
	int r = Ch_AddRes(&a[0], n > 1 ? &a[1] : &one);
	Native_SetInt(out, r);
	return r >= 0;
}

MODE_FNOPT(Chars, AddNewCharRes, 1, 2, Ch_AddResArgs(a, n, out))

/* the AddNewCharRes of a C text */
static int Ch_AddResS(const char *cls, long disc) {
	nativeVal_t c, d;
	Native_SetText(&c, cls, (int)strlen(cls));
	Native_SetInt(&d, disc);
	int r = Ch_AddRes(&c, &d);
	Native_Free(&c);
	return r;
}

/* exec(code) in the module with the variable cr, as the script's exec of a character's Init (the reader of the lines
 * the game execs) */
static byte Ch_Exec(const nativeVal_t *code, const nativeVal_t *cr) {
	execScope_t x = { .module = CH };
	Exec_Var(&x, "cr", cr);
	return Exec_Text(&x, code);
}

/* LocalLoadRes(cr): exec("import "+cr[0]+";"+cr[0]+".Init()"), then the class gets Discardable cr[1] (SAct.SetCls
 * without the class fails without an exception: ceval's SystemError, as in the script) */
static byte Ch_LocalLoadRes(const nativeVal_t *cr) {
	modeVals_t t = { .n = 0 };
	nativeVal_t *name = Mode_V(&t), *head = Mode_V(&t), *code = Mode_V(&t), *r = Mode_V(&t), *disc = Mode_V(&t);
	if (!LvN_Item(cr, 0, name) || !Mode_Cat(&t, head, 2, Mode_S(&t, "import "), name)) {
		return Mode_Done(&t, 0);
	}
	/* not in the original: an instance whose level makes its players a character its start did not load the
	 * library of (GDB's Bishop: single player came there as the bishop, Init preloaded it) preloads it here, and so
	 * do its clients (the class of PRES_O_CHARRES) */
	if ((Net_Side() == NET_INSTANCE || Net_Side() == NET_CLIENT) && name->type == NV_STR) {
		SceneList_CharLib(Native_Text(name));
	}
	Native_Free(name);
	if (!LvN_Item(cr, 0, name) || !Mode_Cat(&t, code, 4, head, Mode_S(&t, ";"), name, Mode_S(&t, ".Init()")) ||
		!Ch_Exec(code, cr)) {
		return Mode_Done(&t, 0);
	}
	Native_Free(name);
	byte ok = LvN_Item(cr, 0, name) && Mode_SActV("GetClass", name, r) && LvN_Item(cr, 1, disc) &&
		LvN_SetCls("Discardable", disc);
	/* not in the original: the players of an instance load the class too (include/scrap/pres.h) */
	if (ok && name->type == NV_STR) {
		Pres_CharRes(Native_Text(name));
	}
	return Mode_Done(&t, ok);
}

/* LoadRes(cls): a discardable class, loaded when it is new (LocalLoadRes through the global of the module) */
static byte Ch_LoadRes(const nativeVal_t *cls) {
	nativeVal_t one, pair;
	Native_SetInt(&one, 1);
	int a = Ch_AddRes(cls, &one);
	if (a <= 0) {
		return a == 0;
	}
	Ch_Pair(&pair, cls, &one);
	byte ok = PORT_OWN(Chars, LocalLoadRes, NULL, "v", &pair);
	Native_Free(&pair);
	return ok;
}

/* DiscardRes(cr): [cr, 1] in CharRes; when it is, TryToDiscardThis([cr, 1]) is scheduled now */
static byte Ch_DiscardRes(const nativeVal_t *cr, nativeVal_t *out) {
	int in = Ch_ResIn(cr, 1);
	if (in < 0) {
		return 0;
	}
	if (in > 0) {
		nativeVal_t time, one, pair;
		Native_SetFloat(&time, Mode_Time());
		Native_SetInt(&one, 1);
		Ch_Pair(&pair, cr, &one);
		/* the global TryToDiscardThis by name: the scheduler takes its entry (Port_Scheduled) */
		byte ok = Mode_AtG(&time, CH, "TryToDiscardThis", &pair, 1);
		Native_Free(&pair);
		if (!ok) {
			return 0;
		}
	}
	Native_SetInt(out, in);
	return 1;
}

/* TryToDiscardThis(res): SAct.DelClass(res[0]); the class leaves CharRes when it is gone (SAct.GetClass(res[0]) == 0) */
static byte Ch_TryToDiscardThis(const nativeVal_t *res) {
	modeVals_t t = { .n = 0 };
	nativeVal_t *name = Mode_V(&t), *r = Mode_V(&t);
	if (!LvN_Item(res, 0, name) || !Mode_SActV("DelClass", name, r)) {
		return Mode_Done(&t, 0);
	}
	Native_Free(name);
	Native_Free(r);
	if (!LvN_Item(res, 0, name) || !Mode_SActV("GetClass", name, r)) {
		return Mode_Done(&t, 0);
	}
	int gone = Mode_CmpI(r, "==", 0);
	return Mode_Done(&t, gone >= 0 && (!gone || Mode_Remove(CH, "CharRes", res)));
}

/* ---- the player ---- */

/* CanDrive(char): the character can drive a ship */
static byte Ch_CanDrive(const nativeVal_t *ch, nativeVal_t *out) {
	nativeVal_t act = { 0 }, list = { 0 };
	int r = Mode_VObj(ch, "ActCtrl", &act) && Mode_G(CH, "CanDriveList", &list) ? Mode_In(&list, &act) : -1;
	Native_Free(&list);
	Native_Free(&act);
	if (r < 0) {
		return 0;
	}
	Native_SetInt(out, r);
	return 1;
}

/* MainCharDeath(name, param): the hook of a mission, else the end of the game */
static byte Ch_MainCharDeath(const nativeVal_t *a) {
	nativeVal_t hook = { 0 };
	/* not in the original: a member's death on a coop instance is the instance's, until the whole party died */
	if (Coop_On() && !Coop_PartyDeath()) {
		return 1;
	}
	/* not in the original: in coop the hook runs in the context of the member who died last (the looser: the
	 * player of the mission's death code, the final fight's respawn) */
	int was = Coop_On() && a[0].type == NV_STR ? Players_EnterOwner(World_FindEntity(Native_Text(&a[0]))) : -2;
	byte ok = Mode_G(CH, "OnMainCharDeath", &hook);
	if (ok) {
		/* not in the original: single player's flows on an instance (a ship the player boarded is in the Players list):
		 * without a mission's hook the death and its life less are the instance's (Rep_Death), no end of the game */
		ok = Native_True(&hook) ? Mode_CallArgs(&hook, NULL, a, 2) :
			Rep_SpFlows() || Coop_MemberDeath() || (Mode_Import("MissionsFuncs") && PORT_CALL(MissionsFuncs, FinishGame, NULL, "i", 0L));
	}
	if (was != -2) {
		Players_Leave(was);
	}
	Native_Free(&hook);
	return ok;
}

static byte Ch_CreatePlayersList(void) {
	return Mode_ListSet("Players", "OnDeath", "Chars.MainCharDeath");
}

/* Init(): the characters of the level: the NPC spawn points, Sputnik outdoors and in the junkyard, the resources
 * so far (from now on lasting), then the class of the player */
static byte Ch_Init(void) {
	/* an error stops it and goes to the caller, as in the script (GDB: the save game's character is not loaded) */
	if (!PORT_OWN(Chars, CreatePlayersList, NULL, "")) {
		return 0;
	}
	if (!Mode_ModGetI("Init", "OutMapSkip", 0) && InitStep_Now("Chars:CharsNPC.BrowseNPC") &&
		!PORT_CALL(CharsNPC, BrowseNPC, NULL, "")) {
		return 0;
	}
	if ((Mode_ModGetI("Init", "Outdoor", 0) || Mode_ModGetI("Init", "isJunkYard", 0)) && Ch_AddResS("Sputnik", 0) < 0) {
		return 0;
	}
	/* the CharRes list Init's loop walks is held by reference (the character scripts it starts append to
	 * it): its length as the for loop takes it each turn (-1 with the error left set, as the port went on), and
	 * cr[1] = 0 on the item itself */
	nativeVal_t list, zero;
	if (!Mode_RefG(CH, "CharRes", &list)) {
		return 0;
	}
	Native_SetInt(&zero, 0);
	for (int i = 0; i < Mode_RefLen(&list); i++) {
		nativeVal_t item, cr = { 0 };
		byte ok = Mode_RefItem(&list, i, &item);
		if (ok) {
			Mode_RefPlain(&item, &cr);
			ok = PORT_OWN(Chars, LocalLoadRes, NULL, "v", &cr) && Mode_RefSetItem(&item, 1, &zero);
		}
		Native_Free(&cr);
		Native_Free(&item);
		if (!ok) {
			Native_Free(&list);
			return 0;
		}
	}
	Native_Free(&list);
	const char *ch = SaveVar_Get("Char");
	return PORT_OWN(Chars, LoadRes, NULL, "s", ch ? ch : "") && Mode_PrintS("Character system initialized.");
}

/* CreateMainChar(CharName, CharType, Pos, Ang): the character of the player (made when it is not there), the camera
 * on it, the controls and the HUD on foot; None after the print of a character of another kind */
static byte Ch_CreateMainChar(const nativeVal_t *a, nativeVal_t *out) {
	const nativeVal_t *name = &a[0], *type = &a[1], *pos = &a[2], *ang = &a[3];
	modeVals_t t = { .n = 0 };
	nativeVal_t *c = Mode_V(&t), *x = Mode_V(&t), *y = Mode_V(&t), *z = Mode_V(&t), *v = Mode_V(&t), *hook = Mode_V(&t);
	nativeVal_t *cam = Mode_V(&t), *cname = Mode_V(&t), *text = Mode_V(&t);
	/* not in the original: the instance's name of a joining player's character (the player steps of the level's
	 * start, include/scrap/initsteps.h), a coop member's own name (include/scrap/coop.h) */
	const char *own = InitSteps_Entering() ? Rep_EnterName() : Coop_MainCharName();
	nativeVal_t *ownName = Mode_V(&t);
	if (own) {
		Native_SetStr(ownName, own);
		name = ownName;
	}
	if (!Mode_Import("CharScorer") || !Mode_EntitySeam(name, c)) {
		return Mode_Done(&t, 0);
	}
	if (!Native_True(c)) {
		Native_Free(c);
		if (!LvN_Item(pos, 0, x) || !LvN_Item(pos, 1, y) || !LvN_Item(pos, 2, z) || !LvN_Create(name, x, y, z, "WalkChar", c) ||
			!Mode_VSet(c, "ActCtrl", type) || !LvN_SetI(c, "UsrControl", InitSteps_UsrSlot()) || !LvN_SetI(c, "AutoSelect", 1) ||
			!LvN_Item(ang, 1, x)) {
			return Mode_Done(&t, 0);
		}
		Native_SetEmpty(v, NV_TUPLE);
		Native_SetInt(Native_Append(v), 0);
		Native_Copy(Native_Append(v), x);
		Native_SetInt(Native_Append(v), 0);
		if (!Mode_VSet(c, "Ang", v) || !Mode_VSet(c, "ViewAng", ang) || !LvN_SetS(c, "TgType", "Green") ||
			!LvN_SetS(c, "EntityList", "Players") || !LvN_SetI(c, "Energy", 2) || !Mode_G(CH, "OnCreateMainChar", hook) ||
			(Native_True(hook) && !Mode_CallArgs(hook, NULL, c, 1))) {
			return Mode_Done(&t, 0);
		}
	} else {
		int walk = Mode_VIsType(c, "WalkChar");
		int other = walk == 0 ? 1 : walk > 0 && Mode_VObj(c, "ActCtrl", v) ? Mode_Cmp(v, "!=", type) : -1;
		if (other < 0) {
			return Mode_Done(&t, 0);
		}
		if (other) {
			return Mode_Done(&t, Mode_Cat(&t, text, 3, Mode_S(&t, "Invalid '"), name, Mode_S(&t, "' character created.")) &&
				Mode_PrintV(text));
		}
	}
	/* a joining player's camera of view 0 is the one of its context (include/scrap/initsteps.h) */
	if (InitSteps_Entering()) {
		LvN_Str(cname, Players_Cur()->camName);
	} else {
		Mode_CamName(0, cname);
	}
	if (!Mode_EntitySeam(cname, cam) || !Mode_VObj(c, "Name", v) || !Mode_VSet(cam, "MainTarget", v) ||
		!Mode_VSet(cam, "Target", v) || !LvN_SetI(cam, "FreeCam", 0) || !Mode_ActionSet("Walk") ||
		!PORT_CALL(CharScorer, Create, NULL, "i", 0L)) {
		return Mode_Done(&t, 0);
	}
	Native_Copy(out, c);
	return Mode_Done(&t, 1);
}

/* CreateStartupPlayer(): offline, the camera and the character of the player at the spawn point of the save game
 * (or the first deathmatch spawn), with the batteries of the save game */
static byte Ch_CreateStartupPlayer(nativeVal_t *out) {
	modeVals_t t = { .n = 0 };
	nativeVal_t *spawn = Mode_V(&t), *dummy = Mode_V(&t), *text = Mode_V(&t), *head = Mode_V(&t), *at = Mode_V(&t);
	nativeVal_t *x = Mode_V(&t), *y = Mode_V(&t), *z = Mode_V(&t), *cam = Mode_V(&t), *cname = Mode_V(&t);
	nativeVal_t *fn = Mode_V(&t), *c = Mode_V(&t), *energy = Mode_V(&t), *rot = Mode_V(&t);
	nativeVal_t *yaw = Mode_V(&t), *two = Mode_V(&t);
	const char *s;
	int off = Native_NetOff();
	if (off <= 0) {
		return Mode_Done(&t, off == 0);
	}
	Mode_SaveVar("Spawn", spawn);
	if (!Mode_DummyStartV(spawn, 1) || !Mode_DummyNextSeam(dummy)) {
		return Mode_Done(&t, 0);
	}
	if (!Native_True(dummy)) {
		Native_Free(spawn);
		Mode_SaveVar("Spawn", spawn);
		if (!Mode_Cat(&t, text, 2, spawn, Mode_S(&t, " Not found!!!!")) || !Mode_PrintV(text) ||
			!Mode_DummyStartSeam("DM_Player_Spawn*", 1)) {
			return Mode_Done(&t, 0);
		}
		Native_Free(dummy);
		if (!Mode_DummyNextSeam(dummy) || !LvN_Item(dummy, 0, head)) {
			return Mode_Done(&t, 0);
		}
		if (LvN_EqS(head, "DM_Player_Spawn_Junkyard")) {
			Native_Free(dummy);
			if (!Mode_DummyNextSeam(dummy)) {
				return Mode_Done(&t, 0);
			}
		}
		if (!Native_True(dummy)) {
			return Mode_Done(&t, Mode_PrintS("Cannot create a main char!"));
		}
		Native_Free(head);
		Native_Free(text);
		if (!LvN_Item(dummy, 0, head) || !Mode_Cat(&t, text, 3, Mode_S(&t, "Using "), head, Mode_S(&t, " indeed.")) ||
			!Mode_PrintV(text)) {
			return Mode_Done(&t, 0);
		}
	}
	if (!LvN_Item(dummy, 1, at) || !LvN_Item(at, 0, x) || !LvN_Item(at, 1, y) || !LvN_Item(at, 2, z) ||
		!LvN_Create(Mode_S(&t, InitSteps_CamName()), x, y, z, "FCam", cam) || !Mode_VObj(cam, "Name", cname) ||
		!Native_ArgStr(cname, 2, &s)) {
		return Mode_Done(&t, 0);
	}
	/* not in the original: a joining player's camera is the camera of view 0 of its context (the instance's view 0
	 * stays: include/scrap/initsteps.h) */
	if (InitSteps_Entering()) {
		Players_NoteCam(s);
	} else {
		cWorld_SetCam(g_pWorld, 0, s);
	}
	Native_Free(head);
	Native_Free(at);
	if (!Mode_G(CH, "CreateMainChar", fn) || !LvN_Item(dummy, 2, rot) || !LvN_Item(rot, 1, head) ||
		!Mode_Arith('+', head, Mode_I(&t, 180), yaw) || !LvN_Item(dummy, 1, at)) {
		return Mode_Done(&t, 0);
	}
	/* fn("Player0", Scrap.GetSaveVar("Char"), dummy[1], (0, yaw, 0)) */
	nativeVal_t call[4];
	LvN_Str(&call[0], "Player0");
	Mode_SaveVar("Char", &call[1]);
	Native_Copy(&call[2], at);
	Native_SetEmpty(&call[3], NV_TUPLE);
	Native_SetInt(Native_Append(&call[3]), 0);
	Native_Copy(Native_Append(&call[3]), yaw);
	Native_SetInt(Native_Append(&call[3]), 0);
	byte ok = Mode_CallArgs(fn, c, call, 4);
	for (int i = 0; i < 4; i++) {
		Native_Free(&call[i]);
	}
	Native_Free(text);
	Mode_SaveVar("AcBatteries", text);
	if (!ok || !Mode_EvalIn(CH, text, energy)) {
		return Mode_Done(&t, 0);
	}
	Native_SetFloat(two, 2.0);
	int low = Mode_Cmp(energy, "<", two);
	if (low < 0) {
		return Mode_Done(&t, 0);
	}
	if (low) {
		Native_Free(energy);
		Native_SetInt(energy, 2);
		SaveVar_Set("AcBatteries", "2");
	}
	Native_Free(head);
	Native_Free(text);
	if (!Mode_VSet(c, "Energy", energy) || !LvN_Item(dummy, 0, head) || !Native_Slice(head, 0, 14, text)) {
		return Mode_Done(&t, 0);
	}
	int floor = Mode_Cmp(text, "!=", Mode_S(&t, "DM_Ship_Spawn_"));
	Native_Free(cname);
	if (floor < 0 || (floor && (!Mode_VObj(c, "Name", cname) || !LvN_SetOnFloor(cname)))) {
		return Mode_Done(&t, 0);
	}
	Native_Copy(out, c);
	return Mode_Done(&t, 1);
}

MODE_FN(Chars, StrSoundStop, 3, Ch_StrSoundStop(&a[0], &a[1], &a[2]))
MODE_FN(Chars, IntSetChar, 2, Ch_IntSetChar(&a[0], &a[1], out))
MODE_FN(Chars, LocalLoadRes, 1, Ch_LocalLoadRes(&a[0]))
MODE_FN(Chars, LoadRes, 1, Ch_LoadRes(&a[0]))
MODE_FN(Chars, DiscardRes, 1, Ch_DiscardRes(&a[0], out))
MODE_FN(Chars, TryToDiscardThis, 1, Ch_TryToDiscardThis(&a[0]))
MODE_FN(Chars, CanDrive, 1, Ch_CanDrive(&a[0], out))
MODE_FN(Chars, SetOnFloor, 1, LvN_SetOnFloorOf(&a[0]))
MODE_FN(Chars, MainCharDeath, 2, Ch_MainCharDeath(a))
MODE_FN(Chars, CreatePlayersList, 0, Ch_CreatePlayersList())
MODE_FN(Chars, CreateMainChar, 4, Ch_CreateMainChar(a, out))
MODE_FN(Chars, CreateStartupPlayer, 0, Ch_CreateStartupPlayer(out))

/* Init takes any arguments (the port did not parse them) */
MODE_FNANY(Chars, Init, Ch_Init())

const portFn_t g_CharsMethods[] = {
	PORT_FN(CanDrive, Chars_CanDrive),
	PORT_FN(CreateMainChar, Chars_CreateMainChar),
	PORT_FN(SetOnFloor, Chars_SetOnFloor),
	PORT_FN(IntSetChar, Chars_IntSetChar),
	PORT_FN(ActSound, Chars_ActSound),
	PORT_FN(StrSound, Chars_StrSound),
	PORT_FN(StrSoundStop, Chars_StrSoundStop),
	PORT_FN(ActSoundLoop, Chars_ActSoundLoop),
	PORT_FN(DiscardRes, Chars_DiscardRes),
	PORT_FN(TryToDiscardThis, Chars_TryToDiscardThis),
	PORT_FN(LoadRes, Chars_LoadRes),
	PORT_FN(AddNewCharRes, Chars_AddNewCharRes),
	PORT_FN(LocalLoadRes, Chars_LocalLoadRes),
	PORT_FN(MainCharDeath, Chars_MainCharDeath),
	PORT_FN(CreatePlayersList, Chars_CreatePlayersList),
	PORT_FN(Init, Chars_Init),
	PORT_FN(CreateStartupPlayer, Chars_CreateStartupPlayer),
	PORT_FNEND
};

PORTS(Chars)
