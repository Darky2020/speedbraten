// Named savestates: the saved state written to savestates/<map>/<name>.sbst so that it outlives the map
// and the client. Picking one makes it the saved state, which loadstate then loads; a run from it is
// segmented like any run with a load in it.

#include "game.h"

namespace game
{
    static const uint STATEFILEMAGIC = 0x54534253U; // "SBST"
    enum { STATEFILEVERSION = 1, MAXSTATENAME = 32 };

    // what a state file says about itself, read without its state
    struct namedstate
    {
        string name, map;
        int mode, snapversion;
        uint crc;
        statedetails details;
    };

    // a map name as one folder name
    static void statemapdir(char *dst, const char *map)
    {
        string m;
        copystring(m, map);
        for(char *c = m; *c; c++) if(*c == '/' || *c == '\\' || *c == ':') *c = '_';
        nformatstring(dst, MAXSTRLEN, "savestates/%s", m);
    }

    static void statefile(char *dst, const char *map, const char *name)
    {
        string dir;
        statemapdir(dir, map);
        nformatstring(dst, MAXSTRLEN, "%s/%s.sbst", dir, name);
    }

    static bool validstatename(const char *name)
    {
        int n = strlen(name);
        if(n < 1 || n > MAXSTATENAME || name[0] == '.' || name[0] == ' ' || name[n-1] == ' ') return false;
        for(const char *c = name; *c; c++) if(!isalnum(uchar(*c)) && !strchr(" _-.", *c)) return false;
        return true;
    }

    static const char *realstatepath(const char *file)
    {
        static string buf;
        copystring(buf, findfile(path(file, true), "wb"));
        return buf;
    }

    static void putstr(stream *f, const char *s)
    {
        int n = strlen(s);
        f->putlil<int>(n);
        f->write(s, n);
    }

    static bool getstr(stream *f, char *s, int size)
    {
        int n = f->getlil<int>();
        if(n < 0 || n >= size || f->read(s, n) != size_t(n)) return false;
        s[n] = '\0';
        return true;
    }

    static bool writestatefile(const char *file, const namedstate &h, const statecopy &c)
    {
        stream *f = opengzfile(path(file, true), "wb");
        if(!f) return false;
        f->putlil<uint>(STATEFILEMAGIC);
        f->putlil<int>(STATEFILEVERSION);
        putstr(f, h.name);
        putstr(f, h.map);
        f->putlil<int>(h.mode);
        f->putlil<uint>(h.crc);
        f->putlil<int>(h.snapversion);
        const statedetails &d = h.details;
        f->putlil<uint>(d.savedat);
        f->putlil<int>(d.runms);
        f->putlil<int>(d.health); f->putlil<int>(d.armour); f->putlil<int>(d.armourtype); f->putlil<int>(d.gun); f->putlil<int>(d.ammo);
        f->putlil<int>(c.tick);
        f->putlil<int>(c.settings.length());
        loopv(c.settings) { putstr(f, statesettingname(i)); f->putlil<int>(c.settings[i]); }
        f->putlil<int>(c.state.length());
        f->write(c.state.getbuf(), c.state.length());
        delete f;
        return true;
    }

    // reads the header of a state file, and with c its state too
    static bool readstatefile(const char *file, namedstate &h, statecopy *c)
    {
        stream *f = opengzfile(path(file, true), "rb");
        if(!f) return false;
        bool ok = f->getlil<uint>() == STATEFILEMAGIC && f->getlil<int>() == STATEFILEVERSION &&
                  getstr(f, h.name, sizeof(h.name)) && getstr(f, h.map, sizeof(h.map));
        if(ok)
        {
            h.mode = f->getlil<int>();
            h.crc = f->getlil<uint>();
            h.snapversion = f->getlil<int>();
            statedetails &d = h.details;
            d.savedat = f->getlil<uint>();
            d.runms = f->getlil<int>();
            d.health = f->getlil<int>(); d.armour = f->getlil<int>(); d.armourtype = f->getlil<int>(); d.gun = f->getlil<int>(); d.ammo = f->getlil<int>();
        }
        if(ok && c)
        {
            c->tick = f->getlil<int>();
            c->details = h.details;
            copystring(c->name, h.name);
            c->settings.setsize(0);
            loopi(statesettingcount()) c->settings.add(statesettingabsent(i));
            int n = f->getlil<int>();
            if(n < 0 || n > 256) ok = false;
            loopi(n)
            {
                string setting;
                if(!ok || !getstr(f, setting, sizeof(setting))) { ok = false; break; }
                int v = f->getlil<int>();
                loopj(statesettingcount()) if(!strcmp(statesettingname(j), setting)) c->settings[j] = v;
            }
            int len = ok ? f->getlil<int>() : -1;
            if(len <= 0 || len > (1<<24)) ok = false;
            else
            {
                c->state.setsize(0);
                c->state.growbuf(len);
                c->state.advance(len);
                if(f->read(c->state.getbuf(), len) != size_t(len)) ok = false;
            }
        }
        delete f;
        return ok;
    }

    // why a named state can't be picked on the map being played, NULL when it can
    static const char *staterefusal(const namedstate &h)
    {
        if(strcmp(h.map, getclientmap())) return "it is for another map";
        if(h.crc != getmapcrc()) return "it is for another version of this map";
        if(h.mode != gamemode) return "it is for another mode";
        if(h.snapversion != snapshotversion()) return "it was saved by a client with another savestate format";
        return NULL;
    }

    // the named states of a map, newest first
    static void liststates(const char *map, vector<namedstate> &out)
    {
        out.setsize(0);
        string dir;
        statemapdir(dir, map);
        vector<char *> files;
        listfiles(dir, "sbst", files);
        loopv(files)
        {
            defformatstring(file, "%s/%s.sbst", dir, files[i]);
            namedstate h;
            if(readstatefile(file, h, NULL) && !strcmp(h.name, files[i])) out.add(h);
        }
        files.deletearrays();
        loopi(out.length()) for(int j = i + 1; j < out.length(); j++)
            if(out[j].details.savedat > out[i].details.savedat) swap(out[i], out[j]);
    }

    // saves the saved state as name on the map being played; overwrite: replace one of that name
    static bool savenamedstate(const char *name, bool overwrite)
    {
        if(!validstatename(name)) { conoutf(CON_ERROR, "a state name is 1-%d letters, digits, spaces, _ - or .", MAXSTATENAME); return false; }
        statecopy c;
        if(!copysavedstate(c)) { conoutf(CON_ERROR, "no saved state to name: save one first"); return false; }
        string file;
        statefile(file, getclientmap(), name);
        if(!overwrite && fileexists(realstatepath(file), "r")) { conoutf(CON_ERROR, "a state named %s already exists on this map", name); return false; }
        namedstate h;
        copystring(h.name, name);
        copystring(h.map, getclientmap());
        h.mode = gamemode;
        h.crc = getmapcrc();
        h.snapversion = snapshotversion();
        h.details = c.details;
        if(!writestatefile(file, h, c)) { conoutf(CON_ERROR, "could not write %s", file); return false; }
        copystring(c.name, name);
        pickstatecopy(c);
        conoutf("\f2saved the state as %s", name);
        return true;
    }

    static bool picknamedstate(const char *name)
    {
        string file;
        statefile(file, getclientmap(), name);
        namedstate h;
        statecopy c;
        if(!readstatefile(file, h, &c)) { conoutf(CON_ERROR, "no state named %s on this map", name); return false; }
        if(const char *why = staterefusal(h)) { conoutf(CON_ERROR, "state %s can't be used: %s", name, why); return false; }
        pickstatecopy(c);
        return true;
    }

    static bool deletenamedstate(const char *map, const char *name)
    {
        string file;
        statefile(file, map, name);
        return remove(realstatepath(file)) == 0;
    }

    static bool renamenamedstate(const char *from, const char *to)
    {
        if(!validstatename(to)) { conoutf(CON_ERROR, "a state name is 1-%d letters, digits, spaces, _ - or .", MAXSTATENAME); return false; }
        string src, dst;
        statefile(src, getclientmap(), from);
        statefile(dst, getclientmap(), to);
        namedstate h;
        statecopy c;
        if(!readstatefile(src, h, &c)) { conoutf(CON_ERROR, "no state named %s on this map", from); return false; }
        if(fileexists(realstatepath(dst), "r")) { conoutf(CON_ERROR, "a state named %s already exists on this map", to); return false; }
        // the name is in the file too: written anew under the new name, then the old file goes
        copystring(h.name, to);
        if(!writestatefile(dst, h, c)) { conoutf(CON_ERROR, "could not write %s", dst); return false; }
        remove(realstatepath(src));
        return true;
    }

    // deletes every named state of the map being played; returns how many
    static int clearnamedstates()
    {
        vector<namedstate> list;
        liststates(getclientmap(), list);
        int n = 0;
        loopv(list) if(deletenamedstate(getclientmap(), list[i].name)) n++;
        return n;
    }

    ICOMMAND(savestatenamed, "si", (char *name, int *overwrite), savenamedstate(name, *overwrite != 0));
    ICOMMAND(pickstate, "s", (char *name), { if(picknamedstate(name)) conoutf("\f2state %s is the saved state", name); });
    ICOMMAND(loadstatenamed, "s", (char *name), { if(picknamedstate(name)) requestloadstate(); });
    ICOMMAND(deletestate, "s", (char *name), { if(deletenamedstate(getclientmap(), name)) conoutf("deleted state %s", name); else conoutf(CON_ERROR, "no state named %s on this map", name); });
    ICOMMAND(renamestate, "ss", (char *from, char *to), { if(renamenamedstate(from, to)) conoutf("renamed state %s to %s", from, to); });
    ICOMMAND(clearstates, "", (), conoutf("deleted %d named states of this map", clearnamedstates()));
    ICOMMAND(clearquicksaves, "", (), { int n = mapsavedstatecount(); clearmapsavedstates(); conoutf("forgot the saved states of %d maps", n); });
    ICOMMAND(liststates, "", (),
    {
        vector<namedstate> list;
        liststates(getclientmap(), list);
        if(list.empty()) { conoutf("no named states on this map"); return; }
        loopv(list)
        {
            const namedstate &h = list[i];
            const char *why = staterefusal(h);
            if(h.details.runms >= 0) conoutf("%s: run %d.%03d s, %d hp%s%s", h.name, h.details.runms/1000, h.details.runms%1000, h.details.health, why ? " - " : "", why ? why : "");
            else conoutf("%s: %d hp%s%s", h.name, h.details.health, why ? " - " : "", why ? why : "");
        }
    });

    // the savestate menu (/savestates): the saved state on top, saved under a name with "save as"; the
    // map's named states below, a click makes one the saved state (loadstate loads it)
    namespace statesmenu
    {
        using sbui::box;
        using sbui::pt;

        static const int TEXT = 0xF2F4F8, SUBTEXT = 0xD5DAE3, PINK = 0xE05A7A, CHOSEN = 0x8F2E49, CARD = 0x161A23,
                         CONTROL = 0x1B2130, CONTROLHOVER = 0x2A3142, BAR = 0x0B0D12, ROWSHADE = 0x12151C, RED = 0xFF8A8A;
        enum { F_SAVEAS = 9100, F_RENAME = 9101, S_LIST = 9102 };
        enum { MENU_DELETE = 9110, MENU_CLEAR = 9111, MENU_FORGET = 9112 };

        static vector<namedstate> states;
        static bool dirty = true;
        static string saveas = "", renamebuf = "", renaming = "", deleting = "", deletingmap = "";

        static void refresh()
        {
            liststates(getclientmap(), states);
            dirty = false;
        }

        static const char *savedwhen(uint when)
        {
            static string buf;
            if(!when) return "";
            time_t t = time_t(when);
            strftime(buf, sizeof(buf), "%d %b %H:%M", localtime(&t));
            return buf;
        }

        static const char *const ITEMS = "packages/hud/items.png";

        // an icon then text at x; returns where the cell ends
        static float iconcell(float x, float y, float size, int hicon, const char *sbicon, const char *s, int fg)
        {
            float is = size*1.35f;
            if(hicon >= 0) sbui::imagecell(ITEMS, box(x, y + (size - is)/2 + pt(1), is, is), 4, 4, hicon);
            else sbui::icon(sbicon, x + (is - size)/2, y + pt(1), size, fg);
            sbui::text(s, x + is + pt(6), y, size, fg);
            return x + is + pt(6) + sbui::textwidth(s, size);
        }

        // health, armour, and the held gun with its ammo, from x; each cell takes at least cellw
        static void itemcells(const statedetails &d, float x, float y, float size, float cellw, int fg)
        {
            defformatstring(hp, "%d", d.health);
            x = max(iconcell(x, y, size, HICON_HEALTH, NULL, hp, fg) + pt(12), x + cellw);
            defformatstring(ar, "%d", d.armour);
            x = max(iconcell(x, y, size, HICON_BLUE_ARMOUR + clamp(d.armourtype, 0, 2), NULL, ar, fg) + pt(12), x + cellw);
            defformatstring(am, "%d", d.ammo);
            if(d.gun >= GUN_FIST && d.gun <= GUN_PISTOL) iconcell(x, y, size, HICON_FIST + d.gun, NULL, d.gun == GUN_FIST ? "" : am, fg);
        }

        static void drawcurrent(const box &card)
        {
            sbui::fill(card, CARD, 200, pt(12));
            float x = card.x + pt(16), w = card.w - pt(32), y = card.y + pt(14);
            sbui::text("saved state", x, y, pt(18), TEXT);
            y += pt(40);
            statedetails d;
            const char *name = NULL;
            if(!savedstateinfo(d, name))
            {
                sbui::text("none on this map", x, y, pt(17), SUBTEXT);
                return;
            }
            sbui::text(name[0] ? name : "quick save", x, y, pt(22), name[0] ? PINK : TEXT, 255, w);
            y += pt(34);
            iconcell(x, y, pt(17), -1, "stopwatch", d.runms >= 0 ? formatruntime(d.runms) : "no run", SUBTEXT);
            y += pt(34);
            itemcells(d, x, y, pt(17), pt(84), SUBTEXT);
            y += pt(34);
            iconcell(x, y, pt(17), -1, "calendar", savedwhen(d.savedat), SUBTEXT);
            y += pt(46);
            box loadb(x, y, w, pt(42));
            if(sbui::iconbutton(loadb, "play", "load", pt(17), PINK, 0xFFFFFF, 0xEB7590)) { sbui::closeandrun("loadstate"); return; }
            y += pt(62);
            sbui::text("save as", x, y, pt(17), TEXT);
            y += pt(30);
            float bw = sbui::textwidth("save", pt(16)) + pt(32);
            box field(x, y, w - bw - pt(8), pt(40));
            sbui::textfield(F_SAVEAS, field, saveas, MAXSTATENAME, "name", pt(17));
            box saveb(x + w - bw, y, bw, pt(40));
            bool go = sbui::button(saveb, "save", pt(16), CONTROL, TEXT, CONTROLHOVER) || sbui::submitted(F_SAVEAS);
            if(go && saveas[0])
            {
                sbui::toastscope ts(sbui::TOAST_ERRORS);
                if(savenamedstate(saveas, false)) { saveas[0] = '\0'; dirty = true; }
            }
        }

        // where the run time, items and saved columns start, 0 for one that doesn't fit: the names keep
        // the width of the longest, and the columns go from the right when the row is too narrow for both
        static float runcol, itemcol, savedcol, namewidth;
        static const float ITEMCELL = 70;

        static void layoutcolumns(float x, float end)
        {
            float need = pt(120);
            loopv(states) need = max(need, sbui::textwidth(states[i].name, pt(17)) + pt(16));
            float runw = sbui::textwidth("0:00.000", pt(16)) + pt(40), itemw = 3*pt(ITEMCELL) + pt(10),
                  savedw = sbui::textwidth("30 Dec 23:59", pt(16)) + pt(34);
            bool saved = true, items = true, run = true;
            while(end - x - (run ? runw : 0) - (items ? itemw : 0) - (saved ? savedw : 0) < need && (saved || items || run))
            {
                if(saved) saved = false;
                else if(items) items = false;
                else run = false;
            }
            float c = end;
            savedcol = saved ? (c -= savedw) : 0;
            itemcol = items ? (c -= itemw) : 0;
            runcol = run ? (c -= runw) : 0;
            namewidth = c - x - pt(12);
        }

        static void drawrow(const namedstate &h, const box &row, bool shade)
        {
            float x = row.x + pt(12), ty = row.y + pt(10), s = pt(16);
            statedetails d;
            const char *cur = NULL;
            bool current = savedstateinfo(d, cur) && !strcmp(cur, h.name);
            const char *why = staterefusal(h);
            if(current) sbui::fill(row, CHOSEN, 230, pt(8));
            else if(sbui::hovered(row) && !why) sbui::fill(row, CONTROLHOVER, 255, pt(8));
            else if(shade) sbui::fill(row, ROWSHADE, 150, pt(8));
            float bw = pt(34), bx = row.x + row.w - pt(8);
            // buttons right to left: delete, rename, load
            box delb(bx - bw, row.y + pt(6), bw, row.h - pt(12)); bx -= bw + pt(6);
            box renb(bx - bw, row.y + pt(6), bw, row.h - pt(12)); bx -= bw + pt(6);
            box loadb(bx - bw, row.y + pt(6), bw, row.h - pt(12)); bx -= bw + pt(10);
            bool onbutton = sbui::hovered(delb) || sbui::hovered(renb) || (!why && sbui::hovered(loadb));
            float namew = namewidth, detailx = x + namew + pt(12);
            if(!strcmp(renaming, h.name))
            {
                box field(x - pt(4), row.y + pt(4), namew, row.h - pt(8));
                sbui::textfield(F_RENAME, field, renamebuf, MAXSTATENAME, NULL, s);
                if(sbui::submitted(F_RENAME))
                {
                    sbui::toastscope ts(sbui::TOAST_ERRORS);
                    if(strcmp(renamebuf, h.name) && renamenamedstate(h.name, renamebuf))
                    {
                        if(current) { statecopy c; if(copysavedstate(c)) { copystring(c.name, renamebuf); pickstatecopy(c); } }
                        dirty = true;
                    }
                    renaming[0] = '\0';
                }
            }
            else
            {
                sbui::text(h.name, x, ty, pt(17), current ? 0xFFFFFF : TEXT, 255, namew);
            }
            if(why) sbui::text(why, detailx, ty, s, RED, 255, bx - detailx);
            else
            {
                int fg = current ? 0xFFFFFF : SUBTEXT;
                const statedetails &d = h.details;
                if(runcol) iconcell(runcol, ty, s, -1, "stopwatch", d.runms >= 0 ? formatruntime(d.runms) : "-", fg);
                if(itemcol) itemcells(d, itemcol, ty, s, pt(ITEMCELL), fg);
                if(savedcol) iconcell(savedcol, ty, s, -1, "calendar", savedwhen(d.savedat), fg);
            }
            if(!why && sbui::iconbutton(loadb, "play", "", s, CONTROL, TEXT, CONTROLHOVER))
            {
                sbui::toastscope ts(sbui::TOAST_ERRORS);
                if(picknamedstate(h.name)) { sbui::closeandrun("loadstate"); return; }
            }
            sbui::tooltip(loadb, "load", NULL);
            if(sbui::iconbutton(renb, "pencil", "", s, CONTROL, TEXT, CONTROLHOVER))
            {
                copystring(renaming, h.name);
                copystring(renamebuf, h.name);
                sbui::focusfield(F_RENAME);
            }
            sbui::tooltip(renb, "rename", NULL);
            if(sbui::iconbutton(delb, "trash", "", s, CONTROL, TEXT, CONTROLHOVER))
            {
                copystring(deleting, h.name);
                copystring(deletingmap, h.map);
                sbui::openmenu(MENU_DELETE, delb.x - pt(120), delb.y + delb.h);
            }
            sbui::tooltip(delb, "delete", NULL);
            if(!why && !onbutton && renaming[0] == '\0' && sbui::clicked(row))
            {
                sbui::toastscope ts(sbui::TOAST_ERRORS);
                picknamedstate(h.name);
            }
        }

        static void drawlist(const box &card)
        {
            sbui::fill(card, CARD, 200, pt(12));
            float x = card.x + pt(16), w = card.w - pt(32), y = card.y + pt(14);
            sbui::text("named states", x, y, pt(18), TEXT);
            y += pt(44);
            // the rows' own inset and buttons, as drawrow lays them out
            layoutcolumns(x + pt(12), x + w - pt(12) - pt(8) - 3*pt(34) - 2*pt(6) - pt(10));
            float footh = pt(64);
            box view(x, y, w, card.y + card.h - footh - y);
            float rowh = pt(42);
            float off = sbui::scroll(S_LIST, view, states.length()*rowh);
            sbui::beginclip(view);
            for(int i = max(int(off/rowh), 0); i < states.length(); i++)
            {
                float ry = view.y + i*rowh - off;
                if(ry > view.y + view.h) break;
                drawrow(states[i], box(view.x, ry, view.w - pt(12), rowh - pt(2)), i&1);
            }
            sbui::endclip();
            if(states.empty()) sbui::text("no named states on this map", x + pt(8), view.y + pt(8), pt(16), SUBTEXT);
            float fy = card.y + card.h - footh;
            sbui::fill(box(x, fy, w, max(pt(1), 1.0f)), CONTROLHOVER);
            int maps = mapsavedstatecount();
            if(states.length())
            {
                defformatstring(clear, "delete all %d", states.length());
                float cw = sbui::textwidth(clear, pt(16)) + pt(56);
                box cb(x, fy + pt(12), cw, pt(40));
                if(sbui::iconbutton(cb, "trash", clear, pt(16), CONTROL, TEXT, CONTROLHOVER)) sbui::openmenu(MENU_CLEAR, cb.x, cb.y - pt(50));
            }
            if(maps)
            {
                defformatstring(forget, "forget quick saves (%d %s)", maps, maps == 1 ? "map" : "maps");
                float fw = sbui::textwidth(forget, pt(16)) + pt(32);
                box fb(x + w - fw, fy + pt(12), fw, pt(40));
                if(sbui::button(fb, forget, pt(16), CONTROL, TEXT, CONTROLHOVER)) sbui::openmenu(MENU_FORGET, fb.x, fb.y - pt(50));
            }
        }

        static void drawmenus()
        {
            defformatstring(del, "delete %s", deleting);
            const char *delitems[1] = { del };
            if(sbui::menu(MENU_DELETE, delitems, 1, pt(16)) == 0)
            {
                deletenamedstate(deletingmap, deleting);
                if(!strcmp(renaming, deleting)) renaming[0] = '\0';
                dirty = true;
            }
            defformatstring(clear, "delete %d named states", states.length());
            const char *clearitems[1] = { clear };
            if(sbui::menu(MENU_CLEAR, clearitems, 1, pt(16)) == 0) { clearnamedstates(); dirty = true; }
            const char *forgetitems[1] = { "forget them" };
            if(sbui::menu(MENU_FORGET, forgetitems, 1, pt(16)) == 0) clearmapsavedstates();
        }

        static void draw(float w, float h)
        {
            if(dirty) refresh();
            sbui::fill(box(0, 0, w, h), 0x10131A, 120);
            float barh = pt(96), pad = pt(24);
            sbui::fill(box(0, 0, w, barh), BAR, 140);
            float cw = sbui::textwidth("close", pt(17)) + pt(56);
            if(sbui::iconbutton(box(w - pad - cw, pt(27), cw, pt(42)), "x", "close", pt(17), CONTROL, TEXT, CONTROLHOVER)) { sbui::closescreen(); return; }
            sbui::text("savestates", pad, pt(14), pt(42), 0xFFFFFF);
            sbui::text(getclientmap()[0] ? getclientmap() : "no map", pad, pt(64), pt(16), SUBTEXT);
            sbui::fill(box(0, barh, w, pt(2)), PINK);
            float top = barh + pt(2) + pt(16), lw = min((w - 2*pad)*0.3f, pt(380));
            drawcurrent(box(pad, top, lw, h - top - pt(20)));
            drawlist(box(pad + lw + pt(16), top, w - 2*pad - lw - pt(16), h - top - pt(20)));
            drawmenus();
        }

        static bool back()
        {
            if(renaming[0]) { renaming[0] = '\0'; return true; }
            return false;
        }

        static void open()
        {
            dirty = true;
            renaming[0] = saveas[0] = '\0';
            sbui::openscreen("savestates");
        }
        ICOMMAND(savestates, "", (), open());

        static struct registerer
        {
            registerer() { sbui::addscreen("savestates", draw, back); }
        } registered;
    }
}
