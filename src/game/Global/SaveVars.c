/*
 * Save variables and save games (Global/SaveVars.cpp). A save variable is a name and a string value; the save
 * game file is "Scrapland savegame", a description and all variables (strings with an int length). Saves are
 * Save0.sav (the autosave) to Save6.sav in the config directory.
 */
#include <string.h>

#include "scrap/console.h"
#include "scrap/coop.h"
#include "scrap/game.h"
#include "scrap/hashtable.h"
#include "scrap/netclass.h"
#include "scrap/party.h"
#include "scrap/play.h"
#include "scrap/players.h"
#include "scrap/pres.h"
#include "scrap/repent.h"
#include "scrap/scrap.h"
#include "scrap/staticinit.h"
#include "scrap/testdet.h"
#include "scrap/travel.h"

void App_GetConfigDir(char *buf, int size);

#define SAVE_MAGIC "Scrapland savegame"

static cGVar GVar_LastSaveGameName;
#define g_SaveDesc (((cString *)&GVar_LastSaveGameName.value))	/* the description of the save loaded last */
static cGVarFunction GVar_OnCrazyDealTarget;

/* called when the number of finished crazy deals changes: one deal, and all three (with g_SuperDealAvaliable) */
#define g_OnCrazyDeal (((cPy_Function *)&GVar_OnCrazyDealTarget.func))
static cGVarFunction GVar_OnCrazyDealFinished;
#define g_OnAllCrazyDeals (((cPy_Function *)&GVar_OnCrazyDealFinished.func))

static cSaveVar *g_SaveVars;
static int g_SaveVarCount;

static cSaveVar *cSaveVar_ctor(cSaveVar *self, const char *name, const char *value) {
	cString_ctor(&self->name);
	cString_ctor(&self->value);
	self->next = g_SaveVars;
	g_SaveVars = self;
	cString_Set(&self->name, name);
	cString_Set(&self->value, value);
	g_SaveVarCount++;
	return self;
}

static HashTable g_SaveVarTable = { .numSlots = 457 };

static cSaveVar *SaveVar_Find(const char *name) {
	return PtrTable_Value((&g_SaveVarTable), name);
}

/* ---- the players' own variables of an instance (not in the original) ---- */

#define SV_OVER_TEXT 1024			/* a value read from the player's state of the coordinator */

/* per player its variables, a NULL value: deleted in its context */
static cSaveVar *g_OverVars[PLAYERS_MAX];

/* the prefix of name is a player's (its row of savevar.tsv) */
static byte SV_PlayerName(const char *name) {
	char prefix[64];
	const char *dot = strchr(name, '.');
	int n = dot ? (int)(dot - name) : (int)strlen(name);
	if (n <= 0 || n >= (int)sizeof(prefix)) {
		return 0;
	}
	memcpy(prefix, name, n);
	prefix[n] = 0;
	/* coop: every variable is the party's story but those of data/coop/rules.def's list local (a member's own; the
	 * story of a member's change goes to every member, Coop_SaveVarChanged) */
	if (Coop_On() && !Party_RuleHas("local", name)) {
		return 0;
	}
	/* PARTY: the coop story's, a player's own in a free world */
	netTag_t tag = NetClass_Find(NCT_SAVEVAR, prefix);
	return tag == NC_PLAYER || (tag == NC_PARTY && !Coop_On());
}

int SaveVar_OverOwner(const char *name) {
	if (Net_Side() != NET_INSTANCE) {
		return -1;
	}
	int i = Players_Current();
	if (i < 0 || i >= PLAYERS_MAX) {
		return -1;
	}
	/* coop: every variable is the party's story but those of data/coop/rules.def's list local (a member's own; the
	 * story of a member's change goes to every member, Coop_SaveVarChanged) */
	if (Coop_On() && !Party_RuleHas("local", name)) {
		return -1;
	}
	return SV_PlayerName(name) ? i : -1;
}

static cSaveVar *SV_OverFind(int i, const char *name) {
	for (cSaveVar *v = g_OverVars[i]; v; v = v->next) {
		if (!strcmp(v->name, name)) {
			return v;
		}
	}
	return NULL;
}

/* player i's entry of name (made with the value; NULL: deleted) */
static cSaveVar *SV_OverSet(int i, const char *name, const char *value) {
	cSaveVar *v = SV_OverFind(i, name);
	if (!v) {
		v = operator_new(sizeof(*v));
		cString_ctor(&v->name);
		cString_ctor(&v->value);
		cString_Set(&v->name, name);
		v->next = g_OverVars[i];
		g_OverVars[i] = v;
	}
	if (value) {
		cString_Set(&v->value, value);
		/* the coordinator keeps it with the player's state (a player without one: nothing) */
		Travel_SetVar(i, name, value);
		Pres_SaveVar(i, name, value);
	} else {
		cString_Set(&v->value, NULL);
		/* the coordinator's copy keeps no value either (a text the player's next level reads as empty) */
		Travel_SetVar(i, name, "");
	}
	return v;
}

/* player i's entry of name, or the one its state of the coordinator gives (taken in), NULL */
static cSaveVar *SV_OverGet(int i, const char *name) {
	static char text[SV_OVER_TEXT];
	cSaveVar *v = SV_OverFind(i, name);
	if (!v && Travel_GetVar(i, name, text, sizeof(text))) {
		v = SV_OverSet(i, name, text);
	}
	return v;
}

/* the player variables the level's start set in the world's context (GDB's Char Bishop): each joining player's */
static cSaveVar *g_LevelVars;
static byte sv_levelOpen;

static void SV_ListFree(cSaveVar **list) {
	while (*list) {
		cSaveVar *v = *list;
		*list = v->next;
		cString_dtor(&v->value);
		cString_dtor(&v->name);
		operator_delete(v);
	}
}

void SaveVar_LevelBegin(void) {
	SV_ListFree(&g_LevelVars);
	/* the worlds of single player's flows (the coop story keeps its party's variables) */
	sv_levelOpen = Rep_SpFlows();
}

static void SV_LevelSet(const char *name, const char *value) {
	cSaveVar *v = g_LevelVars;
	while (v && strcmp(v->name, name)) {
		v = v->next;
	}
	if (!v) {
		v = operator_new(sizeof(*v));
		cString_ctor(&v->name);
		cString_ctor(&v->value);
		cString_Set(&v->name, name);
		v->next = g_LevelVars;
		g_LevelVars = v;
	}
	cString_Set(&v->value, value);
}

void SaveVar_LevelGive(int i) {
	sv_levelOpen = 0;
	if (i < 0 || i >= PLAYERS_MAX) {
		return;
	}
	for (cSaveVar *v = g_LevelVars; v; v = v->next) {
		SV_OverSet(i, v->name, v->value ? v->value : "");
		Con_Printf("savevars: player %d gets the level's %s = %s\n", i, v->name, v->value ? v->value : "");
	}
}

void SaveVar_OverClear(int i) {
	if (i < 0 || i >= PLAYERS_MAX) {
		return;
	}
	SV_ListFree(&g_OverVars[i]);
}

/* the value of a variable as int, 0 if it is missing or has no value */
static int SaveVar_Int(const char *name) {
	cSaveVar *v = SaveVar_Find(name);
	return v && v->value ? crt_atoi(v->value) : 0;
}

/* a new variable into list and table */
static cSaveVar *SaveVar_New(const char *name, const char *value) {
	cSaveVar *v = operator_new(sizeof(*v));
	if (v) {
		v = cSaveVar_ctor(v, name, value);
	}
	const char *key = v->name;
	CHECK(!g_SaveVarTable.locked);
	uint32_t slot = HashTable_Slot((&g_SaveVarTable), key);
	if (!PtrTable_Find((&g_SaveVarTable), key, slot)) {
		PtrTable_Insert((&g_SaveVarTable), key, slot, (void *const *)&v);
	}
	/* not in the original: the coop story's changes (include/scrap/coop.h) */
	if (Net_Side() == NET_INSTANCE) {
		Coop_SaveVarChanged(name, NULL, 0);
	}
	return v;
}

/* 0 if the variable exists already */
byte SaveVar_Create(const char *name, const char *value) {
	int i = SaveVar_OverOwner(name);
	if (i >= 0) {
		if (SaveVar_Get(name)) {
			return 0;
		}
		SV_OverSet(i, name, value);
		return 1;
	}
	if (SaveVar_Find(name)) {
		return 0;
	}
	SaveVar_New(name, value);
	return 1;
}

const char *SaveVar_Get(const char *name) {
	int i = SaveVar_OverOwner(name);
	cSaveVar *v = i >= 0 ? SV_OverGet(i, name) : NULL;
	if (v) {
		return v->value;
	}
	v = SaveVar_Find(name);
	return v ? v->value : NULL;
}

byte SaveVar_Set(const char *name, const char *value) {
	int i = SaveVar_OverOwner(name);
	if (i >= 0) {
		SV_OverSet(i, name, value ? value : "");
		return 1;
	}
	if (sv_levelOpen && SV_PlayerName(name)) {
		SV_LevelSet(name, value ? value : "");
	}
	cSaveVar *v = SaveVar_Find(name);
	if (v) {
		if (Net_Side() == NET_INSTANCE && strcmp(v->value ? v->value : "", value ? value : "")) {
			Coop_SaveVarChanged(name, v->value ? v->value : "", 0);
		}
		cString_Set(&v->value, value);
		return 1;
	}
	return SaveVar_Create(name, value);
}

void SaveVar_Delete(const char *name) {
	int i = SaveVar_OverOwner(name);
	if (i >= 0) {
		SV_OverSet(i, name, NULL);
		return;
	}
	cSaveVar **link = &g_SaveVars;
	while (*link && strcmp((*link)->name, name)) {
		link = &(*link)->next;
	}
	if (*link) {
		cSaveVar *v = *link;
		*link = v->next;
		PtrTable_Delete((&g_SaveVarTable), v->name);
		g_SaveVarCount--;
		cString_dtor(&v->value);
		cString_dtor(&v->name);
		operator_delete(v);
	}
}

void SaveVars_Each(void (*fn)(const char *name, const char *value, void *u), void *u) {
	for (cSaveVar *v = g_SaveVars; v; v = v->next) {
		fn(v->name, v->value ? v->value : "", u);
	}
}

static struct {
	void (*fn)(const char *name, const char *value, void *u);
	void *u;
	int i;
} sv_each;

static void SV_EachKept(const char *key, const char *value, void *u) {
	(void)u;
	if (SaveVar_OverOwner(key) == sv_each.i && !SaveVar_Find(key) && !SV_OverFind(sv_each.i, key)) {
		sv_each.fn(key, value, sv_each.u);
	}
}

void SaveVars_EachSeen(void (*fn)(const char *name, const char *value, void *u), void *u) {
	for (cSaveVar *v = g_SaveVars; v; v = v->next) {
		const char *seen = SaveVar_Get(v->name);
		if (seen) {
			fn(v->name, seen, u);
		}
	}
	int i = Net_Side() == NET_INSTANCE ? Players_Current() : -1;
	if (i < 0 || i >= PLAYERS_MAX) {
		return;
	}
	for (cSaveVar *v = g_OverVars[i]; v; v = v->next) {
		if (v->value && !SaveVar_Find(v->name)) {
			fn(v->name, v->value, u);
		}
	}
	/* the player's own ones its state of the coordinator keeps that it has not read here yet */
	sv_each.fn = fn;
	sv_each.u = u;
	sv_each.i = i;
	Travel_EachVar(i, SV_EachKept, NULL);
}

/* deletes the variables whose name starts with prefix ("" all); a player's own prefix in its context: its variables
 * of the prefix (the world's ones read as deleted there) */
void SaveVars_Delete(const char *prefix) {
	size_t len = strlen(prefix);
	cSaveVar **link = &g_SaveVars;
	int i = prefix[0] ? SaveVar_OverOwner(prefix) : -1;
	if (i >= 0) {
		for (cSaveVar *v = g_SaveVars; v; v = v->next) {
			if (!crt_strncmp(prefix, v->name, len)) {
				SV_OverSet(i, v->name, NULL);
			}
		}
		for (cSaveVar *v = g_OverVars[i]; v; v = v->next) {
			if (!crt_strncmp(prefix, v->name, len) && v->value) {
				SV_OverSet(i, v->name, NULL);
			}
		}
		return;
	}

	while (*link) {
		if (!crt_strncmp(prefix, (*link)->name, len)) {
			cSaveVar *v = *link;
			if (Net_Side() == NET_INSTANCE) {
				Coop_SaveVarChanged(v->name, v->value ? v->value : "", 0);
			}
			*link = v->next;
			PtrTable_Delete((&g_SaveVarTable), v->name);
			g_SaveVarCount--;
			cString_dtor(&v->value);
			cString_dtor(&v->name);
			operator_delete(v);
		} else {
			link = &(*link)->next;
		}
	}
}

void SaveVars_ScriptDelete(const char *prefix) {
	/* not in the original: the coop story stays (include/scrap/coop.h) */
	if (Net_Side() == NET_INSTANCE && Coop_KeepStory(prefix)) {
		return;
	}
	SaveVars_Delete(prefix);
}

/*
 * the crazy deals done: with JackInTheBox.Active "1", deal N counts when CrazyDeal.N.Var names a variable whose
 * value reaches CrazyDeal.N.Tgt (the current player's on an instance: SaveVar_Get)
 */
static int CrazyDeals_Count(void) {
	static const char *const deals[3][2] = {
		{ "CrazyDeal.1.Var", "CrazyDeal.1.Tgt" },
		{ "CrazyDeal.2.Var", "CrazyDeal.2.Tgt" },
		{ "CrazyDeal.3.Var", "CrazyDeal.3.Tgt" },
	};
	int n = 0;

	const char *active = SaveVar_Get("JackInTheBox.Active");
	if (!active || strcmp(active, "1")) {
		return 0;
	}
	for (int i = 0; i < 3; i++) {
		const char *var = SaveVar_Get(deals[i][0]);
		if (!var || !strcmp(var, "")) {
			continue;
		}
		const char *v = SaveVar_Get(var);
		if (!v || !strcmp(v, "")) {
			continue;
		}
		int value = crt_atoi(v);
		const char *tgt = SaveVar_Get(deals[i][1]);
		if (tgt && strcmp(tgt, "") && crt_atoi(tgt) <= value) {
			n++;
		}
	}
	return n;
}

/*
 * adds n to a variable (made with "0" if missing) and returns the new value. A change of the crazy deals done
 * calls their callbacks; a new blueprint makes the Mission item of the HUD blink (Status2).
 */
int SaveVar_Inc(const char *name, int n) {
	int deals = CrazyDeals_Count();
	int blueprints = SaveVar_Int("NewBluePrintAvaliable");

	int over = SaveVar_OverOwner(name);
	cSaveVar *v = over >= 0 ? NULL : SaveVar_Find(name);
	int value;
	if (over >= 0) {
		char text[16];
		const char *was = SaveVar_Get(name);
		value = (was ? crt_atoi(was) : 0) + n;
		Str_PrintfQuiet(text, sizeof(text), "%d", value);
		SV_OverSet(over, name, text);
	} else {
		if (!v) {
			v = SaveVar_New(name, "0");
		}
		value = crt_atoi(v->value) + n;
		cString_Printf(&v->value, "%d", value);
	}
	if (Net_Side() == NET_INSTANCE && n && over < 0) {
		char old[16];
		Str_PrintfQuiet(old, sizeof(old), "%d", value - n);
		Coop_SaveVarChanged(name, old, 1);
	}
	int now = CrazyDeals_Count();
	if (deals != now) {
		if (now > 0 && cPy_Function_IsValid(g_OnCrazyDeal)) {
			cPy_Function_Execute(g_OnCrazyDeal, 0);
		}
		if (now > 2 && cPy_Function_IsValid(g_OnAllCrazyDeals)) {
			g_SuperDealAvaliable = (g_SuperDealAvaliable & ~0xff) | 1;	/* the original stores the low byte */
			cPy_Function_Execute(g_OnAllCrazyDeals, 1);
		}
	}
	if (blueprints < SaveVar_Int("NewBluePrintAvaliable")) {
		cScorer *sc = Scorer_Get(0);
		cScorerItem *item = sc ? cScorer_FindItem(sc, "Mission") : NULL;
		if (item) {
			int on = 1;
			double blink = 15.0, solid = 5.0;
			ScorerItem_Var(item, "Status2", 1, NULL, NULL, &on);
			ScorerItem_Var(item, "BlinkTime", 1, NULL, &blink, NULL);
			ScorerItem_Var(item, "SolidTime", 1, NULL, &solid, NULL);
			item->visible = 1;
		}
	}
	return value;
}

/* the description of a save game into desc (64 bytes, like strncpy) */
static byte SaveGame_ReadDesc(const char *path, char *desc) {
	char buf[0x200];
	byte ok;
	cFile f = { { CFILE_VFTABLE, NULL, 0 }, NULL };

	cFile_Open(&f.base, path, FILE_MODE_READ | FILE_MODE_ABSOLUTE);
	cAbstractFile_ReadString(&f.base, buf, sizeof(buf));
	if (!strcmp(SAVE_MAGIC, buf)) {
		cAbstractFile_ReadString(&f.base, buf, sizeof(buf));
		/* strncpy: not terminated at 64 characters */
		size_t n = strlen(buf);
		memset(desc, 0, 0x40);
		memcpy(desc, buf, n < 0x40 ? n : 0x40);
		cFile_Close(&f.base);
		ok = 1;
	} else {
		Con_Print(0xff, "Invalid Savegame file.\n", 0);
		ok = 0;
	}
	cFile_dtor(&f);
	return ok;
}

/* qsort order of the saves: by time, as a "less than" like the original (not a real compare) */
static int SaveGame_CmpTime(const void *a, const void *b) {
	return ((const cSaveGameInfo *)a)->time < ((const cSaveGameInfo *)b)->time;
}

/* the saves into saves (their count): the autosave first as "AutoSave-<desc>", slot 0, the others by time. path is not
 * used. */
int SaveGames_GetList(const char *path, cSaveGameInfo saves[SAVE_SLOTS]) {
	char base[0x200];
	char file[0x200];
	char desc[0x40];
	byte st[0x24];		/* struct _stat32, st_mtime at 0x1c */
	int n = 0, autosave = 0;

	(void)path;
	App_GetConfigDir(base, sizeof(base));
	Str_Copy(base + strlen(base), "Save", (int)(sizeof(base) - strlen(base)));
	Str_PrintfQuiet(file, sizeof(file), "%s0.sav", base);
	if (!crt_stat32(file, st)) {
		memcpy(&saves[0].time, st + 0x1c, 4);
		if (SaveGame_ReadDesc(file, desc)) {
			Str_Copy(saves[0].desc, "AutoSave-", sizeof(saves[0].desc));
			autosave = 1;
			size_t l = strlen(saves[0].desc);
			Str_Copy(saves[0].desc + l, desc, (int)(sizeof(saves[0].desc) - l));
			n = 1;
			saves[0].slot = 0;
		}
	}
	cSaveGameInfo *s = &saves[n];
	for (int slot = 1; slot < SAVE_SLOTS; slot++) {
		Str_PrintfQuiet(file, sizeof(file), "%s%d.sav", base, slot);
		if (!crt_stat32(file, st)) {
			memcpy(&s->time, st + 0x1c, 4);
			if (SaveGame_ReadDesc(file, s->desc)) {
				s->slot = slot;
				n++;
				s++;
			}
		}
	}
	if (autosave) {
		crt_qsort(&saves[1], n - 1, sizeof(saves[0]), SaveGame_CmpTime);
	} else {
		crt_qsort(saves, n, sizeof(saves[0]), SaveGame_CmpTime);
	}
	return n;
}

/* the variables of a save game file, after deleting all; 1 if the count matches */
static int SaveGame_ReadVars(cAbstractFile *f) {
	char name[0x200];
	char value[0x1000];
	int count;

	SaveVars_Delete("");
	cAbstractFile_ReadString(f, name, sizeof(name));
	if (strcmp(SAVE_MAGIC, name)) {
		Con_Print(0xff, "Invalid Savegame file.\n", 0);
		return 0;
	}
	cAbstractFile_ReadString(f, name, sizeof(name));
	cString_Set(g_SaveDesc, name);
	VFile_Read(f, &count, 4);
	Con_Debugf("Loading %d values:\n", count);
	for (int i = 0; i < count; i++) {
		cAbstractFile_ReadString(f, name, sizeof(name));
		cAbstractFile_ReadString(f, value, sizeof(value));
		if (!SaveVar_Create(name, value)) {
			return 0;
		}
		Con_Debugf("'%s' = '%s'\n", name, value);
	}
	return count == g_SaveVarCount;
}

/* desc NULL: the time of now (asctime without its newline) */
static byte SaveGame_WriteVars(cAbstractFile *f, const char *desc) {
	cSaveVar *v = g_SaveVars;

	cAbstractFile_WriteString(f, SAVE_MAGIC);
	if (!desc) {
		int32_t t;
		crt_time32(&t);
		if (TestDet_On()) {
			t = TestDet_WallTime(NULL);
		}
		char *s = crt_asctime(crt_gmtime32(&t));
		s[strlen(s) - 1] = 0;
		cAbstractFile_WriteString(f, s);
	} else {
		cAbstractFile_WriteString(f, desc);
	}
	int count = g_SaveVarCount;
	VFile_Write(f, &count, 4);
	Con_Debugf("Saving %d values:\n", g_SaveVarCount);
	for (; v; v = v->next) {
		cAbstractFile_WriteString(f, v->name);
		cAbstractFile_WriteString(f, v->value);
		Con_Debugf("'%s' = '%s'\n", v->name, v->value);
	}
	return 1;
}

/* name is "Save/<file>": the file in the config directory */
static void SaveGame_Path(char *path, int size, const char *name) {
	App_GetConfigDir(path, size);
	size_t l = strlen(path);
	Str_Copy(path + l, name + 5, (int)(size - l));
}

byte SaveGame_Load(const char *name) {
	char path[0x200];
	cFile f = { { CFILE_VFTABLE, NULL, 0 }, NULL };

	SaveGame_Path(path, sizeof(path), name);
	cFile_Open(&f.base, path, FILE_MODE_READ | FILE_MODE_ABSOLUTE);
	SaveGame_ReadVars(&f.base);
	cFile_Close(&f.base);
	cFile_dtor(&f);
	return 1;
}

byte SaveGame_Save(const char *name, const char *desc) {
	char path[0x200];
	cFile f = { { CFILE_VFTABLE, NULL, 0 }, NULL };

	/* the headless instance writes no saved game (several instances share the game folder) */
	if (Net_Side() == NET_INSTANCE) {
		return 1;
	}
	SaveGame_Path(path, sizeof(path), name);
	cFile_Open(&f.base, path, FILE_MODE_WRITE | FILE_MODE_CREATE | FILE_MODE_ABSOLUTE);
	SaveGame_WriteVars(&f.base, desc);
	cFile_Close(&f.base);
	cFile_dtor(&f);
	/* the deterministic test mode: the file time, which orders the list of the saved games, by the mode's clock */
	if (TestDet_On()) {
		TestDet_WallTime(path);
	}
	return 1;
}

/* the dynamic initializers of the globals here, run in the order of src/standalone/crtxc.inc */
FINI_GVAR_STRING(Fini_GVar_LastSaveGameName, &GVar_LastSaveGameName)
INIT_GVAR_STRING(Init_GVar_LastSaveGameName, Fini_GVar_LastSaveGameName, &GVar_LastSaveGameName, "LastSaveGameName", 0, "Last SaveGame Name", "")
FINI_CALL(Fini_SaveVarTable, &g_SaveVarTable, PtrTable_Clear)
INIT_HASHTABLE(Init_SaveVarTable, Fini_SaveVarTable, &g_SaveVarTable, 0x1c9, 4, 0x724, 0, 1)
FINI_CALL(Fini_GVar_OnCrazyDealFinished, &GVar_OnCrazyDealFinished.func, cPy_Function_dtor)
INIT_GVAR_FUNCTION(Init_GVar_OnCrazyDealFinished, Fini_GVar_OnCrazyDealFinished, &GVar_OnCrazyDealFinished, "OnCrazyDealFinished", 0, "Function to be called when a taunt is to be launched", "")
FINI_CALL(Fini_GVar_OnCrazyDealTarget, &GVar_OnCrazyDealTarget.func, cPy_Function_dtor)
INIT_GVAR_FUNCTION(Init_GVar_OnCrazyDealTarget, Fini_GVar_OnCrazyDealTarget, &GVar_OnCrazyDealTarget, "OnCrazyDealTarget", 0, "Function to be called when a crazy deal target is reached", "")
