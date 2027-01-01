// Offline input stream. Live input that arrives between ticks is queued and applied at the
// start of the next tick, and everything the simulation reads from the player is recorded
// per tick, so the current attempt can be replayed exactly.

#include "game.h"
#include "sbcompat.h"
#include "inputs.h"
#include "replayio.h"
extern int soundvol;
#include "blake3.h"

extern int identflags;
extern int unescapestring(char *dst, const char *src, const char *end);
extern int zoom;

extern void rebasesleeps(int delta);
extern string picname;
extern Texture *textureload(const char *name, int clamp, bool mipit, bool msg);
extern void renderbackground(const char *caption, Texture *mapshot, const char *mapname, const char *mapinfo, bool restore, bool force);

extern int fullconsole;

namespace game
{
    static vector<inputevent> pending;
    static inputrun recording, previous, replaydata;
    static int curtick = 0, replayattempt = 0, replaypos = 0, replaydesync = 0;
    static bool replaying = false, replaypending = false, havecontrols = false, recordingoff = false;
    static bool runsaved = false;
    static bool recordingran = false; // a flagrun/race life of the recording started its run
    static int lastactivetick = 0, resetarmtick = -1;
    static int replayedticks = 0;
    static bool replaystartstate = false;
    static int splicetextuntil = 0;
    static uint lastreplayhash[DETHASH_GROUPS];
    static string replayfilename = ""; // file of the replay that is playing, "" if not from a file

    // A replay the player opened to watch (from the replay list or the stats) can be paused, moved
    // back and forth and restarted, and it holds on its last frame until the player leaves it.
    MOD(VARP, replayseekstep, 1, 5, 60);
    MOD(VARP, replayfastspeed, 2, 4, 20); // while F is held
    MOD(VARP, replayviewhud, 0, 1, 1);
    MOD(VARP, replayviewkeys, 0, 0, 1); // the replay bar's less used keys, above it (H)
    static bool replayviewing = false, replayviewpaused = false, replayviewfast = false, replayviewslow = false, replayreturnui = false;
    static int replayfastrest = 0; // game time owed to the fast-forward, below one tick
    static inputrun replayviewrun;
    static string replayviewfile = "", replayreturnmap = "", replayreturnserver = "";
    static int replayreturnmode = INT_MAX, replayseektarget = -1;
    struct viewstate { int tick, attempt; vector<uchar> state; };
    static vector<viewstate *> viewstates;
    static bool replayviewhold();

    static void checkpendingreset();

    // A campaign map's state at the start of its first tick, taken on every fresh live start: a reset
    // on that map restores it with a new seed instead of loading the map again. The state at a map's
    // start doesn't depend on the seed and a campaign map's load draws nothing from the RNG, so this is
    // the state a fresh load with that seed would give. Dropped at every map load.
    static vector<uchar> mapstartstate;
    static string mapstartmap = "";
    static int mapstartmode = 0;

    static void takemapstartstate();

    // movement, jump or attack input from the player (aim alone does not count)
    static void noteactivity()
    {
        if(player1->move || player1->strafe || player1->vertical || player1->jumping || player1->attacking) lastactivetick = curtick;
    }

    extern void saverunreplay(const inputrun &run, bool finished, int runtime, bool started);

    static const char * const simsettings[] = { "skill", "killsendsp", "slowmosp", "spawnwait", "attackspawn", "jumpspawn", "deadpush", "aiforcegun", "floatspeed", "racestart", "flagrunrestart", "flagrunspawn", "practiceinvincible", "practiceautojump", "practiceboostforward" };
    enum { NUMSIMSETTINGS = sizeof(simsettings)/sizeof(simsettings[0]) };
    // settings added after replays started recording settings (the last ones of simsettings),
    // with the value that matches replays and saved states made before them
    static const struct { const char *name; int absent; } latesettings[] = { { "racestart", -1 }, { "flagrunrestart", 0 }, { "flagrunspawn", 0 }, { "practiceinvincible", 0 }, { "practiceautojump", 0 }, { "practiceboostforward", 0 } };
    enum { NUMLATESETTINGS = sizeof(latesettings)/sizeof(latesettings[0]), NUMOLDSETTINGS = NUMSIMSETTINGS - NUMLATESETTINGS };
    static void readsettings(int *vals);
    static void bufferheldkeys(inputattempt &rec);

    // A saved state with the setting values in effect when it was taken, and the branch of the
    // recording it was taken on.
    struct statestart
    {
        vector<uchar> state;
        int tick, branch;
        int settings[NUMSIMSETTINGS];
        statestart *life; // start of the life the state was taken in, if known
        uint date;
        bool chained; // where a run of a life starts that goes on from the run before it
        int ghostnode, ghostgen; // the ghost path that led to the state (ghostpathmark)

        statestart() : tick(-1), branch(-1), life(NULL), date(0), chained(false), ghostnode(-1), ghostgen(-1) {}
        bool valid() const { return tick >= 0; }
        void clear() { state.setsize(0); tick = branch = -1; life = NULL; date = 0; chained = false; ghostnode = ghostgen = -1; }
    };

    // Segmented recordings form a tree: every live load starts a new branch at the loaded
    // state's tick, on the branch that state was taken on. A branch holds the input recorded
    // after its fork; the recording of the current attempt is always the current branch's
    // whole chain, so a state's history is its own chain however many loads came between.
    struct inputbranch
    {
        int parent, forktick, discarded, kind, wallms;
        vector<inputevent> events;
        vector<tickhash> hashes;
        vector<rawevent> raw;
        vector<aidmark> aids;

        inputbranch(int parent, int forktick, int discarded, int kind, int wallms) : parent(parent), forktick(forktick), discarded(discarded), kind(kind), wallms(wallms) {}
        ~inputbranch() { loopv(events) DELETEA(events[i].cmd); }
    };
    static vector<inputbranch *> branches;
    static int curbranch = -1;
    // the tick of a state from outside this session that the recording starts from (loadforeignstate), -1 none
    static int foreigntick = -1;

    static void resetbranches()
    {
        foreigntick = -1;
        branches.deletecontents();
        branches.add(new inputbranch(-1, 0, 0, inputsplice::SAVED, -1));
        curbranch = 0;
    }

    // true if tick of branch b lies on the chain that ends at tick headtick of branch head
    static bool onchain(int b, int tick, int head, int headtick)
    {
        for(int c = head, limit = headtick; c >= 0; limit = branches[c]->forktick, c = branches[c]->parent)
            if(c == b) return tick <= limit;
        return false;
    }

    // last tick shared by the chains that end at (a, atick) and (b, btick)
    static int commontick(int a, int atick, int b, int btick)
    {
        for(int c = a, limit = atick; c >= 0; limit = branches[c]->forktick, c = branches[c]->parent)
            for(int d = b, dlimit = btick; d >= 0; dlimit = branches[d]->forktick, d = branches[d]->parent)
                if(c == d) return min(limit, dlimit);
        return 0;
    }

    static void addchain(inputattempt &a, int b, int limit)
    {
        if(b < 0) return;
        const inputbranch &br = *branches[b];
        addchain(a, br.parent, br.forktick);
        loopv(br.events) if(br.events[i].tick <= limit)
        {
            inputevent &e = a.events.add(br.events[i]);
            if(e.cmd) e.cmd = newstring(e.cmd);
        }
        loopv(br.hashes) if(br.hashes[i].tick <= limit) a.hashes.add(br.hashes[i]);
        loopv(br.raw) if(br.raw[i].tick <= limit) a.raw.add(br.raw[i]);
        loopv(br.aids) if(br.aids[i].tick <= limit) a.aids.add(br.aids[i]);
        if(br.parent >= 0)
        {
            inputsplice &sp = a.splices.add();
            sp.tick = br.forktick;
            sp.discarded = br.discarded;
            sp.kind = br.kind;
            sp.wallms = br.wallms;
        }
        else if(foreigntick >= 0)
        {
            inputsplice &sp = a.splices.add();
            sp.tick = foreigntick;
            sp.kind = inputsplice::SAVED;
            sp.wallms = br.wallms;
        }
    }

    // Moves the current branch's input out of the recording into the tree, starts a branch at
    // tick of branch from, and makes the recording that branch's chain.
    // drops the timing of the segments after tick
    static void cuttiming(inputattempt &a, int tick)
    {
        int seg = tick / REPLAYSEGMENTTICKS;
        while(a.timing.length() && a.timing.last().segment > seg) a.timing.pop();
    }

    static void forkrecording(int from, int tick, int kind)
    {
        if(recording.attempts.empty() || curbranch < 0) return;
        inputattempt &rec = recording.last();
        inputbranch &cur = *branches[curbranch];
        loopv(rec.events) if(rec.events[i].tick > cur.forktick) { cur.events.add(rec.events[i]); rec.events[i].cmd = NULL; }
        loopv(rec.hashes) if(rec.hashes[i].tick > cur.forktick) cur.hashes.add(rec.hashes[i]);
        loopv(rec.raw) if(rec.raw[i].tick > cur.forktick) cur.raw.add(rec.raw[i]);
        loopv(rec.aids) if(rec.aids[i].tick > cur.forktick) cur.aids.add(rec.aids[i]);
        int discarded = rec.ticks - commontick(curbranch, rec.ticks, from, tick);
        curbranch = branches.length();
        branches.add(new inputbranch(from, tick, max(discarded, 0), kind, tellsrunms()));
        loopv(rec.events) DELETEA(rec.events[i].cmd);
        rec.events.setsize(0);
        rec.hashes.setsize(0);
        rec.raw.setsize(0);
        rec.aids.setsize(0);
        rec.splices.setsize(0);
        addchain(rec, curbranch, tick);
        rec.ticks = tick;
        cuttiming(rec, tick);
    }

    // The attempt from a saved state on: the state, then the events and hashes after its tick.
    // index of the first entry past tick (entries are in tick order): what comes before it was played
    // before tick. A binary search, so a long attempt's old entries aren't read.
    template<class T> static int firstafter(const vector<T> &v, int tick)
    {
        int lo = 0, hi = v.length();
        while(lo < hi)
        {
            int mid = (lo + hi) / 2;
            if(v[mid].tick <= tick) lo = mid + 1;
            else hi = mid;
        }
        return lo;
    }

    template<class T> static void copyfrom(vector<T> &dst, const vector<T> &src, int first)
    {
        dst.setsize(0);
        for(int i = first; i < src.length(); i++) dst.add(src[i]);
    }

    // The part of an attempt from a saved state on. Only that part is copied: in a flagrun or race
    // every life on a map is in one attempt, which grows for as long as the map is played.
    static void cutattempt(inputattempt &a, const inputattempt &src, const statestart &from)
    {
        a.clear();
        for(int i = firstafter(src.events, from.tick); i < src.events.length(); i++)
        {
            inputevent &e = a.events.add(src.events[i]);
            if(e.cmd) e.cmd = newstring(e.cmd);
        }
        copyfrom(a.hashes, src.hashes, firstafter(src.hashes, from.tick));
        a.settings = src.settings;
        loopv(a.settings) loopj(NUMSIMSETTINGS) if(!strcmp(a.settings[i].name, simsettings[j])) a.settings[i].value = from.settings[j];
        a.snapshot = from.state;
        a.starttick = from.tick;
        copyfrom(a.splices, src.splices, firstafter(src.splices, from.tick));
        a.trace = src.trace;
        a.files = src.files;
        int timed = 0;
        while(timed < src.timing.length() && src.timing[timed].segment < from.tick / REPLAYSEGMENTTICKS) timed++;
        copyfrom(a.timing, src.timing, timed);
        copyfrom(a.raw, src.raw, firstafter(src.raw, from.tick));
        // the last mark at or before the start still covers it
        int marks = firstafter(src.aids, from.tick);
        copyfrom(a.aids, src.aids, marks > 1 ? marks - 1 : 0);
        a.seed = src.seed;
        a.mapcrc = src.mapcrc;
        a.date = from.date ? from.date : src.date;
        copystring(a.player, src.player);
        a.cfgcrc = src.cfgcrc;
        a.hascfgcrc = src.hascfgcrc;
        copystring(a.map, src.map);
        copystring(a.team, src.team);
        a.mode = src.mode;
        a.flagrun = src.flagrun;
        a.race = src.race;
        a.hashgroups = src.hashgroups;
        a.lifeseeds = src.lifeseeds;
        a.chained = from.chained;
        a.ticks = src.ticks;
    }

    // what cutattempt keeps of an attempt besides its events, hashes and timing
    static void lifeheader(inputattempt &a, const inputattempt &src, const statestart &from)
    {
        a.clear();
        a.settings = src.settings;
        loopv(a.settings) loopj(NUMSIMSETTINGS) if(!strcmp(a.settings[i].name, simsettings[j])) a.settings[i].value = from.settings[j];
        a.snapshot = from.state;
        a.starttick = from.tick;
        a.files = src.files;
        a.seed = src.seed;
        a.mapcrc = src.mapcrc;
        a.date = from.date ? from.date : src.date;
        a.cfgcrc = src.cfgcrc;
        a.hascfgcrc = src.hascfgcrc;
        copystring(a.map, src.map);
        copystring(a.team, src.team);
        copystring(a.player, src.player);
        a.mode = src.mode;
        a.flagrun = src.flagrun;
        a.race = src.race;
        a.ticks = src.ticks;
        a.hashgroups = src.hashgroups;
        a.lifeseeds = src.lifeseeds;
        a.chained = from.chained;
    }

    extern int fixedgameseed;

    // the current attempt's seed came from the witness, so its runs are streamed to it
    static bool attemptwitnessed = false;
    bool inputattemptwitnessed() { return attemptwitnessed; }
    static statestart *lifestart;

    // says when the witness won't see the run that began, and why
    static void warnunwitnessed()
    {
        if(replaying || recordingoff || inputreplayactive() || witnessstreaming()) return;
        const char *why = witnessstate() == WITNESS_IDLE ? "no witness is set" :
                          witnessstate() != WITNESS_OPEN ? "not connected to the witness" :
                          !attemptwitnessed ? "the map was loaded before the witness connected: load it again" :
                          "the witness isn't receiving this run";
        conoutf(CON_GAMEINFO, "\f3this run won't be witnessed: %s", why);
    }

    // streams the current life; the attempt's map files and CRCs are only known from tick 1 on
    static void witnesslife(int continues = -1)
    {
        if(!attemptwitnessed || replaying || recordingoff || !lifestart || recording.attempts.length() != 1) return;
        inputattempt header;
        lifeheader(header, recording.last(), *lifestart);
        witnessrunstart(header, recording.last(), lifestart->tick, true, continues);
    }

    // Flagruns and races are judged per life: the replay of a finished run starts at the
    // spawn of the life it was run in, and an unfinished life whose run started is saved
    // on its own when it ends.
    MOD(VARP, replaylifeonly, 0, 1, 1);
    // lifestart: start of the current life, one of lives, which also keeps the life starts that
    // saved states still refer to
    static statestart savedstart;
    // what the menu shows of the saved state, and its name if it came from a named state ("" a quick save)
    static statedetails saveddetails;
    static string savedname = "";
    static vector<statestart *> lives;
    static const statestart nolife;
    static bool lifepending = false, lifesaved = false, chainpending = false;
    // a run began at a spawn whose life (and its stream) starts at the next tick boundary, or at
    // tick 1 for a map's first life
    static bool runbeganpending = false;

    void inputrunbegan()
    {
        if(lifepending) runbeganpending = true;
        else warnunwitnessed();
    }
    static int chainfrom = -1; // the witnessed run the pending chained start goes on from
    static int lifesavedbranch = -1, lifesavedtick = 0; // where the saved replay of this life ends

    // Automatic states for segmented runs, taken every autostateinterval ms while recording;
    // loadautostate steps back through them.
    MOD(VARP, autostateinterval, 0, 1000, 60000);
    MOD(VARP, autostatecount, 0, 30, 1000);
    static vector<statestart *> autostates;
    struct doorstate { int ent, tag; statestart *st; };
    static vector<doorstate> doorstates;
    static int doorcurrent = -1, doorloadpending = -1;
    static bool autoloadpending = false;

    // After a state is loaded live, the simulation holds for loadstatedelay ms (wall clock) so
    // the player can react; frames, aim and further loads go on meanwhile.
    MOD(VARP, loadstatedelay, 0, 1000, 10000);
    static int holduntil = 0;

    void holdafterload()
    {
        if(replaying || loadstatedelay <= 0) return;
        holduntil = totalmillis + loadstatedelay;
        conoutf("resuming in %.1f s", loadstatedelay/1000.0f);
    }

    bool holdsim()
    {
        if(spectatehold() || replayviewhold()) return true;
        if(!holduntil) return false;
        if(totalmillis - holduntil < 0) return true;
        holduntil = 0;
        return false;
    }

    // A live load keeps the keys the player holds now: the state's movement and attack belong
    // to the moment it was saved, and the keys pressed then are not held any more.
    static void hubviewfrom(const statestart &st);
    static void hubviewlater(const statestart &st);
    static statestart *nextview = NULL; // see hubviewlater

    static bool loadlivestate(statestart &st, int kind)
    {
        fpsent &d = *player1;
        bool keys[6] = { d.k_left, d.k_right, d.k_forward, d.k_backward, d.k_up, d.k_down };
        schar move = d.move, strafe = d.strafe, vertical = d.vertical;
        bool jumping = d.jumping, attacking = d.attacking;
        if(!replaying && !recordingoff) witnessstop("a state was loaded");
        hubviewstop();
        DELETEP(nextview);
        chainpending = false;
        if(!restorestate(st.state)) return false;
        if(!replaying && !recordingoff) { forkrecording(st.branch, st.tick, kind); tellsload(); hubviewfrom(st); onlinelifeoffrecord("a saved state was loaded"); ghostpathrestore(st.ghostnode, st.ghostgen); }
        // back to the life the state was taken in, which may have ended since
        if(st.life && onchain(st.life->branch, st.life->tick, st.branch, st.tick)) lifestart = st.life;
        else if(lifestart && !onchain(lifestart->branch, lifestart->tick, st.branch, st.tick)) lifestart = NULL;
        if(lifesaved && !onchain(lifesavedbranch, lifesavedtick, st.branch, st.tick)) lifesaved = false;
        while(autostates.length() && autostates.last()->tick > st.tick) delete autostates.pop();
        d.k_left = keys[0]; d.k_right = keys[1]; d.k_forward = keys[2]; d.k_backward = keys[3]; d.k_up = keys[4]; d.k_down = keys[5];
        d.move = move; d.strafe = strafe; d.vertical = vertical;
        d.jumping = jumping; d.attacking = attacking;
        return true;
    }

    // A state saved before this map load or client launch. Its history isn't in this session's tree, so the
    // recording starts anew from it, as a replay from a saved state does, and the load is a splice at its tick:
    // runs from it are segmented. Afterwards st is the tree's root and loads as an ordinary saved state.
    static bool loadforeignstate(statestart &st)
    {
        fpsent &d = *player1;
        bool keys[6] = { d.k_left, d.k_right, d.k_forward, d.k_backward, d.k_up, d.k_down };
        schar move = d.move, strafe = d.strafe, vertical = d.vertical;
        bool jumping = d.jumping, attacking = d.attacking;
        bool record = !replaying && !recordingoff && recording.attempts.length();
        if(record) witnessstop("a state was loaded");
        hubviewstop();
        DELETEP(nextview);
        chainpending = false;
        if(!restorestate(st.state)) return false;
        lifestart = NULL;
        lifesaved = false;
        autostates.deletecontents();
        if(record)
        {
            inputattempt &rec = recording.last();
            loopv(rec.events) DELETEA(rec.events[i].cmd);
            rec.events.setsize(0);
            rec.hashes.setsize(0);
            rec.raw.setsize(0);
            rec.aids.setsize(0);
            rec.splices.setsize(0);
            rec.timing.setsize(0);
            loopv(rec.settings) loopj(NUMSIMSETTINGS) if(!strcmp(rec.settings[i].name, simsettings[j])) rec.settings[i].value = st.settings[j];
            rec.snapshot = st.state;
            rec.starttick = rec.ticks = st.tick;
            resetbranches();
            branches[0]->wallms = tellsrunms();
            foreigntick = st.tick;
            addchain(rec, curbranch, st.tick);
            st.branch = curbranch;
            st.life = NULL;
            st.ghostnode = st.ghostgen = -1;
            tellsload();
            onlinelifeoffrecord("a saved state was loaded");
        }
        d.k_left = keys[0]; d.k_right = keys[1]; d.k_forward = keys[2]; d.k_backward = keys[3]; d.k_up = keys[4]; d.k_down = keys[5];
        d.move = move; d.strafe = strafe; d.vertical = vertical;
        d.jumping = jumping; d.attacking = attacking;
        return true;
    }

    static void loadautostate();
    static void loaddoorstate();

    bool loadsavedstate()
    {
        if(!savedstart.valid()) return false;
        return savedstart.branch < 0 ? loadforeignstate(savedstart) : loadlivestate(savedstart, inputsplice::SAVED);
    }

    // makes a state from outside this session the saved state: loadstate loads it
    static void pickforeignstate(const vector<uchar> &state, int tick, const int *settings, const statedetails &details, const char *name)
    {
        savedstart.clear();
        savedstart.state = state;
        savedstart.tick = tick;
        memcpy(savedstart.settings, settings, sizeof(savedstart.settings));
        saveddetails = details;
        copystring(savedname, name);
        setsavedstatedata(state, tick);
    }

    int statesettingcount() { return NUMSIMSETTINGS; }
    const char *statesettingname(int i) { return simsettings[i]; }
    // a setting a state file doesn't hold: the value states had before the setting existed
    int statesettingabsent(int i)
    {
        loopj(NUMLATESETTINGS) if(!strcmp(latesettings[j].name, simsettings[i])) return latesettings[j].absent;
        return 0;
    }

    bool copysavedstate(statecopy &c)
    {
        if(!savedstart.valid()) return false;
        c.state = savedstart.state;
        c.tick = savedstart.tick;
        c.settings.setsize(0);
        loopi(NUMSIMSETTINGS) c.settings.add(savedstart.settings[i]);
        c.details = saveddetails;
        copystring(c.name, savedname);
        return true;
    }

    void pickstatecopy(const statecopy &c)
    {
        int settings[NUMSIMSETTINGS];
        loopi(NUMSIMSETTINGS) settings[i] = c.settings.inrange(i) ? c.settings[i] : statesettingabsent(i);
        pickforeignstate(c.state, c.tick, settings, c.details, c.name);
    }

    // The saved state of each map left since the client started, so that it is the saved state again when
    // the map (the same version, in the same mode) is played again.
    struct mapsavedstate
    {
        string map;
        int mode;
        uint crc, savedat;
        vector<uchar> state;
        int tick, settings[NUMSIMSETTINGS];
        statedetails details;
        string name;
    };
    static vector<mapsavedstate *> mapsavedstates;
    static const int MAXMAPSAVEDSTATES = 64;
    // the map being loaded: until its load is done the client still reports the one before
    static string mapbeingloaded = "";

    static void keepmapsavedstate()
    {
        if(!savedstart.valid() || !getclientmap()[0]) return;
        const char *map = getclientmap();
        loopv(mapsavedstates) if(!strcmp(mapsavedstates[i]->map, map) && mapsavedstates[i]->mode == gamemode) delete mapsavedstates.remove(i--);
        if(mapsavedstates.length() >= MAXMAPSAVEDSTATES) delete mapsavedstates.remove(0);
        mapsavedstate &m = *mapsavedstates.add(new mapsavedstate);
        copystring(m.map, map);
        m.mode = gamemode;
        m.crc = getmapcrc();
        m.savedat = uint(time(NULL));
        m.state = savedstart.state;
        m.tick = savedstart.tick;
        memcpy(m.settings, savedstart.settings, sizeof(m.settings));
        m.details = saveddetails;
        copystring(m.name, savedname);
    }

    // after a map load; tell: say so in the console
    void pickmapsavedstate(bool tell)
    {
        if(replaying) return;
        const char *map = mapbeingloaded;
        uint crc = getmapcrc();
        loopv(mapsavedstates)
        {
            const mapsavedstate &m = *mapsavedstates[i];
            if(strcmp(m.map, map) || m.mode != gamemode || m.crc != crc) continue;
            pickforeignstate(m.state, m.tick, m.settings, m.details, m.name);
            if(tell) conoutf("\f2the state saved on %s earlier is the saved state again", map);
            return;
        }
    }

    bool havesavedstate() { return savedstart.valid(); }
    bool savedstateinfo(statedetails &d, const char *&name)
    {
        if(!savedstart.valid()) return false;
        d = saveddetails;
        name = savedname;
        return true;
    }
    int mapsavedstatecount() { return mapsavedstates.length(); }
    void clearmapsavedstates() { mapsavedstates.deletecontents(); }

    static int statessaved = 0;

    // the save and load requests of savestate, loadstate and loadautostate, at a tick boundary
    void runstateops()
    {
        if(!connected) return;
        if(savestatetick())
        {
            statessaved++;
            int tick = 0;
            savedstart.state = savedstatedata(tick);
            savedstart.tick = tick;
            savedstart.branch = curbranch;
            savedstart.life = lifestart;
            ghostpathmark(savedstart.ghostnode, savedstart.ghostgen);
            readsettings(savedstart.settings);
            savedname[0] = '\0';
            saveddetails = statedetails();
            saveddetails.savedat = uint(time(NULL));
            bool running = false;
            int ticks = runtimerticks(running);
            saveddetails.runms = running ? ticks*SIMTICK : -1;
            saveddetails.health = player1->health;
            saveddetails.armour = player1->armour;
            saveddetails.armourtype = player1->armourtype;
            saveddetails.gun = player1->gunselect;
            saveddetails.ammo = player1->ammo[player1->gunselect];
            if(!replaying && !recordingoff) tellssave();
        }
        if(autoloadpending) { autoloadpending = false; loadautostate(); }
        loaddoorstate();
    }

    // a request from a key or the console runs between ticks, when an online life's world is not the
    // active one: it is entered for the request
    void runstateopsnow()
    {
        if(insimtick) return;
        bool enter = lifesession && !lifelocal;
        if(enter) lifeenter();
        runstateops();
        if(enter) lifeleave();
    }

    static bool havebots()
    {
        loopv(players) if(players[i]->ai) return true;
        return false;
    }

    static bool liferefered(const statestart *l)
    {
        if(l == lifestart || l == savedstart.life) return true;
        loopv(autostates) if(autostates[i]->life == l) return true;
        loopv(doorstates) if(doorstates[i].st->life == l) return true;
        return false;
    }

    static void takelifestate()
    {
        lifepending = false;
        lifestart = NULL;
        loopvrev(lives) if(!liferefered(lives[i])) delete lives.remove(i);
        statestart *l = new statestart;
        if(!replaylifeonly || havebots() || !takesnapshot(l->state)) { delete l; return; }
        l->tick = curtick;
        l->branch = curbranch;
        l->date = uint(time(NULL));
        readsettings(l->settings);
        lives.add(l);
        lifestart = l;
        tellslifestart();
        if(curtick >= 1) witnesslife();
        // a spectator joining in a flagrun or race plays only the life going on
        if(curtick >= 1) hubviewlater(*l);
    }

    // After a witnessed run ends in a life that goes on, the life's next run starts at the
    // following tick: a start taken like a life's, without a spawn or a reseed, which the
    // witness checks by playing on from where it re-simulated the run before.
    static void takechainstate()
    {
        chainpending = false;
        statestart *l = new statestart;
        if(!lifestart || !takesnapshot(l->state)) { delete l; return; }
        l->tick = curtick;
        l->branch = curbranch;
        l->date = uint(time(NULL));
        l->chained = true;
        readsettings(l->settings);
        lives.add(l);
        lifestart = l;
        lifesaved = false;
        witnesslife(chainfrom);
    }

    // after a chained start, only a run begun since counts
    static bool liferunstarted()
    {
        if(lifestart && lifestart->chained) return runtimerstarttick() > lifestart->tick;
        return runtimerliferan();
    }

    static bool saveliferun(bool finished, int runtime)
    {
        if(!replaylifeonly || !lifestart || lifesaved || recording.attempts.length() != 1) return false;
        if(!finished && !liferunstarted()) return true;
        inputrun run;
        cutattempt(run.add(), recording.last(), *lifestart);
        tellssavinglife(true);
        saverunreplay(run, finished, runtime, true);
        tellssavinglife(false);
        lifesaved = true;
        lifesavedbranch = curbranch;
        lifesavedtick = curtick;
        return true;
    }

    static void seedlife();

    static bool respawnonkey = false;
    void inputrespawnonkey() { respawnonkey = true; }

    void inputlifespawned()
    {
        respawnonkey = false;
        if(runtimerliferan()) recordingran = true;
        if(!replaying && !recordingoff) saveliferun(false, 0);
        lifestart = NULL;
        lifesaved = chainpending = false;
        lifepending = true;
    }

    // Door checkpoints: the first time a door or switch of the map leaves its starting state in a
    // run, a state is taken at the next tick boundary, so a practice can start from any door reached.
    // A door that shares its tag with a door or switch already counted is the one it opened, and is
    // left out. Loading one keeps the others: a practice never replaces the checkpoints of the run.
    static void takedoorstates()
    {
        if(replaying || recordingoff || !connected || curtick <= 0) return;
        loopv(entities::ents)
        {
            const fpsentity &e = *(const fpsentity *)entities::ents[i];
            if(e.type != ET_MAPMODEL || e.triggerstate == TRIGGER_RESET) continue;
            bool seen = false;
            loopvj(doorstates) if(doorstates[j].ent == i || (e.attr4 && doorstates[j].tag == e.attr4)) { seen = true; break; }
            if(seen) continue;
            statestart *st = new statestart;
            if(!takesnapshot(st->state)) { delete st; return; }
            st->tick = curtick;
            st->branch = curbranch;
            st->life = lifestart;
            ghostpathmark(st->ghostnode, st->ghostgen);
            readsettings(st->settings);
            doorstate &d = doorstates.add();
            d.ent = i;
            d.tag = e.attr4;
            d.st = st;
            doorcurrent = doorstates.length()-1;
        }
    }

    static void cleardoorstates()
    {
        loopv(doorstates) delete doorstates[i].st;
        doorstates.setsize(0);
        doorcurrent = doorloadpending = -1;
    }

    static void loaddoorstate()
    {
        if(doorloadpending < 0) return;
        int i = doorloadpending;
        doorloadpending = -1;
        if(replaying || replaypending) { conoutf(CON_ERROR, "door checkpoints do not work during a replay"); return; }
        if(!doorstates.inrange(i)) { conoutf(CON_ERROR, "no door checkpoint %d (%d so far)", i+1, doorstates.length()); return; }
        if(!loadlivestate(*doorstates[i].st, inputsplice::AUTO)) return;
        doorcurrent = i;
        conoutf("door %d of %d", i+1, doorstates.length());
        holdafterload();
    }

    static void requestdoor(int i)
    {
        doorloadpending = i;
        runstateopsnow();
    }
    ICOMMAND(doorcheckpoint, "i", (int *n), requestdoor(*n - 1));
    ICOMMAND(nextdoor, "", (), requestdoor(doorcurrent + 1));
    ICOMMAND(prevdoor, "", (), requestdoor(max(doorcurrent - 1, 0)));
    ICOMMAND(doorcheckpoints, "", (), intret(doorstates.length()));

    static void takeautostate()
    {
        if(autostateinterval <= 0 || autostatecount <= 0 || replaying || recordingoff || curtick <= 0) return;
        if(curtick % max(autostateinterval / SIMTICK, 1)) return;
        statestart *st = new statestart;
        if(!takesnapshot(st->state)) { delete st; return; }
        st->tick = curtick;
        st->branch = curbranch;
        st->life = lifestart;
        ghostpathmark(st->ghostnode, st->ghostgen);
        readsettings(st->settings);
        autostates.add(st);
        while(autostates.length() > autostatecount) delete autostates.remove(0);
    }

    // a spectator view from a saved state of the current attempt
    static void hubviewfrom(const statestart &st)
    {
        if(replaying || recordingoff || recording.attempts.empty()) return;
        inputattempt header;
        lifeheader(header, recording.last(), st);
        hubviewbegin(header, recording.last(), st.tick);
    }

    // A view from a snapshot of the timeline going on (a keyframe, a life start) goes out once the
    // current view has closed a segment starting at or after the snapshot's tick: spectators then
    // have the current view up to that tick and switch views there without a gap.
    static void hubviewlater(const statestart &st)
    {
        if(!hubviewing()) { DELETEP(nextview); hubviewfrom(st); return; }
        if(!nextview) nextview = new statestart;
        nextview->state = st.state;
        nextview->tick = st.tick;
        nextview->branch = st.branch;
        nextview->date = st.date;
        memcpy(nextview->settings, st.settings, sizeof(st.settings));
    }
    static void hubviewpending()
    {
        if(!nextview || (hubviewing() && hubviewclosed() < nextview->tick)) return;
        hubviewfrom(*nextview);
        DELETEP(nextview);
    }

    // A new spectator view from a snapshot of now: every HUBKEYFRAMETICKS, so a late spectator
    // catches up through at most that, and when streaming becomes wanted mid-attempt. Keyframes
    // are taken at a segment's first tick, where the current view can end without a partial one.
    enum { HUBKEYFRAMETICKS = 12000, HUBKEYFRAMEALIGN = 200 };
    static void hubkeyframe()
    {
        if(replaying || recordingoff || curtick <= 1 || recording.attempts.empty()) return;
        if(curtick % HUBKEYFRAMEALIGN || nextview) return;
        if(hubviewing() ? curtick - hubviewstart() < HUBKEYFRAMETICKS : !hubstreaming()) return;
        statestart st;
        if(!takesnapshot(st.state)) return;
        st.tick = curtick;
        st.branch = curbranch;
        st.date = uint(time(NULL));
        readsettings(st.settings);
        hubviewlater(st);
    }

    // loads the newest automatic state that lies at least a quarter interval back
    static void loadautostate()
    {
        if(replaying || replaypending) { conoutf(CON_ERROR, "savestates do not work during a replay"); return; }
        int margin = max(autostateinterval / SIMTICK / 4, 1);
        for(int i = autostates.length()-1; i >= 0; i--) if(autostates[i]->tick <= curtick - margin)
        {
            int back = curtick - autostates[i]->tick;
            if(loadlivestate(*autostates[i], inputsplice::AUTO))
            {
                conoutf("auto state loaded (%.1f s back)", back*SIMTICK/1000.0f);
                holdafterload();
            }
            return;
        }
        conoutf(CON_ERROR, "no earlier auto state");
    }
    ICOMMAND(loadautostate, "", (), { autoloadpending = true; runstateopsnow(); });

    static bool recordingstarted()
    {
        const inputattempt &first = *recording.attempts[0];
        if(!first.flagrun && !first.race) return m_check(first.mode, M_DMSP | M_CLASSICSP);
        return recordingran || runtimerliferan();
    }

    // Writes the current run as unfinished, once, unless it is a replay or was saved finished;
    // per life, the current life if its run started.
    static void saveunfinishedrun()
    {
        if(replaying || recordingoff || recording.empty()) return;
        if(saveliferun(false, 0)) { runsaved = true; return; }
        if(runsaved) return;
        saverunreplay(recording, false, 0, recordingstarted());
        runsaved = true;
    }

    static void renderrunfinished();

    void inputrunfinished(int runtime)
    {
        if(replaying) renderrunfinished();
        if(replaying || recordingoff || recording.empty()) return;
        if(!saveliferun(true, runtime)) saverunreplay(recording, true, runtime, true);
        else if(lifesaved && (chainfrom = witnesstakefinished()) >= 0) chainpending = true;
        runsaved = true;
    }

    static void restoresettings();
    static void releasecontrols();
    static void stopviewing();

    void inputdisconnect()
    {
        hubspectateleave();
        saveunfinishedrun();
        // a replay (a viewed file or a hub player being spectated) holds the controls until a map
        // start ends it, and a remote server's map never does
        if(replayviewing) stopviewing();
        if(replaying || replaypending)
        {
            replaying = replaypending = false;
            recordingoff = true;
            releasecontrols();
        }
        witnessstop("disconnected");
        restoresettings();
    }
    static inputcontrols lastcontrols;
    static vector<char> lastgui;
    static uint lastcursorx = 0, lastcursory = 0;
    static bool haveguistate = false;
    static int lastzoom = 0;

    static uint floatbits(float f) { uint u; memcpy(&u, &f, sizeof(u)); return u; }
    static float bitsfloat(uint u) { float f; memcpy(&f, &u, sizeof(f)); return f; }

    static void getcontrols(inputcontrols &c)
    {
        c.yaw = floatbits(player1->yaw);
        c.pitch = floatbits(player1->pitch);
        c.move = player1->move;
        c.strafe = player1->strafe;
        c.vertical = player1->vertical;
        c.jumping = player1->jumping;
        c.attacking = player1->attacking;
    }

    static void setcontrols(const inputcontrols &c)
    {
        player1->yaw = bitsfloat(c.yaw);
        player1->pitch = bitsfloat(c.pitch);
        player1->move = c.move;
        player1->strafe = c.strafe;
        player1->vertical = c.vertical;
        player1->jumping = c.jumping;
        player1->attacking = c.attacking;
    }

    static void feedevents();
    static void feedcontrols();

    // Live keys are ignored while a replay plays, so when it ends the replay's last controls
    // would otherwise keep the player moving or shooting.
    static void releasecontrols()
    {
        fpsent &d = *player1;
        d.k_left = d.k_right = d.k_forward = d.k_backward = d.k_up = d.k_down = false;
        d.move = d.strafe = d.vertical = 0;
        d.jumping = d.attacking = false;
    }

    static void clearevents(vector<inputevent> &evs)
    {
        loopv(evs) DELETEA(evs[i].cmd);
        evs.setsize(0);
    }

    void queueinput(int type, int arg, const char *cmd)
    {
        inputevent &e = pending.add();
        e.tick = 0;
        e.type = type;
        e.arg = arg;
        e.source = inputsource;
        e.cursorx = e.cursory = 0;
        e.cmd = cmd ? newstring(cmd) : NULL;
    }

    // Live input is ignored while a replay or the determinism harness drives the player.
    bool inputlocked() { return (replaying || dethashactive()) && !insimtick; }

    // Returns true if the caller must not act now: offline input outside a tick is queued
    // for the next tick, or dropped while input is locked.
    bool deferinput(int type, int arg, const char *cmd)
    {
        if(!simticking || insimtick) return false;
        if(!inputlocked()) queueinput(type, arg, cmd);
        return true;
    }

    int inputtick() { return curtick; }

    // A map change started by the map's own script during play continues a singleplayer run.
    bool mapchained(int mode)
    {
        return insimtick && (identflags&IDF_OVERRIDDEN) && m_check(mode, M_DMSP | M_CLASSICSP) && !runtimerfinishedbeforemap();
    }

    static inputattempt &replaycur() { return *replaydata.attempts[replayattempt]; }

    // While a run plays back (spectated, watched or re-simulated), player1 carries the name of whoever
    // played it, so the scoreboard, the HUD and map scripts name the runner. The player's own name is
    // kept here meanwhile, for what identifies them: the hub, the config, auth keys, recordings.
    static string ownnamebuf = "";
    static bool runnername = false;

    char *ownname() { return runnername ? ownnamebuf : player1->name; }

    static void syncrunnername()
    {
        // the replay state outlives a disconnect to the menu, where the player is themselves again
        const char *runner = connected && replaying && replaydata.attempts.inrange(replayattempt) && replaycur().player[0] ? replaycur().player : NULL;
        if(runner)
        {
            if(!runnername) { copystring(ownnamebuf, player1->name); runnername = true; }
            if(strcmp(player1->name, runner)) copystring(player1->name, runner);
        }
        else if(runnername)
        {
            copystring(player1->name, ownnamebuf);
            runnername = false;
        }
    }

    // the attempt and tick a watched replay is at, for the input display; false when none is watched
    bool replayviewinputs(const inputattempt *&a, int &tick)
    {
        if(!replayviewing || !replaying || !replaydata.attempts.inrange(replayattempt)) return false;
        a = &replaycur();
        tick = curtick;
        return true;
    }

    // 0: a watched replay ends like any input replay instead of holding its last frame, for
    // harness scripts, whose sleeps only run while the simulation ticks
    VAR(replayendhold, 0, 1, 1);

    // seconds a rendered replay goes on after its last tick, with no input
    VARP(replayrendertail, 0, 3, 30);
    // replayrender's defaults. size: 0 the window's, 1-4 720p/1080p/1440p/4K, 5 replayrendercustomw x replayrendercustomh
    VARP(replayrenderfps, 1, 60, 1000);
    VARP(replayrendersize, 0, 0, 5);
    VARP(replayrendercustomw, 16, 1920, 16384);
    VARP(replayrendercustomh, 16, 1080, 16384);
    ICOMMAND(replayrenderwindow, "", (), { defformatstring(size, "%dx%d", (screenw+1)&~1, (screenh+1)&~1); result(size); });
    // the input display, the replay bar and the race ghost in the movie; the full console from the finish on
    VARP(replayrenderinputs, 0, 1, 1);
    VARP(replayrenderbar, 0, 1, 1);
    VARP(replayrenderghosts, 0, 1, 1);
    VARP(replayrendercampath, 0, 1, 1); // draw from the replay's camera path when it has one
    VARP(replayrenderpathwait, 0, 1, 1); // 1: the video goes on until the camera path ends
    VARP(replayrenderconsole, 0, 0, 1);
    // the run's player, date, witness verdict and client in the console at the finish
    VARP(replayrenderinfo, 0, 1, 1);
    static char rendersummary[1024] = "";
    static bool renderbusy();

    // the tick the replay stops at: its last, or later while rendering
    static int replayendtick()
    {
        int ticks = replaycur().ticks;
        if(renderbusy() && replayattempt == replaydata.attempts.length()-1)
        {
            int pathend = replayrenderpathwait && campathplaying() ? int(ceilf(campathend(replayattempt))) : -1;
            ticks = max(ticks + replayrendertail*1000/SIMTICK, pathend);
        }
        return ticks;
    }

    static bool replayviewended()
    {
        return replayviewing && replaying && replayendhold && replayattempt == replaydata.attempts.length()-1 && curtick >= replayendtick();
    }

    // ticks a paused replay still runs: a tick step, or the fast-forward of a step back
    static int replaystepticks = 0;
    static bool replayviewhold() { return replayviewing && ((replayviewpaused && replaystepticks <= 0) || replayviewended()); }
    bool replayviewon() { return replayviewing; }

    // how fast time passes in the replay viewer, also once the replay has ended: 0 while paused
    static float replayviewrate()
    {
        if(!replayviewing || replayviewpaused) return 0;
        if(replayviewfast) return replayfastspeed;
        return replayviewslow ? 0.5f : 1;
    }

    static void clearviewstates() { viewstates.deletecontents(); }

    void viewinputrun(const inputrun &src, const char *file)
    {
        // the spectated run's playback would hold this one until its own data came in; leaving the
        // replay watches that player again
        if(!replayviewing) spectatepause();
        hubspectateleave();
        if(!replayviewing)
        {
            copystring(replayreturnmap, connected ? getclientmap() : "");
            copystring(replayreturnserver, watchleftserver());
            replayreturnmode = gamemode;
            replayreturnui = sbui::claimreturn();
        }
        inputrun run;
        src.copyto(run);
        run.copyto(replayviewrun);
        copystring(replayviewfile, file ? file : "");
        clearviewstates();
        playinputrun(run, file);
        replayviewing = true;
        replayviewpaused = false;
        replayseektarget = -1;
    }

    static void endseekquiet();
    static void stopviewing()
    {
        replayviewing = replayviewpaused = replayviewfast = replayviewslow = false;
        replaystepticks = 0;
        simspeedpercent = 100;
        replayfastrest = 0;
        replayseektarget = -1;
        endseekquiet();
        clearviewstates();
    }

    static void leavereplayview()
    {
        if(!replayviewing) return;
        stopviewing();
        if(replaying || replaypending)
        {
            replaying = replaypending = false;
            recordingoff = true;
            restoresettings();
            releasecontrols();
        }
        uint spectated = spectatepausedtarget();
        if(lifeparked) onlinelifeunpark();
        else if(replayreturnserver[0]) rejoinserver(replayreturnserver);
        else if(replayreturnmap[0]) changemap(replayreturnmap, replayreturnmode);
        else execute("disconnect");
        hubspectateresume(spectated);
        if(replayreturnui) sbui::returntoscreens();
        replayreturnui = false;
    }

    // the ticks replayed to reach a seek's target were shown already: they run without sound or
    // splice notices
    static int seekquietuntil = -1, seeksoundvol = -1;
    static void endseekquiet()
    {
        if(seeksoundvol >= 0) soundvol = seeksoundvol;
        seeksoundvol = seekquietuntil = -1;
    }

    static const viewstate *seekstate = NULL;
    static bool restoreseekstate() { return seekstate && restorestate(const_cast<vector<uchar> &>(seekstate->state)); }

    // at a tick boundary: the move back that seekreplay asked for
    static void applyseek()
    {
        if(replayseektarget < 0) return;
        int target = replayseektarget;
        replayseektarget = -1;
        seekstate = NULL;
        loopvrev(viewstates) if(viewstates[i]->attempt == replayattempt && viewstates[i]->tick <= target) { seekstate = viewstates[i]; break; }
        if(seekstate && inputreplayfromstate(restoreseekstate) && target > curtick)
        {
            seekquietuntil = target;
            if(seeksoundvol < 0) { seeksoundvol = soundvol; soundvol = 0; }
            simfastforward((target - curtick)*SIMTICK);
        }
        seekstate = NULL;
    }

    // at a tick boundary: seeks, and the states that make them possible
    static void runviewops()
    {
        if(!replayviewing) return;
        if(!replaying && !replaypending) { stopviewing(); return; }
        if(!replaying) return;
        if(replaystepticks > 0) replaystepticks--;
        if(seekquietuntil >= 0 && curtick > seekquietuntil) endseekquiet();
        applyseek();
        bool have = false;
        loopv(viewstates) if(viewstates[i]->attempt == replayattempt) { have = true; break; }
        if(have && curtick % (5000/SIMTICK)) return;
        loopv(viewstates) if(viewstates[i]->attempt == replayattempt && viewstates[i]->tick == curtick) return;
        viewstate *v = new viewstate;
        v->tick = curtick;
        v->attempt = replayattempt;
        if(!takesnapshot(v->state)) { delete v; return; }
        viewstates.add(v);
    }

    static void seekreplay(int seconds)
    {
        if(!replayviewing || !replaying) return;
        replayviewpaused = false;
        int ticks = seconds*1000/SIMTICK;
        if(ticks > 0)
        {
            if(replayattempt == replaydata.attempts.length()-1) ticks = min(ticks, replaycur().ticks - curtick);
            simfastforward(ticks*SIMTICK);
        }
        else
        {
            // no earlier than the first state kept, which a seek starts from
            int first = -1;
            loopv(viewstates) if(viewstates[i]->attempt == replayattempt && (first < 0 || viewstates[i]->tick < first)) first = viewstates[i]->tick;
            if(first < 0 || curtick <= first) return;
            replayseektarget = max(curtick + ticks, first);
            if(replayviewended()) applyseek(); // no tick runs while the ended replay holds
        }
    }

    // one tick forward or back, paused
    static void stepreplay(int dir)
    {
        if(!replayviewing || !replaying) return;
        replayviewpaused = true;
        if(dir > 0)
        {
            if(replayviewended()) return;
            replaystepticks++;
            simfastforward(SIMTICK);
        }
        else
        {
            if(curtick <= 0) return;
            int target = curtick - 1;
            replayseektarget = target;
            applyseek();
            replaystepticks = max(target - curtick, 0);
        }
    }

    // the replay's state at this tick as the saved state, kept for its map and mode right away so that
    // it is the saved state when the map is played again, however the replay is left
    static void savereplaystate()
    {
        if(!replayviewing || !replaying) return;
        int before = statessaved;
        execute("savestate");
        if(statessaved == before) return;
        keepmapsavedstate();
        conoutf("\f2it loads when you play %s in %s", getclientmap(), server::modename(gamemode, "?"));
    }

    // replayrender's passes; the replay view's keys are off while one runs
    enum { RENDER_NONE = 0, RENDER_VIDEOWAIT, RENDER_VIDEO, RENDER_SOUNDWAIT, RENDER_SOUND, RENDER_DONE };
    static int renderstate = RENDER_NONE;
    // Where each map of a rendered replay begins: in the video pass, its first frame's time in the movie
    // and the game time it shows; in the sound pass, the game time when the recording was marked and
    // where the mark landed in it. A map's sound is the recording's piece that lines up with its video.
    struct rendermark { int videoms, videomillis, soundmillis, soundms; };
    static vector<rendermark> rendermarks;
    static int rendermarking = -1, rendervideotick = 0, renderfps = 60;

    static void markvideo()
    {
        rendermark &m = rendermarks.add();
        m.videoms = int(movierenderframes()*1000LL/renderfps);
        m.videomillis = lastmillis;
        m.soundmillis = m.soundms = INT_MIN;
    }

    static void marksound()
    {
        if(rendermarking >= 0)
        {
            int ms = moviesoundmarkms();
            if(ms < 0) return;
            rendermarks[rendermarking].soundms = ms;
            rendermarking = -1;
        }
        int next = 0;
        while(next < rendermarks.length() && rendermarks[next].soundmillis != INT_MIN) next++;
        if(next >= rendermarks.length() || next != replayattempt) return;
        if(next ? curtick < 1 : lastmillis < rendermarks[0].videomillis) return;
        rendermarks[next].soundmillis = lastmillis;
        rendermarking = next;
        moviesoundmark();
    }

    static void finishsound(bool mux)
    {
        vector<int> starts, lengths;
        loopv(rendermarks)
        {
            const rendermark &m = rendermarks[i];
            if(m.soundms == INT_MIN) { mux = false; break; }
            starts.add(m.soundms + m.videomillis - m.soundmillis);
            lengths.add(i+1 < rendermarks.length() ? rendermarks[i+1].videoms - m.videoms : 0);
        }
        if(starts.empty()) mux = false;
        moviesoundstop(mux, starts.getbuf(), lengths.getbuf(), starts.length());
    }
    // the viewer's own replay HUD, do not disturb, ghost and console settings, put back after a render
    static int renderviewinputs = -1, renderviewhud = -1, renderviewdnd = -1, renderviewghost = -1, renderviewconsole = -1;
    extern int donotdisturb, ghost;

    static bool renderbusy() { return renderstate != RENDER_NONE; }
    bool replayrenderbusy() { return renderbusy(); }

    static void restartreplayview()
    {
        if(!replayviewing) return;
        inputrun run;
        replayviewrun.copyto(run);
        string file;
        copystring(file, replayviewfile);
        viewinputrun(run, file[0] ? file : NULL);
    }

    // the keys the replay view uses, which then don't run their binds
    bool replayviewtakes(int code)
    {
        if((code == -4 || code == -5 || code == -8 || code == -9) && freecamactive()) return true;
        if(code == -1 && (freecamactive() || freecamleftnow())) return true;
        if(code == SDLK_SPACE && spectating()) return true;
        if(!replayviewing) return false;
        switch(code)
        {
            case SDLK_SPACE: case SDLK_f: case SDLK_LSHIFT: case SDLK_RSHIFT: case SDLK_p: case SDLK_r: case SDLK_i: case SDLK_v:
            case SDLK_LEFT: case SDLK_RIGHT: case SDLK_BACKSPACE: case SDLK_c: case SDLK_x: case SDLK_h:
                return true;
            case SDLK_o: return renderstate == RENDER_DONE;
        }
        return false;
    }

    static void replayviewkey(int keycode)
    {
        if(renderstate == RENDER_DONE && keycode == SDLK_o)
        {
            defformatstring(cmd, "osrevealfile %s", escapestring(movielastname()));
            execute(cmd);
            return;
        }
        if(renderbusy() && keycode != SDLK_BACKSPACE) return;
        switch(keycode)
        {
            case SDLK_p: if(replaying) replayviewpaused = !replayviewpaused; break;
            case SDLK_r: restartreplayview(); break;
            case SDLK_c: campathrecord(); break;
            case SDLK_x: campathplay(!campathplaying()); break;
            case SDLK_LEFT: seekreplay(-replayseekstep); break;
            case SDLK_RIGHT: seekreplay(replayseekstep); break;
            case SDLK_COMMA: stepreplay(-1); break;
            case SDLK_PERIOD: stepreplay(1); break;
            case SDLK_s: savereplaystate(); break;
            case SDLK_BACKSPACE: leavereplayview(); break;
            case SDLK_i: replayinputs = !replayinputs; break;
            case SDLK_v: if(replayviewfile[0]) execute("sb_renderview"); break;
            case SDLK_h: replayviewkeys = !replayviewkeys; break;
        }
    }

    // the extra game time a held F adds to a frame of us microseconds
    static float replayafter = 0; // ticks shown since a watched replay ended and held its last frame

    static void replayfastframe(int us)
    {
        endseekquiet();
        replayafter = replayviewended() ? replayafter + us/1000.0f*replayviewrate()/SIMTICK : 0;
        simspeedpercent = replayviewing && replayviewslow && !replayviewfast && replaying ? 50 : 100;
        if(!replayviewing || !replayviewfast || !replaying || replayviewhold()) { replayfastrest = 0; return; }
        replayfastrest += int(min((long long)us*(replayfastspeed-1)/1000, 1000LL));
        int ms = replayfastrest - replayfastrest%SIMTICK;
        if(ms <= 0) return;
        replayfastrest -= ms;
        simfastforward(ms);
    }

    // replayrender: the replay is drawn into a movie from its first tick to its end, then played again
    // in real time to record its sound. The render clock starts before the map loads, so the frames
    // line up with the ticks the same way every time.
    // set at the run's finish while rendering with replayrenderconsole: the full console stays open from
    // then on, also over the scoreboard an intermission brings up (which would close it)
    static bool renderconsoleopen = false;

    static void renderclearconsole()
    {
        renderconsoleopen = false;
        showscores(false);
        fullconsole = 0;
    }

    static void renderrunfinished()
    {
        if(replayrenderconsole && (renderstate == RENDER_VIDEO || renderstate == RENDER_SOUND)) renderconsoleopen = true;
        if(replayrenderinfo && (renderstate == RENDER_VIDEO || renderstate == RENDER_SOUND) && rendersummary[0])
        {
            for(const char *line = rendersummary; *line;)
            {
                const char *end = strchr(line, '\n');
                int len = end ? int(end - line) : int(strlen(line));
                conoutf(CON_INFO, "%.*s", len, line);
                line += len + (end ? 1 : 0);
            }
        }
    }

    static void replayrender(const char *file, int fps, int w, int h)
    {
        if(multiplayer(false) || renderbusy() || movierendering()) return;
        char *found = executestr("movieffmpegfound 1");
        bool hasffmpeg = found && found[0];
        delete[] found;
        if(!hasffmpeg) { conoutf(CON_ERROR, "video render needs ffmpeg: %s", ffmpegurl()); return; }
        inputrun run;
        replayinfo info;
        if(!readreplay(file, &run, info) || run.empty()) { conoutf(CON_ERROR, "could not read %s", file); return; }
        replayrunsummary(file, rendersummary, sizeof(rendersummary));
        string base;
        const char *name = strrchr(file, '/');
        copystring(base, name ? name+1 : file);
        char *ext = strrchr(base, '.');
        if(ext) *ext = '\0';
        defformatstring(movie, "movies/%s", base);
        if(w <= 0 || h <= 0)
        {
            static const int sizes[][2] = { { 0, 0 }, { 1280, 720 }, { 1920, 1080 }, { 2560, 1440 }, { 3840, 2160 } };
            if(replayrendersize >= 5) { w = replayrendercustomw; h = replayrendercustomh; }
            else { w = sizes[replayrendersize][0]; h = sizes[replayrendersize][1]; }
        }
        renderfps = clamp(fps > 0 ? fps : replayrenderfps, 1, 1000);
        if(!movierender(movie, renderfps, w, h, true)) { conoutf(CON_ERROR, "could not render %s", movie); return; }
        cleargui();
        conagelines();
        viewinputrun(run, file);
        campathplay(replayrendercampath && campathhave());
        renderstate = RENDER_VIDEOWAIT;
        renderviewinputs = replayinputs;
        renderviewhud = replayviewhud;
        replayinputs = replayrenderinputs;
        replayviewhud = replayrenderbar;
        renderviewdnd = donotdisturb;
        donotdisturb = 1;
        renderviewghost = ghost;
        ghost = replayrenderghosts;
        renderviewconsole = fullconsole;
        fullconsole = 0;
    }
    ICOMMAND(replayrender, "siii", (char *file, int *fps, int *w, int *h), replayrender(file, *fps, *w, *h));
    ICOMMAND(replayrendering, "", (), intret(renderstate));
    ICOMMAND(replayviewfile, "", (), result(replayviewing ? replayviewfile : ""));
    ICOMMAND(replayviewname, "", (),
    {
        string name;
        const char *base = strrchr(replayviewfile, '/');
        copystring(name, base ? base+1 : replayviewfile);
        char *ext = strrchr(name, '.');
        if(ext) *ext = '\0';
        result(name);
    });

    // leaving the replay view (Backspace) during a pass aborts the render and deletes the movie
    static void replayrenderframe()
    {
        // a pass begins once the replay plays from its first tick, after any start state it begins from
        bool started = replayviewing && replaying && !replaypending && !replaystartstate, ended = !replaying || replayviewended();
        switch(renderstate)
        {
            case RENDER_VIDEOWAIT:
                if(!replayviewing || !movierendering()) { movierenderstop(); moviediscard(); renderstate = RENDER_NONE; }
                else if(started)
                {
                    replayviewpaused = replayviewfast = replayviewslow = false;
                    movierenderhold(false);
                    rendermarks.setsize(0);
                    markvideo();
                    rendervideotick = curtick;
                    renderstate = RENDER_VIDEO;
                }
                break;
            case RENDER_VIDEO:
                if(!movierendering()) renderstate = RENDER_NONE;
                else if(!replayviewing) { movierenderstop(); moviediscard(); renderstate = RENDER_NONE; }
                else if(replayattempt == rendermarks.length() && replaying && !replaypending && curtick >= 1) markvideo();
                if(renderstate == RENDER_VIDEO && replayviewing && ended)
                {
                    movierenderstop();
                    renderclearconsole();
                    restartreplayview();
                    renderstate = RENDER_SOUNDWAIT;
                }
                break;
            case RENDER_SOUNDWAIT:
                if(!replayviewing) { moviediscard(); renderstate = RENDER_NONE; }
                else if(started)
                {
                    rendermarking = -1;
                    loopv(rendermarks) rendermarks[i].soundmillis = rendermarks[i].soundms = INT_MIN;
                    renderstate = moviesoundstart() ? RENDER_SOUND : RENDER_DONE;
                }
                break;
            case RENDER_SOUND:
                if(replaying && !replaypending) marksound();
                if(!replayviewing) { finishsound(false); moviediscard(); renderstate = RENDER_NONE; }
                else if(ended)
                {
                    finishsound(true);
                    renderstate = RENDER_DONE;
                }
                break;
            case RENDER_DONE:
                if(!replayviewing) renderstate = RENDER_NONE;
                break;
        }
        if(renderconsoleopen && !fullconsole)
        {
            showscores(false);
            fullconsole = 1;
        }
        float frac = 0;
        if(replaying && !replaypending && (renderstate == RENDER_VIDEO || renderstate == RENDER_SOUND))
        {
            int done = curtick - rendervideotick, total = replayendtick() - replaycur().ticks - rendervideotick;
            loopv(replaydata.attempts)
            {
                total += replaydata.attempts[i]->ticks;
                if(i < replayattempt) done += replaydata.attempts[i]->ticks;
            }
            frac = done/float(max(total, 1));
        }
        if(renderstate == RENDER_VIDEOWAIT || renderstate == RENDER_VIDEO) movieprogress("rendering video", frac, "Backspace: abort");
        else if(renderstate == RENDER_SOUNDWAIT || renderstate == RENDER_SOUND) movieprogress("recording sound", frac, "Backspace: abort");
        else if(renderstate == RENDER_DONE)
        {
            defformatstring(label, "saved %s", movielastname());
            movieprogress(label, -1, "O: show file   Backspace: leave replay");
        }
        else
        {
            movieprogress(NULL, 0);
            if(renderviewinputs >= 0) { replayinputs = renderviewinputs; replayviewhud = renderviewhud; renderviewinputs = renderviewhud = -1; }
            if(renderviewdnd >= 0) { donotdisturb = renderviewdnd; renderviewdnd = -1; }
            if(renderviewghost >= 0) { ghost = renderviewghost; renderviewghost = -1; }
            if(renderviewconsole >= 0) { renderclearconsole(); fullconsole = renderviewconsole; renderviewconsole = -1; }
        }
    }

    // the replay bar: a timeline, the transport keys and the keys used most, with the rest above it
    // while replayviewkeys is on (H)
    namespace replaybar
    {
        using sbui::box;
        static float barscale = 1.3f;
        static float pt(float v) { return sbui::pt(v*barscale); }
        static const int TEXT = 0xF2F4F8, DIM = 0xB4BBC8, PINK = 0xE05A7A, BG = 0x10131A, CONTROL = 0x1B2130,
                         CAP = 0x2A3142, CAPEDGE = 0x3A4459, ON = 0x8F2E49, RED = 0xF06A6A;

        // a key name starting with @ is drawn as that icon
        static float capsize(const char *k) { return k[1] || isalnum(k[0]) ? pt(12) : pt(18); }
        static float capwidth(const char *k) { return k[0] == '@' ? pt(21) : max(pt(21), sbui::textwidth(k, capsize(k)) + pt(10)); }

        static float cap(const char *k, float x, float cy, bool lit = false, int alpha = 255)
        {
            float cw = capwidth(k);
            box b(x, cy - pt(10), cw, pt(20));
            sbui::fill(b, lit ? 0xB8435F : CAP, alpha, pt(5));
            sbui::outline(b, max(pt(1), 1.0f), lit ? 0xEB7590 : CAPEDGE, alpha, pt(5));
            if(k[0] == '@') sbui::icon(k + 1, x + (cw - pt(14))/2, cy - pt(7), pt(14), TEXT, alpha);
            else
            {
                float size = capsize(k), ty = size > pt(12) ? cy - size*0.78f : cy - size*0.62f;
                sbui::text(k, x + (cw - sbui::textwidth(k, size))/2, ty, size, TEXT, alpha);
            }
            return cw;
        }

        // a button's parts left to right: an icon (or the pause bars), a label, its key cap
        struct part { const char *icon, *label, *key; bool keyfirst; };

        static float buttonwidth(const part &p)
        {
            float bw = pt(9)*2, gap = pt(6), n = 0;
            if(p.icon) { bw += pt(14); n++; }
            if(p.label) { bw += sbui::textwidth(p.label, pt(13)); n++; }
            if(p.key) { bw += capwidth(p.key); n++; }
            return bw + gap*max(n - 1, 0.0f);
        }

        static void drawicon(const char *icon, float x, float cy)
        {
            if(!strcmp(icon, "pause"))
            {
                sbui::fill(box(x + pt(3), cy - pt(6), pt(3), pt(12)), TEXT, 255, pt(1));
                sbui::fill(box(x + pt(8), cy - pt(6), pt(3), pt(12)), TEXT, 255, pt(1));
            }
            else if(!strcmp(icon, "back2") || !strcmp(icon, "fwd2"))
            {
                const char *c = icon[0] == 'b' ? "chevronleft" : "chevronright";
                sbui::icon(c, x - pt(3), cy - pt(7), pt(14), TEXT);
                sbui::icon(c, x + pt(3), cy - pt(7), pt(14), TEXT);
            }
            else sbui::icon(icon, x, cy - pt(7), pt(14), TEXT);
        }

        static float button(const part &p, float x, float y, int bg, bool lit = false)
        {
            float bw = buttonwidth(p), cy = y + pt(16), cx = x + pt(9);
            sbui::fill(box(x, y, bw, pt(32)), bg, 235, pt(7));
            if(p.key && p.keyfirst) cx += cap(p.key, cx, cy, lit) + pt(6);
            if(p.icon) { drawicon(p.icon, cx, cy); cx += pt(14) + pt(6); }
            if(p.label) { sbui::text(p.label, cx, cy - pt(13)*0.62f, pt(13), TEXT); cx += sbui::textwidth(p.label, pt(13)) + pt(6); }
            if(p.key && !p.keyfirst) cap(p.key, cx, cy, lit);
            return bw;
        }

        // a key cap and a label without a button behind them
        static float hintwidth(const char *k, const char *label) { return capwidth(k) + pt(6) + sbui::textwidth(label, pt(14)); }
        static float hint(const char *k, const char *label, float x, float cy, int colour = DIM, bool lit = false, int alpha = 255)
        {
            float cw = cap(k, x, cy, lit, alpha);
            sbui::text(label, x + cw + pt(6), cy - pt(14)*0.62f, pt(14), colour, alpha);
            return hintwidth(k, label);
        }

        static void clock(char *buf, int t) { nformatstring(buf, MAXSTRLEN, "%d:%04.1f", t*SIMTICK/60000, (t*SIMTICK%60000)/1000.0f); }
    }

    static void drawreplayview(int w, int h)
    {
        using namespace replaybar;
        if(!replayviewing || !replayviewhud || !replaying || menushown() || sbui::openscreenname()) return;
        int ticks = replaycur().ticks, t = min(curtick, ticks);
        string now, total, state = "";
        clock(now, t);
        clock(total, ticks);
        int statecolour = DIM;
        if(campathrecording()) { copystring(state, "recording"); statecolour = RED; }
        else if(replayviewpaused) { copystring(state, "paused"); statecolour = 0xFACC15; }
        else if(replayviewended()) copystring(state, "ended");
        else if(replayviewfast) { formatstring(state, "x%d", replayfastspeed); statecolour = 0x4ADE80; }
        else if(replayviewslow) { copystring(state, "x0.5"); statecolour = 0x4ADE80; }
        if(replaydata.attempts.length() > 1) concformatstring(state, "%smap %d of %d", state[0] ? "   " : "", replayattempt+1, replaydata.attempts.length());

        bool controls = !renderbusy();
        defformatstring(seek, "%ds", replayseekstep);
        defformatstring(fast, "x%d", replayfastspeed);
        part transport[] =
        {
            { "refresh", NULL, "R", false },
            { "back2", seek, "@chevronleft", false },
            { "chevronleft", NULL, ",", false },
            { replayviewpaused || replayviewended() ? "play" : "pause", NULL, "P", false },
            { "chevronright", NULL, ".", false },
            { "fwd2", seek, "@chevronright", true },
        };
        const int ntransport = sizeof(transport)/sizeof(transport[0]);
        part more = { NULL, replayviewkeys ? "less" : "more", "H", false };
        float gap = 0, sepw = 0, hintgap = 0, leftw = 0, rightw = 0, pad = 0, barw = 0;
        // laid out at the full size first, then again smaller when that is too wide for the window
        barscale = 1.3f;
        loopk(2)
        {
            gap = pt(6); sepw = pt(13); hintgap = pt(10); leftw = 0;
            loopi(ntransport) leftw += buttonwidth(transport[i]) + (i ? gap : 0);
            leftw += sepw + hintwidth("Shift", "x0.5") + pt(8) + hintwidth("F", fast);
            rightw = hintwidth("I", "inputs") + hintgap + hintwidth("Bksp", "leave") + pt(8) + buttonwidth(more);
            if(replayviewfile[0]) rightw += hintwidth("V", "video") + hintgap;
            pad = pt(14);
            barw = max(leftw + rightw + pt(30), pt(560)) + 2*pad;
            if(k || barw <= w*0.96f) break;
            barscale *= w*0.96f/barw;
        }
        float barh = pad*2 - pt(4) + pt(12) + (controls ? pt(9) + pt(32) : 0);
        float bx = floorf((w - barw)/2), by = floorf(h - sbui::pt(80) - barh);
        sbui::fill(box(bx, by, barw, barh), BG, 215, pt(12));

        // timeline
        float ty = by + pad - pt(2), tcy = ty + pt(6);
        float noww = sbui::textwidth(now, pt(13)), totw = sbui::textwidth(total, pt(13)), statew = state[0] ? sbui::textwidth(state, pt(12)) + pt(12) : 0;
        sbui::text(now, bx + pad, tcy - pt(13)*0.62f, pt(13), TEXT);
        float trackx = bx + pad + noww + pt(12), trackw = barw - 2*pad - noww - totw - statew - pt(24);
        float f = ticks > 0 ? clamp(float(t)/ticks, 0.0f, 1.0f) : 0;
        sbui::fill(box(trackx, tcy - pt(3), trackw, pt(6)), CAP, 255, pt(3));
        if(f > 0) sbui::fill(box(trackx, tcy - pt(3), max(trackw*f, pt(6)), pt(6)), PINK, 255, pt(3));
        sbui::fill(box(trackx + trackw*f - pt(6), tcy - pt(6), pt(12), pt(12)), TEXT, 255, pt(6));
        sbui::text(total, trackx + trackw + pt(12), tcy - pt(13)*0.62f, pt(13), DIM);
        if(state[0]) sbui::text(state, bx + barw - pad - statew + pt(12), tcy - pt(12)*0.62f, pt(12), statecolour);
        if(!controls) return;

        // transport, speed keys, then the keys used most and H
        float x = bx + pad, y = ty + pt(12) + pt(9), cy = y + pt(16);
        loopi(ntransport)
        {
            bool main = i == 3;
            x += button(transport[i], x, y, main ? PINK : CONTROL, false) + gap;
        }
        x += sepw/2 - gap;
        sbui::fill(box(x, cy - pt(11), max(pt(1), 1.0f), pt(22)), CAPEDGE);
        x += sepw/2;
        x += hint("Shift", "x0.5", x, cy, replayviewslow ? TEXT : DIM, replayviewslow) + pt(8);
        hint("F", fast, x, cy, replayviewfast ? TEXT : DIM, replayviewfast);
        float rx = bx + barw - pad - rightw;
        rx += hint("I", "inputs", rx, cy, replayinputs ? TEXT : DIM, replayinputs != 0) + hintgap;
        if(replayviewfile[0]) rx += hint("V", "video", rx, cy) + hintgap;
        rx += hint("Bksp", "leave", rx, cy) + pt(8);
        float morex = rx;
        button(more, morex, y, replayviewkeys ? ON : CONTROL);

        if(!replayviewkeys) return;
        // the rest of the keys, above the bar's right end
        bool freecam = freecamactive();
        struct row { const char *key, *label; int colour; bool on; } rows[] =
        {
            { "S", "save state", DIM, true },
            { "C", campathrecording() ? "stop recording" : "record camera path", campathrecording() ? RED : DIM, true },
            { "X", campathplaying() ? "path off" : "play path", DIM, campathhave() },
            { "Space", "free camera", freecam ? TEXT : DIM, !freecam },
            { "Click", "follow a player", DIM, freecam },
            { "Wheel", "camera speed", DIM, freecam },
        };
        const int n = sizeof(rows)/sizeof(rows[0]);
        float pw = 0;
        loopi(n) pw = max(pw, hintwidth(rows[i].key, rows[i].label));
        pw += 2*pt(16);
        float rowh = pt(26), ph = n*rowh + pt(20), px = bx + barw - pw, py = by - pt(8) - ph;
        sbui::fill(box(px, py, pw, ph), BG, 225, pt(12));
        loopi(n) hint(rows[i].key, rows[i].label, px + pt(16), py + pt(10) + rowh*i + rowh/2, rows[i].colour, false, rows[i].on ? 255 : 90);
    }

    ICOMMAND(replayfast, "i", (int *on), replayviewfast = replayviewing && *on != 0);
    ICOMMAND(replaypause, "", (), { if(replayviewing && replaying) replayviewpaused = !replayviewpaused; });
    ICOMMAND(replayseek, "i", (int *seconds), seekreplay(*seconds));
    ICOMMAND(replayrestart, "", (), restartreplayview());
    ICOMMAND(replayleave, "", (), leavereplayview());
    ICOMMAND(replaywatch, "s", (char *file),
    {
        defformatstring(cmd, "replaywatch %s", escapestring(file));
        if(leaveservertowatch(cmd)) return;
        inputrun run;
        replayinfo info;
        if(!readreplay(file, &run, info)) { conoutf(CON_ERROR, "could not read %s", file); return; }
        viewinputrun(run, file);
    });
    ICOMMAND(replayviewing, "", (), intret(replayviewing ? 1 : 0));
    float replayviewclock()
    {
        if(!replaying) return -1;
        if(replayviewended()) return curtick + replayafter;
        return max(curtick - 1 + simdisplayalpha(), 0.0f);
    }
    ICOMMAND(replaytick, "", (), intret(replaying ? curtick : -1));
    ICOMMAND(replayticks, "", (), intret(replaying ? replaycur().ticks : -1));

    bool replaylifecheck = false;
    string replaylifecheckresult = "skipped";
    enum { LIFECHECKWAIT = 400 };

    static uint lifeseed(uint seed, int life)
    {
        uint h = seed ^ (uint(life) * 0x9E3779B1U);
        h ^= h >> 16; h *= 0x85EBCA6BU; h ^= h >> 13; h *= 0xC2B2AE35U; h ^= h >> 16;
        return h;
    }

    // At the start of the tick after a spawn in a flagrun or race, where the life's saved state
    // is taken, the RNG is reseeded: a life then starts from the same RNG state whatever came
    // before it in the session, and can be checked on its own.
    static void seedlife()
    {
        const inputattempt *a = replaying ? &replaycur() : !recordingoff && recording.attempts.length() ? &recording.last() : NULL;
        if(!a || !a->lifeseeds || (!a->flagrun && !a->race)) return;
        seedMT(lifeseed(a->seed, player1->lifesequence));
    }

    // Settings the simulation reads that are not part of the player's input. A recording
    // stores them at the start of each attempt and records every later change; a replay
    // plays with the recorded values and then gives the player's own values back.
    static int cursettings[NUMSIMSETTINGS], usersettings[NUMSIMSETTINGS];
    // the settings after the last frame that ran a tick, and the ticks recorded this frame
    static int framesettings[NUMSIMSETTINGS], frameticks = 0;
    static bool settingsforced = false;
    // during playback: the settings when the last frame's ticks ended, and the ticks run this frame
    static int playsettings[NUMSIMSETTINGS], playframeticks = 0;

    static int findsetting(const char *name)
    {
        loopi(NUMSIMSETTINGS) if(!strcmp(simsettings[i], name)) return i;
        return -1;
    }

    static int getsetting(int i)
    {
        ident *id = getident(simsettings[i]);
        return id && id->type == ID_VAR ? *id->storage.i : 0;
    }

    // writes the value directly, so a map script's override of the variable is kept
    static void setsetting(int i, int val)
    {
        ident *id = getident(simsettings[i]);
        if(!id || id->type != ID_VAR) return;
        val = clamp(val, id->minval, id->maxval);
        if(*id->storage.i == val) return;
        *id->storage.i = val;
        id->changed();
    }

    static void readsettings(int *vals) { loopi(NUMSIMSETTINGS) vals[i] = getsetting(i); }

    static void applysettings() { loopi(NUMSIMSETTINGS) setsetting(i, cursettings[i]); }

    static void forcesettings(const inputattempt &a)
    {
        if(!settingsforced)
        {
            readsettings(usersettings);
            settingsforced = true;
        }
        readsettings(cursettings);
        for(size_t j = 0; j < sizeof(latesettings)/sizeof(latesettings[0]); j++)
        {
            int k = findsetting(latesettings[j].name);
            if(k >= 0) cursettings[k] = latesettings[j].absent;
        }
        loopv(a.settings)
        {
            int k = findsetting(a.settings[i].name);
            if(k >= 0) cursettings[k] = a.settings[i].value;
        }
        applysettings();
        readsettings(playsettings);
    }

    // a setting that differs from playsettings at the first tick of a frame was changed by the
    // player (console, menu) since the last ticks; it becomes their own value
    static void takeplayersettings()
    {
        loopi(NUMSIMSETTINGS)
        {
            int val = getsetting(i);
            if(val != playsettings[i]) usersettings[i] = playsettings[i] = val;
        }
    }

    // the player's own value of a recorded setting, also while a replay plays with the recorded one
    int ownsetting(const char *name)
    {
        int i = findsetting(name);
        if(i < 0) return 0;
        if(settingsforced && getsetting(i) == playsettings[i]) return usersettings[i];
        return getsetting(i);
    }
    void setownsetting(const char *name, int val)
    {
        int i = findsetting(name);
        if(i < 0) return;
        if(!settingsforced) { setsetting(i, val); return; }
        ident *id = getident(simsettings[i]);
        if(id && id->type == ID_VAR) usersettings[i] = clamp(val, id->minval, id->maxval);
    }

    static void restoresettings()
    {
        if(!settingsforced) return;
        settingsforced = false;
        loopi(NUMSIMSETTINGS) setsetting(i, usersettings[i]);
    }

    static void recordsettings(inputattempt &a)
    {
        readsettings(cursettings);
        a.settings.setsize(0);
        loopi(NUMSIMSETTINGS)
        {
            inputsetting &s = a.settings.add();
            copystring(s.name, simsettings[i]);
            s.value = cursettings[i];
        }
    }

    // Records the settings changed since the last tick, other than through recorded input. The
    // player can only change one between frames; a change at the first tick comes from the map
    // load, and one made during a tick (another tick already ran this frame, or the value was
    // there when the last frame's ticks ended) comes from the map's script.
    static void recordsettingchanges(inputattempt &a)
    {
        loopi(NUMSIMSETTINGS)
        {
            int val = getsetting(i);
            if(val == cursettings[i]) continue;
            bool map = curtick <= 1 || frameticks > 0 || val == framesettings[i];
            cursettings[i] = val;
            inputevent &e = a.events.add();
            e.tick = curtick;
            e.type = INPUT_SETTING;
            e.source = map ? INPUTSRC_MAP : INPUTSRC_RECORDER;
            e.arg = val;
            memset(&e.controls, 0, sizeof(e.controls));
            e.cursorx = e.cursory = 0;
            e.cmd = newstring(simsettings[i]);
        }
    }

    bool queuemenuinput(const char *cmd, bool scripted)
    {
        if(!simticking || insimtick || !connected) return false;
        if(scripted) queueinput(INPUT_MAPGUI, 0, cmd);
        else deferinput(INPUT_MAPGUI, 0, cmd);
        return true;
    }

    static void applyevent(const inputevent &e)
    {
        switch(e.type)
        {
            case INPUT_CONTROLS: lastcontrols = e.controls; break;
            case INPUT_JUMP: if(canjump()) player1->jumping = true; break;
            case INPUT_ATTACK: doattack(e.arg != 0); break;
            // arg 1: a command outside the replay command list, read from a replay file
            case INPUT_COMMAND:
                if(!e.cmd) break;
                if(e.arg) conoutf(CON_ERROR, "replay command refused: %s", e.cmd);
                else execute(e.cmd);
                break;
            case INPUT_MAPGUI:
                if(e.cmd && mapguiontop())
                {
                    mapbinding = true;
                    execute(e.cmd);
                    mapbinding = false;
                }
                break;
            case INPUT_GUI: setmapguistate(e.cmd ? e.cmd : "", bitsfloat(e.cursorx), bitsfloat(e.cursory)); break;
            case INPUT_ZOOM: zoom = e.arg; break;
            case INPUT_SETTING:
            {
                int i = e.cmd ? findsetting(e.cmd) : -1;
                if(i >= 0 && settingsforced) { cursettings[i] = e.arg; setsetting(i, e.arg); }
                break;
            }
        }
    }

    static const mapdatafile *finddatafile(const vector<mapdatafile> &files, const char *path)
    {
        loopv(files) if(!strcmp(files[i].path, path)) return &files[i];
        return NULL;
    }

    static vector<char *> modelmismatches;
    const vector<char *> &inputmodelmismatches() { return modelmismatches; }
    void inputclearmodelmismatches() { modelmismatches.deletearrays(); }

    // a map model whose files here differ from the recording's copy: the game may still play back, so only a warning
    static void modelmismatch(const char *path)
    {
        const char *name = !strncmp(path, "packages/models/", 16) ? path + 16 : path;
        loopv(modelmismatches) if(!strcmp(modelmismatches[i], name)) return;
        modelmismatches.add(newstring(name));
        conoutf(CON_WARN, "\f3model %s differs from the one this replay was recorded with: it may not play back correctly", name);
    }

    static void checkdatafiles(const vector<mapdatafile> &recorded)
    {
        vector<mapdatafile> loaded;
        loaded = getmapdatafiles();
        bool models = false;
        loopv(recorded) if(recorded[i].role == 2) models = true;
        if(models) addmodelfiles(loaded);
        loopv(recorded)
        {
            const mapdatafile *f = finddatafile(loaded, recorded[i].path);
            if(recorded[i].role == 2)
            {
                if(!f || f->size != recorded[i].size || memcmp(f->hash, recorded[i].hash, sizeof(f->hash))) modelmismatch(recorded[i].path);
                continue;
            }
            if(!f) conoutf(CON_ERROR, "replay was recorded with %s, which this game did not load", recorded[i].path);
            else if(f->size != recorded[i].size || memcmp(f->hash, recorded[i].hash, sizeof(f->hash)))
                conoutf(CON_ERROR, "replay was recorded with a different %s: it will likely not play back correctly", recorded[i].path);
        }
        loopv(loaded) if(!finddatafile(recorded, loaded[i].path))
        {
            if(loaded[i].role == 2) modelmismatch(loaded[i].path);
            else conoutf(CON_ERROR, "replay was recorded without %s: it will likely not play back correctly", loaded[i].path);
        }
    }

    static const char * const hashgroupnames[DETHASH_GROUPS] = { "player", "monsters", "projectiles", "movables", "entities", "rng", "server", "actors", "world" };

    static int replaydesyncgroups = 0, replayhashpos = 0;

    // Reports the first mismatching tick, then logs when each further group first differs.
    static void checkreplayhash(const tickhash &h)
    {
        const inputattempt &a = replaycur();
        while(replayhashpos < a.hashes.length() && a.hashes[replayhashpos].tick < curtick) replayhashpos++;
        if(replayhashpos >= a.hashes.length() || a.hashes[replayhashpos].tick != curtick) return;
        const tickhash &want = a.hashes[replayhashpos];
        if(want.combined)
        {
            if(replaydesync || combinedhash(h.groups, a.hashgroups) == want.groups[0]) return;
            replaydesync = curtick;
            conoutf(CON_ERROR, "replay desync at tick %d (%.3f s)", curtick, (curtick-1)*SIMTICK/1000.0f);
            return;
        }
        vector<char> diff;
        bool named = replaydesyncgroups != 0;
        loopi(a.hashgroups) if(h.groups[i] != want.groups[i] && !(replaydesyncgroups & (1<<i)))
        {
            replaydesyncgroups |= 1<<i;
            if(diff.length()) diff.add(' ');
            diff.put(hashgroupnames[i], strlen(hashgroupnames[i]));
        }
        if(diff.empty()) return;
        diff.add('\0');
        if(!replaydesync)
        {
            replaydesync = curtick;
            conoutf(CON_ERROR, "replay desync at tick %d (%.3f s): %s", curtick, (curtick-1)*SIMTICK/1000.0f, diff.getbuf());
        }
        else if(!named) conoutf(CON_ERROR, "replay desync, by tick %d (%.3f s): %s", curtick, (curtick-1)*SIMTICK/1000.0f, diff.getbuf());
        else logoutf("replay desync spreads at tick %d (%.3f s): %s", curtick, (curtick-1)*SIMTICK/1000.0f, diff.getbuf());
    }

    // On load during a recording, the attempt is cut back to the restored tick, so it still
    // replays from map start: the restored state is the state it had at that tick.
    // saved states: section SETX holds the first late setting, SETN a count and the rest, so
    // states saved with fewer of them still restore
    void snaplatesettings(snapio &s) { s.i(cursettings[NUMOLDSETTINGS]); }
    void resetlatesettings(snapio &s) { loopi(NUMLATESETTINGS) cursettings[NUMOLDSETTINGS + i] = latesettings[i].absent; }
    void snapmorelatesettings(snapio &s)
    {
        int n = s.count(NUMLATESETTINGS - 1, 1000);
        loopi(n)
        {
            int k = NUMOLDSETTINGS + 1 + i, v = k < NUMSIMSETTINGS ? cursettings[k] : 0;
            s.i(v);
            if(s.loading && k < NUMSIMSETTINGS) cursettings[k] = v;
        }
        if(s.loading) for(int i = n + 1; i < NUMLATESETTINGS; i++) cursettings[NUMOLDSETTINGS + i] = latesettings[i].absent;
    }
    void resetmorelatesettings(snapio &s) { for(int i = 1; i < NUMLATESETTINGS; i++) cursettings[NUMOLDSETTINGS + i] = latesettings[i].absent; }

    void snaprecorder(snapio &s)
    {
        int tick = curtick;
        s.i(tick);
        s.u(lastcontrols.yaw); s.u(lastcontrols.pitch);
        s.n(lastcontrols.move); s.n(lastcontrols.strafe); s.n(lastcontrols.vertical);
        s.n(lastcontrols.jumping); s.n(lastcontrols.attacking);
        s.n(havecontrols);
        s.bytes(lastgui);
        s.u(lastcursorx); s.u(lastcursory); s.n(haveguistate);
        s.i(lastzoom); s.i(zoom);
        loopi(NUMOLDSETTINGS) s.i(cursettings[i]);
        s.i(lastactivetick);
        if(!s.loading || !s.ok) return;
        curtick = tick;
        resetarmtick = -1;
    }

    // Restores a state saved earlier in the current recording, or in the replay that is
    // playing, and replays the recorded input from the restored tick, checking the state
    // hashes against the recording.
    bool inputreplayfromstate(bool (*restore)())
    {
        if(replaypending) return false;
        if(!replaying)
        {
            if(recordingoff || recording.attempts.empty()) return false;
            recording.copyto(replaydata);
            if(!restore()) { replaydata.clear(); return false; }
            replaying = true;
            replayattempt = replaydata.attempts.length()-1;
        }
        else if(!restore()) return false;
        const inputattempt &a = replaycur();
        replaypos = 0;
        while(replaypos < a.events.length() && a.events[replaypos].tick <= curtick) replaypos++;
        replayhashpos = 0;
        replaydesync = replaydesyncgroups = 0;
        replayedticks = 0;
        memset(lastreplayhash, 0, sizeof(lastreplayhash));
        return true;
    }

    void begintick()
    {
        if(!connected) { clearevents(pending); return; }
        // the state a replay starts from holds its RNG: a pending life's reseed must not replace it
        bool startrestored = false;
        if(replaystartstate && replaying)
        {
            inputattempt &a = replaycur();
            bool lifecheck = replaylifecheck && (a.flagrun || a.race);
            // the fresh state to check a life against is taken where a life's state is taken:
            // at the start of the tick after the spawn, here the map start's
            static int lifecheckwait = 0;
            if(lifecheck && !lifepending && lifecheckwait++ < LIFECHECKWAIT) return;
            if(lifecheck && !lifepending) copystring(replaylifecheckresult, "no spawn at the map start");
            lifecheckwait = 0;
            replaystartstate = false;
            if(lifecheck && lifepending) lifestartfresh();
            if(!restorereplaystart(a.snapshot))
            {
                conoutf(CON_ERROR, "the replay's saved state does not fit this map or build: replay stopped");
                replaying = false;
                recordingoff = true;
                restoresettings();
            }
            else
            {
                startrestored = true;
                // a life played from its state starts alive: the scoreboard a death opened closes as on a respawn
                showscores(false);
                if(lifecheck && !strcmp(replaylifecheckresult, "skipped"))
                    lifestartcompare(a.lifeseeds, lifeseed(a.seed, player1->lifesequence), replaylifecheckresult, sizeof(replaylifecheckresult));
                replaypos = 0;
                while(replaypos < a.events.length() && a.events[replaypos].tick <= curtick) replaypos++;
                replayhashpos = 0;
            }
        }
        replaystartstate = false;
        if(!curtick) takemapstartstate();
        if(lifepending)
        {
            if(!startrestored) seedlife();
            takelifestate();
            if(runbeganpending && curtick >= 1) { runbeganpending = false; warnunwitnessed(); }
        }
        else if(chainpending) takechainstate();
        runstateops();
        runviewops();
        snapcycletick();
        takeautostate();
        takedoorstates();
        hubkeyframe();
        if(replaying && replaychainhook && replayattempt == replaydata.attempts.length()-1 && curtick+1 > replaycur().ticks) replaychainhook();
        curtick++;
        tickhash h;
        if(replaying && curtick == replaycur().ticks+1 && replayendtick() > replaycur().ticks)
        {
            lastcontrols.move = lastcontrols.strafe = lastcontrols.vertical = 0;
            lastcontrols.jumping = lastcontrols.attacking = false;
            releasecontrols();
        }
        if(replaying && curtick > replayendtick())
        {
            replaying = false;
            recordingoff = true;
            restoresettings();
            releasecontrols();
            if(replaydesync) conoutf(CON_ERROR, "input replay finished (desynced at tick %d)", replaydesync);
            else conoutf("input replay finished");
        }
        noteactivity();
        checkpendingreset();
        if(!curtick) return;
        if(recordingoff)
        {
            // after a replay the game goes on live, but the attempt is not recorded
            while(pending.length())
            {
                inputevent e = pending.remove(0);
                applyevent(e);
                DELETEA(e.cmd);
                if(!recordingoff) return;
            }
            return;
        }
        if(replaying)
        {
            inputattempt &a = replaycur();
            if(curtick == 1 && a.mapcrc && getmapcrc() != a.mapcrc)
                conoutf(CON_ERROR, "replay was recorded on a different version of %s (map crc %08x, loaded %08x): it will not play back correctly", a.map, a.mapcrc, getmapcrc());
            if(curtick == 1 && a.hascfgcrc && getmapcfgcrc() != a.cfgcrc)
                conoutf(CON_ERROR, "replay was recorded with a different %s.cfg (crc %08x, loaded %08x): it will likely not play back correctly", a.map, a.cfgcrc, getmapcfgcrc());
            if(curtick == 1 && a.files.length()) checkdatafiles(a.files);
            // mirrors the recording: setting changes come first in a tick, and changes made
            // by the tick's own input are not events
            if(settingsforced && !playframeticks++) takeplayersettings();
            while(replaypos < a.events.length() && a.events[replaypos].tick <= curtick && a.events[replaypos].type == INPUT_SETTING)
                applyevent(a.events[replaypos++]);
            if(settingsforced) applysettings();
            while(replaypos < a.events.length() && a.events[replaypos].tick <= curtick)
            {
                int attempt = replayattempt;
                applyevent(a.events[replaypos++]);
                if(!replaying || attempt != replayattempt || !curtick) return;
            }
            if(settingsforced) readsettings(cursettings);
            setcontrols(lastcontrols);
            // a splice at tick T: the player loaded the state of T, so T+1 is the first tick after
            int loads = 0;
            loopv(a.splices) if(a.splices[i].tick == curtick-1) loads++;
            if(loads && seekquietuntil < 0)
            {
                if(loads > 1) conoutf("\f6splice at %.3f s: a state was loaded here (%d times)", (curtick-1)*SIMTICK/1000.0f, loads);
                else conoutf("\f6splice at %.3f s: a state was loaded here", (curtick-1)*SIMTICK/1000.0f);
                splicetextuntil = totalmillis + 1500;
            }
            hashgamestate(h.groups);
            checkreplayhash(h);
            memcpy(lastreplayhash, h.groups, sizeof(lastreplayhash));
            replayedticks++;
            return;
        }
        inputattempt &rec = recording.last();
        if(curtick == 1)
        {
            copystring(rec.team, player1->team);
            rec.mapcrc = getmapcrc();
            rec.cfgcrc = getmapcfgcrc();
            rec.hascfgcrc = true;
            rec.files = getmapdatafiles();
            addmodelfiles(rec.files);
            if(attemptwitnessed && !(replaylifeonly && (rec.flagrun || rec.race)))
            {
                if(recording.attempts.length() == 1) witnessrunstart(rec, rec, -1, false);
                else witnessnextattempt(rec);
            }
            else witnesslife();
            if(runbeganpending) { runbeganpending = false; warnunwitnessed(); }
            if(m_check(gamemode, M_DMSP | M_CLASSICSP) && recording.attempts.length() == 1) inputrunbegan();
            if(recording.attempts.length() == 1 || !hubviewing()) hubviewbegin(rec, rec, -1);
            else hubviewnextattempt(rec);
        }
        recordsettingchanges(rec);
        feedevents();
        while(pending.length())
        {
            inputevent e = pending.remove(0);
            e.tick = curtick;
            applyevent(e);
            if(curtick != e.tick) { DELETEA(e.cmd); return; }
            rec.events.add(e);
        }
        feedcontrols();
        bufferheldkeys(rec);
        readsettings(cursettings);
        inputcontrols c;
        getcontrols(c);
        if(!havecontrols || c != lastcontrols)
        {
            inputevent &e = rec.events.add();
            e.tick = curtick;
            e.type = INPUT_CONTROLS;
            e.source = INPUTSRC_RECORDER;
            e.arg = 0;
            e.controls = c;
            e.cursorx = e.cursory = 0;
            e.cmd = NULL;
            lastcontrols = c;
            havecontrols = true;
        }
        static vector<char> gui;
        float cx, cy;
        getmapguistate(gui, cx, cy);
        if(!haveguistate || strcmp(gui.getbuf(), lastgui.getbuf()) || floatbits(cx) != lastcursorx || floatbits(cy) != lastcursory)
        {
            inputevent &e = rec.events.add();
            e.tick = curtick;
            e.type = INPUT_GUI;
            e.source = INPUTSRC_RECORDER;
            e.arg = 0;
            memset(&e.controls, 0, sizeof(e.controls));
            e.cursorx = lastcursorx = floatbits(cx);
            e.cursory = lastcursory = floatbits(cy);
            e.cmd = newstring(gui.getbuf());
            lastgui = gui;
            haveguistate = true;
        }
        // zooming out ends by itself (-1 -> 0), which the replay does too
        if(zoom != lastzoom && !(lastzoom < 0 && !zoom))
        {
            inputevent &e = rec.events.add();
            e.tick = curtick;
            e.type = INPUT_ZOOM;
            e.source = INPUTSRC_RECORDER;
            e.arg = zoom;
            memset(&e.controls, 0, sizeof(e.controls));
            e.cursorx = e.cursory = 0;
            e.cmd = NULL;
        }
        lastzoom = zoom;
        hashgamestate(h.groups);
        h.tick = curtick;
        rec.hashes.add(h);
        rec.ticks = curtick;
        frameticks++;
    }

    // harnessfeed: plays a replay's input into the next live attempt as if it were typed, so
    // the live recorder records it (the determinism harness's stand-in for a player)
    static inputrun feedrun;
    static int feedpos = 0, feeduntil = 0;
    static bool feeding = false, feedseed = false;
    static inputcontrols feedlast;

    static void feedevents()
    {
        if(!feeding) return;
        const inputattempt &a = *feedrun.attempts[0];
        if(strcmp(getclientmap(), a.map)) return;
        if(curtick == 1) feedpos = 0;
        while(feedpos < a.events.length() && a.events[feedpos].tick < curtick) feedpos++;
        for(int i = feedpos; i < a.events.length() && a.events[i].tick == curtick; i++)
        {
            const inputevent &e = a.events[i];
            if(e.type == INPUT_CONTROLS) feedlast = e.controls;
            else if(e.type == INPUT_JUMP || e.type == INPUT_ATTACK || e.type == INPUT_COMMAND)
            {
                inputevent &p = pending.add(e);
                if(p.cmd) p.cmd = newstring(p.cmd);
            }
        }
        if((feedpos >= a.events.length() && curtick > a.ticks) || (feeduntil > 0 && curtick >= feeduntil)) { feeding = false; conoutf("harnessfeed: done"); }
    }

    static void feedcontrols() { if(feeding) setcontrols(feedlast); }

#ifndef SPEEDBRATEN_RELEASE
    // until: the last tick to feed, 0 for the whole replay; ownseed: start with the replay's seed
    ICOMMAND(harnessfeed, "sii", (char *file, int *until, int *ownseed),
    {
        tellsharness();
        replayinfo info;
        feeding = false;
        if(!readreplay(file, &feedrun, info) || feedrun.empty()) { conoutf(CON_ERROR, "harnessfeed: could not read %s", file); return; }
        getcontrols(feedlast);
        feedpos = 0;
        feeduntil = *until;
        feedseed = *ownseed != 0;
        feeding = true;
        forcesettings(*feedrun.attempts[0]);
        applysettings();
    });
    // a player's position as this client knows it, for harnesses that run without rendering
    ICOMMAND(harnessclientpos, "i", (int *cn),
    {
        fpsent *d = getclient(*cn);
        if(!d) { result(""); return; }
        defformatstring(pos, "%.1f %.1f %.1f %d", d->o.x, d->o.y, d->o.z, d->state);
        result(pos);
    });
#endif

    static void seedattempt(const inputattempt &a)
    {
        gameseed = a.seed;
        seedMT(gameseed);
        logoutf("game seed: %u (replay of %s, %d events)", gameseed, a.map, a.events.length());
    }

    static bool instantresetting = false;

    void inputmapstart(const char *name, int mode)
    {
        restoremapbinds();
        if(!instantresetting) tellsmapload();
        respawnonkey = false;
        mapstartstate.setsize(0);
        bool chained = mapchained(mode) && !recordingoff, unstarted = lifestart && !lifesaved && !liferunstarted();
        if(!chained || replaypending) { saveunfinishedrun(); hubviewstop(); }
        DELETEP(nextview);
        lifestart = NULL;
        lives.deletecontents();
        lifepending = lifesaved = chainpending = false;
        autostates.deletecontents();
        autoloadpending = false;
        cleardoorstates();
        keepmapsavedstate();
        copystring(mapbeingloaded, name);
        savedstart.clear();
        savedname[0] = '\0';
        saveddetails = statedetails();
        resetbranches();
        clearevents(pending);
        curtick = 0;
        havecontrols = haveguistate = recordingoff = false;
        lastzoom = 0;
        lastactivetick = 0;
        resetarmtick = -1;
        replaypos = replayhashpos = 0;
        if(replaypending)
        {
            replaypending = false;
            replaying = true;
            replayattempt = 0;
            replaydesync = replaydesyncgroups = 0;
            seedattempt(replaycur());
            restoresettings();
            forcesettings(replaycur());
            replaystartstate = !replaycur().snapshot.empty();
            return;
        }
        if(replaying)
        {
            if(chained && replayattempt+1 >= replaydata.attempts.length() && replaywaitattempt) replaywaitattempt();
            if(chained && replayattempt+1 < replaydata.attempts.length() && !strcmp(replaydata.attempts[replayattempt+1]->map, name))
            {
                replayattempt++;
                seedattempt(replaycur());
                forcesettings(replaycur());
                replaystartstate = !replaycur().snapshot.empty();
                return;
            }
            replaying = false;
            restoresettings();
            releasecontrols();
            conoutf(replaydesync ? CON_ERROR : CON_INFO, "input replay ended%s", replaydesync ? " (desynced)" : "");
            chained = false;
        }
        hubspectateleave();
        if(chained) {}
        else if(unstarted) witnessdrop("the map changed");
        else witnessstop("the map changed");
        // a demo's players move by its recorded positions: nothing to record or witness
        int gamemode = mode;
        static bool afterdemo = false;
        if(!m_demo && !demoplayback && afterdemo)
        {
            // what the player's side queued while the demo played (spawns, model changes) means
            // nothing to this game, and a life whose state holds it is not a fresh one
            messages.setsize(0);
            afterdemo = false;
        }
        if(m_demo || demoplayback)
        {
            afterdemo = true;
            if(!recording.empty()) recording.moveto(previous);
            recording.clear();
            recordingoff = true;
            return;
        }
        seedgame();
        uint seed;
        // a campaign run that starts after the campaign's first map is practice: no witness
        const char *firstmap = chained && recording.attempts.length() ? recording.attempts[0]->map : name;
        // the next map of a run the witness no longer watches can't be streamed: its seed would be wasted
        attemptwitnessed = !fixedgameseed && campaignmap(firstmap, NULL) <= 0 && (!chained || witnessstreaming()) && witnessseed(seed);
        if(attemptwitnessed) { gameseed = seed; seedMT(gameseed); logoutf("game seed: %u (from the witness)", gameseed); }
        else if(feeding && feedseed && !strcmp(name, feedrun.attempts[0]->map)) { gameseed = feedrun.attempts[0]->seed; seedMT(gameseed); logoutf("game seed: %u (harnessfeed)", gameseed); }
        if(!chained && !recording.empty()) recording.moveto(previous);
        if(!chained) { recording.clear(); runsaved = false; recordingran = false; tellsrunstart(); }
        inputattempt &a = recording.add();
        a.seed = gameseed;
        a.date = uint(time(NULL));
        copystring(a.player, ownname());
        a.lifeseeds = true;
        copystring(a.map, name);
        a.mode = mode;
        a.flagrun = server::flagrunactive() ? 1 : 0;
        a.race = server::racerulesactive() ? 1 : 0;
        recordsettings(a);
        readsettings(framesettings);
        frameticks = 0;
    }

    const char *internbind(const char *s, int len)
    {
        static vector<char *> pool;
        loopv(pool) if(int(strlen(pool[i])) == len && !strncmp(pool[i], s, len)) return pool[i];
        return pool.add(newstring(s, len));
    }

    // the keys physically held now, as their last key-down read them
    static vector<rawevent> heldkeys;

    static void trackheld(const rawevent &e)
    {
        if(e.kind == rawevent::FOCUS) { if(!(e.flags&rawevent::GAINED)) heldkeys.setsize(0); return; }
        if(e.kind != rawevent::KEYDOWN && e.kind != rawevent::KEYUP) return;
        if(e.flags&rawevent::TEXT) return;
        loopvrev(heldkeys) if(heldkeys[i].code == e.code) heldkeys.remove(i);
        if(e.kind == rawevent::KEYDOWN) heldkeys.add(e);
    }

    // movement keys held through a respawn keep moving the new life from its first tick
    MOD(VARP, bufferkeys, 0, 1, 1);

    static bool bindnames(const char *bind, const char *action)
    {
        if(!bind) return false;
        int n = strlen(action);
        for(const char *s = bind; (s = strstr(s, action)); s += n)
            if((s == bind || !isalnum(s[-1])) && !isalnum(s[n])) return true;
        return false;
    }

    // At the first recorded tick of every life: the held movement keys the respawn cleared are pressed
    // again, and recorded in the raw input as BUFFERED key-downs.
    static void bufferheldkeys(inputattempt &rec)
    {
        static int life = -1;
        static const inputattempt *attempt = NULL;
        if(player1->state != CS_ALIVE || (player1->lifesequence == life && &rec == attempt)) return;
        life = player1->lifesequence;
        attempt = &rec;
        if(!bufferkeys) return;
        loopv(heldkeys)
        {
            const rawevent &h = heldkeys[i];
            bool fwd = bindnames(h.bind, "forward"), back = bindnames(h.bind, "backward"), left = bindnames(h.bind, "left"), right = bindnames(h.bind, "right");
            if(!fwd && !back && !left && !right) continue;
            if(fwd) { player1->k_forward = true; player1->move = 1; }
            if(back) { player1->k_backward = true; player1->move = -1; }
            if(left) { player1->k_left = true; player1->strafe = 1; }
            if(right) { player1->k_right = true; player1->strafe = -1; }
            rawevent &r = rec.raw.add(h);
            r.tick = curtick;
            r.us = tellsrunus();
            r.flags = (r.flags & ~rawevent::REPEAT) | rawevent::BUFFERED;
        }
    }

    void rawinput(const rawevent &e)
    {
        hubinputseen();
        trackheld(e);
        if(respawnonkey && (e.kind == rawevent::KEYDOWN || e.kind == rawevent::BUTTONDOWN) && !(e.flags&(rawevent::TEXT|rawevent::REPEAT)) &&
           !replaying && connected && (flagrunrules() || racerules()))
        {
            respawnonkey = false;
            inputsourcescope src(e.kind == rawevent::KEYDOWN ? INPUTSRC_KEY : INPUTSRC_MOUSE);
            execute("respawnnow");
        }
        if(replayviewing && !(e.flags&rawevent::TEXT))
        {
            bool shift = e.keycode == SDLK_LSHIFT || e.keycode == SDLK_RSHIFT;
            if(renderbusy()) replayviewfast = replayviewslow = false;
            if(e.kind == rawevent::KEYDOWN && e.keycode == SDLK_f) replayviewfast = !renderbusy();
            else if((e.kind == rawevent::KEYUP && e.keycode == SDLK_f) || e.kind == rawevent::FOCUS) replayviewfast = replayviewslow = false;
            else if(shift) replayviewslow = e.kind == rawevent::KEYDOWN && !renderbusy();
            else if(e.kind == rawevent::KEYDOWN) replayviewkey(e.keycode);
        }
        if(!(e.flags&rawevent::TEXT) && (replayviewing || spectating()))
        {
            if(e.kind == rawevent::KEYDOWN && e.keycode == SDLK_SPACE && !(e.flags&rawevent::REPEAT) && !renderbusy()) freecamenter();
            else if(e.kind == rawevent::BUTTONDOWN && e.code == SDL_BUTTON_LEFT && freecamactive()) freecamleave();
            // macOS turns the wheel sideways while Shift is held
            else if(e.kind == rawevent::WHEEL && (e.dy || e.dx) && freecamactive()) freecamspeedstep((e.dy ? e.dy : -e.dx) > 0 ? 1 : -1);
        }
        if(!simticking || replaying || recordingoff || recording.attempts.empty() || !connected) return;
        rawevent &r = recording.last().raw.add(e);
        r.tick = curtick + 1;
        r.us = tellsrunus();
        if(r.bind) r.bind = internbind(r.bind, strlen(r.bind));
    }

    // the aids on during a frame count for the tick the frame leads up to
    static void markaids(inputattempt &a, int tick, int mask)
    {
        if(a.aids.length() && a.aids.last().tick == tick) { a.aids.last().mask |= mask; return; }
        if(a.aids.length() ? a.aids.last().mask == mask : !mask) return;
        aidmark &m = a.aids.add();
        m.tick = tick;
        m.mask = mask;
    }

    int inputrunaids(const inputrun &r)
    {
        int mask = 0;
        loopv(r.attempts) loopvj(r.attempts[i]->aids) mask |= r.attempts[i]->aids[j].mask;
        return mask;
    }

    // a frame of a game played on a server (no life): no sim ticks, but the witness and hub connections go on
    void untickedframe()
    {
        witnessupdate();
        hubupdate();
    }

    void frametimed(int us, int ticks, bool drawn)
    {
        sbui::flushdeferred();
        syncrunnername();
        replayrenderframe();
        replayfastframe(us);
        spectateframe(us);
        runtimerframe();
        legacydemoframe();
        witnessupdate();
        hubupdate();
        int aids = tellsframe(us);
        if(frameticks) readsettings(framesettings);
        frameticks = 0;
        if(playframeticks) readsettings(playsettings);
        playframeticks = 0;
        if(replaying || recordingoff || recording.attempts.empty() || !connected) return;
        inputattempt &a = recording.last();
        markaids(a, max(curtick, 0) + 1, aids);
        if(tellsassistframe(aids)) { witnessstop("an assist was used"); onlinelifeoffrecord("an assist was used"); }
        int seg = max(curtick, 0) / REPLAYSEGMENTTICKS;
        cuttiming(a, curtick);
        if(a.timing.empty() || a.timing.last().segment != seg) a.timing.add(segmenttiming(seg));
        segmenttiming &t = a.timing.last();
        static const int limits[segmenttiming::BUCKETS-1] = { 2000, 4000, 8000, 16000, 33000, 66000, 250000 };
        int bucket = 0;
        while(bucket < segmenttiming::BUCKETS-1 && us >= limits[bucket]) bucket++;
        t.hist[bucket]++;
        t.wallus += us;
        // the hold after a live load isn't a pause: a life with a load in it is segmented anyway,
        // and a life that starts after one would otherwise take over its second's hold
        if(ispaused()) t.pausedus += us;
        if(!ticks) t.frames0++;
        else if(ticks >= 2) t.frames2++;
        if(drawn) t.drawn++;
        int speed = scaletime(1);
        if(!t.frames++) t.speedmin = t.speedmax = speed;
        else { t.speedmin = min(t.speedmin, speed); t.speedmax = max(t.speedmax, speed); }
        t.fixedframe = max(t.fixedframe, fixedframe);
        witnessframe(curtick);
        hubviewframe(curtick);
        hubviewpending();
    }

    // A replay of a map updated since plays on the files it was recorded with. Each recorded map
    // file that differs from the installed one is read from mapversions/<BLAKE3 hex> in the home
    // dir, which the hub fills on request from the witness's copies; the replay starts once the
    // versions it needs are here or the hub has said it has none.
    bool replayfetchesversions = true;
    static inputrun versionrun;
    static string versionfile = "";
    static bool versionwaiting = false;
    static vector<char *> versionsunavailable;

    // the only files a replay may name for a version: a map in packages/base
    bool mapversionpath(const char *p)
    {
        if(strncmp(p, "packages/base/", 14)) return false;
        p += 14;
        const char *dot = strrchr(p, '.');
        if(!dot || dot == p || (strcmp(dot, ".ogz") && strcmp(dot, ".cfg"))) return false;
        for(const char *c = p; c < dot; c++) if(!isalnum(uchar(*c)) && *c != '_' && *c != '-') return false;
        return true;
    }

    static bool installedmatches(const mapdatafile &f)
    {
        size_t len = 0;
        char *buf = loadfile(path(f.path, true), &len, false);
        if(!buf) return false;
        if(f.role == 1)
        {
            size_t n = 0;
            loopi(int(len)) if(buf[i] != '\r' || size_t(i+1) >= len || buf[i+1] != '\n') buf[n++] = buf[i];
            len = n;
        }
        uchar hash[32];
        blake3_hasher h;
        blake3_hasher_init(&h);
        blake3_hasher_update(&h, buf, len);
        blake3_hasher_finalize(&h, hash, sizeof(hash));
        delete[] buf;
        return len == f.size && !memcmp(hash, f.hash, sizeof(hash));
    }

    // false: a version is on its way from the hub
    static bool usemapversions(const inputrun &run)
    {
        if(!replayfetchesversions) return true;
        clearmapversionfiles();
        vector<char *> wanted;
        loopvk(run.attempts) loopv(run.attempts[k]->files)
        {
            const mapdatafile &f = run.attempts[k]->files[i];
            if(f.role > 1 || !mapversionpath(f.path) || installedmatches(f)) continue;
            string hex;
            sbr2::tohex(f.hash, sizeof(f.hash), hex);
            hex[2*sizeof(f.hash)] = '\0';
            defformatstring(stored, "mapversions/%s", hex);
            const char *file = findfile(path(stored, true), "r");
            if(fileexists(file, "r")) { setmapversionfile(f.path, file); continue; }
            bool unavailable = false;
            loopvj(versionsunavailable) if(!strcmp(versionsunavailable[j], hex)) unavailable = true;
            if(!unavailable) wanted.add(newstring(hex));
        }
        bool asked = wanted.length() && hubgetmapversion(wanted[0]);
        wanted.deletearrays();
        if(asked) { clearmapversionfiles(); return false; }
        if(mapversionfilecount()) conoutf("playing on the version of the map the replay was recorded on");
        return true;
    }

    void mapversionarrived(const char *hex, bool ok)
    {
        if(!ok)
        {
            versionsunavailable.add(newstring(hex));
            if(versionwaiting) conoutf(CON_WARN, "the hub has no copy of the map version this replay was recorded on");
        }
        if(!versionwaiting) return;
        inputrun run;
        versionrun.copyto(run);
        string file;
        copystring(file, versionfile);
        playinputrun(run, file[0] ? file : NULL);
    }

    // every map load: one that isn't a replay's own goes back to the installed map files
    void replaymapload()
    {
        if(replaying || replaypending) return;
        clearmapversionfiles();
        versionwaiting = false;
    }

    static bool replaymapchange = false; // inside playinputrun's own changemap
    void playinputrun(const inputrun &src, const char *file)
    {
        versionwaiting = false;
        if(!usemapversions(src))
        {
            src.copyto(versionrun);
            copystring(versionfile, file ? file : "");
            versionwaiting = true;
            conoutf("getting the version of the map this replay was recorded on..");
            return;
        }
        copystring(replayfilename, file ? file : "");
        src.copyto(replaydata);
        const inputattempt &first = *replaydata.attempts[0];
        server::forcenextteam(first.team);
        server::forcenextflagrun(first.flagrun);
        server::forcenextracerules(first.race);
        replaypending = true;
        replayedticks = 0;
        memset(lastreplayhash, 0, sizeof(lastreplayhash));
        replaymapchange = true;
        changemap(first.map, first.mode);
        replaymapchange = false;
    }

    bool inputreplayactive() { return replaying || replaypending; }
    // whether a map load of this name is the replay's own: its first map, or one a later attempt of a
    // chained replay plays
    bool inputreplaymap(const char *name)
    {
        if(replaymapchange) return true;
        if(!replaying && !replaypending) return false;
        for(int i = max(replayattempt, 0); i < replaydata.attempts.length(); i++)
            if(!strcmp(replaydata.attempts[i]->map, name)) return true;
        return false;
    }

    // A replay whose file is still being written (sauer_resim -L). extend copies in what is
    // known now; until the file is complete every attempt's length is unbounded. appendonly
    // leaves the attempts already there alone, for use inside a tick.
    bool (*replaywaitattempt)() = NULL;

    void inputreplayextend(const inputrun &src, bool complete, bool appendonly)
    {
        loopv(src.attempts)
        {
            bool known = i < replaydata.attempts.length();
            inputattempt &a = known ? *replaydata.attempts[i] : replaydata.add();
            if(!known || !appendonly) src.attempts[i]->copyto(a);
            a.ticks = complete ? src.attempts[i]->ticks : INT_MAX;
        }
    }

    // the replay is about to play a tick of its last known attempt at or after known
    bool inputreplayneeds(int known)
    {
        return replaying && replayattempt == replaydata.attempts.length()-1 && curtick+1 >= known;
    }

    // A file still being written only gets its attempts' tick counts with its trailer. An attempt that a later
    // one already follows, played well past everything recorded for it, missed the recording's map change
    // (a desync), so it can only end with those tick counts.
    bool inputreplayoverrun()
    {
        if(!replaying || replayattempt >= replaydata.attempts.length()-1) return false;
        const inputattempt &a = replaycur();
        int last = 0;
        if(a.hashes.length()) last = max(last, a.hashes[a.hashes.length()-1].tick);
        if(a.events.length()) last = max(last, a.events[a.events.length()-1].tick);
        return curtick > last + 5*REPLAYSEGMENTTICKS;
    }

    int inputreplayattempts() { return replaydata.attempts.length(); }

    // Called where a replay of a whole file would end, after its last tick; it may hand
    // over the next run of the same life with inputreplaycontinue.
    void (*replaychainhook)() = NULL;

    // Goes on with a run that continues the one just replayed, from the state that replay
    // left: its events and hashes after the current tick, without its saved start state.
    bool inputreplaycontinue(const inputrun &src)
    {
        if(!replaying || src.attempts.length() != 1) return false;
        const inputattempt &n = *src.attempts[0];
        if(strcmp(n.map, replaycur().map) || n.mode != replaycur().mode || n.starttick > curtick) return false;
        src.copyto(replaydata);
        replayattempt = 0;
        const inputattempt &a = replaycur();
        replaypos = 0;
        while(replaypos < a.events.length() && a.events[replaypos].tick <= curtick) replaypos++;
        replayhashpos = 0;
        replaydesync = replaydesyncgroups = 0;
        replayedticks = 0;
        memset(lastreplayhash, 0, sizeof(lastreplayhash));
        copystring(replaylifecheckresult, "chained");
        return true;
    }
    // Plays a run that starts from a saved state on the map being replayed in place of the
    // replay: its state is restored at the next tick, without loading the map.
    bool inputreplayswitch(const inputrun &src)
    {
        if(!replaying || src.attempts.empty()) return false;
        const inputattempt &n = *src.attempts[0];
        if(n.snapshot.empty() || strcmp(n.map, replaycur().map) || n.mode != replaycur().mode) return false;
        src.copyto(replaydata);
        replayattempt = 0;
        replaypos = replayhashpos = 0;
        replaydesync = replaydesyncgroups = 0;
        replayedticks = 0;
        memset(lastreplayhash, 0, sizeof(lastreplayhash));
        seedattempt(replaycur());
        forcesettings(replaycur());
        replaystartstate = true;
        return true;
    }

    bool inputrecordinglive() { return !replaying && !replaypending && !recordingoff; }
    // the replay file being watched, "" when none or not played from a file
    const char *inputwatchedfile() { return replaying || replaypending ? replayfilename : ""; }
    int inputattemptindex() { return replaying ? replayattempt : max(recording.attempts.length()-1, 0); }

    // the first attempt of the run being played or replayed (its map and mode name the run)
    const inputattempt *inputrunfirst()
    {
        const inputrun &run = replaying ? replaydata : recording;
        return run.attempts.length() ? run.attempts[0] : NULL;
    }

    // the map and mode a finished single player run starts over on: its first map
    const char *sprestartmap(int &mode)
    {
        if(spectating()) return NULL;
        const inputattempt *a = inputrunfirst();
        if(!a || !a->map[0]) return NULL;
        mode = a->mode;
        return a->map;
    }

    // state loads in the run being played: for a flagrun or race life saved on its own, only
    // those since the life started, as in its replay
    int inputsplicecount()
    {
        const inputrun &run = replaying ? replaydata : recording;
        int n = 0;
        if(!replaying && replaylifeonly && lifestart && run.attempts.length() == 1)
        {
            loopv(run.attempts[0]->splices) if(run.attempts[0]->splices[i].tick > lifestart->tick) n++;
            return n;
        }
        loopv(run.attempts) n += run.attempts[i]->splices.length();
        return n;
    }

    // first desync tick (0 = none), ticks replayed so far and the state hash after the last one
    int inputreplayresult(int &ticks, uint hash[DETHASH_GROUPS])
    {
        ticks = replayedticks;
        memcpy(hash, lastreplayhash, sizeof(lastreplayhash));
        return replaydesync;
    }

    MOD(VARP, speedrunresetidle, 0, 1000, 10000);
    // 0: a reset always loads the map again
    MOD(VARP, speedruninstantreset, 0, 1, 1);
    // ms an instant reset shows the loading screen for, as a load would: keys pressed meanwhile reach the
    // first tick, the same way every time
    MOD(VARP, speedrunresetload, 0, 200, 10000);

    static void takemapstartstate()
    {
        if(replaying || recordingoff || recording.attempts.length() != 1 || multiplayer(false) || havebots() ||
           !m_check(gamemode, M_DMSP | M_CLASSICSP) || worldedited())
            return;
        // The frames between the load and the first tick already apply the player's live keys and mouse;
        // the kept state is the spawn's, standing at its playerstart's angle, as a load leaves it.
        fpsent &d = *player1;
        float yaw = d.yaw, pitch = d.pitch;
        bool keys[6] = { d.k_left, d.k_right, d.k_forward, d.k_backward, d.k_up, d.k_down };
        int move = d.move, strafe = d.strafe;
        bool jumping = d.jumping, attacking = d.attacking;
        d.k_left = d.k_right = d.k_forward = d.k_backward = d.k_up = d.k_down = false;
        d.move = d.strafe = 0;
        d.jumping = d.attacking = false;
        const vector<extentity *> &ents = entities::getents();
        const extentity *start = NULL;
        float closest = 32;
        loopv(ents) if(ents[i]->type == PLAYERSTART && ents[i]->o.dist(d.o) < closest) { start = ents[i]; closest = ents[i]->o.dist(d.o); }
        if(start) { d.yaw = start->attr1; d.pitch = 0; }
        bool taken = takesnapshot(mapstartstate);
        d.yaw = yaw; d.pitch = pitch;
        d.k_left = keys[0]; d.k_right = keys[1]; d.k_forward = keys[2]; d.k_backward = keys[3]; d.k_up = keys[4]; d.k_down = keys[5];
        d.move = move; d.strafe = strafe;
        d.jumping = jumping; d.attacking = attacking;
        if(!taken) { mapstartstate.setsize(0); return; }
        copystring(mapstartmap, recording.attempts[0]->map);
        mapstartmode = recording.attempts[0]->mode;
    }

    static bool instantresetok(const char *map, int mode)
    {
        return mapstartstate.length() && !replaying && !strcmp(map, mapstartmap) && mode == mapstartmode && !strcmp(getclientmap(), map) &&
               mode == gamemode && !worldedited() && !multiplayer(false);
    }

    // a new attempt on the map being played, from its start state: what a load of it would do, without
    // the load
    static void instantreset()
    {
        vector<uchar> start;
        start.put(mapstartstate.getbuf(), mapstartstate.length());
        string map;
        copystring(map, mapstartmap);
        int mode = mapstartmode;
        runtimermapstart(mode, true);
        instantresetting = true;
        inputmapstart(map, mode);
        instantresetting = false;
        pickmapsavedstate(false);
        if(!restorereplaystart(start)) { conoutf(CON_ERROR, "the run's start could not be restored: loading the map"); changemap(map, mode); return; }
        seedMT(gameseed);
        readsettings(cursettings);
        readsettings(framesettings);
        // the state was taken as tick 1 began, its clock already a tick on from the load's; the sleeps it
        // restored keep their times
        resetsimclock(lastmillis - SIMTICK);
        rebasesleeps(SIMTICK);
        // what a game start resets outside the simulation: the hit crosshair and respawn flash would otherwise
        // wait for the clock to pass their old times
        extern int lastspawnattempt;
        lasthit = lastspawnattempt = 0;
        maprealtime = 0;
        showscores(false);
        execident("mapstart");
        mapstartstate.setsize(0);
        mapstartstate.put(start.getbuf(), start.length());
        if(speedrunresetload > 0)
        {
            renderbackground("loading...", textureload(picname, 3, true, false), map, getmapinfo(), false, true);
            for(Uint32 until = SDL_GetTicks() + speedrunresetload; int(until - SDL_GetTicks()) > 0;) SDL_Delay(1);
        }
        copystring(mapstartmap, map);
        mapstartmode = mode;
        conoutf("\f2run reset");
    }

    // Pressing speedrunreset arms a restart of the current run from its first map; it fires
    // once the player has given no movement or attack input for speedrunresetidle ms after
    // the press, and any such input before that cancels it. A stray press mid-run therefore
    // never throws the run away.
    static void checkpendingreset()
    {
        if(resetarmtick < 0) return;
        if(lastactivetick > resetarmtick)
        {
            resetarmtick = -1;
            conoutf("\f3reset cancelled");
            return;
        }
        if((curtick - resetarmtick)*SIMTICK < speedrunresetidle) return;
        resetarmtick = -1;
        // the server owns the map: a new life is the reset, never a start state of the player's own or a map load
        if(lifesession) { queueinput(INPUT_COMMAND, 0, "respawnnow"); return; }
        const inputrun &run = replaying ? replaydata : recording;
        const char *map = run.attempts.length() ? run.attempts[0]->map : getclientmap();
        int mode = run.attempts.length() ? run.attempts[0]->mode : gamemode;
        if(speedruninstantreset && instantresetok(map, mode)) { instantreset(); return; }
        // flagruns and races judge each life on its own, from a fresh map start: a respawn is a reset
        if(speedruninstantreset && !replaying && !multiplayer(false) && !strcmp(map, getclientmap()) && (server::flagrunactive() || server::racerulesactive()))
        {
            queueinput(INPUT_COMMAND, 0, "respawnnow");
            return;
        }
        changemap(map, mode);
    }

    ICOMMAND(speedrunreset, "", (),
    {
        if(!connected || (multiplayer(false) && !lifesession)) { conoutf(CON_ERROR, "speedrunreset: offline or race servers only"); return; }
        if(resetarmtick >= 0) return;
        resetarmtick = curtick;
        tellsreset();
        if(speedrunresetidle > 0) conoutf("\f2resetting in %.1f s - move or shoot to cancel", speedrunresetidle/1000.0f);
    });

    // small text under the crosshair: the hold after a load, an armed run reset, a splice in a
    // replay, picking a race start
    void drawinputtimers(int w, int h)
    {
        string buf = "";
        if(holduntil && totalmillis - holduntil < 0) formatstring(buf, "resuming in %.1f s", (holduntil - totalmillis)/1000.0f);
        else if(resetarmtick >= 0 && speedrunresetidle > 0)
            formatstring(buf, "resetting in %.1f s", max(speedrunresetidle - (curtick - resetarmtick)*SIMTICK, 0)/1000.0f);
        else if(spawncountdown(buf)) {}
        else if(splicetextuntil && totalmillis - splicetextuntil < 0) copystring(buf, "splice");
        else if(freecamspeedshown() >= 0) formatstring(buf, "floatspeed %d", freecamspeedshown());
        else if(racestartpicking()) copystring(buf, "left click a playerstart");
        drawreplayview(w, h);
        drawlegacydemo(w, h);
        drawreplayinputs(w, h);
        if(!buf[0]) return;
        const float scale = 0.4f;
        int tw = 0, th = 0;
        text_bounds(buf, tw, th);
        pushhudmatrix();
        hudmatrix.scale(scale, scale, 1);
        flushhudmatrix();
        draw_text(buf, int(w/2.0f/scale - tw/2.0f), int(h/2.0f/scale + th/2), 255, 255, 255, 220);
        pophudmatrix();
    }

    // 0 replays the current run, 1 the one before it
    ICOMMAND(inputreplay, "i", (int *which),
    {
        inputrun &src = *which ? previous : recording;
        if(multiplayer(false) || src.empty()) { conoutf(CON_ERROR, "inputreplay: no recorded run"); return; }
        playinputrun(src);
    });

    static void writefromstate(const char *cmd, const char *file, const statestart &from)
    {
        bool replayed = replaying || (recordingoff && replaydata.attempts.inrange(replayattempt));
        const inputattempt *src = replayed ? &replaycur() : (recording.attempts.empty() ? NULL : &recording.last());
        if(!from.valid() || !src || src->ticks < from.tick)
        {
            conoutf(CON_ERROR, "%s: no saved state in the current attempt", cmd);
            return;
        }
        inputrun run;
        inputattempt &a = run.add();
        cutattempt(a, *src, from);
        bool finished = false;
        int runtime = runtimerresult(finished);
        replayinfo info;
        fillreplayinfo(run, finished, runtime, info);
        if(writereplay(file, run, info)) conoutf("%s: wrote %s (ticks %d-%d, %d events)", cmd, file, from.tick+1, a.ticks, a.events.length());
        else conoutf(CON_ERROR, "%s: could not write %s", cmd, file);
    }

    // Harness: writes the current attempt (of the recording, or of the replay that is playing or
    // has just ended) from the state saved with savestate, or from the start of player1's
    // current life.
    ICOMMAND(inputsavefromstate, "s", (char *file), writefromstate("inputsavefromstate", file, savedstart));
    ICOMMAND(inputsavelife, "s", (char *file), writefromstate("inputsavelife", file, lifestart ? *lifestart : nolife));

    // Debug text dump of a run (0 = current, 1 = previous), readable by inputload.
    ICOMMAND(inputdump, "si", (char *file, int *which),
    {
        inputrun &run = *which ? previous : recording;
        if(run.empty()) { conoutf(CON_ERROR, "inputdump: no recorded run"); return; }
        stream *f = openutf8file(path(file, true), "w");
        if(!f) { conoutf(CON_ERROR, "inputdump: could not open %s", file); return; }
        int events = 0;
        int ticks = 0;
        loopvk(run.attempts)
        {
            const inputattempt &a = *run.attempts[k];
            f->printf("attempt %d %u %d %s %s %d %d %d\n", k+1, a.seed, a.mode, escapestring(a.map), escapestring(a.team), a.flagrun, a.ticks, a.race);
            loopv(a.settings) f->printf("s %s %d\n", escapestring(a.settings[i].name), a.settings[i].value);
            loopv(a.splices) f->printf("sp %d %d\n", a.splices[i].tick, a.splices[i].discarded);
            if(a.hascfgcrc) f->printf("cfgcrc %08x\n", a.cfgcrc);
            // the saved state as hex, 1024 bytes per line
            if(a.snapshot.length()) f->printf("snap %d\n", a.starttick);
            for(int pos = 0; pos < a.snapshot.length(); pos += 1024)
            {
                f->printf("sb ");
                for(int j = pos; j < min(pos + 1024, a.snapshot.length()); j++) f->printf("%02x", a.snapshot[j]);
                f->printf("\n");
            }
            loopv(a.events)
            {
                const inputevent &e = a.events[i];
                const inputcontrols &c = e.controls;
                f->printf("e %d %d %d %u %u %d %d %d %d %d %u %u %s\n", e.tick, e.type, e.arg, c.yaw, c.pitch,
                    c.move, c.strafe, c.vertical, c.jumping ? 1 : 0, c.attacking ? 1 : 0, e.cursorx, e.cursory,
                    escapestring(e.cmd ? e.cmd : ""));
            }
            loopv(a.hashes)
            {
                const tickhash &h = a.hashes[i];
                f->printf("h %d", h.tick);
                loopj(a.hashgroups) f->printf(" %u", h.groups[j]);
                f->printf("\n");
            }
            events += a.events.length();
            ticks += a.ticks;
        }
        delete f;
        conoutf("inputdump: wrote %d maps, %d events, %d ticks to %s", run.attempts.length(), events, ticks, file);
    });

    // explodelist keeps cubescript escapes (^", ^^) inside quoted elements
    static char *unescaped(const char *s)
    {
        int len = strlen(s);
        char *d = newstring(len);
        d[unescapestring(d, s, s + len)] = '\0';
        return d;
    }

    static void copyunescaped(char *dst, const char *s)
    {
        char *u = unescaped(s);
        copystring(dst, u, MAXSTRLEN);
        delete[] u;
    }

    // Loads an inputdump file into the previous-attempt slot and replays it.
    ICOMMAND(inputload, "s", (char *file),
    {
        if(multiplayer(false)) return;
        {
            inputrun run;
            replayinfo info;
            if(readreplay(file, &run, info) && !run.empty())
            {
                conoutf("inputload: %d maps, starting on %s", run.attempts.length(), run.attempts[0]->map);
                playinputrun(run);
                return;
            }
        }
        stream *f = openutf8file(path(file, true), "r");
        if(!f) { conoutf(CON_ERROR, "inputload: could not open %s", file); return; }
        inputrun &run = previous;
        run.clear();
        inputattempt *cur = NULL;
        char line[4096];
        while(f->getline(line, sizeof(line)))
        {
            vector<char *> w;
            explodelist(line, w);
            if(w.length() >= 6 && !strcmp(w[0], "attempt"))
            {
                inputattempt &a = *(cur = &run.add());
                a.seed = uint(strtoul(w[2], NULL, 10));
                a.mode = parseint(w[3]);
                copyunescaped(a.map, w[4]);
                copyunescaped(a.team, w[5]);
                a.flagrun = w.length() > 6 ? parseint(w[6]) : 0;
                a.ticks = w.length() > 7 ? parseint(w[7]) : 0;
                a.race = w.length() > 8 ? parseint(w[8]) : 0;
            }
            else if(cur && w.length() >= 2 && !strcmp(w[0], "snap")) cur->starttick = parseint(w[1]);
            else if(cur && w.length() >= 2 && !strcmp(w[0], "cfgcrc")) { cur->cfgcrc = uint(strtoul(w[1], NULL, 16)); cur->hascfgcrc = true; }
            else if(cur && w.length() >= 3 && !strcmp(w[0], "sp"))
            {
                inputsplice &sp = cur->splices.add();
                sp.tick = parseint(w[1]);
                sp.discarded = parseint(w[2]);
            }
            else if(cur && w.length() >= 2 && !strcmp(w[0], "sb"))
            {
                for(const char *c = w[1]; c[0] && c[1]; c += 2)
                {
                    char hex[3];
                    hex[0] = c[0]; hex[1] = c[1]; hex[2] = '\0';
                    cur->snapshot.add(uchar(strtoul(hex, NULL, 16)));
                }
            }
            else if(cur && w.length() >= 3 && !strcmp(w[0], "s"))
            {
                inputsetting &st = cur->settings.add();
                copyunescaped(st.name, w[1]);
                st.value = parseint(w[2]);
            }
            else if(cur && w.length() >= 13 && !strcmp(w[0], "e"))
            {
                inputevent &e = cur->events.add();
                e.tick = parseint(w[1]);
                e.type = parseint(w[2]);
                e.arg = parseint(w[3]);
                e.source = INPUTSRC_OTHER;
                inputcontrols &c = e.controls;
                c.yaw = uint(strtoul(w[4], NULL, 10));
                c.pitch = uint(strtoul(w[5], NULL, 10));
                c.move = parseint(w[6]);
                c.strafe = parseint(w[7]);
                c.vertical = parseint(w[8]);
                c.jumping = parseint(w[9]) != 0;
                c.attacking = parseint(w[10]) != 0;
                e.cursorx = uint(strtoul(w[11], NULL, 10));
                e.cursory = uint(strtoul(w[12], NULL, 10));
                e.cmd = unescaped(w.length() > 13 ? w[13] : "");
            }
            else if(cur && w.length() >= 7 && !strcmp(w[0], "h"))
            {
                // the oldest dumps have one hash per tick, no tick number and 6 groups
                bool hastick = w.length() != 1 + DETHASH_LEGACYGROUPS;
                int first = hastick ? 2 : 1;
                int groups = min(w.length() - first, int(DETHASH_GROUPS));
                if(cur->hashes.empty()) cur->hashgroups = groups;
                tickhash &h = cur->hashes.add();
                h.tick = hastick ? parseint(w[1]) : cur->hashes.length();
                memset(h.groups, 0, sizeof(h.groups));
                loopi(groups) h.groups[i] = uint(strtoul(w[i+first], NULL, 10));
                if(!hastick) cur->ticks = max(cur->ticks, h.tick);
            }
            w.deletearrays();
        }
        delete f;
        if(run.empty()) { conoutf(CON_ERROR, "inputload: %s is not an input dump", file); run.clear(); return; }
        conoutf("inputload: %d maps, starting on %s", run.attempts.length(), run.attempts[0]->map);
        playinputrun(run);
    });

    ICOMMAND(inputevents, "", (), intret(replaying ? replaycur().events.length() : (recording.attempts.empty() ? 0 : recording.last().events.length())));
    ICOMMAND(inputmaps, "i", (int *which), intret((*which ? previous : recording).attempts.length()));
    ICOMMAND(inputdesync, "", (), intret(replaydesync));
    ICOMMAND(inputreplayed, "", (), intret(replayedticks));
    ICOMMAND(getclientmap, "", (), result(getclientmap()));
    static void getmapguis()
    {
        vector<char> names;
        float cx = 0, cy = 0;
        getmapguistate(names, cx, cy);
        result(names.getbuf());
    }
    COMMAND(getmapguis, "");
}
