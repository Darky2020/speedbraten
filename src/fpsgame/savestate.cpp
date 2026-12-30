// Savestates: the whole offline simulation state written to a byte buffer at a tick
// boundary (the start of begintick) and restored from it bit-exactly. The buffer is
// portable between platforms. Cosmetic state (particles, gibs' sounds, ragdolls, render and
// sound entity flags) is not part of it.

#include "game.h"
#include "inputs.h"

namespace game
{
    enum { SNAPVERSION = 1 };
    static const uint SNAPMAGIC = 0x54534253U; // "SBST"
    static const int COSMETICENTFLAGS = EF_RENDER | EF_SOUND;

    static bool mapedited = false;

    void noteworldedit() { mapedited = true; }
    bool worldedited() { return mapedited; }

    static uint snaptag(const char *s) { return uint(s[0]) | (uint(s[1])<<8) | (uint(s[2])<<16) | (uint(s[3])<<24); }

    void snapfpsent(snapio &s, fpsent &d)
    {
        s.phys(d);
        s.n(d.k_left); s.n(d.k_right); s.n(d.k_forward); s.n(d.k_backward); s.n(d.k_up); s.n(d.k_down);
        s.state(d);
        s.i(d.weight); s.i(d.lifesequence); s.i(d.respawned); s.i(d.suicided);
        s.i(d.lastpain); s.i(d.lastaction); s.i(d.lastattackgun); s.i(d.lasthitpushgun);
        s.n(d.attacking); s.i(d.lasttaunt);
        s.i(d.lastpickup); s.i(d.lastpickupmillis); s.i(d.lastbase); s.i(d.lastrepammo);
        s.i(d.flagpickup); s.i(d.tokens); s.v(d.lastcollect);
        s.i(d.frags); s.i(d.flags); s.i(d.deaths); s.i(d.totaldamage); s.i(d.totalshots); s.i(d.suicides);
        s.str(d.team, sizeof(d.team));
        s.i(d.lastnode);
    }

    // Bots are restored in place; the header makes sure the players match.
    static void snapbots(snapio &s)
    {
        loopv(players)
        {
            fpsent &d = *players[i];
            if(&d == player1) continue;
            snapfpsent(s, d);
            if(d.ai) ai::snapaiinfo(s, *d.ai);
        }
        ai::snapai(s);
    }

    static void snapentities(snapio &s)
    {
        const vector<extentity *> &ents = entities::getents();
        int n = s.count(ents.length(), ents.length());
        if(s.loading && n != ents.length()) s.ok = false;
        if(!s.ok) return;
        loopv(ents)
        {
            fpsentity &e = *(fpsentity *)ents[i];
            int type = e.type, flags = e.flags & ~COSMETICENTFLAGS;
            s.i(type);
            if(type != e.type) { s.ok = false; return; }
            s.i(flags);
            if(s.loading) e.flags = (e.flags & COSMETICENTFLAGS) | (flags & ~COSMETICENTFLAGS);
            s.i(e.triggerstate); s.i(e.lasttrigger);
        }
    }

    static void snaprng(snapio &s)
    {
        uint st[MTSTATESIZE];
        int cur = 0;
        if(!s.loading) saveMT(st, cur);
        loopi(MTSTATESIZE) s.u(st[i]);
        s.i(cur);
        if(s.loading && s.ok) loadMT(st, cur);
    }

    static void snapdynentcache(snapio &s)
    {
        vector<int> v;
        if(!s.loading && !savedynentcache(v)) v.setsize(0);
        int n = s.count(v.length(), 1<<22);
        if(s.loading) loopi(n) v.add(0);
        loopv(v) s.i(v[i]);
        if(s.loading && s.ok && !loaddynentcache(v)) s.ok = false;
    }

    static void snapscripts(snapio &s)
    {
        vector<char> b;
        if(!s.loading) savescriptstate(b);
        s.bytes(b);
        if(s.loading && s.ok && !loadscriptstate(b)) s.ok = false;
    }

    // Header fields that must match the running game; checked before any state is touched.
    static bool snapheader(snapio &s)
    {
        uint magic = SNAPMAGIC;
        int version = SNAPVERSION, mode = gamemode, ents = entities::getents().length();
        uint crc = getmapcrc();
        string map;
        copystring(map, getclientmap());
        s.u(magic); s.i(version); s.str(map, sizeof(map)); s.u(crc); s.i(mode); s.i(ents);
        // the same players and bots, with the same client numbers
        int n = s.count(players.length(), MAXCLIENTS + MAXBOTS);
        bool sameplayers = n == players.length();
        loopi(n)
        {
            int cn = !s.loading ? players[i]->clientnum : 0, ai = !s.loading && players[i]->ai ? 1 : 0;
            s.i(cn); s.i(ai);
            if(s.loading && (!sameplayers || cn != players[i]->clientnum || ai != (players[i]->ai ? 1 : 0))) sameplayers = false;
        }
        if(!s.loading) return true;
        const char *differs = !s.ok || magic != SNAPMAGIC ? "format" : version != SNAPVERSION ? "savestate version" :
                              strcmp(map, getclientmap()) ? "map" : crc != getmapcrc() ? "map version" : mode != gamemode ? "mode" :
                              ents != entities::getents().length() ? "entities" : !sameplayers ? "players or bots" : NULL;
        if(differs) conoutf(CON_ERROR, "savestate: the saved state has a different %s", differs);
        return !differs;
    }

    static void snapplayer1(snapio &s) { snapfpsent(s, *player1); }

    // In order: objects are recreated first, so that saved dynent indices resolve. Sections
    // with a reset function were added later; states saved before them restore without.
    static const struct { const char *tag; void (*snap)(snapio &); void (*absent)(snapio &); } snapsections[] =
    {
        { "MONS", snapmonsters }, { "MONF", snapmonsterfields }, { "MOVE", snapmovables },
        { "CLK ", snapgameclock }, { "RNG ", snaprng }, { "PLY ", snapplayer1 }, { "BOTS", snapbots },
        { "ENT ", snapentities }, { "SHOT", snapshots }, { "SERV", server::snapstate },
        { "MODE", snapclientmodes }, { "DYNC", snapdynentcache }, { "SCRP", snapscripts },
        { "MSGS", snapmessages }, { "RUN ", snapruntimer }, { "REC ", snaprecorder },
        { "SPWN", snapspawns, resetspawns }, { "SETX", snaplatesettings, resetlatesettings },
        { "RSPN", snaprespawn, resetrespawn }, { "SETN", snapmorelatesettings, resetmorelatesettings },
        { "SPWT", snapteamspawns, resetteamspawns }
    };

    static void snapall(snapio &s)
    {
        for(size_t i = 0; i < sizeof(snapsections)/sizeof(snapsections[0]); i++)
        {
            if(s.loading && snapsections[i].absent && !s.peektag(snaptag(snapsections[i].tag)))
            {
                snapsections[i].absent(s);
                continue;
            }
            s.tag(snaptag(snapsections[i].tag));
            snapsections[i].snap(s);
            if(!s.ok)
            {
                if(s.loading) conoutf(CON_ERROR, "savestate: could not restore section %s", snapsections[i].tag);
                return;
            }
        }
        s.tag(snaptag("END "));
    }

    static const char *snapshotrefusal()
    {
        if(!connected || multiplayer(false)) return "savestates only work offline";
        if(editmode) return "savestates do not work in edit mode";
        if(mapedited) return "savestates do not work once the map was edited";
        if(m_capture || m_collect || m_hold) return "savestates do not work in capture, collect or hold modes";
        return NULL;
    }

    static bool writesnapshot(vector<uchar> &buf)
    {
        buf.setsize(0);
        if(snapshotrefusal()) return false;
        snapio s(buf, false);
        snapheader(s);
        snapall(s);
        return true;
    }

    static bool readsnapshot(vector<uchar> &buf)
    {
        if(snapshotrefusal()) { conoutf(CON_ERROR, "savestate: %s", snapshotrefusal()); return false; }
        snapio s(buf, true);
        if(!snapheader(s)) return false;
        int oldmillis = lastmillis;
        snapall(s);
        if(!s.ok) conoutf(CON_ERROR, "savestate: the saved state is damaged; the game is now in an undefined state");
        // effects carry timestamps of the clock; after it moved they would play backwards
        else if(lastmillis != oldmillis)
        {
            clearparticles();
            cleardecals();
            cleardynlights();
            clearragdolls();
            cleardamagescreen();
        }
        return s.ok;
    }

    static uint bufdigest(const vector<uchar> &buf)
    {
        uint h = 2166136261U;
        loopv(buf) h = (h ^ buf[i]) * 16777619U;
        return h;
    }

    bool takesnapshot(vector<uchar> &buf) { return writesnapshot(buf); }
    bool restorestate(vector<uchar> &buf) { return readsnapshot(buf); }

    uint snapshotdigest()
    {
        vector<uchar> buf;
        return writesnapshot(buf) ? bufdigest(buf) : 0;
    }

    enum { SNAP_NONE = 0, SNAP_SAVE, SNAP_LOAD, SNAP_REPLAY };
    static vector<uchar> savedstate;
    static int savedtick = 0;
    static int pendingsnap = SNAP_NONE;

    const vector<uchar> &savedstatedata(int &tick) { tick = savedtick; return savedstate; }
    void setsavedstatedata(const vector<uchar> &state, int tick) { savedstate = state; savedtick = tick; }
    int snapshotversion() { return SNAPVERSION; }

    // Checks a life's saved start against the state of a fresh map start, which is what a
    // respawn puts the world back to: lifestartfresh() before the saved state is restored,
    // lifestartcompare() after. Sections that hold only clocks, counters and stats, the
    // player's own spawn point (SPWN: a life may start at a custom spawn) and the player
    // (checked field by field) are not compared byte for byte.
    static const char * const lifesameSections[] = { "MONS", "MONF", "MOVE", "ENT ", "SCRP", "SETX", "RSPN", "SETN" };
    extern uint lifeflagsdigest(), lifeshotsdigest();
    extern bool lifemessagesok();
    extern void lifemessagesfresh();
    enum { LIFESAME = sizeof(lifesameSections)/sizeof(lifesameSections[0]) };
    static uint freshsections[LIFESAME], freshflags, freshshots;
    static int freshhealth, freshmaxhealth, fresharmour, fresharmourtype, freshgun, freshammo[NUMGUNS];

    static uint sectiondigest(const char *tag)
    {
        for(size_t i = 0; i < sizeof(snapsections)/sizeof(snapsections[0]); i++) if(!strcmp(snapsections[i].tag, tag))
        {
            vector<uchar> buf;
            snapio s(buf, false);
            snapsections[i].snap(s);
            return bufdigest(buf);
        }
        return 0;
    }

    void lifestartfresh()
    {

        loopi(LIFESAME) freshsections[i] = sectiondigest(lifesameSections[i]);
        freshflags = lifeflagsdigest();
        freshshots = lifeshotsdigest();
        lifemessagesfresh();
        fpsent &d = *player1;
        freshhealth = d.health; freshmaxhealth = d.maxhealth; fresharmour = d.armour; fresharmourtype = d.armourtype; freshgun = d.gunselect;
        loopi(NUMGUNS) freshammo[i] = d.ammo[i];
    }

    // out: "ok" or the differences; checkrng: the RNG must be in the state seedMT(rngseed) gives
    void lifestartcompare(bool checkrng, uint rngseed, char *out, int outlen)
    {
        string diff = "";
        loopi(LIFESAME) if(sectiondigest(lifesameSections[i]) != freshsections[i]) { concatstring(diff, diff[0] ? "," : ""); concatstring(diff, lifesameSections[i]); }
        if(lifeflagsdigest() != freshflags) { concatstring(diff, diff[0] ? "," : ""); concatstring(diff, "flags"); }
        if(lifeshotsdigest() != freshshots) { concatstring(diff, diff[0] ? "," : ""); concatstring(diff, "shots"); }
        if(!lifemessagesok()) { concatstring(diff, diff[0] ? "," : ""); concatstring(diff, "messages"); }
        fpsent &d = *player1;
        bool spawnok = d.state == CS_ALIVE && d.health == freshhealth && d.maxhealth == freshmaxhealth && d.armour == fresharmour &&
                       d.armourtype == fresharmourtype && d.gunselect == freshgun && d.vel.iszero() && d.falling.iszero();
        loopi(NUMGUNS) if(d.ammo[i] != freshammo[i]) spawnok = false;
        if(!spawnok) { concatstring(diff, diff[0] ? "," : ""); concatstring(diff, "player"); }
        if(checkrng)
        {
            vector<uchar> saved;
            snapio keep(saved, false);
            snaprng(keep);
            uint now = sectiondigest("RNG ");
            seedMT(rngseed);
            uint want = sectiondigest("RNG ");
            snapio back(saved, true);
            snaprng(back);
            if(now != want) { concatstring(diff, diff[0] ? "," : ""); concatstring(diff, "rng"); }
        }
        copystring(out, diff[0] ? diff : "ok", outlen);
    }

    // starts a replay from a saved state: the player's own sleeps keep counting from now
    bool restorereplaystart(vector<uchar> &buf)
    {
        int oldmillis = lastmillis;
        if(!readsnapshot(buf)) return false;
        shiftusersleeps(lastmillis - oldmillis);
        return true;
    }

    static bool restoresavedstate() { return readsnapshot(savedstate); }
    static int cycleticks = 0, cyclemismatches = 0;

    void savestatemapstart()
    {
        mapedited = false;
        pendingsnap = SNAP_NONE;
        pickmapsavedstate(true);
    }

    // Harness check: save and restore the state at every tick. A run with snapcycle 1 must
    // hash exactly like the same run without it, and every restored state must save back to
    // the same bytes.
    VARF(snapcycle, 0, 0, 1, { cycleticks = cyclemismatches = 0; });

    static void cyclestate()
    {
        vector<uchar> a, b;
        if(!writesnapshot(a)) return;
        if(!readsnapshot(a)) { cyclemismatches++; return; }
        writesnapshot(b);
        cycleticks++;
        if(a.length() != b.length() || memcmp(a.getbuf(), b.getbuf(), a.length()))
        {
            if(!cyclemismatches) conoutf(CON_ERROR, "snapcycle: restored state saves differently at tick %d", inputtick());
            cyclemismatches++;
        }
    }

    // returns true if a state was saved
    bool savestatetick()
    {
        bool saved = false;
        int op = pendingsnap;
        pendingsnap = SNAP_NONE;
        if(op == SNAP_SAVE)
        {
            if(writesnapshot(savedstate)) { saved = true; savedtick = inputtick(); conoutf("state saved at tick %d (%d bytes)", inputtick(), savedstate.length()); }
            else conoutf(CON_ERROR, "%s", snapshotrefusal());
        }
        else if(op == SNAP_LOAD)
        {
            if(savedstate.empty() || !havesavedstate()) conoutf(CON_ERROR, "no saved state on this map");
            else if(inputreplayactive()) conoutf(CON_ERROR, "savestates do not work during a replay");
            else if(loadsavedstate()) { conoutf("state loaded (tick %d)", inputtick()); holdafterload(); }
            else if(snapshotrefusal()) conoutf(CON_ERROR, "%s", snapshotrefusal());
            else conoutf(CON_ERROR, "the saved state belongs to another map, mode or set of bots");
        }
        else if(op == SNAP_REPLAY)
        {
            if(savedstate.empty()) conoutf(CON_ERROR, "no saved state");
            else if(inputreplayfromstate(restoresavedstate)) conoutf("state loaded (tick %d), replaying the recorded input from there", inputtick());
            else conoutf(CON_ERROR, "could not replay from the saved state");
        }
        return saved;
    }

    void snapcycletick() { if(snapcycle) cyclestate(); }

    // Between ticks the game is at a tick boundary, so a request from a key runs at once (also
    // while the game holds after a load); scripts running inside a tick wait for the next one.
    static void requestsnap(int op)
    {
        pendingsnap = op;
        runstateopsnow();
    }
    ICOMMAND(savestate, "", (), requestsnap(SNAP_SAVE));
    ICOMMAND(loadstate, "", (), requestsnap(SNAP_LOAD));
    void requestloadstate() { requestsnap(SNAP_LOAD); }
    // harness: rewinds to the saved state and replays the current recording from it
    ICOMMAND(loadstatereplay, "", (), pendingsnap = SNAP_REPLAY);
    void snapcyclereport()
    {
        if(snapcycle) conoutf("snapcycle: %d ticks saved and restored, %d mismatches", cycleticks, cyclemismatches);
    }
    ICOMMAND(snapdigest, "", (),
    {
        defformatstring(res, "%08x", snapshotdigest());
        result(res);
    });
}
