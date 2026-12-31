// The replays screen (/replays): your saved replays as a filtered, scrolling list with the chosen
// one's details and actions beside it, the render options, and the replays
// shared in the hub. It runs the replay commands of replayfile.cpp, inputs.cpp and hub.cpp.

#include "game.h"
#include "sbcompat.h"
#include "inputs.h"

extern int mainmenu;

namespace game
{
    using sbui::box;
    using sbui::pt;

    enum { TAB_MINE = 0, TAB_SHARED };
    enum { MENU_DELETE = 1 };
    enum { FIELD_MAP = 1, FIELD_RENAME, FIELD_FPS, FIELD_TAIL, FIELD_CUSTOMW, FIELD_CUSTOMH, FIELD_CLEANUPN, FIELD_SMOOTH };

    static const int TEXT = 0xF2F4F8, SUBTEXT = 0xE6E9EF, PINK = 0xE05A7A, CARD = 0x161A23, CONTROL = 0x1B2130,
                     CONTROLHOVER = 0x2A3142, BAR = 0x0B0D12, GREEN = 0x40FF80, YELLOW = 0xFFFF40, ORANGE = 0xFF8040, RED = 0xFF6060;

    struct reprow
    {
        string file, name, date, time, map, mode, player, runtime, length, size, verdict;
        int maps, modenum, flagrun, race, splices, finished, kept, pb, assisted, outdated;
        bool verdictread;
    };

    static int tab = TAB_MINE;
    static vector<reprow> reps; // the first rows of the filtered list, more loaded as it is scrolled
    static int selected = -1, nfiltered = 0, shownrows = 0, lastrefilter = 0;
    static bool loading = false;
    static const int ROWPAGE = 100;
    static string saved = "", totalsize = "", mapfilter = "", newname = "";
    static bool rendering = false;
    static int seendeletions = 0;

    static void csstr(const char *cmd, char *out, int len)
    {
        char *s = executestr(cmd);
        copystring(out, s ? s : "", len);
        delete[] s;
    }

    static void field(int i, const char *name, char *out, int len)
    {
        defformatstring(cmd, "replayfield %d %s", i, name);
        csstr(cmd, out, len);
    }

    static int intfield(int i, const char *name)
    {
        defformatstring(cmd, "replayfield %d %s", i, name);
        return execute(cmd);
    }

    static int ivar(const char *name)
    {
        ident *id = getident(name);
        return id && id->type == ID_VAR ? *id->storage.i : 0;
    }

    static void loadrow(int i, reprow &r)
    {
        field(i, "file", r.file, sizeof(r.file));
        field(i, "name", r.name, sizeof(r.name));
        field(i, "date", r.date, sizeof(r.date));
        field(i, "time", r.time, sizeof(r.time));
        field(i, "map", r.map, sizeof(r.map));
        field(i, "mode", r.mode, sizeof(r.mode));
        field(i, "player", r.player, sizeof(r.player));
        field(i, "runtime", r.runtime, sizeof(r.runtime));
        field(i, "length", r.length, sizeof(r.length));
        field(i, "size", r.size, sizeof(r.size));
        r.maps = intfield(i, "maps");
        r.modenum = intfield(i, "modenum");
        r.flagrun = intfield(i, "flagrun");
        r.race = intfield(i, "race");
        r.splices = intfield(i, "splices");
        r.finished = intfield(i, "finished");
        r.kept = intfield(i, "kept");
        r.pb = intfield(i, "pb");
        r.assisted = intfield(i, "assisted");
        r.outdated = intfield(i, "outdated");
        r.verdict[0] = '\0';
        r.verdictread = false;
    }

    // rows past those loaded, up to shownrows
    static void appendrows()
    {
        for(int i = reps.length(); i < min(nfiltered, shownrows); i++) loadrow(i, reps.add());
    }

    static void loadrows(bool keepselection = true)
    {
        string keep = "";
        if(keepselection && reps.inrange(selected)) copystring(keep, reps[selected].file);
        reps.setsize(0);
        selected = -1;
        loopi(min(nfiltered, shownrows))
        {
            reprow &r = reps.add();
            loadrow(i, r);
            if(keep[0] && !strcmp(r.file, keep)) selected = i;
        }
        if(selected < 0 && reps.length()) selected = 0;
        if(reps.inrange(selected)) copystring(newname, reps[selected].name);
        csstr("replaytotalsize", totalsize, sizeof(totalsize));
    }

    static void refilter(bool keepselection = true)
    {
        nfiltered = replayrefilter();
        loadrows(keepselection);
        lastrefilter = totalmillis;
    }

    static void updatesaved()
    {
        string counted;
        replaylistedsize(counted, sizeof(counted));
        int n = atoi(counted);
        const char *size = strchr(counted, ',');
        formatstring(saved, "%d replay%s saved%s%s", n, n == 1 ? "" : "s", size ? "," : "", size ? size + 1 : "");
    }

    // lists the folders again; headers are checked over the next frames unless the cache has them all
    static void rescan()
    {
        replaylistbegin();
        shownrows = ROWPAGE;
        loading = replaylistload(8) > 0;
        refilter(false);
        if(!loading) updatesaved();
    }

    static void loadstep()
    {
        if(!loading) return;
        loading = replaylistload(10) > 0;
        if(!loading || totalmillis - lastrefilter > 250) refilter();
        if(!loading) updatesaved();
    }

    static const char *verdictof(reprow &r)
    {
        if(!r.verdictread)
        {
            int i = int(&r - reps.getbuf());
            field(i, "verdict", r.verdict, sizeof(r.verdict));
            r.verdictread = true;
        }
        return r.verdict;
    }

    static void choose(int i)
    {
        if(!reps.inrange(i) || i == selected) return;
        selected = i;
        copystring(newname, reps[i].name);
        rendering = false;
    }

    // replays added to the selection with ctrl (cmd) or shift, by file: rows reload as the list
    // is filtered or scrolled. Two or more are watched together (blobwatch).
    static vector<char *> marked;

    static int markedindex(const char *file) { loopv(marked) if(!strcmp(marked[i], file)) return i; return -1; }
    static bool ismarked(int i) { return reps.inrange(i) && markedindex(reps[i].file) >= 0; }
    static void mark(int i) { if(reps.inrange(i) && !ismarked(i)) marked.add(newstring(reps[i].file)); }
    static void clearmarked() { marked.deletearrays(); }

    static void clickrow(int i)
    {
        int mods = SDL_GetModState();
        if(mods & KMOD_SHIFT && reps.inrange(selected))
        {
            clearmarked();
            for(int k = min(i, selected); k <= max(i, selected); k++) mark(k);
            return;
        }
        if(mods & (KMOD_CTRL | KMOD_GUI))
        {
            if(marked.empty()) mark(selected);
            int m = markedindex(reps[i].file);
            if(m >= 0) delete[] marked.remove(m); else mark(i);
            if(m < 0) choose(i);
            return;
        }
        clearmarked();
        choose(i);
    }

    // "2026-12-22" as "22 Dec", or "22 Dec 2026" with year
    static void shortdate(const char *date, char *out, int len, bool year)
    {
        static const char * const months[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
        int y = 0, m = 0, d = 0;
        if(sscanf(date, "%d-%d-%d", &y, &m, &d) != 3 || m < 1 || m > 12) { copystring(out, date, len); return; }
        if(year) nformatstring(out, len, "%d %s %d", d, months[m-1], y);
        else nformatstring(out, len, "%d %s", d, months[m-1]);
    }

    static const char *kindicon(const reprow &r)
    {
        if(r.race) return "stopwatch";
        if(r.flagrun) return "flag";
        if(!strcmp(r.mode, "dmsp")) return "skull";
        return "person";
    }

    // a tag: icon and word on a dark chip; returns its width
    static float chip(const char *icon, const char *label, float x, float y, int colour, bool draw = true)
    {
        float size = pt(15), w = size + pt(5) + sbui::textwidth(label, size) + pt(16);
        if(draw)
        {
            sbui::fill(box(x, y, w, pt(26)), BAR, 255, pt(6));
            sbui::icon(icon, x + pt(7), y + pt(5.5f), size, colour);
            sbui::text(label, x + pt(7) + size + pt(5), y + pt(5), size, colour);
        }
        return w;
    }

    struct tag { const char *icon, *label; int colour; };

    static void tagsof(reprow &r, vector<tag> &tags)
    {
        if(r.pb) { tag &t = tags.add(); t.icon = "trophy"; t.label = "PB"; t.colour = GREEN; }
        if(r.kept) { tag &t = tags.add(); t.icon = "lock"; t.label = "kept"; t.colour = YELLOW; }
        if(r.splices) { tag &t = tags.add(); t.icon = "scissors"; t.label = "seg"; t.colour = ORANGE; }
        if(r.assisted) { tag &t = tags.add(); t.icon = "wand"; t.label = "assisted"; t.colour = RED; }
        const char *v = verdictof(r);
        if(!strcmp(v, "valid")) { tag &t = tags.add(); t.icon = "shieldok"; t.label = "verified"; t.colour = GREEN; }
        else if(!strcmp(v, "unverified")) { tag &t = tags.add(); t.icon = "shieldq"; t.label = "unverified"; t.colour = YELLOW; }
        else if(v[0]) { tag &t = tags.add(); t.icon = "shieldno"; t.label = "rejected"; t.colour = RED; }
    }

    // an icon and a word, as a label before controls; returns its width
    static float iconlabel(const char *icon, const char *label, float x, float y, float size, int colour)
    {
        sbui::icon(icon, x, y + size*0.05f, size, colour);
        sbui::text(label, x + size*1.4f, y, size, colour);
        return size*1.4f + sbui::textwidth(label, size);
    }

    static void mappicture(const char *map, const box &b, float radius, int corners = sbui::ALLCORNERS)
    {
        defformatstring(path, "packages/base/%s.jpg", map);
        if(map[0] && sbui::image(path, b, 255, radius, corners)) return;
        sbui::fill(b, 0x232A3A, 255, radius, corners);
        float s = min(b.w, b.h)*0.45f;
        sbui::icon("map", b.x + (b.w - s)/2, b.y + (b.h - s)/2, s, 0x8A93A6);
    }

    static void quotedcmd(char *out, int len, const char *cmd, const char *file, const char *rest = "")
    {
        nformatstring(out, len, "%s %s%s", cmd, escapestring(file), rest);
    }

    // ---- filters ----

    static bool pillrow(const char *icon, const char *label, float x, float y, float labelw, const char * const *items, const char * const *icons, int n, const char *var, float *w = NULL)
    {
        float size = pt(16);
        iconlabel(icon, label, x, y + pt(8), size, TEXT);
        float pw = 0;
        int hit = sbui::pills(x + labelw, y, items, n, ivar(var), size, &pw, icons);
        if(w) *w = labelw + pw;
        if(hit < 0 || hit == ivar(var)) return false;
        setvar(var, hit);
        return true;
    }

    static float drawfilters(float x, float y, float w)
    {
        static const char * const kinds[] = { "all", "sp", "dmsp", "flagrun", "race" };
        static const char * const kindicons[] = { "pad", "person", "skull", "flag", "stopwatch" };
        static const char * const flagmodes[] = { "all", "effic", "insta", "weaponless" };
        static const char * const results[] = { "all", "finished", "DNF" };
        static const char * const resulticons[] = { "", "check", "xcircle" };
        static const char * const assisted[] = { "any", "no", "yes" };
        bool changed = false;
        float lw = pt(96), rw = 0, gap = pt(28);
        changed |= pillrow("pad", "kind", x, y, lw, kinds, kindicons, 5, "replayfilterkind", &rw);
        if(ivar("replayfilterkind") == 3) changed |= pillrow("flag", "mode", x + rw + gap, y, pt(72), flagmodes, NULL, 4, "replayfilterflagmode");
        y += pt(44);
        float cx = x;
        changed |= pillrow("check", "result", cx, y, lw, results, resulticons, 3, "replayfilterresult", &rw);
        cx += rw + gap;
        changed |= pillrow("wand", "assisted", cx, y, pt(100), assisted, NULL, 3, "replayfilterassisted", &rw);
        cx += rw + gap;
        cx += iconlabel("star", "only", cx, y + pt(8), pt(16), TEXT) + pt(10);
        static const char * const onlys[] = { "segmented", "kept", "PBs" };
        static const char * const onlyicons[] = { "scissors", "lock", "trophy" };
        static const char * const onlyvars[] = { "replayfilterseg", "replayfilterkept", "replayfilterpb" };
        loopi(3)
        {
            float pw = 0;
            bool on = ivar(onlyvars[i]) != 0;
            if(sbui::pills(cx, y, &onlys[i], 1, on ? 0 : -1, pt(16), &pw, &onlyicons[i]) == 0) { setvar(onlyvars[i], on ? 0 : 1); changed = true; }
            cx += pw + pt(4);
        }
        if(changed) refilter();
        return y + pt(36) + pt(12);
    }

    // ---- the list ----

    struct columns { float pic, map, date, time, length, size; };

    // fills exactly x..x+w: length and size at the right end, the spare width shared by the map and the time with its tags
    static columns layoutcolumns(float x, float w)
    {
        columns c;
        float gap = pt(14), datew = pt(130), timew = pt(110), lengthw = pt(58), sizew = pt(82);
        float rest = max(w - (pt(6) + pt(76) + datew + timew + lengthw + sizew + 5*gap + pt(10)), 0.0f);
        float mapw = clamp(rest*0.45f, min(rest, pt(170)), pt(320));
        c.pic = x + pt(6);
        c.map = c.pic + pt(76) + gap;
        c.date = c.map + mapw + gap;
        c.time = c.date + datew + gap;
        c.size = x + w - pt(10) - sizew;
        c.length = c.size - gap - lengthw;
        return c;
    }

    static void drawrow(int i, const box &b, const columns &c)
    {
        reprow &r = reps[i];
        bool sel = marked.length() >= 2 ? ismarked(i) : i == selected;
        sbui::feedback rf = sbui::animate(b, 0);
        sbui::fill(b, sel ? 0x8F2E49 : sbui::blend(i&1 ? 0x12151C : CARD, CONTROL, rf.hover), 255, pt(10));
        sbui::ripples(b, pt(10));
        if(sel) sbui::outline(b, max(pt(2), 1.0f), PINK, 255, pt(10));
        mappicture(r.map, box(c.pic, b.y + pt(6), pt(76), pt(52)), pt(7));
        float mw = c.date - c.map - pt(14);
        sbui::text(r.map, c.map, b.y + pt(9), pt(19), TEXT, 255, mw);
        int sub = sel ? 0xFFE3EA : SUBTEXT;
        sbui::icon(kindicon(r), c.map, b.y + pt(37), pt(16), sub);
        sbui::text(r.mode, c.map + pt(22), b.y + pt(36), pt(16), sub, 255, mw - pt(22));
        string when, day;
        shortdate(r.date, day, sizeof(day), false);
        formatstring(when, "%s %s", day, r.time);
        sbui::text(when, c.date, b.y + pt(22), pt(17), TEXT);
        if(r.finished) sbui::text(r.runtime, c.time, b.y + pt(21), pt(19), sel ? 0xFFFFFF : GREEN);
        else chip("xcircle", "DNF", c.time, b.y + pt(19), ORANGE);
        sbui::text(r.length, c.length, b.y + pt(22), pt(17), TEXT);
        sbui::text(r.size, c.size, b.y + pt(22), pt(17), TEXT);
        vector<tag> tags;
        tagsof(r, tags);
        float tx = c.time + (r.finished ? sbui::textwidth(r.runtime, pt(19)) : chip("xcircle", "DNF", 0, 0, 0, false)) + pt(10), tend = c.length - pt(10);
        loopv(tags)
        {
            float tw = chip(tags[i].icon, tags[i].label, 0, 0, 0, false);
            if(tx + tw > tend) break;
            chip(tags[i].icon, tags[i].label, tx, b.y + pt(19), tags[i].colour);
            tx += tw + pt(6);
        }
        if(sbui::clicked(b)) clickrow(i);
    }

    static void drawlist(const box &area)
    {
        columns c = layoutcolumns(area.x, area.w - pt(12));
        float hy = area.y;
        // a click sorts by the column, a second click reverses it, a third goes back to newest first
        static const char * const heads[] = { "map", "date", "time", "length", "size" };
        static const char * const headicons[] = { "map", "calendar", "stopwatch", "clock", "disk" };
        static const int headkeys[] = { 1, 2, 3, 4, 5 };
        float hx[6] = { c.map, c.date, c.time, c.length, c.size, area.x + area.w - pt(12) };
        int key = ivar("replaysortkey"), desc = ivar("replaysortdesc");
        loopi(5)
        {
            int k = headkeys[i];
            bool on = k && key == k;
            int colour = on ? 0xFFFFFF : 0xD5DAE3;
            box hb(hx[i] - pt(6), hy - pt(4), hx[i+1] - hx[i] - pt(4), pt(26));
            if(k) { sbui::feedback hf = sbui::animate(hb, 0); if(hf.hover > 0) sbui::fill(hb, CONTROL, int(255*hf.hover), pt(6)); sbui::ripples(hb, pt(6)); }
            float lw = iconlabel(headicons[i], heads[i], hx[i], hy, pt(16), colour);
            if(on) sbui::icon(desc ? "chevrondown" : "chevronup", hx[i] + lw + pt(6), hy + pt(1), pt(16), PINK);
            if(k && sbui::clicked(hb))
            {
                if(!on) { setvar("replaysortkey", k); setvar("replaysortdesc", 0); }
                else if(!desc) setvar("replaysortdesc", 1);
                else { setvar("replaysortkey", 0); setvar("replaysortdesc", 0); }
                refilter();
            }
        }
        box view(area.x, area.y + pt(30), area.w, area.h - pt(30));
        float rowh = pt(64), step = rowh + pt(6), content = nfiltered*step;
        if(reps.empty())
        {
            sbui::text(loading ? "loading.." : "no replays", area.x + pt(10), view.y + pt(16), pt(20), SUBTEXT);
            return;
        }
        float off = sbui::scroll(10, view, content);
        int needed = min(int((off + view.h)/step) + 1, nfiltered);
        if(needed + 5 > reps.length() && reps.length() < nfiltered)
        {
            shownrows = max(shownrows, (needed/ROWPAGE + 1)*ROWPAGE);
            appendrows();
        }
        sbui::beginclip(view);
        int first = max(int(off/step), 0);
        for(int i = first; i < reps.length(); i++)
        {
            float y = view.y + i*step - off;
            if(y > view.y + view.h) break;
            drawrow(i, box(area.x, y, area.w - pt(12), rowh), c);
        }
        sbui::endclip();
    }

    // ---- the chosen replay ----

    static bool actionbutton(const box &b, const char *icon, const char *label, int fg = TEXT)
    {
        return sbui::iconbutton(b, icon, label, pt(17), CONTROLHOVER, fg, 0x3A4459);
    }

    static bool primarybutton(const box &b, const char *icon, const char *label)
    {
        bool hit = sbui::iconbutton(b, icon, label, pt(18), 0x8F2E49, 0xFFFFFF, 0xA3385A);
        sbui::outline(b, max(pt(2), 1.0f), PINK, 255, pt(6));
        return hit;
    }

    static string closecmd = ""; // an action that leaves the screen, run once the panel is drawn
    static bool reloadrows = false;

    // the chosen replay's panel from top down; returns where it ends
    static float drawdetailsbody(const box &panel, float top)
    {
        reprow &r = reps[selected];
        float pad = pt(18), x = panel.x + pad, w = panel.w - 2*pad;

        box banner(panel.x, top, panel.w, pt(96));
        mappicture(r.map, banner, pt(14), sbui::TOPLEFT|sbui::TOPRIGHT);
        sbui::fill(banner, BAR, 140, pt(14), sbui::TOPLEFT|sbui::TOPRIGHT);
        defformatstring(title, "%s %s", r.map, r.finished ? r.runtime : "DNF");
        float sbw = sbui::textwidth("stats", pt(15)) + pt(48);
        sbui::text(title, x, banner.y + banner.h - pt(64), pt(24), 0xFFFFFF, 255, w - sbw - pt(8));
        if(r.finished && sbui::iconbutton(box(panel.x + panel.w - pad - sbw, banner.y + pt(12), sbw, pt(34)), "stopwatch", "stats", pt(15), CONTROL, TEXT, CONTROLHOVER))
        {
            defformatstring(cmd, "stats %s %s %d", escapestring(r.map), r.flagrun ? "flagrun" : r.race ? "race" : "sp", r.race ? 0 : r.modenum);
            sbui::run(cmd);
            return -1;
        }
        vector<tag> tags;
        tagsof(r, tags);
        float tx = x;
        loopv(tags) tx += chip(tags[i].icon, tags[i].label, tx, banner.y + banner.h - pt(32), tags[i].colour) + pt(6);

        float y = banner.y + banner.h + pt(10), rowh = pt(25), lw = pt(92);
        string day, s;
        shortdate(r.date, day, sizeof(day), true);
        formatstring(s, "%s, %s", day, r.time);
        string maps, mode;
        formatstring(maps, "%s (%d map%s)", r.map, r.maps, r.maps == 1 ? "" : "s");
        if(r.flagrun || r.race) formatstring(mode, "%s (%s)", r.mode, r.flagrun ? "flagrun" : "race");
        else copystring(mode, r.mode);
        const char *icons[] = { "calendar", "map", "flag", "person", "stopwatch", "clock", "disk" };
        const char *labels[] = { "date", "map", "mode", "player", "run time", "length", "size" };
        const char *values[] = { s, maps, mode, r.player, r.runtime, r.length, r.size };
        loopi(7)
        {
            sbui::icon(i == 2 ? kindicon(r) : icons[i], x, y + pt(1), pt(18), PINK);
            sbui::text(labels[i], x + pt(28), y, pt(17), 0xD5DAE3);
            sbui::text(values[i], x + pt(28) + lw, y, pt(17), TEXT, 255, w - pt(28) - lw);
            y += rowh;
        }
        if(r.splices)
        {
            defformatstring(seg, "segmented: %d state loads", r.splices);
            sbui::icon("scissors", x, y + pt(1), pt(17), ORANGE);
            sbui::text(seg, x + pt(27), y, pt(16), ORANGE, 255, w - pt(27));
            y += rowh;
        }
        if(r.outdated)
        {
            sbui::icon("warning", x, y + pt(1), pt(17), RED);
            sbui::text("made with an older build: will likely desync", x + pt(27), y, pt(16), RED, 255, w - pt(27));
            y += rowh;
        }

        y += pt(8);
        string cmd;
        if(primarybutton(box(x, y, w, pt(46)), "play", "play"))
        {
            formatstring(closecmd, "replayplay %d", selected);
            return -1;
        }
        y += pt(54);
        // two to a row when the longest label fits beside its icon, else one per row
        static const char * const actions[4] = { "race this run", "share", "render video..", "delete.." };
        static const char * const actionicons[4] = { "ghost", "share", "film", "trash" };
        float need = 0;
        loopi(4) need = max(need, sbui::textwidth(actions[i], pt(17)) + pt(17)*1.1f + pt(17)*0.4f + pt(28));
        int cols = need <= (w - pt(8))/2 ? 2 : 1;
        float bw = cols == 2 ? (w - pt(8))/2 : w;
        loopi(4)
        {
            box bb(x + (i%cols)*(bw + pt(8)), y + (i/cols)*pt(48), bw, pt(40));
            if(!actionbutton(bb, actionicons[i], actions[i], i == 3 ? 0xFF9AAE : TEXT)) continue;
            switch(i)
            {
                case 0: quotedcmd(closecmd, sizeof(closecmd), "ghostrace", r.file, " \"\""); return -1;
                case 1: quotedcmd(cmd, sizeof(cmd), "replayshare", r.file); sbui::run(cmd); break;
                case 2: rendering = true; break;
                case 3: sbui::openmenu(MENU_DELETE, bb.x, bb.y + bb.h + pt(4)); break;
            }
        }
        y += (4/cols)*pt(48);

        sbui::icon("lock", x, y + pt(9), pt(17), PINK);
        sbui::text("keep (protect from cleanup)", x + pt(28), y + pt(8), pt(17), TEXT);
        bool kept = r.kept != 0;
        if(sbui::toggle(box(x + w - pt(44), y + pt(6), pt(44), pt(24)), kept))
        {
            defformatstring(keep, "replaykeep %d", selected);
            sbui::run(keep);
            reloadrows = true;
        }
        y += pt(42);

        float rbw = sbui::textwidth("rename", pt(17)) + pt(56);
        sbui::textfield(FIELD_RENAME, box(x, y, w - rbw - pt(8), pt(40)), newname, sizeof(newname), "name", pt(17));
        if((actionbutton(box(x + w - rbw, y, rbw, pt(40)), "pencil", "rename") || sbui::submitted(FIELD_RENAME)) && newname[0] && strcmp(newname, r.name))
        {
            defformatstring(ren, "replayrename %d %s", selected, escapestring(newname));
            sbui::run(ren);
            reloadrows = true;
        }
        return y + pt(40);
    }

    // the panel while two or more replays are marked
    static void drawmarked(const box &panel)
    {
        float pad = pt(18), x = panel.x + pad, w = panel.w - 2*pad, y = panel.y + pad;
        int finished = 0;
        const char *map = NULL;
        bool onemap = true;
        loopv(reps) if(ismarked(i))
        {
            if(reps[i].finished) finished++;
            if(!map) map = reps[i].map;
            else if(strcmp(map, reps[i].map)) onemap = false;
        }
        defformatstring(title, "%d replays", marked.length());
        sbui::text(title, x, y, pt(24), 0xFFFFFF, 255, w);
        y += pt(36);
        if(map) sbui::text(onemap ? map : "several maps", x, y, pt(17), onemap ? TEXT : ORANGE, 255, w);
        y += pt(34);
        if(finished < 2) return;
        defformatstring(label, "watch %d", finished);
        if(primarybutton(box(x, y, w, pt(46)), "play", label))
        {
            vector<char> cmd;
            const char *head = "blobwatch [";
            cmd.put(head, strlen(head));
            loopv(marked) { const char *q = escapestring(marked[i]); cmd.put(q, strlen(q)); cmd.add(' '); }
            cmd.add(']');
            cmd.add('\0');
            clearmarked();
            sbui::closeandrun(cmd.getbuf());
        }
    }

    static void drawdetails(const box &panel)
    {
        sbui::fill(panel, CARD, 255, pt(14));
        if(marked.length() >= 2) { drawmarked(panel); return; }
        if(!reps.inrange(selected)) { sbui::text(loading ? "loading.." : "no replay chosen", panel.x + pt(18), panel.y + pt(18), pt(18), SUBTEXT); return; }
        static float contenth = 0;
        float off = sbui::scroll(30, panel, contenth);
        sbui::beginclip(panel);
        closecmd[0] = '\0';
        reloadrows = false;
        float end = drawdetailsbody(panel, panel.y - off);
        sbui::endclip();
        if(end >= 0) contenth = end - (panel.y - off) + pt(18);
        if(reloadrows) loadrows();
        if(closecmd[0]) sbui::closeandrun(closecmd);
    }

    // ---- render options ----

    // render option rows: all ROWH tall, the label centred on the control at the row's right end
    static float rowh() { return pt(40); }
    static float fieldw() { return pt(90); }
    static void rowlabel(const char *label, float x, float y) { sbui::text(label, x, y + pt(11), pt(16), TEXT); }

    static bool togglerow(const char *label, const char *var, float x, float y, float w)
    {
        rowlabel(label, x, y);
        bool on = ivar(var) != 0;
        if(!sbui::toggle(box(x + w - pt(44), y + pt(8), pt(44), pt(24)), on)) return false;
        setvar(var, on ? 1 : 0);
        return true;
    }

    static bool numrow(int id, const char *label, const char *var, float x, float y, float fieldx, float fieldw, const char *fmt)
    {
        ident *v = getident(var);
        if(!v || v->type != ID_VAR) return false;
        if(label) rowlabel(label, x, y);
        float f = float(*v->storage.i);
        if(!sbui::numberfield(id, box(fieldx, y + pt(3), fieldw, pt(34)), f, float(v->minval), float(v->maxval), fmt, pt(15))) return false;
        setvar(var, int(roundf(f)));
        return true;
    }

    // a group title with a rule after it
    static float rendersection(const char *title, float x, float y, float w)
    {
        sbui::text(title, x, y + pt(4), pt(13), SUBTEXT, 170);
        float tw = sbui::textwidth(title, pt(13)) + pt(10);
        sbui::fill(box(x + tw, y + pt(12), w - tw, max(pt(1), 1.0f)), CONTROLHOVER);
        return y + pt(28);
    }

    static float drawvideooptions(float x, float y, float w)
    {
        y = rendersection("video", x, y, w);
        rowlabel("size", x, y);
        int size = ivar("replayrendersize");
        if(size == 5)
        {
            float fw = pt(80);
            numrow(FIELD_CUSTOMH, NULL, "replayrendercustomh", x, y, x + w - fw, fw, "%.0f");
            sbui::text("x", x + w - fw - pt(16), y + pt(11), pt(15), TEXT);
            numrow(FIELD_CUSTOMW, NULL, "replayrendercustomw", x, y, x + w - 2*fw - pt(26), fw, "%.0f");
        }
        else
        {
            static const char * const fixed[] = { "", "1280 x 720", "1920 x 1080", "2560 x 1440", "3840 x 2160" };
            string res;
            if(size == 0) csstr("replayrenderwindow", res, sizeof(res)); else copystring(res, fixed[size]);
            sbui::text(res, x + w - sbui::textwidth(res, pt(16)), y + pt(11), pt(16), SUBTEXT);
        }
        y += rowh();
        static const char * const sizes[] = { "window", "720p", "1080p", "1440p", "4K", "custom" };
        int hit = sbui::pills(x, y + pt(4), sizes, 6, size, pt(15));
        if(hit >= 0) setvar("replayrendersize", hit);
        y += rowh() + pt(4);

        rowlabel("fps", x, y);
        static const char * const fpss[] = { "30", "60", "120" };
        static const int fpsvals[] = { 30, 60, 120 };
        int fps = ivar("replayrenderfps"), chosen = -1;
        loopi(3) if(fps == fpsvals[i]) chosen = i;
        float fx = x + w - fieldw() - pt(10) - sbui::pillswidth(fpss, 3, pt(15));
        hit = sbui::pills(fx, y + (rowh() - pt(15)*1.7f)/2, fpss, 3, chosen, pt(15));
        if(hit >= 0) setvar("replayrenderfps", fpsvals[hit]);
        numrow(FIELD_FPS, NULL, "replayrenderfps", x, y, x + w - fieldw(), fieldw(), "%.0f");
        y += rowh();
        numrow(FIELD_TAIL, "tail after the finish", "replayrendertail", x, y, x + w - fieldw(), fieldw(), "%.0f s");
        return y + rowh();
    }

    static float drawshowoptions(float x, float y, float w)
    {
        y = rendersection("show", x, y, w);
        static const char * const labels[] = { "inputs", "replay bar", "ghosts", "run info at the finish", "full console at the finish" };
        static const char * const vars[] = { "replayrenderinputs", "replayrenderbar", "replayrenderghosts", "replayrenderinfo", "replayrenderconsole" };
        loopi(5) { togglerow(labels[i], vars[i], x, y, w); y += rowh(); }
        return y;
    }

    static float drawpathoptions(const char *file, float x, float y, float w)
    {
        static string pathchecked = "";
        static int pathcheckedat = 0;
        static bool haspath = false;
        if(strcmp(pathchecked, file) || totalmillis - pathcheckedat > 500)
        {
            copystring(pathchecked, file);
            pathcheckedat = totalmillis;
            haspath = campathexists(file);
        }
        if(!haspath) return y;
        y = rendersection("camera path", x, y, w);
        togglerow("follow the path", "replayrendercampath", x, y, w);
        y += rowh();
        if(!ivar("replayrendercampath")) return y;
        togglerow("wait for the path to end", "replayrenderpathwait", x, y, w);
        y += rowh();
        rowlabel("smoothing", x, y);
        ident *smoothvar = getident("campathsmooth");
        float smooth = smoothvar && smoothvar->type == ID_FVAR ? *smoothvar->storage.f : 0;
        if(sbui::numberfield(FIELD_SMOOTH, box(x + w - fieldw(), y + pt(3), fieldw(), pt(34)), smooth, 0, 3, "%.1f s", pt(15))) setfvar("campathsmooth", smooth);
        return y + rowh();
    }

    enum { RENDERPANEL_NONE = 0, RENDERPANEL_RENDER, RENDERPANEL_BACK };

    // the render options for one replay file, in one column or two; returns what was clicked.
    // needed: the height they take
    static bool ffmpegpopup = false;

    static bool hasffmpeg(bool again)
    {
        string found;
        csstr(again ? "movieffmpegfound 1" : "movieffmpegfound", found, sizeof(found));
        return found[0] != '\0';
    }

    static int drawrenderpanel(const box &panel, const char *file, const char *name, float *needed = NULL, bool twocolumns = false, int alpha = 255)
    {
        // renders need ffmpeg: it is looked for again each time the panel opens, in case it was just installed
        static int drawnat = 0;
        bool ffmpeg = hasffmpeg(totalmillis - drawnat > 500);
        drawnat = totalmillis;
        sbui::fill(panel, CARD, alpha, pt(14));
        float pad = pt(20), x = panel.x + pad, w = panel.w - 2*pad, y = panel.y + pad;
        sbui::icon("film", x, y + pt(2), pt(24), PINK);
        sbui::text("render video", x + pt(34), y, pt(24), 0xFFFFFF);
        y += pt(34);
        sbui::text(name, x, y, pt(15), SUBTEXT, 255, w);
        y += pt(34);
        if(!ffmpeg)
        {
            sbui::icon("warning", x, y + pt(1), pt(17), RED);
            sbui::text("ffmpeg not found", x + pt(27), y, pt(16), RED, 255, w - pt(27));
            sbui::tooltip(box(x, y - pt(4), pt(27) + sbui::textwidth("ffmpeg not found", pt(16)), pt(26)), "ffmpeg",
                "A free video encoder. Renders use it to turn the game's frames into a small MP4 with sound. Click render to set it up.");
            y += pt(30);
        }

        // the options scroll between the title and the buttons when the panel is too short for them
        static float contenth = 0;
        float by = panel.y + panel.h - pad - pt(46), top = y - pt(4);
        box view(panel.x, top, panel.w - pt(2), max(by - pt(10) - top, pt(40)));
        float off = sbui::scroll(70, view, contenth);
        sbui::beginclip(view);
        y -= off;
        float bottom;
        if(twocolumns)
        {
            float gap = pt(36), cw = (w - gap)/2;
            float left = drawvideooptions(x, y, cw);
            float right = drawpathoptions(file, x + cw + gap, drawshowoptions(x + cw + gap, y, cw) + pt(10), cw);
            bottom = max(left, right);
        }
        else
        {
            y = drawvideooptions(x, y, w) + pt(10);
            y = drawshowoptions(x, y, w) + pt(10);
            bottom = drawpathoptions(file, x, y, w);
        }
        sbui::endclip();
        contenth = bottom + off - top;
        if(needed) *needed = top - panel.y + contenth + pt(10) + pt(46) + pad;
        float backw = sbui::textwidth("back", pt(16)) + pt(48);
        if(primarybutton(box(x, by, w - backw - pt(10), pt(46)), "film", "render"))
        {
            if(hasffmpeg(true)) return RENDERPANEL_RENDER;
            ffmpegpopup = true;
        }
        if(sbui::button(box(x + w - backw, by, backw, pt(46)), "back", pt(16), CONTROLHOVER, TEXT, 0x3A4459)) return RENDERPANEL_BACK;
        return RENDERPANEL_NONE;
    }

    // over the screen that asked for a render without an ffmpeg; closes once one is chosen
    static void drawffmpegpopup(float w, float h)
    {
        if(hasffmpeg(false)) { ffmpegpopup = false; return; }
        static const char *about = "ffmpeg is a free video encoder. Renders use it to turn the game's frames into a small MP4 "
                                   "with sound: without it, a minute of video would take gigabytes.";
        static const char * const steps[] = {
#if defined(WIN32)
            "1. get ffmpeg downloads a zip", "2. unzip it anywhere", "3. choose bin\\ffmpeg.exe from the unzipped folder",
#elif defined(__APPLE__)
            "1. get ffmpeg downloads a zip", "2. open it to unpack ffmpeg", "3. choose that ffmpeg file",
#else
            "1. install ffmpeg with your package manager (sudo apt install ffmpeg)", "2. click render again",
#endif
        };
        const int nsteps = int(sizeof(steps)/sizeof(steps[0]));
        sbui::fill(box(0, 0, w, h), 0x10131A, 150);
        float pw = min(w - pt(40), pt(560)), pad = pt(24), x = (w - pw)/2 + pad, iw = pw - 2*pad;
        float ts = pt(17), stepgap = pt(6);
        float abouth = sbui::textblock(about, 0, 0, ts, iw, TEXT, 255, false), stepsh = 0;
        loopi(nsteps) stepsh += sbui::textblock(steps[i], 0, 0, ts, iw, TEXT, 255, false) + stepgap;
        float ph = pad + pt(36) + abouth + pt(18) + stepsh + pt(14) + pt(40) + pt(24) + pt(46) + pad, y = (h - ph)/2;
        box card((w - pw)/2, y, pw, ph);
        sbui::fill(card, CARD, 255, pt(14));
        sbui::outline(card, max(pt(2), 1.0f), RED, 255, pt(14));
        y += pad;
        sbui::icon("warning", x, y + pt(2), pt(24), RED);
        sbui::text("ffmpeg needed", x + pt(34), y, pt(24), 0xFFFFFF);
        y += pt(36);
        sbui::textblock(about, x, y, ts, iw, TEXT);
        y += abouth + pt(18);
        loopi(nsteps) y += sbui::textblock(steps[i], x, y, ts, iw, TEXT) + stepgap;
        y += pt(14);
        float cy = y + pt(20);
        sbui::text("ffmpeg path", x, cy - pt(16)/2, pt(16), TEXT);
        drawffmpegpath(x + sbui::textwidth("ffmpeg path", pt(16)) + pt(16), x + iw, cy, pt(16), pt(38), false);
        y += pt(40) + pt(24);
        float closew = sbui::textwidth("close", pt(16)) + pt(48);
        if(primarybutton(box(x, y, iw - closew - pt(10), pt(46)), "film", "get ffmpeg")) osopenurl(ffmpegurl());
        if(sbui::button(box(x + iw - closew, y, closew, pt(46)), "close", pt(16), CONTROLHOVER, TEXT, 0x3A4459)) ffmpegpopup = false;
    }

    static void drawrender(const box &panel)
    {
        if(!reps.inrange(selected)) { rendering = false; return; }
        reprow &r = reps[selected];
        switch(drawrenderpanel(panel, r.file, r.name))
        {
            case RENDERPANEL_RENDER:
            {
                string cmd;
                quotedcmd(cmd, sizeof(cmd), "replayrender", r.file);
                sbui::closeandrun(cmd);
                break;
            }
            case RENDERPANEL_BACK: rendering = false; break;
        }
    }

    // the render options as a screen of their own, over a watched replay (V) or another menu
    static string renderfile = "", rendername = "", renderback = "";

    static void drawrenderscreen(float w, float h)
    {
        sbui::block(ffmpegpopup);
        sbui::fill(box(0, 0, w, h), 0x10131A, 120);
        // the height last frame's options needed, in points so it holds while the screen zooms open
        static float neededpt = 0;
        bool two = w > pt(820);
        float needed = 0, pw = two ? pt(800) : min(w - pt(40), pt(470)), ph = neededpt > 0 ? min(h - pt(40), pt(neededpt)) : h - pt(40);
        int clicked = drawrenderpanel(box((w - pw)/2, (h - ph)/2, pw, ph), renderfile, rendername, &needed, two, 200);
        neededpt = needed/pt(1);
        switch(clicked)
        {
            case RENDERPANEL_RENDER:
            {
                string cmd;
                quotedcmd(cmd, sizeof(cmd), "replayrender", renderfile);
                sbui::closescreen();
                sbui::runlater(cmd);
                break;
            }
            case RENDERPANEL_BACK:
                sbui::closescreen();
                if(renderback[0]) sbui::runlater(renderback);
                break;
        }
        sbui::block(false);
        if(ffmpegpopup) drawffmpegpopup(w, h);
    }

    static bool renderscreenback()
    {
        if(!ffmpegpopup) return false;
        ffmpegpopup = false;
        return true;
    }

    ICOMMAND(rendervideo, "sss", (char *file, char *name, char *back),
    {
        if(!file[0]) return;
        copystring(renderfile, file);
        copystring(rendername, name[0] ? name : file);
        copystring(renderback, back);
        ffmpegpopup = false;
        sbui::openscreen("render");
    });

    static void drawshared(const box &area)
    {
        float x = area.x, y = area.y;
        sbui::icon("share", x, y + pt(2), pt(26), PINK);
        sbui::text("shared in the hub recently", x + pt(38), y, pt(26), 0xFFFFFF);
        float rw = sbui::textwidth("refresh", pt(16)) + pt(54);
        if(sbui::iconbutton(box(area.x + area.w - rw, y - pt(4), rw, pt(40)), "refresh", "refresh", pt(16), CONTROLHOVER, TEXT, 0x3A4459)) sbui::run("sharedrefresh");
        y += pt(52);
        int n = execute("sharednum");
        if(!n) { sbui::text("nothing shared recently", x, y, pt(18), SUBTEXT); return; }
        box view(area.x, y, area.w, area.y + area.h - y);
        float cardh = pt(110), gap = pt(12), colw = (area.w - gap)/2, step = cardh + gap;
        float off = sbui::scroll(20, view, ((n + 1)/2)*step);
        sbui::beginclip(view);
        loopi(n)
        {
            box c(x + (i%2)*(colw + gap), y + (i/2)*step - off, colw - (i%2 ? pt(12) : 0), cardh);
            if(c.y > view.y + view.h || c.y + c.h < view.y) continue;
            sbui::fill(c, CARD, 255, pt(12));
            string map, title, info, cmd;
            formatstring(cmd, "sharedfield %d map", i); csstr(cmd, map, sizeof(map));
            formatstring(cmd, "sharedfield %d title", i); csstr(cmd, title, sizeof(title));
            formatstring(cmd, "sharedfield %d info", i); csstr(cmd, info, sizeof(info));
            mappicture(map, box(c.x, c.y, pt(170), c.h), pt(12), sbui::LEFT);
            float tx = c.x + pt(188), bw = pt(100), tw = c.x + c.w - tx - bw - pt(28);
            sbui::text(title, tx, c.y + pt(18), pt(19), 0xFFFFFF, 255, tw);
            sbui::textblock(info, tx, c.y + pt(48), pt(15), tw, SUBTEXT);
            if(primarybutton(box(c.x + c.w - bw - pt(18), c.y + (c.h - pt(40))/2, bw, pt(40)), "play", "play"))
            {
                sbui::endclip();
                defformatstring(play, "sharedplay %d", i + 1);
                sbui::closeandrun(play);
                return;
            }
        }
        sbui::endclip();
    }

    // ---- the screen ----

    static void drawreplays(float w, float h)
    {
        loadstep();
        bool overmap = !mainmenu;
        sbui::block(ffmpegpopup);
        sbui::fill(box(0, 0, w, h), 0x10131A, 185);

        float barh = pt(96), pad = pt(24);
        box bar(0, 0, w, barh);
        const char *curmap = getclientmap();
        bool pic = false;
        if(overmap && curmap && curmap[0])
        {
            defformatstring(path, "packages/base/%s.jpg", curmap);
            pic = sbui::image(path, bar);
        }
        sbui::fill(bar, BAR, pic ? 185 : 140);
        sbui::text("replays", pad, pt(14), pt(42), 0xFFFFFF);
        if(loading)
        {
            defformatstring(progress, "loading %d/%d", replaylisttotal() - replaylistload(-1), replaylisttotal());
            sbui::text(progress, pad, pt(64), pt(16), SUBTEXT);
        }
        else sbui::text(saved, pad, pt(64), pt(16), SUBTEXT);

        float tx = pad + pt(220);
        float mw = sbui::textwidth("mine", pt(17)) + pt(60), shw = sbui::textwidth("shared", pt(17)) + pt(60);
        static const char * const tabnames[2] = { "mine", "shared" }, * const tabicons[2] = { "folder", "share" };
        box tb[2] = { box(tx, pt(27), mw, pt(42)), box(tx + mw + pt(6), pt(27), shw, pt(42)) };
        int hit = sbui::tabs(tb, 2, tabnames, tabicons, tab == TAB_MINE ? 0 : 1, pt(17), max(pt(2), 1.0f));
        if(hit == 0 && tab != TAB_MINE) tab = TAB_MINE;
        else if(hit == 1 && tab != TAB_SHARED) { tab = TAB_SHARED; sbui::run("sharedrefresh"); }
        float rx = w - pad;
        float cw = sbui::textwidth("close", pt(17)) + pt(56);
        rx -= cw;
        if(sbui::iconbutton(box(rx, pt(27), cw, pt(42)), "x", "close", pt(17), CONTROL, TEXT, CONTROLHOVER)) { sbui::block(false); sbui::closescreen(); return; }
        if(tab == TAB_MINE)
        {
            float clw = sbui::textwidth("cleanup..", pt(17)) + pt(56);
            rx -= clw + pt(8);
            if(sbui::iconbutton(box(rx, pt(27), clw, pt(42)), "brush", "cleanup..", pt(17), CONTROLHOVER, TEXT, 0x3A4459)) { sbui::run("cleanup"); return; }
            float fx = tx + mw + shw + pt(40);
            fx += iconlabel("map", "map", fx, pt(37), pt(18), TEXT) + pt(12);
            float fw = min(pt(300), rx - pt(60) - fx);
            if(fw > pt(80) && sbui::textfield(FIELD_MAP, box(fx, pt(27), fw, pt(42)), mapfilter, sizeof(mapfilter), NULL, pt(17), sbui::FIELD_KEEPFOCUS))
            {
                setsvar("replayfilter", mapfilter);
                refilter();
            }
            if(mapfilter[0] && fw > pt(80) && sbui::iconbutton(box(fx + fw + pt(6), pt(27), pt(42), pt(42)), "x", "", pt(17), CONTROL, TEXT, CONTROLHOVER))
            {
                mapfilter[0] = '\0';
                setsvar("replayfilter", "");
                refilter();
            }
        }
        sbui::fill(box(0, barh, w, pt(2)), PINK);

        float top = barh + pt(2) + pt(14);
        if(tab == TAB_SHARED) drawshared(box(pad, top + pt(6), w - 2*pad, h - top - pt(26)));
        else
        {
            if(seendeletions != cleanupdeletions()) { seendeletions = cleanupdeletions(); rescan(); }
            float y = drawfilters(pad, top, w - 2*pad);
            float panelw = clamp(w*0.3f, pt(380), pt(470)), lw = w - 3*pad - panelw + pt(6);
            box listarea(pad, y, lw, h - y - pt(20));
            drawlist(listarea);
            box panel(w - pad - panelw, y, panelw, h - y - pt(20));
            if(rendering) drawrender(panel); else drawdetails(panel);
            if(!sbui::openscreenname()) return;

            // confirmations last, so nothing is drawn over them
            if(reps.inrange(selected))
            {
                defformatstring(confirm, "delete %s", reps[selected].name);
                const char *items[1] = { confirm };
                if(sbui::menu(MENU_DELETE, items, 1, pt(17)) == 0)
                {
                    defformatstring(del, "replaydelete %d", selected);
                    sbui::run(del);
                    refilter(false);
                    updatesaved();
                }
            }
        }
        sbui::block(false);
        if(ffmpegpopup) drawffmpegpopup(w, h);
    }

    // replays toggles the screen; replays mine / replays shared opens that tab
    static void replayscmd(const char *what)
    {
        const char *open = sbui::openscreenname();
        bool isopen = open && !strcmp(open, "replays");
        if(!what[0] && isopen) { sbui::closescreen(); return; }
        if(!strcmp(what, "shared")) tab = TAB_SHARED;
        else if(!strcmp(what, "mine")) tab = TAB_MINE;
        if(isopen) return;
        rendering = false;
        ffmpegpopup = false;
        seendeletions = cleanupdeletions();
        ident *f = getident("replayfilter");
        copystring(mapfilter, f && f->type == ID_SVAR ? *f->storage.s : "");
        rescan();
        execute("sharedrefresh");
        sbui::openscreen("replays");
    }
    ICOMMAND(replays, "s", (char *what), replayscmd(what));

    static bool replaysback()
    {
        if(ffmpegpopup) { ffmpegpopup = false; return true; }
        if(marked.empty()) return false;
        clearmarked();
        return true;
    }

    static struct replaysregister
    {
        replaysregister()
        {
            sbui::addscreen("replays", drawreplays, replaysback);
            sbui::addcornerbutton("replays", "replays", 20);
            sbui::addscreen("render", drawrenderscreen, renderscreenback);
        }
    } replaysregistered;
}
