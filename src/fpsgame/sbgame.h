extern void hashprojectiles(dethasher &h);
extern void hashshotids(dethasher &h);
extern void hashclientstate(dethasher &h);
extern void hashgameclock(dethasher &h);
extern int dethashdetail;
extern void snapshots(snapio &s);
extern void snapgameclock(snapio &s);
extern void snapclientmodes(snapio &s);
extern void snapmessages(snapio &s);
extern void snapmonsters(snapio &s);
extern void snapmonsterfields(snapio &s);
extern void snapmovables(snapio &s);

// savestate
extern void snapfpsent(snapio &s, fpsent &d);
extern int dynentindex(const physent *d);
extern dynent *dynentat(int i);
extern bool savestatetick();
extern bool takesnapshot(vector<uchar> &buf);
extern bool restorestate(vector<uchar> &buf);
extern void holdafterload();
extern void runstateops();
extern void runstateopsnow();
extern void snapcycletick();
extern bool loadsavedstate();
extern void drawinputtimers(int w, int h);
extern void noteworldedit();
extern bool worldedited();
extern void savestatemapstart();
extern uint snapshotdigest();
extern void snapcyclereport();
extern const vector<uchar> &savedstatedata(int &tick);
extern void setsavedstatedata(const vector<uchar> &state, int tick);
// the saved state of each map left this client run, picked again when the map is (inputs.cpp)
extern void pickmapsavedstate(bool tell);
extern bool havesavedstate();
// the saved state as the savestate menu and named state files hold it (inputs.cpp, namedstates.cpp)
struct statedetails
{
    uint savedat; // unix time
    int runms;    // run time at the state, -1 when no run was going
    int health, armour, armourtype, gun, ammo; // ammo of the held gun
    statedetails() : savedat(0), runms(-1), health(0), armour(0), armourtype(0), gun(0), ammo(0) {}
};
struct statecopy
{
    vector<uchar> state;
    int tick;
    vector<int> settings; // in the order of statesettingname
    statedetails details;
    string name;          // "" a quick save
    statecopy() : tick(-1) { name[0] = '\0'; }
};
extern bool copysavedstate(statecopy &c);
extern bool savedstateinfo(statedetails &d, const char *&name);
extern void pickstatecopy(const statecopy &c);
extern int statesettingcount();
extern const char *statesettingname(int i);
extern int statesettingabsent(int i);
extern int snapshotversion();
extern void requestloadstate();
extern int mapsavedstatecount();
extern void clearmapsavedstates();
extern bool restorereplaystart(vector<uchar> &buf);

// dethash
// the first DETHASH_LEGACYGROUPS groups are hashed exactly as in replay versions 1-3
enum { DETHASH_GROUPS = 9, DETHASH_LEGACYGROUPS = 6 };
extern void hashgamestate(uint groups[DETHASH_GROUPS]);
extern void dethashframe();

// fps
extern uint gameseed;
extern void seedgame();

// inputs
enum { INPUT_CONTROLS = 0, INPUT_JUMP, INPUT_ATTACK, INPUT_COMMAND, INPUT_GUI, INPUT_ZOOM, INPUT_SETTING, INPUT_MAPGUI };
extern void queueinput(int type, int arg = 0, const char *cmd = NULL);
extern bool deferinput(int type, int arg = 0, const char *cmd = NULL);
extern bool dethashactive();
extern void inputmapstart(const char *name, int mode);
extern void replaymapload();
extern bool hubgetmapversion(const char *hex);
extern void mapversionarrived(const char *hex, bool ok);
extern int inputtick();
extern void inputrunfinished(int runtime);
// a run finished (hub.cpp): the lobby hears of it
extern void hubrunfinished(int runtime);
// nextfollow while spectating a hub player cycles the hub's players (hub.cpp)
extern bool hubspectatenext(int dir);
extern bool hubdonotdisturb();
extern bool replayrenderbusy();
extern const char *formatruntime(int ms);
extern void inputdisconnect();
extern void snaprecorder(snapio &s);
extern bool inputreplayfromstate(bool (*restore)());

// runtimer
extern void runtimermapstart(int mode, bool local);
extern void runtimerendsp();
extern void runtimerflagtaken(fpsent *d, int flag, const vec &loc, float radius);
extern void runtimerflagscored(fpsent *d);
extern void runtimertick();
extern void runtimerframe();
extern int runtimerticks(bool &running);
extern bool runtimerholding(); // the flag is taken and the timer waits for the first move
extern bool runtimerfinished();
extern int runtimerflagside();
extern void renderflagboards();
extern bool runtimerfinishedbeforemap();
extern int campaignmap(const char *map, int *length);
extern const char *runlabel(const char *map);
// the mode a run's board and stats are kept under: race rules play the same in ffa and coop edit,
// so a race map has one board, kept as mode 0
inline int boardmode(const char *kind, int mode) { return kind && !strcmp(kind, "race") ? 0 : mode; }
extern const char *campaignfirst(const char *map);
extern bool mappageshown(const char *map);
extern int campaigncount();
extern const char *campaignname(int i);
extern const char *campaignmapat(int i, int j); // NULL past the campaign's last map
extern const char *sprestartmap(int &mode);
extern const char *hubboardhud();
extern const char *runtimerkindname();
extern bool inputrecordinglive();
extern int inputattemptindex();
extern int inputsplicecount();
extern void ghosttick();
extern void splittick();
enum { FINISH_NONE = 0, FINISH_PB, FINISH_FASTER, FINISH_SLOWER };
extern int splitsfinishresult();
extern void splitentityused(int n, fpsent *d, bool teleport);
extern void rendersplitzones();
extern void drawsplits(int w, int h);
extern void renderghost(bool mainpass);
// watches the fastest of these finished replays with the others drawn as ghosts on its clock
extern void blobwatch(const vector<const char *> &files);
extern void snapruntimer(snapio &s);
extern void snapspawns(snapio &s);
extern void resetspawns(snapio &s);
extern void snapteamspawns(snapio &s);
extern void resetteamspawns(snapio &s);
extern void snaprespawn(snapio &s);
extern void resetrespawn(snapio &s);
extern void snaplatesettings(snapio &s);
extern void resetlatesettings(snapio &s);
extern void snapmorelatesettings(snapio &s);
extern void resetmorelatesettings(snapio &s);
extern bool pickcustomspawn(fpsent *d, int &forceent);
// the player holds a practice loadout given since their last spawn
extern bool practicegivenheld();
// practice assists apply: offline, or in an online life (its own world, off the record once used)
extern bool practiceallowed();
extern bool practiceinvincibleon();
extern bool practiceautojumpon();
extern bool practiceboostforwardon(int gun); // hitscan guns only
// a rocket or grenade of the player's in flight: a rocket flies straight to `to`; a grenade's
// simulated position (not the drawn one), velocity, physics state and remaining lifetime
struct ownshot { int gun; vec o, vel, to; int physstate, lifetime; };
extern void ownshots(vector<ownshot> &out);
extern void spawnmapstart(const char *map);
extern void respawn();
extern void spawntick();
extern void checkarmedspawn();
extern bool spawncountdown(char *buf);
extern bool runtimerperlife();
extern bool runtimerliferan();
extern int runtimerstarttick();
extern void inputlifespawned();
extern void inputrespawnonkey();
extern void runtimerspawned(fpsent *d);
extern void runtimeredittoggled(bool on);
extern void drawruntimer(int w, int h);
extern void drawspeedometer(int w, int h);
// hudedit: an element drawn at <name>x, <name>y with <name>scale reports the area it covered, in
// the HUD's unscaled coordinates
extern bool hudediting;
extern void hudeditarea(const char *name, float x0, float y0, float x1, float y1);
// settings previews: while hudpreview is set the HUD drawers show sample values, and the area they
// cover is collected in hudpreviewarea (x0 y0 x1 y1, empty when x0 > x1)
extern bool hudpreview;
extern float hudpreviewarea[4];
extern void drawsplitlines(int w, int h);
extern void drawrunstats(int w, int h);
extern void drawhudedit(int w, int h);
extern bool flagheldby(int flag, fpsent *d);
extern bool flagspawnloc(bool own, vec &loc);
extern char *ownname();
extern float flagtouchlocs(vector<vec> &locs);
extern bool racegoal(const extentity &e, float &r);
extern int nummonsterslots();
extern fpsent *monsterslot(int i, int &tag, int &maxhealth);
extern void renderpracticelabels();
    extern void drawpracticehud(int w, int h);
extern int nummovableslots();
extern dynent *movableslot(int i, int &health, int &maxhealth);
extern bool flagrunrules();
extern int flagrunminimap;
extern bool racerules();
extern bool mapchained(int mode);

// online life (onlinelife.cpp)
extern int onlinelife;
extern string lifesentfile, lifesentmap;
extern bool lifeworldsent;
extern bool lifepaused();
extern int lifegamespeed();
extern bool lifebeside();
extern bool racestartpicking();
extern int racestartaimed();
extern vec racestartfloor(const vec &o);
extern void racestartmarkers(vector<vec> &floors, vector<float> &radii);
enum { RACESTARTRING = 5 };
extern int racestartchosen();
extern bool racestartpickattack(bool on);
extern bool ongameserver();
extern void lifekilled();
extern void lifedropsent();
extern bool lifemapfile(const char *name);
extern bool lifewanted(const char *name, int mode);
extern void onlinelifestart(const char *mapname, int mode);
extern void lifeend(const char *why);
extern bool lifeparked;
extern bool parkedbeside();
extern bool onlinelifepark();
extern void onlinelifeunpark();
extern void onlinelifeparkend();
extern void onlinelifeparkedspectator(bool on);
extern void onlinelifeparkedspawn(int lifesequence, int gun);
extern bool inputreplaymap(const char *name);
extern void lifequeuemsg(int type, const uchar *buf, int len, int mcn, bool reliable);
extern bool onlinelifemapchange(const char *name, int mode, bool items);
extern void onlinelifemapready(const char *name);
extern bool onlinelifedied(fpsent *victim, fpsent *actor, int frags);
extern bool onlinelifesentmap(const char *file, const char *name);
extern const char *onlinelifeserver();
extern bool onraceserver(); // on a hub-listed race server (coop edit)
extern int servereditgetmap;
extern void onlinelifeoffrecord(const char *why);
extern void onlinelifeteleport(fpsent *d, int tp, int td);
extern void onlinelifejumppad(fpsent *d, int jp);
extern void onlinelifegrenadegone(fpsent *owner, int id);
extern void onlinelifespawncheck();
extern bool onlinelifespawnpending();
extern bool onlinelifehidepos();
extern const char *hubserverlabel(const ENetAddress &a);
extern bool hubjoiningtospectate();
// one online hub player, as the hub view shows it (hub.cpp)
struct hubcardinfo
{
    uint id;
    const char *name, *map, *kind, *mode, *server, *following;
    int lobbysize, away, ms, best, pb; // away: AWAY_ flags; best, pb: -1 none
    bool me, inmylobby, playing, replay, running, canplayalong, canspectate;
};
extern void hubcardlist(vector<hubcardinfo> &out);
// the maps screen's view of the hub's maps and board summary (hub.cpp)
extern const vector<char *> &mapbrowselist(const char *kind, const char *text, int mode);
extern bool mapboardsum(const char *map, const char *kind, int mode, int &recordms, int &rank, int &legacyms);
extern bool mapboardsumsready();
extern void mapaskboardsummary();
extern bool hubhavemap(const char *name);
extern bool hubfetchlifemap(const char *name);
extern bool hubmapdownloading(const char *name);
struct racethumbstatus { int missing, left, total, got; long long missingbytes, totalbytes, gotbytes; };
extern void racethumbsstatus(racethumbstatus &out);
// one map, kind and board mode (boardmode) of the statistics file: runs, finished runs, PB (-1 none),
// last played (unix time)
struct statsmapline { string map, kind; int mode, runs, finished, pb; int64_t last, playedms; };
extern void statsmaplines(vector<statsmapline> &out);
// a category's finished normal runs, oldest first
struct statspoint { int id, runtime, side; int64_t date; bool replay; };
extern void statspoints(const char *map, const char *kind, int mode, vector<statspoint> &out);
// replay cleanup (replayfile.cpp): the rules, a cached scan of the replays they may delete, and what they match
struct cleanuprule { string kind, result, cond; int n; }; // kind any|sp|flagrun|race, result any|unfinished|finished
extern void cleanuprules(vector<cleanuprule> &out);
extern void setcleanuprules(const vector<cleanuprule> &rules);
struct cleanupfolder { string name; int count; int64_t bytes; bool touched; };
struct cleanupmatch { const char *file, *map, *kind; uint date; int finished, runtime, ticks, size, rule; };
extern void cleanupscanfiles(vector<cleanupfolder> &folders); // reads every replay the rules can reach
extern bool cleanuphasscan();
extern void cleanupmatches(vector<cleanupmatch> &out, vector<int> &rulecount, vector<int64_t> &rulebytes);
extern int cleanupdeletematched(); // deletes what the last cleanupmatches listed; the scan is then stale
extern int cleanupdeletions();     // counts deletions, so a list of replays knows to reload
struct hubchatline { int scope; time_t at; char line[1280]; }; // scope: HUBCHAT_GLOBAL or HUBCHAT_LOBBY; at: when it arrived; line has colour codes
extern const vector<hubchatline> &hubchatlines();
extern bool hubconnected();
extern bool hubrefreshsummary();
extern bool leaveservertowatch(const char *cmd, bool park = true);
extern const char *watchleftserver();
extern void rejoinserver(const char *addr);
extern bool hubinlobby();

// video render needs an ffmpeg: where to get one for this OS, and the picker for one (settingsview.cpp)
extern const char *ffmpegurl();
extern bool ffmpegpicking();
extern void ffmpegpick();
extern void drawffmpegpath(float left, float right, float cy, float cs, float ch, bool getbutton);
