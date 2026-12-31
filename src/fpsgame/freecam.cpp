// A free camera for watching replays and spectating hub players. It flies through walls like
// vanilla's spectator (same speed and easing), on wall-clock time, so it moves the same while
// playback is paused, slowed or fast-forwarded. The replayed player is never touched: the camera
// only replaces camera1 while it is on.

#include "game.h"
#include "inputs.h"

namespace game
{

    static physent cam;
    static bool camon = false;
    static string cammap = "";
    static int camlast = 0;
    static bool held[6]; // forward, backward, left, right, up, down; kept while the camera is off

    static bool freecamallowed() { return replayviewon() || spectating(); }

    static void freecamoff() { camon = false; }

    static void freecamstart()
    {
        cam.reset();
        cam.type = ENT_CAMERA;
        cam.o = camera1->o;
        cam.yaw = camera1->yaw;
        cam.pitch = camera1->pitch;
        cam.roll = 0;
        cam.vel = vec(0, 0, 0);
        cam.eyeheight = cam.aboveeye = cam.radius = cam.xradius = cam.yradius = 2;
        copystring(cammap, getclientmap());
        camlast = totalmillis;
        camon = true;
    }

    bool freecamactive() { return camon; }

    // Camera path: a free camera flight through a replay, kept against the replay's clock and drawn
    // (smoothed) in place of the camera, also by replayrender. It is saved next to the replay as
    // <replay>.cam: a line per point, "attempt time x y z yaw pitch", time in ticks.
    struct campoint { int attempt; float t; vec o; float yaw, pitch; };
    static vector<campoint> campath, camtake, camsmooth; // the path, the flight being recorded, the smoothed path
    static bool camrecording = false, camplaying = false;
    static string campathfile = ""; // the replay the path belongs to
    static float camsmoothedwith = -1;
    FVARP(campathsmooth, 0, 0.5f, 3); // seconds of the path averaged into each point

    static bool keybefore(int a1, float t1, int a2, float t2) { return a1 < a2 || (a1 == a2 && t1 < t2); }

    static bool replayclock(int &attempt, float &t)
    {
        t = replayviewclock();
        if(!replayviewon() || t < 0) return false;
        attempt = inputattemptindex();
        return true;
    }

    static void smoothpath()
    {
        camsmoothedwith = campathsmooth;
        camsmooth.setsize(0);
        float sigma = campathsmooth*1000/SIMTICK/2; // in ticks
        loopv(campath)
        {
            campoint p = campath[i];
            if(sigma > 0)
            {
                vec o(0, 0, 0);
                float yaw = 0, pitch = 0, total = 0;
                for(int j = i; j >= 0 && campath[j].attempt == p.attempt && p.t - campath[j].t <= 3*sigma; j--)
                {
                    float d = (p.t - campath[j].t)/sigma, w = expf(-d*d/2);
                    o.add(vec(campath[j].o).mul(w)); yaw += campath[j].yaw*w; pitch += campath[j].pitch*w; total += w;
                }
                for(int j = i+1; j < campath.length() && campath[j].attempt == p.attempt && campath[j].t - p.t <= 3*sigma; j++)
                {
                    float d = (campath[j].t - p.t)/sigma, w = expf(-d*d/2);
                    o.add(vec(campath[j].o).mul(w)); yaw += campath[j].yaw*w; pitch += campath[j].pitch*w; total += w;
                }
                p.o = o.div(total);
                p.yaw = yaw/total;
                p.pitch = pitch/total;
            }
            camsmooth.add(p);
        }
    }

    static void campathname(char *out, int len, const char *replay) { nformatstring(out, len, "%s.cam", replay); }

    static void savepath()
    {
        string name;
        campathname(name, sizeof(name), campathfile);
        if(campath.empty()) { remove(findfile(path(name, true), "wb")); return; }
        stream *f = openutf8file(path(name, true), "w");
        if(!f) { conoutf(CON_ERROR, "could not write %s", name); return; }
        loopv(campath)
        {
            const campoint &p = campath[i];
            f->printf("%d %.3f %.3f %.3f %.3f %.3f %.3f\n", p.attempt, p.t, p.o.x, p.o.y, p.o.z, p.yaw, p.pitch);
        }
        delete f;
    }

    // the path of the replay being watched, read when another replay starts
    static void checkpathfile()
    {
        const char *file = inputwatchedfile();
        if(!file[0] || !strcmp(file, campathfile)) return;
        copystring(campathfile, file);
        campath.setsize(0);
        camtake.setsize(0);
        camrecording = camplaying = false;
        string name;
        campathname(name, sizeof(name), file);
        stream *f = openutf8file(path(name, true), "r");
        if(f)
        {
            char line[256];
            while(f->getline(line, sizeof(line)))
            {
                campoint p;
                if(sscanf(line, "%d %f %f %f %f %f %f", &p.attempt, &p.t, &p.o.x, &p.o.y, &p.o.z, &p.yaw, &p.pitch) == 7) campath.add(p);
            }
            delete f;
        }
        smoothpath();
    }

    static void recordpoint()
    {
        int attempt;
        float t;
        if(!replayclock(attempt, t)) return;
        if(camtake.length())
        {
            const campoint &last = camtake.last();
            if(!keybefore(last.attempt, last.t, attempt, t)) return; // paused, or seeked back
        }
        campoint &p = camtake.add();
        p.attempt = attempt;
        p.t = t;
        p.o = cam.o;
        // yaw kept unwrapped, so averaging and interpolation turn the short way
        p.yaw = cam.yaw;
        if(camtake.length() > 1)
        {
            float prev = camtake[camtake.length()-2].yaw;
            while(p.yaw - prev > 180) p.yaw -= 360;
            while(p.yaw - prev < -180) p.yaw += 360;
        }
        p.pitch = cam.pitch;
    }

    // the flight replaces the stretch of the path it covers
    static void stoprecording()
    {
        if(!camrecording) return;
        camrecording = false;
        if(camtake.length() < 2) { camtake.setsize(0); return; }
        const campoint &first = camtake[0], &last = camtake.last();
        vector<campoint> merged;
        bool added = false;
        loopv(campath)
        {
            const campoint &p = campath[i];
            bool inside = !keybefore(p.attempt, p.t, first.attempt, first.t) && !keybefore(last.attempt, last.t, p.attempt, p.t);
            if(inside) continue;
            if(!added && keybefore(last.attempt, last.t, p.attempt, p.t)) { loopvj(camtake) merged.add(camtake[j]); added = true; }
            merged.add(p);
        }
        if(!added) loopvj(camtake) merged.add(camtake[j]);
        campath.setsize(0);
        loopv(merged) campath.add(merged[i]);
        conoutf("camera path: %.1f s recorded", (last.t - first.t)*SIMTICK/1000.0f);
        camtake.setsize(0);
        smoothpath();
        savepath();
    }

    // the smoothed path at the replay time shown now; false outside the stretch it covers
    static bool pathcamera()
    {
        int attempt;
        float t;
        if(camsmoothedwith != campathsmooth) smoothpath();
        if(camsmooth.empty() || !replayclock(attempt, t)) return false;
        int lo = -1, hi = -1;
        loopv(camsmooth) if(camsmooth[i].attempt == attempt) { if(lo < 0) lo = i; hi = i; }
        if(lo < 0 || t < camsmooth[lo].t || t > camsmooth[hi].t) return false;
        int k = lo;
        while(k < hi && camsmooth[k+1].t <= t) k++;
        const campoint &a = camsmooth[k], &b = camsmooth[min(k+1, hi)];
        float f = b.t > a.t ? clamp((t - a.t)/(b.t - a.t), 0.0f, 1.0f) : 0;
        cam.o.lerp(a.o, b.o, f);
        cam.yaw = fmodf(a.yaw + (b.yaw - a.yaw)*f, 360);
        if(cam.yaw < 0) cam.yaw += 360;
        cam.pitch = a.pitch + (b.pitch - a.pitch)*f;
        cam.roll = 0;
        return true;
    }

    bool campathrecording() { return camrecording; }
    bool campathplaying() { return camplaying; }
    bool campathhave() { checkpathfile(); return campath.length() > 0; }
    bool campathexists(const char *replay)
    {
        string name;
        campathname(name, sizeof(name), replay);
        return fileexists(findfile(path(name, true), "r"), "r");
    }
    ICOMMAND(campathsaved, "s", (char *replay), intret(campathexists(replay) ? 1 : 0));
    float campathend(int attempt)
    {
        checkpathfile();
        if(camsmoothedwith != campathsmooth) smoothpath();
        for(int i = camsmooth.length()-1; i >= 0; i--) if(camsmooth[i].attempt == attempt) return camsmooth[i].t;
        return -1;
    }

    // C in the replay viewer: starts recording a flight (entering the free camera) or stops it
    void campathrecord()
    {
        checkpathfile();
        if(camrecording) { stoprecording(); return; }
        if(!replayviewon()) return;
        camplaying = false;
        if(!camon) freecamenter();
        if(!camon) return;
        camtake.setsize(0);
        camrecording = true;
    }

    // X in the replay viewer: the camera follows the path, or not
    void campathplay(bool on)
    {
        checkpathfile();
        if(on && campath.empty()) { conoutf("no camera path: press C to record one"); return; }
        if(on) stoprecording();
        camplaying = on;
    }

    void campathclear()
    {
        checkpathfile();
        camrecording = camplaying = false;
        camtake.setsize(0);
        campath.setsize(0);
        smoothpath();
        if(campathfile[0]) savepath();
    }
    ICOMMAND(campathrecord, "", (), campathrecord());
    ICOMMAND(campathplay, "i", (int *on), campathplay(*on != 0));
    ICOMMAND(campathclear, "", (), campathclear());
    ICOMMAND(campathlength, "", (), { checkpathfile(); floatret(campath.length() > 1 ? (campath.last().t - campath[0].t)*SIMTICK/1000.0f : 0); });

    physent *freecamera()
    {
        checkpathfile();
        if(camplaying && replayviewon())
        {
            if(cam.type != ENT_CAMERA) { cam.reset(); cam.type = ENT_CAMERA; cam.eyeheight = cam.aboveeye = cam.radius = cam.xradius = cam.yradius = 2; }
            if(pathcamera()) return &cam;
        }
        if(camon && (!freecamallowed() || strcmp(cammap, getclientmap()))) freecamoff();
        if(camrecording && !camon) stoprecording();
        if(!camon) return NULL;
        int ms = clamp(totalmillis - camlast, 0, 200);
        camlast = totalmillis;
        int move = int(held[0]) - int(held[1]), strafe = int(held[2]) - int(held[3]), vertical = int(held[4]) - int(held[5]);
        vec want(0, 0, 0);
        if(move || strafe || vertical)
        {
            vecfromyawpitch(cam.yaw, cam.pitch, move, strafe, want);
            if(vertical) want.add(vec(cam.yaw*RAD, (cam.pitch + 90)*RAD).mul(vertical));
            want.safenormalize().mul(cam.maxspeed*ownsetting("floatspeed")/100.0f);
        }
        // vanilla's floating movement: velocity eases toward the wanted one with friction 6, in 5 ms steps
        for(int step; ms > 0; ms -= step)
        {
            step = min(ms, 5);
            cam.vel.lerp(want, cam.vel, powf(1 - 1/6.0f, step/20.0f));
            cam.o.add(vec(cam.vel).mul(step/1000.0f));
        }
        if(camrecording) recordpoint();
        return &cam;
    }

    static void freecamkey(const char *name, bool down)
    {
        static const char * const names[6] = { "forward", "backward", "left", "right", "up", "down" };
        loopi(6) if(!strcmp(name, names[i])) held[i] = down;
    }
    static struct freecamhook { freecamhook() { movekeyhook = freecamkey; } } freecamhooked;

    // scroll wheel while flying: dir 1 faster, -1 slower; the player's floatspeed, which vanilla's
    // spectating and editing fly at, not the one a replay plays with
    static int speedstepat = -1;
    void freecamspeedstep(int dir)
    {
        int speed = ownsetting("floatspeed");
        setownsetting("floatspeed", max(dir > 0 ? speed*5/4 + 1 : speed*4/5, 10));
        speedstepat = totalmillis;
    }
    // the speed for a moment after the wheel changed it, else -1
    int freecamspeedshown() { return camon && speedstepat >= 0 && totalmillis - speedstepat < 1500 ? ownsetting("floatspeed") : -1; }

    // on: from the view shown now; off: back to following the player, in first or third person
    void freecamenter() { camplaying = false; if(!camon && freecamallowed()) freecamstart(); }
    static int leftat = -1;
    void freecamleave() { if(camon || camplaying) leftat = totalmillis; camplaying = false; freecamoff(); }
    // the click that left the camera in this frame, which then doesn't run its bind
    bool freecamleftnow() { return leftat == totalmillis; }
    ICOMMAND(freecam, "i", (int *on), { if(*on) freecamenter(); else freecamleave(); });
}
