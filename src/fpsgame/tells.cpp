// Run-level metadata for replay files: the client that played the run, the session around it,
// the player's history before it, how it was produced, the input settings and the window. None
// of it affects playback; it lets a verifier see runs that don't look like ordinary live play.

#include "game.h"
#include "sbcompat.h"
#include "inputs.h"
#include "replayio.h"
#include "blake3.h"
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#ifndef SPEEDBRATEN_COMMIT
#define SPEEDBRATEN_COMMIT "unknown"
#endif
#ifndef SPEEDBRATEN_DIRTY
#define SPEEDBRATEN_DIRTY 0
#endif

#if defined(WIN32)
#define TELLS_OS "windows"
#elif defined(__APPLE__)
#define TELLS_OS "macos"
#else
#define TELLS_OS "linux"
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
#define TELLS_ARCH "arm64"
#else
#define TELLS_ARCH "x86_64"
#endif

extern int screenw, screenh;

namespace game
{
    static const time_t sessionstart = time(NULL);
    static int runssession = 0, resets = 0;

    struct tellcounters
    {
        Uint64 startcounter;
        uint startms;
        int saves, loads, focuslosses, minimizes, fixedframe;
        long long focuslostus;
        bool harness, dethash, edit, seedforced;

        void start()
        {
            memset(this, 0, sizeof(*this));
            startms = SDL_GetTicks();
            startcounter = SDL_GetPerformanceCounter();
        }
    };
    // since the run began (whole-run replays), and since the current life began (replays of
    // a flagrun or race life)
    static tellcounters run, life;
    static bool savinglife = false;

    // settings and aids recorded when they were on at any tick the saved run kept
    static const char * const featurenames[] = { "ghost", "ghostdiff", "speedometer", "splithud", "splitshowzones", "runtimer", "thirdperson", "fullbright", "wireframe", "outline", "practicevisualizers", "slowmosp", "customspawn", "racestart", "gamespeed", "paused", "loadout", "invincible", "autojump", "boostforward" };
    enum { NUMFEATURES = sizeof(featurenames)/sizeof(featurenames[0]), FEATUREVARS = NUMFEATURES - 8 };
    enum { F_PRACTICE = 1<<(FEATUREVARS-2), F_SLOWMOSP = 1<<(FEATUREVARS-1), F_CUSTOMSPAWN = 1<<FEATUREVARS, F_RACESTART = 1<<(FEATUREVARS+1), F_GAMESPEED = 1<<(FEATUREVARS+2), F_PAUSED = 1<<(FEATUREVARS+3),
           F_LOADOUT = 1<<(FEATUREVARS+4), F_INVINCIBLE = 1<<(FEATUREVARS+5),
           F_AUTOJUMP = 1<<(FEATUREVARS+6), F_BOOSTFORWARD = 1<<(FEATUREVARS+7) };
    enum { ASSISTS = F_GAMESPEED | F_PAUSED | F_SLOWMOSP | F_PRACTICE | F_LOADOUT | F_INVINCIBLE | F_AUTOJUMP | F_BOOSTFORWARD };
    extern int fixedgameseed;
    static bool lastfocus = true, lastminimized = false;

    void tellsrunstart()
    {
        runssession++;
        run.start();
        life.start();
        lastfocus = hasfocus;
        lastminimized = minimized;
    }

    void tellslifestart() { life.start(); }

    bool tellsassisted(const inputrun &r)
    {
        const tellcounters &c = savinglife ? life : run;
        return inputrunaids(r) & ASSISTS || c.fixedframe;
    }
    // a frame's features (tellsframe) include an assist: changed game speed, pause, slow
    // motion, practice visualizers, or a fixed frame time
    bool tellsassistframe(int features) { return (features & ASSISTS) || fixedframe; }
    void tellssavinglife(bool on) { savinglife = on; }
    void tellssave() { run.saves++; life.saves++; }
    void tellsload() { run.loads++; life.loads++; }
    void tellsreset() { resets++; }
    void tellsharness() { run.harness = life.harness = true; }
    int tellsrunms() { return int(SDL_GetTicks() - run.startms); }
    long long tellsrunus() { return (long long)((SDL_GetPerformanceCounter() - run.startcounter)*1000000/SDL_GetPerformanceFrequency()); }

    static void countframe(tellcounters &c, int us, bool focuslost, bool minimizedagain)
    {
        if(focuslost) c.focuslosses++;
        if(minimizedagain) c.minimizes++;
        if(!hasfocus) c.focuslostus += us;
        if(editmode) c.edit = true;
        if(dethashactive()) c.dethash = true;
        if(fixedgameseed) c.seedforced = true;
        c.fixedframe = max(c.fixedframe, fixedframe);
    }

    int tellsframe(int us)
    {
        bool focuslost = lastfocus && !hasfocus, minimizedagain = !lastminimized && minimized;
        lastfocus = hasfocus;
        lastminimized = minimized;
        static ident *vars[FEATUREVARS];
        static bool looked = false;
        if(!looked) { loopi(FEATUREVARS) vars[i] = getident(featurenames[i]); looked = true; }
        int features = 0;
        loopi(FEATUREVARS) if(vars[i] && vars[i]->type == ID_VAR && *vars[i]->storage.i) features |= 1<<i;
        bool custom = false, race = false;
        if(spawnaidsactive(custom, race))
        {
            if(custom) features |= F_CUSTOMSPAWN;
            if(race) features |= F_RACESTART;
        }
        if(scaletime(1) != 100) features |= F_GAMESPEED;
        if(ispaused()) features |= F_PAUSED;
        extern int practiceinvincible;
        if(practicegivenheld()) features |= F_LOADOUT;
        if(practiceinvincible && !isconnected(false, false)) features |= F_INVINCIBLE;
        if(practiceautojumpon()) features |= F_AUTOJUMP;
        extern int practiceboostforward;
        if(practiceboostforward && !isconnected(false, false)) features |= F_BOOSTFORWARD;
        countframe(run, us, focuslost, minimizedagain);
        countframe(life, us, focuslost, minimizedagain);
        return features;
    }

    static bool hashpath(const char *file, uchar *out)
    {
        FILE *f = fopen(file, "rb");
        if(!f) return false;
        blake3_hasher h;
        blake3_hasher_init(&h);
        uchar buf[65536];
        for(size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) blake3_hasher_update(&h, buf, n);
        fclose(f);
        blake3_hasher_finalize(&h, out, 32);
        return true;
    }

    static bool exehash(uchar *out)
    {
        static int state = 0; // 1 hashed, 2 failed
        static uchar hash[32];
        if(!state)
        {
            char file[4096] = "";
#if defined(WIN32)
            if(!GetModuleFileNameA(NULL, file, sizeof(file))) file[0] = '\0';
#elif defined(__APPLE__)
            uint32_t size = sizeof(file);
            if(_NSGetExecutablePath(file, &size)) file[0] = '\0';
#else
            copystring(file, "/proc/self/exe", sizeof(file));
#endif
            state = file[0] && hashpath(file, hash) ? 1 : 2;
        }
        if(state != 1) return false;
        memcpy(out, hash, 32);
        return true;
    }

    // Listing the input devices takes from a few to hundreds of ms, so it happens at map loads
    // (behind the loading screen) and saved runs carry the list of the last one.
    static vector<inputdevice> knowndevices;
    static bool devicesknown = false;

    void tellsmapload()
    {
        knowndevices.setsize(0);
        listinputdevices(knowndevices);
        devicesknown = true;
        uchar hash[32];
        exehash(hash);
    }

    static void addchunk(vector<runchunk *> &out, const char *type, sbr2::kvwriter &kv)
    {
        runchunk *c = out.add(new runchunk);
        memcpy(c->type, type, sizeof(c->type));
        kv.build(c->data);
    }

    static void addsetting(sbr2::kvwriter &kv, const char *name)
    {
        ident *id = getident(name);
        if(!id) return;
        if(id->type == ID_VAR) kv.svar(name, *id->storage.i);
        else if(id->type == ID_FVAR) kv.f32(name, *id->storage.f);
    }

    static int bucket(long long v, const int *limits, int n)
    {
        int b = 0;
        while(b < n && v >= limits[b]) b++;
        return b;
    }

    static void histogram(sbr2::kvwriter &kv, const char *key, const int *counts, int n)
    {
        string s = "";
        loopi(n) concformatstring(s, "%s%d", i ? " " : "", counts[i]);
        kv.str(key, s);
    }

    // key presses, auto-repeats and holds, and mouse motion sizes over the whole run
    static void rawstatistics(const inputrun &r, sbr2::kvwriter &kv)
    {
        static const int holdlimits[7] = { 20, 40, 60, 80, 120, 200, 500 }; // ms
        static const int sizelimits[7] = { 2, 4, 8, 16, 32, 64, 128 };                           // |dx|+|dy|
        int holds[8] = { 0 }, sizes[8] = { 0 }, presses = 0, repeats = 0, motions = 0;
        long long minhold = -1;
        loopvk(r.attempts)
        {
            const vector<rawevent> &raw = r.attempts[k]->raw;
            loopv(raw)
            {
                const rawevent &e = raw[i];
                if(e.kind == rawevent::MOTION)
                {
                    motions++;
                    sizes[bucket(abs(e.dx) + abs(e.dy), sizelimits, 7)]++;
                }
                else if(e.kind == rawevent::KEYDOWN && e.flags & rawevent::BUFFERED) continue;
                else if(e.kind == rawevent::KEYDOWN && e.flags & rawevent::REPEAT) repeats++;
                else if((e.kind == rawevent::KEYDOWN && !(e.flags & rawevent::REPEAT)) || e.kind == rawevent::BUTTONDOWN)
                {
                    presses++;
                    int up = e.kind == rawevent::KEYDOWN ? int(rawevent::KEYUP) : int(rawevent::BUTTONUP);
                    for(int j = i+1; j < raw.length(); j++) if(raw[j].kind == up && raw[j].code == e.code)
                    {
                        // SDL's timestamps: the game can read a press and its release in the
                        // same poll after a stall
                        long long hold = int(raw[j].sdlms - e.sdlms);
                        holds[bucket(hold, holdlimits, 7)]++;
                        if(minhold < 0 || hold < minhold) minhold = hold;
                        break;
                    }
                }
            }
        }
        kv.var("presses", presses);
        kv.var("repeats", repeats);
        kv.svar("minholdms", minhold);
        histogram(kv, "holdhist", holds, 8);
        kv.var("motions", motions);
        histogram(kv, "motionhist", sizes, 8);
    }

    static const char * const inputsettings[] = { "sensitivity", "sensitivityscale", "mouseaccel", "invmouse", "zoomsens", "zoomaccel", "zoomautosens", "fov" };

    // version: prints (and returns) this client's version, base, commit and platform
    ICOMMAND(version, "", (),
    {
        ident *id = getident(SPEEDBRATEN_VERSIONVAR);
        const char *v = id && id->type == ID_SVAR ? *id->storage.s : "";
        const char *base = strchr(SPEEDBRATEN_CLIENT, '-');
        defformatstring(text, "speedbraten %s (%s, commit %s%s, %s-%s)", v[0] && v[0] != '<' ? v : "development build",
                        base ? base + 1 : "p1xbraten", SPEEDBRATEN_COMMIT, SPEEDBRATEN_DIRTY ? " modified" : "", TELLS_OS, TELLS_ARCH);
        conoutf("%s", text);
        result(text);
    });

    // the line naming this build at launch: its release tag, or the commit of a development build
    void launchmessage()
    {
        ident *id = getident(SPEEDBRATEN_VERSIONVAR);
        const char *v = id && id->type == ID_SVAR ? *id->storage.s : "";
        if(v[0] && v[0] != '<') conoutf("speedbraten %s", v);
        else conoutf("speedbraten development build (%s%s)", SPEEDBRATEN_COMMIT, SPEEDBRATEN_DIRTY ? ", modified" : "");
    }

    void tellsencode(const inputrun &r, const replayinfo &info, vector<runchunk *> &out)
    {
        const tellcounters &run = savinglife ? life : game::run;
        uchar hash[32];
        sbr2::kvwriter client;
        ident *version = getident(SPEEDBRATEN_VERSIONVAR);
        client.str("build", version && version->type == ID_SVAR ? *version->storage.s : "");
        client.str("commit", SPEEDBRATEN_COMMIT);
        client.boolean("dirty", SPEEDBRATEN_DIRTY != 0);
        client.str("compiler", __VERSION__);
        client.str("platform", TELLS_OS "-" TELLS_ARCH);
        client.var("simversion", info.simversion);
        string os, cpu;
        systeminfo(os, cpu);
        client.str("os", os);
        client.str("cpu", cpu);
        if(exehash(hash)) client.bytes("exehash", hash, 32);
        const char *autoexec = findfile("autoexec.cfg", "rb");
        if(fileexists(autoexec, "r") && hashpath(autoexec, hash)) client.bytes("autoexec", hash, 32);
        addchunk(out, "cLNT", client);

        sbr2::kvwriter session;
        session.var("sessionstart", (unsigned long long)sessionstart);
        session.var("sessionms", SDL_GetTicks());
        session.var("runssession", runssession);
        session.var("resets", resets);
        session.var("saves", run.saves);
        session.var("loads", run.loads);
        session.var("runms", int(SDL_GetTicks() - run.startms));
        addchunk(out, "sESS", session);

        sbr2::kvwriter history;
        vector<splittime> pb;
        vector<splitsegment> best;
        int pbms = -1;
        statssplitcompare(info.map, info.race ? "race" : info.flagrun ? "flagrun" : "sp", info.mode, info.splices > 0, "", pb, best, pbms);
        history.svar("pbms", pbms);
        long long bestsum = best.length() ? 0 : -1;
        loopv(best) bestsum += best[i].ticks * SIMTICK;
        history.svar("bestsum", bestsum);
        int count = 0, attempts = 0;
        if(statshistory(hash, count, attempts))
        {
            history.bytes("historyhead", hash, 32);
            history.var("historycount", count);
            history.var("attempts", attempts);
        }
        addchunk(out, "hIST", history);

        sbr2::kvwriter prov;
        prov.boolean("live", true);
        prov.boolean("harness", run.harness);
        prov.boolean("dethash", run.dethash);
        prov.var("fixedframe", run.fixedframe);
        prov.boolean("edit", run.edit);
        prov.boolean("seedforced", run.seedforced);
        addchunk(out, "pROV", prov);

        // features in use, and the category the run falls in
        sbr2::kvwriter features;
        int aids = inputrunaids(r);
        loopi(NUMFEATURES) features.boolean(featurenames[i], (aids & (1<<i)) != 0);
        string category;
        copystring(category, info.race ? "race" : info.flagrun ? "flagrun" : m_check(info.mode, M_CLASSICSP) ? "sp" : m_check(info.mode, M_DMSP) ? "dmsp" : "other");
        if(info.splices > 0) concatstring(category, "-segmented");
        features.str("category", category);
        addchunk(out, "fEAT", features);

        sbr2::kvwriter settings;
        loopi(sizeof(inputsettings)/sizeof(inputsettings[0])) addsetting(settings, inputsettings[i]);
        addchunk(out, "SETS", settings);

        sbr2::kvwriter window;
        window.var("focuslosses", run.focuslosses);
        window.var("focuslostms", run.focuslostus / 1000);
        window.var("minimizes", run.minimizes);
        defformatstring(resolution, "%dx%d", screenw, screenh);
        window.str("resolution", resolution);
        addsetting(window, "vsync");
        addsetting(window, "maxfps");
        addsetting(window, "fullscreen");
        addchunk(out, "wIND", window);
        out.last()->late = true;

        // input devices: var count, per device u8 kind, var vendor, var product, str transport, str name
        if(!devicesknown) tellsmapload();
        vector<inputdevice> devices;
        loopv(knowndevices) devices.add(knowndevices[i]);
        runchunk *devs = out.add(new runchunk);
        memcpy(devs->type, "dEVS", sizeof(devs->type));
        sbr2::byteswriter dw(devs->data);
        int unique = 0;
        loopv(devices)
        {
            bool dup = false;
            loopj(i) if(devices[j].kind == devices[i].kind && devices[j].vendor == devices[i].vendor && devices[j].product == devices[i].product && !strcmp(devices[j].name, devices[i].name)) { dup = true; break; }
            if(dup) devices.remove(i--);
            else unique++;
        }
        dw.var(unique);
        loopv(devices)
        {
            dw.u8(devices[i].kind);
            dw.var(devices[i].vendor);
            dw.var(devices[i].product);
            dw.str(devices[i].transport);
            dw.str(devices[i].name);
        }

        sbr2::kvwriter rawstats;
        rawstatistics(r, rawstats);
        addchunk(out, "rSTA", rawstats);
        out.last()->late = true;
    }
}
