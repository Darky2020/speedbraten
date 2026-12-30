// Practice loadout (/loadout): a panel at the right of the world that gives the player chosen
// health, armour, quad and ammo at once, and switches invincibility. Offline or in an online
// life only: otherwise a remote server owns this state. practicegive carries the values themselves, so a replay holds what was
// given. Both are assists (tells.cpp): a run that used them is never a PB nor on record.

#include "game.h"
#include "sbcompat.h"
#include "inputs.h"

namespace game
{
    VARF(practiceinvincible, 0, 0, 1, server::practiceinvincible(practiceinvincible != 0));
    // movement assists: jump again while jump is held, and hitscan kickback that pushes the
    // player where they aim
    VAR(practiceautojump, 0, 0, 1);
    VAR(practiceboostforward, 0, 0, 1);

    enum { V_HEALTH = 0, V_ARMOUR, V_ARMOURTYPE, V_QUAD, V_AMMO, NUMVALS = V_AMMO + GUN_PISTOL - GUN_SG + 1 };
    static const int vallo[NUMVALS] = { 1, 0, A_BLUE, 0, 0, 0, 0, 0, 0, 0 },
                     valhi[NUMVALS] = { 9999, 9999, A_YELLOW, 3600, 999, 999, 999, 999, 999, 999 };

    bool practiceallowed() { return !isconnected(false, false) || lifesession; }
    static bool remotegame() { return !practiceallowed(); }

    bool practiceinvincibleon() { return practiceinvincible && !remotegame(); }
    bool practiceautojumpon() { return practiceautojump && !remotegame(); }
    bool practiceboostforwardon(int gun) { return practiceboostforward && !guns[gun].projspeed && !remotegame(); }

    bool practicegivenheld() { return player1->practicegiven && player1->state == CS_ALIVE; }

    // the gun to hold after a give when the held one has no ammo
    static int firstloaded(const fpsent *d)
    {
        static const int order[] = { GUN_RIFLE, GUN_RL, GUN_SG, GUN_CG, GUN_GL, GUN_PISTOL };
        loopi(sizeof(order)/sizeof(order[0])) if(d->ammo[order[i]] > 0) return order[i];
        return GUN_FIST;
    }

    ICOMMAND(practicegive, "V", (tagval *args, int numargs),
    {
        if(remotegame()) { conoutf(CON_ERROR, "practicegive: offline or race servers only"); return; }
        if(numargs != NUMVALS) { conoutf(CON_ERROR, "practicegive: %d numbers needed", NUMVALS); return; }
        if(player1->state != CS_ALIVE) return;
        int vals[NUMVALS];
        loopi(NUMVALS) vals[i] = clamp(args[i].getint(), vallo[i], valhi[i]);
        server::practicegive(vals);
        fpsent *d = player1;
        d->health = vals[V_HEALTH];
        d->maxhealth = max(100, vals[V_HEALTH]);
        d->armour = vals[V_ARMOUR];
        d->armourtype = vals[V_ARMOURTYPE];
        d->quadmillis = vals[V_QUAD]*1000;
        loopi(GUN_PISTOL - GUN_SG + 1) d->ammo[GUN_SG + i] = vals[V_AMMO + i];
        d->practicegiven = true;
        if(d->gunselect != GUN_FIST && !d->ammo[d->gunselect]) gunselect(firstloaded(d), d);
        else if(d->gunselect == GUN_FIST && firstloaded(d) != GUN_FIST) gunselect(firstloaded(d), d);
    });

    namespace loadoutpanel
    {
        using sbui::box;
        using sbui::pt;

        static const int TEXT = 0xF2F4F8, PINK = 0xE05A7A, CHOSEN = 0x8F2E49, CARD = 0x161A23,
                         CONTROL = 0x1B2130, CONTROLHOVER = 0x2A3142, ROWSHADE = 0x12151C;
        enum { F_FIRST = 80 };
        enum { P_INSTA = 0, P_EFFIC, P_FULL, P_CUSTOM, NUMPRESETS };
        static const char * const presetnames[NUMPRESETS] = { "insta", "effic", "full stack", "custom" };
        //                                             hp   arm  type      quad  SG  CG  RL  RI  GL  PI
        static const int presets[P_CUSTOM][NUMVALS] = { { 1,   0,   A_BLUE,   0,    0,  0,  0,  100, 0, 0 },
                                                        { 100, 100, A_GREEN,  0,    20, 20, 10, 10, 20, 0 },
                                                        { 200, 200, A_YELLOW, 0,    30, 60, 15, 15, 30, 120 } };

        MOD(VARP, loadoutpreset, 0, P_FULL, NUMPRESETS - 1);
        MOD(SVARP, loadoutcustom, "100 50 0 0 0 0 0 0 0 40");

        static int vals[NUMVALS];
        static int shownpreset = -1;

        static void loadcustom()
        {
            vector<char *> parts;
            explodelist(loadoutcustom, parts);
            loopi(NUMVALS) vals[i] = clamp(parts.inrange(i) ? parseint(parts[i]) : 0, vallo[i], valhi[i]);
            parts.deletearrays();
        }

        static void savecustom()
        {
            string s = "";
            loopi(NUMVALS) { defformatstring(n, "%s%d", i ? " " : "", vals[i]); concatstring(s, n); }
            setsvar("loadoutcustom", s);
        }

        static void choose(int p)
        {
            setvar("loadoutpreset", p);
            shownpreset = p;
            if(p == P_CUSTOM) loadcustom();
            else memcpy(vals, presets[p], sizeof(vals));
        }

        static const char *const ITEMS = "packages/hud/items.png";

        static void itemicon(int hicon, const box &b) { sbui::imagecell(ITEMS, b, 4, 4, hicon); }

        // a number with the item's icon before it; editing switches to the custom set
        static void numbercell(int v, int hicon, float x, float y, float w, const char *fmt)
        {
            float is = pt(36), fh = pt(38);
            itemicon(hicon, box(x, y + (fh - is)/2, is, is));
            float f = vals[v];
            if(sbui::numberfield(F_FIRST + v, box(x + is + pt(8), y, w - is - pt(8), fh), f, vallo[v], valhi[v], fmt, pt(19)))
            {
                int nv = int(f);
                if(nv != vals[v])
                {
                    vals[v] = nv;
                    setvar("loadoutpreset", P_CUSTOM);
                    shownpreset = P_CUSTOM;
                    savecustom();
                }
            }
        }

        static void give()
        {
            string cmd = "practicegive";
            loopi(NUMVALS) { defformatstring(n, " %d", vals[i]); concatstring(cmd, n); }
            queueinput(INPUT_COMMAND, 0, cmd);
        }

        static void drawpanel(float sw, float sh)
        {
            bool on = sbui::panelactive(), remote = remotegame();
            if(shownpreset != loadoutpreset) choose(loadoutpreset);
            // shrinks to stay within the screen's height and its right 40%, measured in unzoomed points
            static float needed = 0;
            float fit = min(1.0f, 0.4f*sw/pt(426));
            if(needed > 0) fit = min(fit, sh/(needed*pt(1)));
            sbui::zoom(fit);
            float w = pt(410), x = sw - w - pt(16), y = pt(16), h = sh - pt(32);
            box card(x, y, w, h);
            if(!on) sbui::fade(0.5f);
            sbui::fill(card, CARD, on ? 245 : 190, pt(14));
            sbui::outline(card, max(pt(1.5f), 1.0f), on ? PINK : CONTROLHOVER, 255, pt(14));
            float px = x + pt(16), pw = w - pt(32), cy = y + pt(14);
            sbui::text("loadout", px, cy, pt(24), 0xFFFFFF);
            if(sbui::iconbutton(box(px + pw - pt(34), cy, pt(34), pt(34)), "x", "", pt(15), CONTROL, TEXT, CONTROLHOVER))
            {
                sbui::showpanel(NULL);
                return;
            }
            const char *key = on ? "Tab: world" : "Tab: panel";
            float kw = sbui::textwidth(key, pt(14)) + pt(18);
            box kb(px + pw - pt(42) - kw, cy + pt(4), kw, pt(26));
            sbui::fill(kb, on ? CHOSEN : CONTROL, 255, pt(7));
            sbui::text(key, kb.x + pt(9), kb.y + pt(5), pt(14), TEXT);
            cy += pt(50);

            if(remote)
            {
                box row(px, cy, pw, pt(40));
                sbui::fill(row, ROWSHADE, 255, pt(8));
                sbui::icon("warning", px + pt(10), cy + pt(11), pt(18), 0xF5B041);
                sbui::text("this server: off", px + pt(36), cy + pt(10), pt(18), TEXT);
                cy += pt(50);
            }

            box pb[NUMPRESETS];
            float gap = pt(5), bw = (pw - gap*(NUMPRESETS - 1))/NUMPRESETS;
            loopi(NUMPRESETS) pb[i] = box(px + i*(bw + gap), cy, bw, pt(42));
            int p = sbui::tabs(pb, NUMPRESETS, presetnames, NULL, loadoutpreset, pt(17));
            if(p >= 0 && p != loadoutpreset) choose(p);
            cy += pt(58);

            float colw = (pw - pt(12))/2, col2 = px + colw + pt(12), rowh = pt(48);
            numbercell(V_HEALTH, HICON_HEALTH, px, cy, colw, "%.0f");
            numbercell(V_QUAD, HICON_QUAD, col2, cy, colw, "%.0f s");
            cy += rowh;
            numbercell(V_ARMOUR, HICON_BLUE_ARMOUR + vals[V_ARMOURTYPE], px, cy, colw, "%.0f");
            loopi(3)
            {
                float ab = pt(46), bx = px + pw - (3 - i)*(ab + pt(5)) + pt(5);
                box b(bx, cy - pt(2), ab, pt(42));
                bool chosen = vals[V_ARMOURTYPE] == A_BLUE + i;
                sbui::feedback f = sbui::animate(b);
                sbui::pushscale(b, f.scale);
                sbui::fill(b, chosen ? CHOSEN : sbui::blend(CONTROL, CONTROLHOVER, f.hover), 255, pt(8));
                if(chosen) sbui::outline(b, max(pt(1.5f), 1.0f), PINK, 255, pt(8));
                itemicon(HICON_BLUE_ARMOUR + i, box(b.x + (ab - pt(30))/2, b.y + pt(6), pt(30), pt(30)));
                sbui::ripples(b, pt(8));
                sbui::popscale();
                if(sbui::clicked(b) && !chosen)
                {
                    vals[V_ARMOURTYPE] = A_BLUE + i;
                    setvar("loadoutpreset", P_CUSTOM);
                    shownpreset = P_CUSTOM;
                    savecustom();
                }
            }
            cy += rowh + pt(4);
            sbui::fill(box(px, cy, pw, max(pt(1), 1.0f)), CONTROLHOVER);
            cy += pt(14);

            loopi(GUN_PISTOL - GUN_SG + 1)
            {
                float cx = i&1 ? col2 : px;
                numbercell(V_AMMO + i, HICON_SG + i, cx, cy, colw, "%.0f");
                if(i&1) cy += rowh;
            }
            cy += pt(6);

            sbui::text("Invincible", px, cy + pt(3), pt(19), TEXT);
            bool inv = practiceinvincible != 0;
            if(sbui::toggle(box(px + pw - pt(52), cy, pt(52), pt(28)), inv) && !remote) setvar("practiceinvincible", inv ? 1 : 0);

            needed = (cy + pt(28) - y)/pt(1) + 16 + 50 + 16 + 32;
            box apply(px, y + h - pt(16) - pt(50), pw, pt(50));
            if(remote) sbui::fade(0.5f);
            if(sbui::button(apply, "apply", pt(21), PINK, 0xFFFFFF, 0xEB6E8C) && !remote) give();
        }
    }

    // loadout: shows or hides the practice loadout panel; loadout 1 only shows it
    ICOMMAND(loadout, "s", (char *show),
    {
        bool up = sbui::shownpanel() == (sbui::drawfn)loadoutpanel::drawpanel;
        if(up && !show[0]) sbui::showpanel(NULL);
        else if(!up) sbui::showpanel(loadoutpanel::drawpanel);
    });
}
