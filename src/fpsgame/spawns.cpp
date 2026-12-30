// Spawn tools. Flagruns: the player spawns at the playerstart nearest to the enemy flag, or at a
// spawn point of their own, set by standing still for a second; it is saved per map, mode and team
// in spawns/<map>_<mode>_<team>.cfg and applied through a recorded command, so replays respawn at
// the same point. Races: racestart picks a fixed playerstart.

#include "game.h"
#include "sbcompat.h"
#include "inputs.h"

namespace server { extern void setlocalteam(const char *team); }

namespace game
{
    // the map's Nth playerstart (of the default spawn group) for race respawns, -1 random;
    // a replay-forced sim setting
    MOD(VARP, racestart, -1, -1, 255);
    // flagruns without a custom spawn start at the playerstart nearest to the enemy flag rather than
    // at a random one of the team's; a replay-forced sim setting
    MOD(VAR, flagrunspawn, 0, 1, 1);

    struct customspawn
    {
        bool valid;
        vec o;
        float yaw, pitch;
    };
    // the custom spawns of the good and the evil team
    static customspawn spawns[2] = { { false, vec(0, 0, 0), 0, 0 }, { false, vec(0, 0, 0), 0, 0 } };
    static const char * const spawnteams[2] = { "good", "evil" };

    // 1 good, 2 evil, 0 neither
    static int teamnum(const char *team) { return !strcmp(team, "good") ? 1 : !strcmp(team, "evil") ? 2 : 0; }
    static customspawn *teamspawn() { int t = teamnum(player1->team); return t ? &spawns[t-1] : NULL; }

    // respawnnow: the life whose end was asked for, until the next life has started; -1 none
    static int respawnlife = -1;

    // setspawn arms a countdown; standing still on the ground until it ends sets the spawn
    enum { STILLMS = 1000 };
    static const float STILLDIST = 1;
    static vec armpos(0, 0, 0);
    static int armedat = -1;

    static void snapspawn(snapio &s, customspawn &c) { s.n(c.valid); s.v(c.o); s.f(c.yaw); s.f(c.pitch); }
    // states saved before spawns were per team hold one spawn, for both teams
    void snapspawns(snapio &s)
    {
        snapspawn(s, spawns[0]);
        if(s.loading) spawns[1] = spawns[0];
    }
    void resetspawns(snapio &s) { spawns[0].valid = spawns[1].valid = false; }
    void snapteamspawns(snapio &s) { snapspawn(s, spawns[0]); snapspawn(s, spawns[1]); }
    void resetteamspawns(snapio &s) {}
    void snaprespawn(snapio &s) { s.i(respawnlife); }
    void resetrespawn(snapio &s) { respawnlife = -1; }

    static bool customspawnactive() { customspawn *c = teamspawn(); return c && c->valid && m_ctf && flagrunrules(); }

    static int nthplayerstart(int n)
    {
        const vector<extentity *> &ents = entities::getents();
        loopv(ents) if(ents[i]->type == PLAYERSTART && !ents[i]->attr2 && !n--) return i;
        return -1;
    }

    static int countplayerstarts()
    {
        const vector<extentity *> &ents = entities::getents();
        int n = 0;
        loopv(ents) if(ents[i]->type == PLAYERSTART && !ents[i]->attr2) n++;
        return n;
    }

    // the playerstart nearest to a flag of the team other than player1's, -1 if none; ties go to
    // the first in the map's entity list
    static int nearestflagstart()
    {
        int team = teamnum(player1->team);
        if(!team) return -1;
        const vector<extentity *> &ents = entities::getents();
        int best = -1;
        float bestdist = 0;
        loopv(ents) if(ents[i]->type == PLAYERSTART)
        {
            loopvj(ents) if(ents[j]->type == FLAG && ents[j]->attr2 == 3 - team)
            {
                float dist = ents[i]->o.squaredist(ents[j]->o);
                if(best < 0 || dist < bestdist) { best = i; bestdist = dist; }
            }
        }
        return best;
    }

    // places d at a custom spawn or returns the entity to force (-1: none)
    bool pickcustomspawn(fpsent *d, int &forceent)
    {
        if(d != player1) return false;
        if(customspawnactive())
        {
            onlinelifeoffrecord("a custom spawn was used");
            const customspawn &spawn = *teamspawn();
            d->o = spawn.o;
            d->yaw = spawn.yaw;
            d->pitch = spawn.pitch;
            d->roll = 0;
            d->resetinterp();
            return true;
        }
        // the local server keeps its rules while the player is on a remote one
        if(racestart >= 0 && racerules()) forceent = nthplayerstart(racestart);
        else if(flagrunspawn && m_ctf && flagrunrules()) forceent = nearestflagstart();
        return false;
    }

    // A suicide in a multiplayer mode reaches the server as an event, so a spawn request in
    // the same tick is refused; respawnnow keeps asking until the new life has started.
    ICOMMAND(respawnnow, "", (),
    {
        if(deferinput(INPUT_COMMAND, 0, "respawnnow")) return;
        if(!connected || intermission) return;
        respawnlife = player1->lifesequence;
        if(player1->state == CS_ALIVE) suicide(player1);
        respawn();
    });

    void spawntick()
    {
        if(respawnlife >= 0)
        {
            if(player1->state == CS_ALIVE && player1->lifesequence != respawnlife) respawnlife = -1;
            else if(player1->state == CS_DEAD) respawn();
        }
        if(armedat >= 0) checkarmedspawn();
        onlinelifespawncheck();
    }

    static bool standing() { return player1->state == CS_ALIVE && player1->physstate >= PHYS_SLOPE && !player1->timeinair; }

    // a team's spawn file (team 1 good, 2 evil), or with team 0 the one saved before spawns were per team
    static void spawnfile(char *dst, const char *map, int mode, int team)
    {
        string m;
        copystring(m, map);
        for(char *c = m; *c; c++) if(*c == '/' || *c == '\\') *c = '_';
        if(team) nformatstring(dst, MAXSTRLEN, "spawns/%s_%d_%s.cfg", m, mode, spawnteams[team-1]);
        else nformatstring(dst, MAXSTRLEN, "spawns/%s_%d.cfg", m, mode);
    }

    static void queuespawn(const vec &o, float yaw, float pitch, bool place, int team)
    {
        defformatstring(cmd, "setspawnat %.9g %.9g %.9g %.9g %.9g %d %d", o.x, o.y, o.z, yaw, pitch, place ? 1 : 0, team);
        queueinput(INPUT_COMMAND, 0, cmd);
    }

    // A recorded command: sets team's custom spawn (0: both teams, as replays recorded before spawns
    // were per team mean it), and with place also moves player1 there when it is player1's team.
    ICOMMAND(setspawnat, "fffffii", (float *x, float *y, float *z, float *yaw, float *pitch, int *place, int *team),
    {
        loopi(2) if(!*team || *team == i+1)
        {
            spawns[i].valid = true;
            spawns[i].o = vec(*x, *y, *z);
            spawns[i].yaw = *yaw;
            spawns[i].pitch = *pitch;
        }
        if(*place && player1->state == CS_ALIVE && (!*team || *team == teamnum(player1->team)))
        {
            player1->o = vec(*x, *y, *z);
            player1->yaw = *yaw;
            player1->pitch = *pitch;
            player1->vel = player1->falling = vec(0, 0, 0);
            player1->resetinterp();
        }
    });
    ICOMMAND(clearspawnat, "i", (int *team), loopi(2) if(!*team || *team == i+1) spawns[i].valid = false);

    ICOMMAND(setspawn, "", (),
    {
        if(!m_ctf || !server::flagrunactive() || multiplayer(false)) { conoutf(CON_ERROR, "setspawn: only in flagruns"); return; }
        if(inputreplayactive()) { conoutf(CON_ERROR, "setspawn: not during a replay"); return; }
        if(!standing()) { conoutf(CON_ERROR, "setspawn: stand on the ground first"); return; }
        armedat = lastmillis;
        armpos = player1->o;
    });

    // the countdown under the crosshair while setspawn is armed
    bool spawncountdown(char *buf)
    {
        if(armedat < 0) return false;
        nformatstring(buf, MAXSTRLEN, "setting spawn in %.1f s", max(STILLMS - (lastmillis - armedat), 0)/1000.0f);
        return true;
    }

    // harness: the countdown text, empty when not armed
    ICOMMAND(spawncountdowntext, "", (), { string buf = ""; spawncountdown(buf); result(buf); });

    void checkarmedspawn()
    {
        if(!standing() || player1->o.dist(armpos) >= STILLDIST || !m_ctf || !flagrunrules() || inputreplayactive())
        {
            armedat = -1;
            conoutf(CON_ERROR, "spawn not set: you moved");
            return;
        }
        if(lastmillis - armedat < STILLMS) return;
        armedat = -1;
        int team = teamnum(player1->team);
        if(!team) { conoutf(CON_ERROR, "spawn not set: you are on no team"); return; }
        queuespawn(player1->o, player1->yaw, player1->pitch, false, team);
        string file;
        spawnfile(file, getclientmap(), gamemode, team);
        stream *f = openutf8file(path(file, true), "w");
        if(f)
        {
            f->printf("%.9g %.9g %.9g %.9g %.9g\n", player1->o.x, player1->o.y, player1->o.z, player1->yaw, player1->pitch);
            delete f;
        }
        conoutf("spawn set for %s (%s), team %s", getclientmap(), server::modename(gamemode, "?"), spawnteams[team-1]);
    }

    ICOMMAND(clearspawn, "", (),
    {
        if(inputreplayactive()) return;
        int team = teamnum(player1->team);
        if(!team) { conoutf(CON_ERROR, "clearspawn: you are on no team"); return; }
        defformatstring(cmd, "clearspawnat %d", team);
        queueinput(INPUT_COMMAND, 0, cmd);
        // an empty file, so the spawn saved before spawns were per team doesn't apply either
        string file;
        spawnfile(file, getclientmap(), gamemode, team);
        stream *f = openutf8file(path(file, true), "w");
        delete f;
        conoutf("spawn cleared for %s, team %s", getclientmap(), spawnteams[team-1]);
    });

    ICOMMAND(havespawn, "", (), intret(customspawnactive() ? 1 : 0));
    // harness: the playerstart a flagrun spawns at by default, and player1's team and position
    ICOMMAND(spawninfo, "", (),
    {
        int e = nearestflagstart();
        const vector<extentity *> &ents = entities::getents();
        vec start = ents.inrange(e) ? ents[e]->o : vec(-1, -1, -1);
        defformatstring(res, "start=%d at %.1f %.1f %.1f team=%s pos=%.1f %.1f %.1f custom=%d", e, start.x, start.y, start.z,
                        player1->team, player1->o.x, player1->o.y, player1->o.z, customspawnactive() ? 1 : 0);
        result(res);
    });
    bool spawnaidsactive(bool &custom, bool &race)
    {
        custom = customspawnactive();
        race = racestart >= 0 && server::racerulesactive();
        return custom || race;
    }
    ICOMMAND(racestartcount, "", (), intret(countplayerstarts()));
    static bool inracenow() { return (!multiplayer(false) || lifesession) && server::racerulesactive(); }
    ICOMMAND(inrace, "", (), intret(inracenow() ? 1 : 0));

    int racestartchosen() { return racestart; }

    // where a start stands: the floor below it, at most a player height down
    vec racestartfloor(const vec &o)
    {
        float d = raycube(o, vec(0, 0, -1), player1->eyeheight + player1->aboveeye, RAY_CLIPMAT);
        return vec(o).sub(vec(0, 0, d));
    }

    // the race starts' markers, in racestart order: the floor point below each and its ring's radius,
    // RACESTARTRING at most and small enough that neighbouring rings never overlap
    void racestartmarkers(vector<vec> &floors, vector<float> &radii)
    {
        floors.setsize(0);
        radii.setsize(0);
        const vector<extentity *> &ents = entities::getents();
        loopv(ents) if(ents[i]->type == PLAYERSTART && !ents[i]->attr2) floors.add(racestartfloor(ents[i]->o));
        loopv(floors)
        {
            float r = RACESTARTRING;
            loopvj(floors) if(j != i) r = min(r, floors[i].dist(floors[j])/2 - 0.5f);
            radii.add(max(r, 1.0f));
        }
    }

    // the start under the crosshair, its racestart number, -1 none: a ring the camera's ray meets the
    // floor in, else the nearest post (from the ring up to head height) the ray passes. The start the
    // camera stands in is left out.
    int racestartaimed()
    {
        vec dir;
        vecfromyawpitch(camera1->yaw, camera1->pitch, 1, 0, dir);
        const vec &c = camera1->o;
        const float tall = player1->eyeheight + player1->aboveeye, post = 1.5f;
        static vector<vec> floors;
        static vector<float> radii;
        racestartmarkers(floors, radii);
        int ring = -1, nearpost = -1;
        float ringt = 1e16f, postt = 1e16f;
        loopv(floors)
        {
            const vec &f = floors[i];
            float r2 = radii[i]*radii[i];
            if(vec(c.x - f.x, c.y - f.y, 0).squaredlen() <= r2) continue;
            if(dir.z < -1e-4f)
            {
                float t = (f.z - c.z)/dir.z;
                vec h = vec(dir).mul(t).add(c);
                if(t > 0 && t < ringt && vec(h.x - f.x, h.y - f.y, 0).squaredlen() <= r2) { ringt = t; ring = i; }
            }
            float a = dir.x*dir.x + dir.y*dir.y;
            if(a > 1e-6f)
            {
                float t = -((c.x - f.x)*dir.x + (c.y - f.y)*dir.y)/a, z = c.z + t*dir.z;
                vec h = vec(dir).mul(t).add(c);
                if(t > 0 && t < postt && z >= f.z && z <= f.z + tall && vec(h.x - f.x, h.y - f.y, 0).squaredlen() <= post*post) { postt = t; nearpost = i; }
            }
        }
        return ring >= 0 ? ring : nearpost;
    }

    // The race start window (/racestarts): random or one of the map's starts. Its pick mode marks
    // every start in the world, and while the world has the mouse a left click takes the start
    // nearest the crosshair instead of attacking.
    static bool racepicking = false, pickheld = false;

    namespace racestartpanel
    {
        using sbui::box;
        using sbui::pt;

        static const int TEXT = 0xF2F4F8, PINK = 0xE05A7A, PINKHOVER = 0xEE7A94, CHOSEN = 0x8F2E49, CARD = 0x161A23,
                         CONTROL = 0x1B2130, CONTROLHOVER = 0x2A3142, ROWSHADE = 0x12151C;

        static void choose(int n)
        {
            defformatstring(cmd, "sb_racestart %d", n);
            sbui::run(cmd);
        }

        void drawpanel(float sw, float sh)
        {
            bool on = sbui::panelactive(), race = inracenow();
            int count = countplayerstarts(), start = racestart;
            float fit = min(1.0f, 0.3f*sw/pt(376));
            sbui::zoom(fit);
            float w = pt(360), h = pt(14) + pt(50) + (race ? 0 : pt(50)) + pt(50) + pt(40) + pt(16);
            float x = sw - w - pt(16), y = (sh - h)/2;
            box card(x, y, w, h);
            if(!on) sbui::fade(0.5f);
            sbui::fill(card, CARD, on ? 245 : 190, pt(14));
            sbui::outline(card, max(pt(1.5f), 1.0f), on ? PINK : CONTROLHOVER, 255, pt(14));
            float px = x + pt(16), pw = w - pt(32), cy = y + pt(14);
            sbui::text("race playerstart", px, cy + pt(2), pt(22), 0xFFFFFF);
            if(sbui::iconbutton(box(px + pw - pt(34), cy, pt(34), pt(34)), "x", "", pt(15), CONTROL, TEXT, CONTROLHOVER))
            {
                sbui::showpanel(NULL);
                racepicking = false;
                return;
            }
            const char *key = on ? "Tab: world" : "Tab: panel";
            float kw = sbui::textwidth(key, pt(14)) + pt(18);
            box kb(px + pw - pt(42) - kw, cy + pt(4), kw, pt(26));
            sbui::fill(kb, on ? CHOSEN : CONTROL, 255, pt(7));
            sbui::text(key, kb.x + pt(9), kb.y + pt(5), pt(14), TEXT);
            cy += pt(50);

            if(!race)
            {
                box row(px, cy, pw, pt(40));
                sbui::fill(row, ROWSHADE, 255, pt(8));
                sbui::icon("warning", px + pt(10), cy + pt(11), pt(18), 0xF5B041);
                sbui::text("races only", px + pt(36), cy + pt(10), pt(18), TEXT);
                cy += pt(50);
                sbui::fade(0.5f);
            }

            sbui::text("Pick in world", px, cy + pt(3), pt(19), TEXT);
            bool pick = racepicking;
            if(sbui::toggle(box(px + pw - pt(52), cy, pt(52), pt(28)), pick) && race)
            {
                racepicking = pick;
                if(pick) sbui::setpanelactive(false);
            }
            cy += pt(50);

            float cs = pt(19), ch = pt(40), bw = pt(40), gap = pt(8);
            float rw = sbui::textwidth("random", cs) + pt(28), mw = pw - rw - gap - 2*bw;
            string mid;
            if(start < 0) formatstring(mid, "all %d", count); else formatstring(mid, "%d of %d", start + 1, count);
            if(sbui::button(box(px, cy, rw, ch), "random", cs, start < 0 ? PINK : CONTROL, TEXT, start < 0 ? PINKHOVER : CONTROLHOVER) && race && start >= 0) choose(-1);
            float bx = px + rw + gap;
            if(sbui::button(box(bx, cy, bw, ch), "<", cs, CONTROL, TEXT, CONTROLHOVER) && race && count) choose(start <= 0 ? count - 1 : start - 1);
            sbui::fill(box(bx + bw, cy, mw, ch), ROWSHADE, 255);
            sbui::text(mid, bx + bw + (mw - sbui::textwidth(mid, cs))/2, cy + (ch - cs)/2, cs, TEXT);
            if(sbui::button(box(bx + bw + mw, cy, bw, ch), ">", cs, CONTROL, TEXT, CONTROLHOVER) && race && count) choose(start < 0 || start >= count - 1 ? 0 : start + 1);
        }
    }

    // pick mode, from the window or racestartpick, is shown in a race while the world has the mouse
    bool racestartpicking()
    {
        return racepicking && inracenow() && !sbui::openscreenname() && !(sbui::shownpanel() && sbui::panelactive());
    }

    // an attack key event from the player; true when pick mode took it, so it is no attack
    bool racestartpickattack(bool on)
    {
        if(!on) { bool held = pickheld; pickheld = false; return held; }
        if(!racestartpicking()) return false;
        pickheld = true;
        int n = racestartaimed();
        if(n >= 0)
        {
            racepicking = false;
            racestartpanel::choose(n);
        }
        return true;
    }

    // racestarts: shows or hides the race start window; racestarts 1 only shows it
    ICOMMAND(racestarts, "s", (char *show),
    {
        bool up = sbui::shownpanel() == (sbui::drawfn)racestartpanel::drawpanel;
        if(up && !show[0]) { sbui::showpanel(NULL); racepicking = false; }
        else if(!up) sbui::showpanel(racestartpanel::drawpanel);
    });
    // racestartpick: switches pick mode on or off without the window; racestartpick 1/0 sets it
    ICOMMAND(racestartpick, "s", (char *on),
    {
        bool want = on[0] ? atoi(on) != 0 : !racepicking;
        if(want && !inracenow()) { conoutf(CON_ERROR, "races only"); return; }
        racepicking = want;
    });

    // Each team's saved spawn of this map and mode is applied on the first tick, and player1 placed
    // at their own team's (the team is not known yet here). A team without a file of its own takes
    // the spawn saved before spawns were per team.
    // A flagrun's flag is the enemy's, so the player's team picks it: put the player on the team
    // that takes the flag the map's PB was taken from. Flags are numbered in entity order, as
    // ctf.h numbers them.
    static void pbteam(const char *map)
    {
        int side = 0;
        string file;
        if(!statspbreplay(map, "flagrun", gamemode, false, side, file) || side <= 0) return;
        const vector<extentity *> &ents = entities::getents();
        int n = 0;
        loopv(ents) if(ents[i]->type == FLAG && ents[i]->attr2 >= 1 && ents[i]->attr2 <= 2 && n++ == side-1)
        {
            const char *team = ents[i]->attr2 == 1 ? "evil" : "good";
            if(strcmp(player1->team, team))
            {
                copystring(player1->team, team, MAXTEAMLEN+1);
                server::setlocalteam(team);
            }
            return;
        }
    }

    void spawnmapstart(const char *map)
    {
        racepicking = false;
        spawns[0].valid = spawns[1].valid = false;
        armedat = -1;
        if(multiplayer(false) || !m_ctf || !server::flagrunactive() || inputreplayactive()) return;
        pbteam(map);
        for(int team = 1; team <= 2; team++)
        {
            string file;
            spawnfile(file, map, gamemode, team);
            stream *f = openutf8file(path(file, true), "r");
            if(!f)
            {
                spawnfile(file, map, gamemode, 0);
                f = openutf8file(path(file, true), "r");
            }
            if(!f) continue;
            char line[256];
            vec o;
            float yaw, pitch;
            if(f->getline(line, sizeof(line)) && sscanf(line, "%f %f %f %f %f", &o.x, &o.y, &o.z, &yaw, &pitch) == 5) queuespawn(o, yaw, pitch, true, team);
            delete f;
        }
    }
}
