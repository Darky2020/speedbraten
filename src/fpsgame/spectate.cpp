// Spectating another player's witnessed run through the hub: the hub sends the run's replay
// file as its segments close (SPECRUN, SPECDATA), and the run is played back from that growing
// file as the witness's live re-simulation does it. Playback holds the simulation when it needs
// a tick the file doesn't have yet, and plays faster while it is far behind.

#include "game.h"
#include "inputs.h"

namespace game
{
    // views from the hub have segments of this many ticks in every mode
    enum { VIEWSEGMENT = 200 };

    static uint spectarget = 0, specrun = 0;
    static bool specstarted = false, specchained = false;
    static bool specwaiting = false; // the spectated player stopped playing; the next run comes on its own
    static int specbytes = 0, specparsed = 0, specknown = 0;
    // A new view on the map being played that starts from a saved state replaces the playing
    // one in place once that one is played out, up to oldknown, without a map load.
    static bool specswitch = false;
    static int oldknown = 0;
    static int switchtick = -1; // where the new view starts, once its file has arrived; -1 before
    static string specmap = "", speckind = "";
    static int specmode = 0;
    static string specname = "";
    static string returnmap = "", returnkind = "";
    static int returnmode = 0;
    static const char *specfile = "spectate.sbr";

    bool spectating() { return spectarget != 0; }
    uint spectatingid() { return spectarget; }
    const char *spectatingname() { return specname; }
    // before the spectated player's first run, and while they aren't playing one
    bool spectatewaiting() { return spectarget && (specwaiting || !specrun); }
    void spectaterename(const char *name) { copystring(specname, name); }

    void spectatewait()
    {
        if(!spectarget || specwaiting) return;
        specwaiting = true;
        conoutf("\f2%s stopped playing: waiting for their next run", specname);
    }

    // the tick playback may run up to: the file's known tick, or while a new view waits to replace
    // the playing one, where the new view starts (a gap or a rewind otherwise) unless the old one
    // ends before that
    static int playablelimit()
    {
        if(!specswitch) return specknown;
        return switchtick >= 0 ? min(oldknown, switchtick) : oldknown;
    }

    // the simulation waits for the file to catch up with playback
    bool spectatehold() { return spectarget && specstarted && inputreplayneeds(playablelimit()); }

    // Far behind (a spectator who just joined), playback adds as many ticks a frame as fit in
    // CATCHUPFRAMEUS of the frame's time, adapting to how long the frames take.
    enum { CATCHUPFRAMEUS = 30000, CATCHUPMINTICKS = 4, CATCHUPMAXTICKS = 20000 };
    static int catchupticks = CATCHUPMINTICKS;

    // once per frame, with the time the last one took
    void spectateframe(int us)
    {
        int behind = spectarget && specstarted && inputreplayactive() ? playablelimit() - inputtick() : 0;
        if(behind <= 2*VIEWSEGMENT) { catchupticks = CATCHUPMINTICKS; return; }
        catchupticks = us < CATCHUPFRAMEUS ? min(catchupticks*2, int(CATCHUPMAXTICKS)) : max(catchupticks/2, int(CATCHUPMINTICKS));
        simfastforward(min(catchupticks, behind - VIEWSEGMENT)*SIMTICK);
    }

    // seconds of play the spectator is behind the newest segment, for the HUD
    float spectatebehind() { return spectarget && specstarted ? max(playablelimit() - inputtick(), 0)*SIMTICK/1000.0f : 0; }

    // SPECTATOR and the spectated runner under it, on top of the text in the screen's bottom right corner
    void drawhubspectate(int conw, int conh, int fonth, int &roffset)
    {
        if(!spectarget || !specname[0]) return;
        string status, who;
        if(spectatewaiting()) copystring(status, "waiting");
        else formatstring(status, "%.1f s behind", spectatebehind());
        formatstring(who, "\f2%s  \f4(%s)", specname, status);
        const char *lines[] = { who, "SPECTATOR" };
        loopi(2)
        {
            roffset += fonth;
            int lw, lh;
            text_bounds(lines[i], lw, lh);
            draw_text(lines[i], conw-lw-fonth, conh-fonth/2-roffset);
        }
    }

    void spectatebegin(uint target, const char *name, const char *map, int mode, const char *kind)
    {
        if(!spectarget)
        {
            copystring(returnmap, map);
            returnmode = mode;
            copystring(returnkind, kind);
        }
        spectarget = target;
        copystring(specname, name);
        specrun = 0;
        specstarted = specwaiting = false;
    }

    // a new run of the spectated player: the file starts over
    void spectaterun(uint run, const char *map, int mode, const char *kind, bool chained)
    {
        if(!spectarget) return;
        // what arrived of the old view counts towards how far it can be played
        if(specstarted && !specswitch) spectateupdate();
        stream *f = openrawfile(path(specfile, true), "wb");
        if(f) delete f;
        bool same = specstarted && inputreplayactive() && !strcmp(map, specmap) && mode == specmode;
        if(same && !specswitch) oldknown = specknown;
        specswitch = same;
        switchtick = -1;
        specrun = run;
        specwaiting = false;
        specbytes = specparsed = specknown = 0;
        specchained = chained && specstarted && inputreplayactive();
        specstarted = specswitch;
        copystring(specmap, map);
        copystring(speckind, kind);
        specmode = mode;

        if(!specswitch) conoutf("\f2spectating %s on %s", specname, runlabel(map));
    }

    void spectatedata(uint run, int offset, const uchar *data, int len)
    {
        if(!spectarget || run != specrun || offset != specbytes) return;
        stream *f = openrawfile(path(specfile, true), "ab");
        if(!f) return;
        f->write(data, len);
        delete f;
        specbytes += len;
    }

    static void spectatefinish(bool reload)
    {
        spectarget = specrun = 0;
        specstarted = specswitch = specwaiting = false;
        specname[0] = '\0';
        // a fresh game on the map that was being watched, else back to the player's own map
        if(specmap[0]) { copystring(returnmap, specmap); returnmode = specmode; copystring(returnkind, speckind); }
        specmap[0] = '\0';
        if(!reload || remote) return;
        if(!returnmap[0]) { copystring(returnmap, clientmap); returnmode = gamemode; returnkind[0] = '\0'; }
        if(!returnmap[0]) return;
        server::forcenextflagrun(!strcmp(returnkind, "flagrun") ? 1 : 0);
        server::forcenextracerules(!strcmp(returnkind, "race") ? 1 : 0);
        changemap(returnmap, returnmode);
    }

    void spectateend(const char *why)
    {
        if(!spectarget) return;
        conoutf("\f2stopped spectating: %s", why);
        spectatefinish(true);
    }

    void spectatestop() { if(spectarget) spectatefinish(true); }
    // stops without going back, for a map load that follows straight away
    void spectatequit() { if(spectarget) spectatefinish(false); }

    // who was being watched when a replay was opened, and where spectating was to return to, so
    // that leaving the replay watches them again
    static uint pausedtarget = 0;
    static string pausedmap = "", pausedkind = "";
    static int pausedmode = 0;

    void spectatepause()
    {
        pausedtarget = spectarget;
        copystring(pausedmap, returnmap);
        copystring(pausedkind, returnkind);
        pausedmode = returnmode;
    }

    uint spectatepausedtarget() { uint t = pausedtarget; pausedtarget = 0; return t; }

    void spectateresume(uint target, const char *name)
    {
        spectatebegin(target, name, pausedmap, pausedmode, pausedkind);
    }

    // harness: the spectate state
    ICOMMAND(spectatestate, "", (),
    {
        defformatstring(res, "target=%u started=%d switch=%d known=%d tick=%d replay=%d catchup=%d map=%s", spectarget, specstarted ? 1 : 0,
                        specswitch ? 1 : 0, playablelimit(), inputtick(), inputreplayactive() ? 1 : 0, catchupticks, clientmap);
        result(res);
    });

    // once per frame: plays what has arrived
    void spectateupdate()
    {
        if(!spectarget || specbytes == specparsed) return;
        inputrun run;
        replayinfo info;
        int known = 0;
        if(specswitch && switchtick < 0)
        {
            if(!readreplayprefix(specfile, run, info, known) || run.attempts.empty()) return;
            const inputattempt &a = *run.attempts[0];
            switchtick = a.snapshot.empty() ? oldknown : max(a.starttick, 0);
        }
        if(specswitch && !inputreplayneeds(playablelimit())) return;
        if(!readreplayprefix(specfile, run, info, known)) return;
        specparsed = specbytes;
        specknown = known;
        if(specswitch)
        {
            if(run.attempts.empty()) return;
            specswitch = false;
            if(inputreplayswitch(run)) { inputreplayextend(run, false, false); return; }
            specstarted = false;
        }
        else if(specstarted) { inputreplayextend(run, false, false); return; }
        // a view from a snapshot shows the player even before any input of theirs
        if(run.attempts.empty() || (run.empty() && run.attempts[0]->snapshot.empty())) return;
        if(specchained && inputreplaycontinue(run)) {}
        else playinputrun(run, specfile);
        inputreplayextend(run, false, false);
        specstarted = true;
    }
}
