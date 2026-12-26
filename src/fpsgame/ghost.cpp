// PB ghost: while a run is timed, player1's path is sampled on the run timer's clock and saved
// with the run's replay when it finishes. The ghost of the PB replay (or one picked by hand) is
// drawn at the live run time. The ghost is not a game entity; it never touches the simulation.

#include "game.h"
#include "inputs.h"

namespace game
{
    VARP(ghost, 0, 1, 1);     // draw the ghost
    VARP(ghostidle, 0, 0, 1); // flagruns: also while the run timer is stopped (before the run starts, after the finish)
    VARP(ghostdiff, 0, 1, 1); // show the live time difference to it
    VARP(ghostdiffwindow, 1, 30, 600); // seconds of the ghost's path searched either side of the run time
    VARP(ghostdiffsmooth, 0, 100, 2000); // ms of real time the shown difference is averaged over
    VARP(ghostsegpb, 0, 0, 1);
    FVARP(ghostalpha, 0.1f, 0.4f, 1);

    enum { SAMPLETICKS = 2 };
    static const float GHOSTHIDEDIST = 8, GHOSTFADEDIST = 16;

    // the current run's samples, with the index of the chained map each was taken on
    static vector<ghostsample> live;
    static vector<int> livemaps;

    // Every sample of the session, linked to the one before it on its path: a state remembers its path's
    // last node, so loading it after a restart brings back the path that led to it.
    struct pathnode { ghostsample s; int map, parent; };
    static vector<pathnode> pathnodes;
    static vector<int> livenodes; // the node of each live sample
    static int pathgen = 0;       // bumped when the nodes start over; older states keep no path
    enum { MAXPATHNODES = 1<<19 };

    static int addpathnode(const ghostsample &s, int map, int parent)
    {
        pathnode &n = pathnodes.add();
        n.s = s;
        n.map = map;
        n.parent = parent;
        return pathnodes.length()-1;
    }

    void ghostpathmark(int &node, int &gen)
    {
        node = livenodes.length() ? livenodes.last() : -1;
        gen = pathgen;
    }

    void ghostpathrestore(int node, int gen)
    {
        if(gen != pathgen || !pathnodes.inrange(node)) return;
        vector<int> chain;
        for(int n = node; n >= 0; n = pathnodes[n].parent) chain.add(n);
        live.setsize(0);
        livemaps.setsize(0);
        livenodes.setsize(0);
        loopvrev(chain)
        {
            live.add(pathnodes[chain[i]].s);
            livemaps.add(pathnodes[chain[i]].map);
            livenodes.add(chain[i]);
        }
    }

    void ghostattach(inputrun &run)
    {
        loopv(run.attempts) run.attempts[i]->trace.setsize(0);
        loopv(live) if(run.attempts.inrange(livemaps[i])) run.attempts[livemaps[i]]->trace.add(live[i]);
    }

    void sampleplayer(ghostsample &g, int tick)
    {
        g.tick = tick;
        g.o = player1->o;
        g.yaw = player1->yaw;
        g.pitch = player1->pitch;
        g.flags = ((player1->move+1) << ghostsample::MOVESHIFT) | ((player1->strafe+1) << ghostsample::STRAFESHIFT) |
                  (player1->inwater ? ghostsample::INWATER : 0) | (player1->timeinair > 100 ? ghostsample::INAIR : 0) |
                  (player1->lastaction > lastmillis - SAMPLETICKS*SIMTICK ? ghostsample::ATTACK : 0) |
                  (player1->gunselect << ghostsample::GUNSHIFT);
    }

    static void recordsample()
    {
        bool running;
        int t = runtimerticks(running);
        if(!running || player1->state != CS_ALIVE || t % SAMPLETICKS) return;
        // a state load or a new run moves the clock back
        while(live.length() && live.last().tick >= t) { live.pop(); livemaps.pop(); livenodes.pop(); }
        sampleplayer(live.add(), t);
        livemaps.add(inputattemptindex());
        if(pathnodes.length() >= MAXPATHNODES)
        {
            pathnodes.setsize(0);
            pathgen++;
            loopv(livenodes) livenodes[i] = addpathnode(live[i], livemaps[i], i ? livenodes[i-1] : -1);
        }
        livenodes.add(addpathnode(live.last(), livemaps.last(), livenodes.length() ? livenodes.last() : -1));
    }

    // the ghost being shown: every attempt's samples in run order, and the map of each
    static inputrun ghostrun;
    static string ghostfile = "", ghostkey = "", ghostlabel = "";
    static bool ghostisreplay = false; // chosen by file rather than being a PB
    static int ghostruntime = -1;
    static vector<ghostsample> samples;
    static vector<int> samplemaps;

    // a replay, or a legacy record's ghost (.sbg)
    static bool readghostfile(const char *file, inputrun &run, replayinfo &info)
    {
        int len = strlen(file), side = 0;
        if(len > 4 && !strcasecmp(file + len - 4, ".sbg")) return readlegacyghost(file, run, info, side);
        return readreplay(file, &run, info);
    }

    static bool loadghost(const char *file)
    {
        if(!strcmp(file, ghostfile)) return samples.length() > 0;
        copystring(ghostfile, file);
        samples.setsize(0);
        samplemaps.setsize(0);
        ghostrun.clear();
        replayinfo info;
        ghostruntime = -1;
        if(!file[0] || !readghostfile(file, ghostrun, info)) return false;
        ghostruntime = info.finished ? info.runtime : -1;
        loopvk(ghostrun.attempts) loopv(ghostrun.attempts[k]->trace)
        {
            samples.add(ghostrun.attempts[k]->trace[i]);
            samplemaps.add(k);
        }
        return samples.length() > 0;
    }

    static void clearghost()
    {
        ghostfile[0] = '\0';
        samples.setsize(0);
        samplemaps.setsize(0);
        ghostrun.clear();
    }

    // Picks the ghost again whenever the run, its category or the statistics change: the replay
    // chosen for the map, kind and mode, else the PB (the segmented PB in a segmented run, with
    // ghostsegpb, or when chosen).
    static void chooseghost()
    {
        const inputattempt *first = inputrunfirst();
        const char *kind = runtimerkindname();
        if(!first || !kind) { ghostkey[0] = '\0'; clearghost(); return; }
        bool segmented = inputsplicecount() > 0;
        int side = runtimerflagside();
        defformatstring(key, "%s %s %d %d %d %d %d", first->map, kind, first->mode, segmented ? 1 : 0, ghostsegpb, side, statsversion());
        if(!strcmp(key, ghostkey)) return;
        copystring(ghostkey, key);
        string source = "pb", file = "", label = "";
        statsghostchoice(first->map, kind, first->mode, source, file, label);
        ghostisreplay = false;
        if(!strcmp(source, "file") && loadghost(file))
        {
            copystring(ghostlabel, label[0] ? label : "ghost");
            ghostisreplay = true;
            return;
        }
        bool seg = segmented || ghostsegpb || !strcmp(source, "segpb");
        int found = side;
        if(!statspbreplay(first->map, kind, first->mode, seg, found, file))
        {
            found = side;
            if(!statspbreplay(first->map, kind, first->mode, !seg, found, file)) { clearghost(); return; }
            seg = !seg;
        }
        loadghost(file);
        // a run picked for the flag of this run is that flag's best, which is called the flag's
        // PB only when the map's PB is faster (from the other flag)
        bool flagbest = false;
        if(side && found == side)
        {
            runsummary summary;
            statsrunsummary(first->map, kind, first->mode, seg, summary);
            int best = statssidebest(first->map, kind, first->mode, seg, side);
            flagbest = best >= 0 && summary.pb >= 0 && best > summary.pb;
        }
        copystring(ghostlabel, label[0] ? label : seg ? (flagbest ? "flag seg PB" : "seg PB") : (flagbest ? "flag PB" : "PB"));
    }

    const char *ghostname() { return ghostlabel; }

    // whether the replay being watched is the ghost's own file
    static bool watchingghost()
    {
        const char *watched = inputwatchedfile();
        return watched[0] && ghostfile[0] && !strcmp(watched, ghostfile);
    }

    bool ghostchosenreplay(const char *&file, const vector<ghostsample> *&s, const vector<int> *&maps, int &runtime)
    {
        if(!ghostisreplay || samples.empty() || watchingghost()) return false;
        file = ghostfile;
        s = &samples;
        maps = &samplemaps;
        runtime = ghostruntime;
        return true;
    }

    // the sample of a path at run tick t on chained map `map`, interpolated; false if none
    static bool sampleat(const vector<ghostsample> &samples, const vector<int> &samplemaps, int map, int t, ghostsample &out)
    {
        if(samples.empty()) return false;
        int lo = 0, hi = samples.length();
        while(hi - lo > 1)
        {
            int mid = (lo + hi) / 2;
            if(samples[mid].tick <= t) lo = mid; else hi = mid;
        }
        if(samplemaps[lo] != map)
        {
            // before this map's first sample: wait there
            int first = -1;
            loopv(samplemaps) if(samplemaps[i] == map) { first = i; break; }
            if(first < 0) return false;
            lo = first;
        }
        out = samples[lo];
        if(lo + 1 < samples.length() && samplemaps[lo+1] == map && samples[lo].tick < t && samples[lo+1].tick > samples[lo].tick)
        {
            const ghostsample &next = samples[lo+1];
            float f = clamp(float(t - samples[lo].tick) / (next.tick - samples[lo].tick), 0.0f, 1.0f);
            out.o.lerp(samples[lo].o, next.o, f);
            float dyaw = next.yaw - samples[lo].yaw;
            if(dyaw > 180) dyaw -= 360; else if(dyaw < -180) dyaw += 360;
            out.yaw = samples[lo].yaw + dyaw*f;
            out.pitch = samples[lo].pitch + (next.pitch - samples[lo].pitch)*f;
        }
        return true;
    }

    // the ghost's sample at run tick t on the current map
    static bool ghostat(int t, ghostsample &out)
    {
        int map = inputattemptindex();
        if(!ghostrun.attempts.inrange(map) || strcmp(ghostrun.attempts[map]->map, getclientmap())) return false;
        return sampleat(samples, samplemaps, map, t, out);
    }

    static bool currentghost(ghostsample &g)
    {
        if(!ghost || !connected || !runtimerkindname() || watchingghost()) return false;
        bool running;
        int t = runtimerticks(running);
        if(!running && !ghostidle && !strcmp(runtimerkindname(), "flagrun")) return false;
        return ghostat(running || t > 0 ? t : 0, g);
    }

    static const float DELTARANGE = 64; // farther from the ghost's path than this: no delta
    // Within GOALFAR of touching the flag a flagrun is scored at, the difference moves toward the
    // time at which the ghost was as far from touching it, fully at GOALNEAR: near the flag the
    // nearest point on the ghost's path says little when the run approaches it on another line.
    // The zone shrinks to the distances the ghost passed only once (a route can pass under the
    // flag and come back to it), and the run has to be on the ghost's final approach.
    static const float GOALFAR = 160, GOALNEAR = 64, GOALMIN = 24, GOALRADIUS = 16;

    extern bool runtimertakenflag(vec &loc);

    // the flag the ghost finished at and how far each of its samples was from touching it
    struct ghostgoal
    {
        string file;
        int map;
        bool valid;
        vec loc;
        vector<float> left;
        float zone; // the farthest from the flag the goal is used at
        int enter; // the ghost's tick when it entered the zone for the last time
        ghostgoal() : map(-1), valid(false), zone(0), enter(0) { file[0] = '\0'; }
    };
    static ghostgoal goal;

    static void setupgoal(int map)
    {
        if(goal.map == map && !strcmp(goal.file, ghostfile)) return;
        copystring(goal.file, ghostfile);
        goal.map = map;
        goal.valid = false;
        goal.left.setsize(0);
        vec taken;
        if(ghostruntime < 0 || strcmp(runtimerkindname(), "flagrun") || !runtimertakenflag(taken)) return;
        int last = -1;
        loopv(samples) if(samplemaps[i] == map) last = i;
        if(last < 0) return;
        vec end = vec(samples[last].o).subz(player1->eyeheight);
        const vector<extentity *> &ents = entities::getents();
        float best = GOALRADIUS + 8;
        loopv(ents)
        {
            const extentity &e = *ents[i];
            if(e.type != FLAG || e.attr2 < 1 || e.attr2 > 2 || e.o.dist(taken) < GOALRADIUS) continue;
            float d = e.o.dist(end);
            if(d < best) { best = d; goal.loc = e.o; goal.valid = true; }
        }
        if(!goal.valid) return;
        loopv(samples) goal.left.add(samplemaps[i] == map ? vec(samples[i].o).subz(player1->eyeheight).dist(goal.loc) - GOALRADIUS : -1);
        int finish = ghostruntime/SIMTICK;
        float farthest = min(goal.left[last], 0.0f);
        goal.zone = GOALFAR;
        for(int i = last; i >= 0; i--) if(samplemaps[i] == map && samples[i].tick <= finish)
        {
            if(farthest > goal.left[i] + 2) goal.zone = min(goal.zone, goal.left[i]);
            farthest = max(farthest, goal.left[i]);
        }
        goal.enter = 0;
        for(int i = last; i >= 0; i--) if(samplemaps[i] == map && goal.left[i] >= goal.zone) { goal.enter = samples[i].tick; break; }
        if(goal.zone < GOALMIN) goal.valid = false;
    }

    // the latest ghost tick at which it was at least left from touching the flag; -1 if none
    static float goaltick(int map, float left)
    {
        int finish = ghostruntime/SIMTICK, nexttick = finish;
        float nextleft = 0;
        for(int i = samples.length()-1; i >= 0; i--)
        {
            if(samplemaps[i] != map || samples[i].tick > finish) continue;
            if(goal.left[i] >= left)
            {
                float f = goal.left[i] > nextleft ? clamp((goal.left[i] - left) / (goal.left[i] - nextleft), 0.0f, 1.0f) : 0;
                return samples[i].tick + f*(nexttick - samples[i].tick);
            }
            nextleft = goal.left[i];
            nexttick = samples[i].tick;
        }
        return -1;
    }

    static float goalweight = 0;

    // How far behind the ghost the player is, in ticks (negative: ahead): the run time minus
    // the time at which the ghost passed the point of its path closest to the player. Taken at
    // the end of a tick, where player1 is at its simulated position.
    static bool computedelta(int &delta)
    {
        if(!ghostdiff || samples.empty() || !runtimerkindname() || watchingghost()) return false;
        bool running;
        int t = runtimerticks(running);
        if(!running) return false;
        int map = inputattemptindex(), window = ghostdiffwindow*1000/SIMTICK;
        vec p = player1->o;
        float bestdist = DELTARANGE;
        int bestt = -1;
        loopv(samples)
        {
            if(samplemaps[i] != map || samples[i].tick < t - window) continue;
            if(samples[i].tick > t + window) break;
            const ghostsample &a = samples[i];
            if(i + 1 < samples.length() && samplemaps[i+1] == map)
            {
                const ghostsample &b = samples[i+1];
                vec ab = vec(b.o).sub(a.o);
                float len2 = ab.squaredlen(), f = len2 > 0 ? clamp(vec(p).sub(a.o).dot(ab) / len2, 0.0f, 1.0f) : 0;
                float dist = vec(ab).mul(f).add(a.o).dist(p);
                if(dist < bestdist) { bestdist = dist; bestt = a.tick + int(f*(b.tick - a.tick) + 0.5f); }
            }
            else if(a.o.dist(p) < bestdist) { bestdist = a.o.dist(p); bestt = a.tick; }
        }
        goalweight = 0;
        setupgoal(map);
        if(goal.valid && bestt >= goal.enter - 2*SAMPLETICKS)
        {
            float left = vec(p).subz(player1->eyeheight).dist(goal.loc) - GOALRADIUS,
                  nearzone = min(GOALNEAR, goal.zone*0.4f),
                  w = clamp((goal.zone - left) / (goal.zone - nearzone), 0.0f, 1.0f),
                  gt = w > 0 ? goaltick(map, left) : -1;
            if(gt >= 0)
            {
                goalweight = w;
                float nearest = t - bestt;
                delta = int(floorf(nearest + (t - gt - nearest)*w + 0.5f));
                return true;
            }
        }
        if(bestt < 0) return false;
        delta = t - bestt;
        return true;
    }

    static int lastdelta = 0;
    static bool havedelta = false;

    // The difference can swing by a few ticks from one tick to the next; it is shown as an
    // exponential average over ghostdiffsmooth ms that snaps to big changes such as a state load.
    // The average shortens toward the flag so that the last difference shown is the raw one.
    bool ghostdelta(int &delta)
    {
        static float shown = 0;
        static int lastmillis = 0;
        static bool valid = false;
        if(!havedelta || !ghostdiff) { valid = false; return false; }
        int dt = totalmillis - lastmillis;
        lastmillis = totalmillis;
        if(!valid || ghostdiffsmooth <= 0 || dt < 0 || dt > 1000 || fabs(lastdelta - shown) > 50) shown = lastdelta;
        else if(goalweight >= 1) shown = lastdelta;
        else shown += (lastdelta - shown) * (1 - expf(-dt / (ghostdiffsmooth*(1 - goalweight))));
        valid = true;
        delta = int(floorf(shown + 0.5f));
        return true;
    }

    static void checkblob();

    void ghosttick()
    {
        if(inputrecordinglive()) recordsample();
        checkblob();
        chooseghost();
        havedelta = computedelta(lastdelta);
    }

    static fpsent *ghostent = NULL;

    // draws a ghost sample on d; false if the camera is too close to see it
    static bool drawghost(fpsent &d, const ghostsample &g, float maxalpha, const char *label, int labelcolour, bool mainpass, int team = 0)
    {
        // fades out as the camera gets inside it
        float alpha = maxalpha * clamp((camera1->o.dist(g.o) - GHOSTHIDEDIST) / GHOSTFADEDIST, 0.0f, 1.0f);
        if(alpha <= 0) return false;
        // a map start or a state load moves the clock back; animation blending from timestamps
        // in the future would extrapolate the mesh
        if(lastmillis < d.lastrendered || lastmillis < d.lastaction)
        {
            loopi(MAXANIMPARTS) d.animinterp[i].reset();
            d.lastrendered = 0;
            d.lastaction = 0;
        }
        d.o = g.o;
        d.yaw = g.yaw;
        d.pitch = g.pitch;
        d.move = ((g.flags >> ghostsample::MOVESHIFT) & 3) - 1;
        d.strafe = ((g.flags >> ghostsample::STRAFESHIFT) & 3) - 1;
        d.inwater = g.flags & ghostsample::INWATER ? 1 : 0;
        d.timeinair = g.flags & ghostsample::INAIR ? 200 : 0;
        d.physstate = g.flags & ghostsample::INAIR ? PHYS_FALL : PHYS_FLOOR;
        d.gunselect = clamp(g.flags >> ghostsample::GUNSHIFT, 0, int(GUN_PISTOL));
        if(g.flags & ghostsample::ATTACK) { d.lastaction = lastmillis; d.lastattackgun = d.gunselect; }
        d.state = CS_ALIVE;
        d.lastpain = 0;
        d.armour = 0;
        renderplayer(&d, getplayermodelinfo(player1), team, alpha, mainpass);
        if(mainpass && label[0]) particle_textcopy(d.abovehead(), label, PART_TEXT, 1, labelcolour, 2.0f);
        return true;
    }

    // Lobby ghosts: the other lobby members on this map where they are now, from the samples the
    // hub passes on, drawn LOBBYGHOSTDELAY ms behind the newest so they move smoothly.
    VARP(lobbyghosts, 0, 1, 1);
    FVARP(lobbyghostalpha, 0.1f, 0.4f, 1);
    enum { LOBBYGHOSTDELAY = 100, LOBBYGHOSTTIMEOUT = 1000, LOBBYGHOSTKEEP = 16 };

    struct lobbyghost
    {
        uint id;
        string name;
        vector<ghostsample> got; // tick holds the totalmillis it arrived at
        fpsent *ent;

        lobbyghost() : id(0), ent(NULL) { name[0] = '\0'; }
        ~lobbyghost() { DELETEP(ent); }
    };
    static vector<lobbyghost *> lobbyghostlist;

    void lobbyghostsample(uint id, const char *name, const ghostsample &s)
    {
        lobbyghost *l = NULL;
        loopv(lobbyghostlist) if(lobbyghostlist[i]->id == id) { l = lobbyghostlist[i]; break; }
        if(!l) { l = lobbyghostlist.add(new lobbyghost); l->id = id; }
        copystring(l->name, name);
        ghostsample &g = l->got.add(s);
        g.tick = totalmillis;
        while(l->got.length() > LOBBYGHOSTKEEP) l->got.remove(0);
    }

    void lobbyghostsclear() { lobbyghostlist.deletecontents(); }
    ICOMMAND(lobbyghostcount, "", (), intret(lobbyghostlist.length()));
    ICOMMAND(lobbyghostpos, "i", (int *n), { if(lobbyghostlist.inrange(*n) && lobbyghostlist[*n]->got.length()) { const vec &o = lobbyghostlist[*n]->got.last().o; defformatstring(s, "%.1f %.1f %.1f", o.x, o.y, o.z); result(s); } });

    // where a lobby ghost is drawn now, interpolated
    static bool lobbyghostat(const lobbyghost &l, ghostsample &out)
    {
        int t = totalmillis - LOBBYGHOSTDELAY;
        const vector<ghostsample> &got = l.got;
        if(got.empty()) return false;
        int i = 0;
        while(i + 1 < got.length() && got[i+1].tick <= t) i++;
        out = got[i];
        if(i + 1 < got.length() && got[i].tick < t)
        {
            const ghostsample &next = got[i+1];
            float f = clamp(float(t - got[i].tick) / max(next.tick - got[i].tick, 1), 0.0f, 1.0f);
            out.o.lerp(got[i].o, next.o, f);
            float dyaw = next.yaw - got[i].yaw;
            if(dyaw > 180) dyaw -= 360; else if(dyaw < -180) dyaw += 360;
            out.yaw = got[i].yaw + dyaw*f;
            out.pitch = got[i].pitch + (next.pitch - got[i].pitch)*f;
        }
        return true;
    }

    static void renderlobbyghosts(bool mainpass)
    {
        loopvrev(lobbyghostlist) if(totalmillis - lobbyghostlist[i]->got.last().tick > LOBBYGHOSTTIMEOUT) delete lobbyghostlist.remove(i);
        if(!lobbyghosts || hubdonotdisturb() || !connected) return;
        loopv(lobbyghostlist)
        {
            lobbyghost &l = *lobbyghostlist[i];
            ghostsample g;
            if(!lobbyghostat(l, g)) continue;
            if(!l.ent) l.ent = new fpsent;
            drawghost(*l.ent, g, lobbyghostalpha, l.name, 0xFFC040, mainpass);
        }
    }

    // Run blob: several finished runs of one map watched together. The fastest is the replay
    // being watched; the others are drawn as ghosts on its run clock until another replay is
    // watched or the viewer is left.
    enum { BLOBMAX = 200 };
    struct blobmap { string name; };
    struct blobrun
    {
        string file;
        int runtime;
        vector<ghostsample> samples;
        vector<int> samplemaps;
        vector<blobmap> maps; // map name of each chained attempt
        fpsent *ent;
        blobrun() : runtime(0), ent(NULL) { file[0] = '\0'; }
        ~blobrun() { DELETEP(ent); }
    };
    static vector<blobrun *> blob;
    static string blobfile = ""; // the watched replay the blob belongs to
    // after the watched run finishes the slower runs go on, on the replay viewer's clock, which
    // keeps counting once the replay ends and holds the simulation
    static int blobfinish = -1;
    static float blobfinishclock = 0;

    static void checkblob()
    {
        if(blob.length() && (!replayviewon() || strcmp(inputwatchedfile(), blobfile))) blob.deletecontents();
    }

    static bool blobactive() { checkblob(); return blob.length() > 0; }

    // a finished replay's path; NULL if it can't be read or has none
    static blobrun *loadblobrun(const char *file)
    {
        inputrun run;
        replayinfo info;
        if(!readreplay(file, &run, info) || !info.finished || run.attempts.empty()) return NULL;
        blobrun *b = new blobrun;
        copystring(b->file, file);
        b->runtime = info.runtime;
        loopvk(run.attempts)
        {
            copystring(b->maps.add().name, run.attempts[k]->map);
            loopv(run.attempts[k]->trace)
            {
                b->samples.add(run.attempts[k]->trace[i]);
                b->samplemaps.add(k);
            }
        }
        if(b->samples.empty()) DELETEP(b);
        return b;
    }

    static bool blobrunfaster(const blobrun *a, const blobrun *b) { return a->runtime < b->runtime; }

    // watches the fastest of the files and draws the others with it; runs that are unfinished or
    // start on another map than the fastest are left out
    void blobwatch(const vector<const char *> &files)
    {
        if(multiplayer(false)) return;
        vector<blobrun *> runs;
        int skipped = 0;
        loopv(files)
        {
            blobrun *b = loadblobrun(files[i]);
            if(b) runs.add(b); else skipped++;
        }
        if(runs.empty()) { conoutf(CON_ERROR, "no finished runs to watch"); return; }
        runs.sort(blobrunfaster);
        loopvrev(runs) if(strcmp(runs[i]->maps[0].name, runs[0]->maps[0].name)) { delete runs.remove(i); skipped++; }
        while(runs.length() > BLOBMAX) { delete runs.pop(); skipped++; }
        inputrun run;
        replayinfo info;
        if(!readreplay(runs[0]->file, &run, info)) { conoutf(CON_ERROR, "could not read %s", runs[0]->file); runs.deletecontents(); return; }
        viewinputrun(run, runs[0]->file);
        blob.deletecontents();
        copystring(blobfile, runs[0]->file);
        delete runs.remove(0);
        loopv(runs) blob.add(runs[i]);
        if(skipped) conoutf("%d %s left out (unfinished, another map or over %d)", skipped, skipped == 1 ? "run" : "runs", int(BLOBMAX));
    }

    // blobwatch [file1 file2 ..]
    ICOMMAND(blobwatch, "s", (char *list),
    {
        defformatstring(cmd, "blobwatch %s", escapestring(list));
        if(leaveservertowatch(cmd)) return;
        vector<char *> names;
        explodelist(list, names);
        vector<const char *> files;
        loopv(names) files.add(names[i]);
        blobwatch(files);
        names.deletearrays();
    });
    ICOMMAND(blobcount, "", (), intret(blobactive() ? blob.length() + 1 : 0));

    static int blobtick()
    {
        bool running;
        int t = runtimerticks(running);
        if(!runtimerfinished()) { blobfinish = -1; return running || t > 0 ? t : 0; }
        if(t != blobfinish) { blobfinish = t; blobfinishclock = replayviewclock(); }
        return t + max(int(replayviewclock() - blobfinishclock), 0);
    }

    static void renderblob(bool mainpass)
    {
        if(!blobactive()) return;
        static int t = 0;
        if(mainpass) t = blobtick();
        int map = inputattemptindex();
        loopv(blob)
        {
            blobrun &b = *blob[i];
            if(!b.maps.inrange(map) || strcmp(b.maps[map].name, getclientmap())) continue;
            ghostsample g;
            if(!sampleat(b.samples, b.samplemaps, map, t, g)) continue;
            if(!b.ent) b.ent = new fpsent;
            drawghost(*b.ent, g, 1, "", 0, mainpass, 2); // red team skin: the watched run is drawn blue or plain
        }
    }

    void renderghost(bool mainpass)
    {
        if(mainpass) renderflagboards();
        renderlobbyghosts(mainpass);
        if(blobactive()) { renderblob(mainpass); return; }
        ghostsample g;
        if(!currentghost(g)) return;
        if(!ghostent) ghostent = new fpsent;
        drawghost(*ghostent, g, ghostalpha, ghostlabel, 0x80FFFF, mainpass);
    }

    static const char *replaykindof(const replayinfo &info) { return info.race ? "race" : info.flagrun ? "flagrun" : "sp"; }

    // ghostrace file [label]: races that replay on its map, kind and mode from now on
    static void ghostrace(const char *file, const char *label)
    {
        inputrun run;
        replayinfo info;
        if(!readghostfile(file, run, info)) { conoutf(CON_ERROR, "could not read %s", file); return; }
        bool path = false;
        loopv(run.attempts) if(run.attempts[i]->trace.length()) path = true;
        if(!path) { conoutf(CON_ERROR, "%s has no ghost path: only replays made with speedbraten v0.1.0 or later can be ghosts", file); return; }
        string name;
        if(label[0]) copystring(name, label);
        else if(info.finished) formatstring(name, "%s %d:%02d.%03d", info.player, info.runtime/60000, (info.runtime/1000)%60, info.runtime%1000);
        else copystring(name, info.player);
        statssetghost(info.map, replaykindof(info), info.mode, "file", file, name);
        conoutf("ghost on %s (%s): %s", info.map, server::modename(info.mode, "?"), name);
    }
    ICOMMAND(ghostrace, "ss", (char *file, char *label), ghostrace(file, label));
    ICOMMAND(ghostuse, "s", (char *file), ghostrace(file, ""));

    // the current run's category, for the commands below
    static bool currentcategory(const char *&map, const char *&kind, int &mode)
    {
        if(!connected) return false;
        const inputattempt *first = inputrunfirst();
        kind = runtimerkindname();
        if(!first || !kind) return false;
        map = first->map;
        mode = first->mode;
        return true;
    }

    // ghostsource pb|segpb [map kind mode]: races the PB or the segmented PB on the current map
    // and mode, or on the one given
    static void ghostsource(const char *source, const char *map, const char *kind, int mode)
    {
        if(!map[0] && !currentcategory(map, kind, mode)) { conoutf(CON_ERROR, "ghostsource: start a run on the map first"); return; }
        statssetghost(map, kind, mode, !strcmp(source, "segpb") ? "segpb" : "pb", NULL, NULL);
    }
    ICOMMAND(ghostsource, "sssi", (char *source, char *map, char *kind, int *mode), ghostsource(source, map, kind, *mode));

    // ghostlabel text: renames the ghost of the current map and mode ("" for the default)
    static void setghostlabel(const char *label)
    {
        const char *map, *kind;
        int mode;
        if(!currentcategory(map, kind, mode)) { conoutf(CON_ERROR, "ghostlabel: start a run on the map first"); return; }
        string source = "pb", file = "", old = "";
        statsghostchoice(map, kind, mode, source, file, old);
        statssetghost(map, kind, mode, source, file, label);
    }
    ICOMMAND(ghostlabel, "s", (char *label), setghostlabel(label));

    // ghostchoice field: source, file or label of the current map and mode's ghost, and name
    // (the label shown)
    static void ghostchoicefield(const char *field)
    {
        const char *map, *kind;
        int mode;
        string source = "pb", file = "", label = "";
        if(!currentcategory(map, kind, mode)) { result(""); return; }
        statsghostchoice(map, kind, mode, source, file, label);
        if(!strcmp(field, "source")) result(source);
        else if(!strcmp(field, "file")) result(file);
        else if(!strcmp(field, "label")) result(label);
        else if(!strcmp(field, "name")) result(ghostlabel);
        else result("");
    }
    ICOMMAND(ghostchoice, "s", (char *field), ghostchoicefield(field));

    // harness: the ghost's sample count and its position now
    ICOMMAND(ghostinfo, "", (),
    {
        ghostsample g;
        if(!currentghost(g)) { defformatstring(res, "samples=%d none", samples.length()); result(res); return; }
        defformatstring(res, "samples=%d pos=%.3f %.3f %.3f animswitch=%d rendered=%d now=%d", samples.length(), g.o.x, g.o.y, g.o.z,
                        ghostent ? ghostent->animinterp[0].lastswitch : -1, ghostent ? ghostent->lastrendered : -1, lastmillis);
        result(res);
    });
}
