// The maps screen (/maps): the hub's flagrun and race maps and the campaigns, as pictures or a
// sortable list, and a map's page with its board, your numbers and your runs. The data comes from
// hub.cpp (map lists, board summary, boards), stats.cpp (your runs) and runtimer.cpp (campaigns).

#include "game.h"
#include "sbcompat.h"
#include "inputs.h"

extern int mainmenu;
extern int naturalsort(const char *a, const char *b);

namespace game
{
    using sbui::box;
    using sbui::pt;

    enum { KIND_FLAGRUN = 0, KIND_RACE, KIND_SP, KIND_RECENT, NUMKINDS };
    enum { FIELD_SEARCH = 301 };
    enum { SORT_NAME = 0, SORT_RECORD, SORT_LEGACY, SORT_PB, SORT_RANK, SORT_RUNS, SORT_LAST, SORT_KIND };
    enum { RUNSORT_DATE = 0, RUNSORT_TIME, RUNSORT_PLAYED, RUNSORT_IDLE };

    static const int TEXT = 0xF2F4F8, SUBTEXT = 0xD5DAE3, DIM = 0x8A93A6, PINK = 0xE05A7A, CHOSEN = 0x8F2E49, CHOSENHOVER = 0xA3385A,
                     CARD = 0x161A23, CONTROL = 0x1B2130, CONTROLHOVER = 0x2A3142, BAR = 0x0B0D12, GREEN = 0x4ADE80, RED = 0xFF8A8A,
                     GOLD = 0xF5C451, LEGACY = 0xC9A0FF;

    static const char * const kindnames[NUMKINDS] = { "flagrun", "race", "singleplayer", "recent" };
    static const char * const kindicons[NUMKINDS] = { "flag", "stopwatch", "person", "clock" };
    // the Recent tab lists at most this many maps
    static const int RECENTMAX = 100;
    static const int flagmodes[3] = { 11, 12, 17 };
    static const char * const flagmodenames[3] = { "ctf", "insta ctf", "effic ctf" };

    struct mapentry
    {
        string map, title, chain;
        int recordms, rank, legacyms, pb, runs, finished, campaign;
        int64_t last;
        int ekind, emode; // the board the entry is for: the tab's own, or on Recent each map's
        bool have;
    };

    static int kind = KIND_FLAGRUN, flagmode = 0;
    static string search = "";
    static bool filtersopen = false, thumbsdismissed = false;
    // the page was opened from outside the browser (another screen, the game), so Escape leaves it the way it came
    static bool pagedirect = false;
    static int filtersopenedat = -1;
    static vector<mapentry> entries;
    static int builtat = -100000, statsat = -1;
    static bool rebuild = true;
    static vector<statsmapline> statslines;
    // per tab; Recent starts newest first
    static int sortkeys[NUMKINDS] = { SORT_NAME, SORT_NAME, SORT_NAME, SORT_LAST }, sortdescs[NUMKINDS] = { 0, 0, 0, 0 };

    // the map page
    static string pagemap = "";
    static int pagekindof = KIND_FLAGRUN, pagemode = 11;
    struct runline { string date, time, runtime, length, idle, replay; int finished, pb, splices, index; int64_t lengthms, idlems; };
    static vector<runline> runs;
    static int runsort = RUNSORT_DATE, runsortdesc = 1, runsfinished = 1, runspbs = 0, runsside = 0;
    static string pagepb = "", pageavg = "";
    static int pagefinished = 0, pageattempts = 0;
    static bool pagepbreplay = false;
    static string closecmd = "";
    // play on a race map's page, on a race server, asks it for the map in chat as speedyruns does it
    VARP(serverforcemap, 0, 1, 1);
    // leaving edit mode on a race server asks it for its map again, without which it stops counting the player's runs
    VARP(servereditgetmap, 0, 1, 1);

    static int ivar(const char *name)
    {
        ident *id = getident(name);
        return id && id->type == ID_VAR ? *id->storage.i : 0;
    }

    static void csstr(const char *cmd, char *out, int len)
    {
        char *s = executestr(cmd);
        copystring(out, s ? s : "", len);
        delete[] s;
    }

    static bool hascase(const char *s, const char *text)
    {
        int n = strlen(text);
        for(; *s; s++)
        {
            int i = 0;
            while(i < n && s[i] && tolower(uchar(s[i])) == tolower(uchar(text[i]))) i++;
            if(i == n) return true;
        }
        return !n;
    }

    static const char *boardkind(int k) { return k == KIND_FLAGRUN ? "flagrun" : k == KIND_RACE ? "race" : "campaign"; }
    static const char *statskind(int k) { return k == KIND_SP ? "sp" : boardkind(k); }
    static int kindmode(int k) { return k == KIND_FLAGRUN ? flagmodes[flagmode] : k == KIND_RACE ? 0 : -3; }

    static float iconlabel(const char *icon, const char *label, float x, float y, float size, int colour)
    {
        sbui::icon(icon, x, y + size*0.05f, size, colour);
        sbui::text(label, x + size*1.4f, y, size, colour);
        return size*1.4f + sbui::textwidth(label, size);
    }

    static float chip(const char *icon, const char *label, float x, float y, int colour, bool draw = true)
    {
        float size = pt(14), w = (icon ? size + pt(5) : 0) + sbui::textwidth(label, size) + pt(14);
        if(draw)
        {
            sbui::fill(box(x, y, w, pt(24)), BAR, 225, pt(6));
            float tx = x + pt(7);
            if(icon) { sbui::icon(icon, tx, y + pt(5), size, colour); tx += size + pt(5); }
            sbui::text(label, tx, y + pt(4), size, colour);
        }
        return w;
    }

    static void mappicture(const char *map, const box &b, float radius, int corners = sbui::ALLCORNERS, const char *namefallback = NULL)
    {
        defformatstring(path, "packages/base/%s.jpg", map);
        if(map[0] && sbui::image(path, b, 255, radius, corners)) return;
        sbui::fill(b, 0x12151C, 255, radius, corners);
        if(namefallback)
        {
            float size = min(pt(19), b.h*0.2f), tw = min(sbui::textwidth(namefallback, size), b.w - pt(16));
            sbui::text(namefallback, b.x + (b.w - tw)/2, b.y + (b.h - size)/2, size, DIM, 255, b.w - pt(16));
            return;
        }
        float s = min(b.w, b.h)*0.4f;
        sbui::icon("map", b.x + (b.w - s)/2, b.y + (b.h - s)/2, s, 0x4A5468);
    }

    static bool smallbutton(const box &b, const char *icon, const char *label)
    {
        return sbui::iconbutton(b, icon, label, pt(15), CONTROLHOVER, TEXT, 0x3A4459);
    }

    static const char *timeor(int ms, const char *none = "-") { return ms > 0 ? formatruntime(ms) : none; }

    static const char *lastplayed(int64_t when, bool clock = false)
    {
        static string buf;
        if(when <= 0) return "-";
        time_t t = time_t(when), now = time(NULL);
        if(now - t < 24*3600 && localtime(&t)->tm_mday == localtime(&now)->tm_mday)
        {
            if(!clock) return "today";
            strftime(buf, sizeof(buf), "today %H:%M", localtime(&t));
            return buf;
        }
        tm w = *localtime(&t);
        int year = localtime(&now)->tm_year;
        strftime(buf, sizeof(buf), w.tm_year == year ? "%d %b" : "%d %b %y", &w);
        return buf;
    }

    // ---- the list of maps ----

    static const statsmapline *statsof(const char *map, const char *skind, int mode)
    {
        loopv(statslines) if(statslines[i].mode == mode && !strcmp(statslines[i].map, map) && !strcmp(statslines[i].kind, skind)) return &statslines[i];
        return NULL;
    }

    static int sortsign(int a, int b, bool missinglast)
    {
        if(missinglast && (a <= 0) != (b <= 0)) return a <= 0 ? 1 : -1;
        return a < b ? -1 : a > b ? 1 : 0;
    }

    static const char *entrykindlabel(const mapentry &e)
    {
        if(e.ekind == KIND_FLAGRUN) return e.emode == 12 ? "flagrun, insta ctf" : e.emode == 17 ? "flagrun, effic ctf" : "flagrun, ctf";
        return e.ekind == KIND_RACE ? "race" : "campaign";
    }

    static bool entrybefore(const mapentry &a, const mapentry &b)
    {
        int c = 0, sortkey = sortkeys[kind], sortdesc = sortdescs[kind];
        switch(sortkey)
        {
            case SORT_RECORD: c = sortsign(a.recordms, b.recordms, true); break;
            case SORT_LEGACY: c = sortsign(a.legacyms, b.legacyms, true); break;
            case SORT_PB: c = sortsign(a.pb, b.pb, true); break;
            case SORT_RANK: c = sortsign(a.rank, b.rank, true); break;
            case SORT_RUNS: c = -sortsign(a.runs, b.runs, false); break;
            case SORT_LAST: c = a.last != b.last ? (a.last > b.last ? -1 : 1) : 0; break;
            case SORT_KIND: c = strcmp(entrykindlabel(a), entrykindlabel(b)); break;
        }
        if(sortdesc) c = -c;
        if(!c) c = naturalsort(a.title, b.title);
        return c < 0;
    }

    static bool newerentry(const mapentry &a, const mapentry &b) { return a.last > b.last; }

    // Recent: every map you have runs on, one entry per board, newest first
    static void buildrecent()
    {
        loopv(statslines)
        {
            const statsmapline &l = statslines[i];
            int k = !strcmp(l.kind, "flagrun") ? KIND_FLAGRUN : !strcmp(l.kind, "race") ? KIND_RACE : !strcmp(l.kind, "sp") && l.mode == -3 ? KIND_SP : -1;
            if(k < 0 || l.last <= 0) continue;
            const char *title = k == KIND_SP ? runlabel(l.map) : l.map;
            if(search[0] && !hascase(title, search) && !hascase(l.map, search)) continue;
            mapentry &e = entries.add();
            copystring(e.map, l.map);
            copystring(e.title, title);
            e.chain[0] = '\0';
            e.campaign = -1;
            e.ekind = k;
            e.emode = l.mode;
            e.pb = l.pb > 0 ? l.pb : -1;
            e.runs = l.runs;
            e.finished = l.finished;
            e.last = l.last;
        }
        loopv(entries)
        {
            mapentry &e = entries[i];
            mapboardsum(e.map, boardkind(e.ekind), e.emode, e.recordms, e.rank, e.legacyms);
            e.have = hubhavemap(e.map);
        }
        if(entries.length() > RECENTMAX)
        {
            entries.sort(newerentry);
            entries.setsize(RECENTMAX);
        }
    }

    static void buildentries()
    {
        if(statsat != statsversion()) { statslines.setsize(0); statsmaplines(statslines); statsat = statsversion(); }
        entries.setsize(0);
        if(kind == KIND_RECENT)
        {
            buildrecent();
            entries.sort(entrybefore);
            builtat = totalmillis;
            rebuild = false;
            return;
        }
        const char *bkind = boardkind(kind), *skind = statskind(kind);
        int mode = kindmode(kind);
        if(kind == KIND_SP)
        {
            loopi(campaigncount())
            {
                const char *first = campaignmapat(i, 0), *name = campaignname(i);
                if(search[0] && !hascase(name, search) && !hascase(first, search)) continue;
                mapentry &e = entries.add();
                copystring(e.map, first);
                copystring(e.title, name);
                int n = 0;
                while(campaignmapat(i, n)) n++;
                if(n > 1) formatstring(e.chain, "%d maps: %s - %s", n, first, campaignmapat(i, n-1));
                else copystring(e.chain, first);
                e.campaign = i;
            }
        }
        else
        {
            const vector<char *> &maps = mapbrowselist(bkind, search, mode);
            loopv(maps)
            {
                mapentry &e = entries.add();
                copystring(e.map, maps[i]);
                copystring(e.title, maps[i]);
                e.chain[0] = '\0';
                e.campaign = -1;
            }
        }
        loopv(entries)
        {
            mapentry &e = entries[i];
            mapboardsum(e.map, bkind, mode, e.recordms, e.rank, e.legacyms);
            const statsmapline *s = statsof(e.map, skind, mode);
            e.pb = s ? s->pb : -1;
            e.runs = s ? s->runs : 0;
            e.finished = s ? s->finished : 0;
            e.last = s ? s->last : 0;
            e.have = hubhavemap(e.map);
            e.ekind = kind;
            e.emode = mode;
        }
        entries.sort(entrybefore);
        builtat = totalmillis;
        rebuild = false;
    }

    static void openpage(const char *map, int k, int mode);

    static bool usepictures() { return kind != KIND_RECENT && (kind == KIND_SP || ivar(kind == KIND_FLAGRUN ? "flagrunmapgrid" : "racemapgrid") != 0); }

    // a stopwatch button that opens the stats of a map the player finished; true when clicked
    static bool statsbutton(const mapentry &e, const box &b)
    {
        if(e.finished <= 0) return false;
        sbui::feedback f = sbui::animate(b, 0);
        sbui::fill(b, sbui::blend(CONTROL, 0x3A4459, f.hover), 255, pt(6));
        float s = b.h*0.55f;
        sbui::icon("stopwatch", b.x + (b.w - s)/2, b.y + (b.h - s)/2, s, TEXT);
        sbui::tooltip(b, "stats", NULL);
        if(!sbui::clicked(b)) return false;
        defformatstring(cmd, "stats %s %s %d", escapestring(e.map), statskind(e.ekind), e.emode);
        sbui::run(cmd);
        return true;
    }

    static void drawcard(const mapentry &e, const box &b)
    {
        sbui::feedback f = sbui::animate(b);
        sbui::pushscale(b, f.scale);
        sbui::fill(b, sbui::blend(CARD, CONTROL, f.hover), 255, pt(12));
        box pic(b.x, b.y, b.w, b.w*0.56f);
        mappicture(e.map, pic, pt(12), sbui::TOPLEFT|sbui::TOPRIGHT, kind == KIND_RACE ? e.map : NULL);
        if(e.rank == 1) chip("trophy", "#1", pic.x + pt(8), pic.y + pt(8), GOLD);
        if(hubmapdownloading(e.map))
        {
            float cw = chip("disk", "getting..", 0, 0, 0, false);
            chip("disk", "getting..", pic.x + pic.w - cw - pt(8), pic.y + pt(8), SUBTEXT);
        }
        float x = b.x + pt(12), w = b.w - pt(24), y = pic.y + pic.h + pt(8);
        sbui::text(e.title, x, y, pt(18), TEXT, 255, w);
        y += pt(26);
        defformatstring(rec, "#1 %s", timeor(e.recordms));
        defformatstring(pb, "PB %s", timeor(e.pb));
        float pbw = sbui::textwidth(pb, pt(14));
        sbui::text(rec, x, y + pt(1), pt(14), SUBTEXT, 255, w - pbw - pt(8));
        sbui::text(pb, x + w - pbw, y + pt(1), pt(14), e.pb > 0 ? GREEN : DIM);
        y += pt(22);
        if(kind == KIND_SP) sbui::text(e.chain, x, y, pt(14), DIM, 255, w);
        else if(e.legacyms > 0)
        {
            // the legacy record's time, and a chip that carries a check once the board's #1 beats it
            bool beaten = e.recordms > 0 && e.recordms < e.legacyms;
            const char *icon = beaten ? "check" : NULL;
            float cw = chip(icon, "legacy", 0, 0, 0, false);
            sbui::text(formatruntime(e.legacyms), x, y, pt(15), LEGACY, 255, w - cw - pt(8));
            chip(icon, "legacy", x + w - cw, y - pt(4), beaten ? GREEN : DIM);
        }
        sbui::ripples(b, pt(12));
        sbui::outline(b, max(pt(1), 1.0f), e.rank == 1 ? GOLD : sbui::blend(CONTROLHOVER, 0x3A4459, f.hover), 255, pt(12));
        sbui::popscale();
        if(statsbutton(e, box(pic.x + pic.w - pt(42), pic.y + pic.h - pt(42), pt(34), pt(34)))) return;
        if(sbui::clicked(b)) openpage(e.map, e.ekind, e.emode);
    }

    static float cardheight(float cw) { return cw*0.56f + pt(84); }

    static void drawpictures(const box &area)
    {
        int cols = max(2, int((area.w + pt(16))/pt(186)));
        float gap = pt(16), cw = (area.w - pt(12) - (cols - 1)*gap)/cols, ch = cardheight(cw), step = ch + gap;
        int rows = (entries.length() + cols - 1)/cols;
        float off = sbui::scroll(30 + kind, area, rows*step);
        sbui::beginclip(area);
        int first = max(int(off/step), 0);
        for(int r = first; r < rows; r++)
        {
            float y = area.y + r*step - off;
            if(y > area.y + area.h) break;
            loopi(cols)
            {
                int n = r*cols + i;
                if(n >= entries.length()) break;
                drawcard(entries[n], box(area.x + i*(cw + gap), y, cw, ch));
            }
        }
        sbui::endclip();
    }

    struct listcols { float pic, map, record, legacy, pb, rank, runs, last, end; };

    static listcols layoutlist(float x, float w)
    {
        listcols c;
        float gap = pt(14);
        c.end = x + w;
        c.last = c.end - pt(12) - pt(110) - pt(40);
        c.runs = c.last - gap - pt(64);
        c.rank = c.runs - gap - pt(64);
        c.pb = c.rank - gap - pt(100);
        c.legacy = c.pb - gap - pt(kind == KIND_RECENT ? 160 : 100);
        c.record = c.legacy - gap - pt(100);
        c.pic = x + pt(6);
        c.map = c.pic + pt(64) + gap;
        return c;
    }

    static void drawlist(const box &area)
    {
        listcols c = layoutlist(area.x, area.w - pt(12));
        bool recent = kind == KIND_RECENT;
        const char *heads[] = { "map", "#1", recent ? "kind" : "legacy", "your PB", "rank", "runs", "last played" };
        const int keys[] = { SORT_NAME, SORT_RECORD, recent ? SORT_KIND : SORT_LEGACY, SORT_PB, SORT_RANK, SORT_RUNS, SORT_LAST };
        int &sortkey = sortkeys[kind], &sortdesc = sortdescs[kind], fallback = recent ? SORT_LAST : SORT_NAME;
        float hx[8] = { c.map, c.record, c.legacy, c.pb, c.rank, c.runs, c.last, c.end };
        bool legacycol = recent;
        loopv(entries) if(entries[i].legacyms > 0) { legacycol = true; break; }
        loopi(7)
        {
            if(i == 2 && !legacycol) continue;
            bool on = sortkey == keys[i];
            box hb(hx[i] - pt(6), area.y - pt(4), hx[i+1] - hx[i] - pt(4), pt(26));
            { sbui::feedback hf = sbui::animate(hb, 0); if(hf.hover > 0) sbui::fill(hb, CONTROL, int(255*hf.hover), pt(6)); sbui::ripples(hb, pt(6)); }
            sbui::text(heads[i], hx[i], area.y, pt(16), on ? 0xFFFFFF : SUBTEXT);
            if(on) sbui::icon(sortdesc ? "chevrondown" : "chevronup", hx[i] + sbui::textwidth(heads[i], pt(16)) + pt(6), area.y + pt(1), pt(16), PINK);
            if(sbui::clicked(hb))
            {
                if(!on) { sortkey = keys[i]; sortdesc = 0; }
                else if(!sortdesc) sortdesc = 1;
                else { sortkey = fallback; sortdesc = 0; }
                entries.sort(entrybefore);
            }
        }
        box view(area.x, area.y + pt(30), area.w, area.h - pt(30));
        float rowh = pt(46), step = rowh + pt(4);
        float off = sbui::scroll(40 + kind, view, entries.length()*step);
        sbui::beginclip(view);
        for(int i = max(int(off/step), 0); i < entries.length(); i++)
        {
            float y = view.y + i*step - off;
            if(y > view.y + view.h) break;
            const mapentry &e = entries[i];
            box b(area.x, y, area.w - pt(12), rowh);
            sbui::feedback rf = sbui::animate(b, 0);
            sbui::fill(b, sbui::blend(i&1 ? CARD : 0x12151C, CONTROL, rf.hover), 255, pt(8));
            sbui::ripples(b, pt(8));
            mappicture(e.map, box(c.pic, y + pt(5), pt(64), pt(36)), pt(6));
            float ty = y + pt(13);
            float nw = sbui::textwidth(e.title, pt(17));
            sbui::text(e.title, c.map, ty, pt(17), TEXT, 255, c.record - c.map - pt(20));
            if(hubmapdownloading(e.map) && nw + pt(120) < c.record - c.map) chip("disk", "getting..", c.map + nw + pt(10), y + pt(11), SUBTEXT);
            sbui::text(timeor(e.recordms), c.record, ty, pt(17), e.rank == 1 ? GOLD : TEXT);
            if(recent) sbui::text(entrykindlabel(e), c.legacy, ty + pt(1), pt(15), SUBTEXT, 255, c.pb - c.legacy - pt(12));
            else if(legacycol) sbui::text(timeor(e.legacyms), c.legacy, ty, pt(17), e.legacyms > 0 ? LEGACY : DIM);
            sbui::text(timeor(e.pb), c.pb, ty, pt(17), e.pb > 0 ? GREEN : DIM);
            defformatstring(rank, "#%d", e.rank);
            sbui::text(e.rank ? rank : "-", c.rank, ty, pt(17), e.rank == 1 ? GOLD : SUBTEXT);
            defformatstring(nruns, "%d", e.runs);
            sbui::text(nruns, c.runs, ty, pt(17), e.runs ? SUBTEXT : DIM);
            sbui::text(lastplayed(e.last, recent), c.last, ty, pt(17), e.last ? SUBTEXT : DIM);
            if(statsbutton(e, box(b.x + b.w - pt(42), y + pt(7), pt(32), pt(32)))) continue;
            if(sbui::clicked(b)) openpage(e.map, e.ekind, e.emode);
        }
        sbui::endclip();
    }

    // the filters popover: the map browser's own filter vars (hub.cpp)
    static void drawfilterpopover(float x, float y, const box &opener)
    {
        static const char * const played[] = { "any", "never played", "played", "has a run", "has the record" };
        static const char * const record[] = { "any", "has a record", "no record" };
        static const char * const legacy[] = { "any", "not beaten", "beaten" };
        struct { const char *label, *var; const char * const *items; int n; } rows[3] =
        {
            { "you", "mapfilterplayed", played, 5 }, { "record", "mapfilterrecord", record, 3 }, { "legacy", "mapfilterlegacy", legacy, 3 }
        };
        int nrows = 3;
        float w = pt(560), h = pt(24) + nrows*pt(70) + pt(52);
        box pop(x, y, w, h);
        sbui::fill(box(pop.x + pt(4), pop.y + pt(8), pop.w, pop.h), 0, 120, pt(12));
        sbui::fill(pop, CARD, 255, pt(12));
        sbui::outline(pop, max(pt(1), 1.0f), CONTROLHOVER, 255, pt(12));
        float ry = pop.y + pt(16);
        loopi(nrows)
        {
            sbui::text(rows[i].label, pop.x + pt(18), ry, pt(15), SUBTEXT);
            int hit = sbui::pills(pop.x + pt(18), ry + pt(24), rows[i].items, rows[i].n, ivar(rows[i].var), pt(15));
            if(hit >= 0) { setvar(rows[i].var, hit); rebuild = true; }
            ry += pt(70);
        }
        if(smallbutton(box(pop.x + pt(18), ry, pt(90), pt(32)), "x", "clear"))
        {
            setvar("mapfilterplayed", 0); setvar("mapfilterrecord", 0); setvar("mapfilterlegacy", 0);
            rebuild = true;
        }
        float mx = sbui::mousex(), my = sbui::mousey();
        if(sbui::mousereleased() && totalmillis != filtersopenedat && !pop.contains(mx, my) && !opener.contains(mx, my)) filtersopen = false;
    }

    static float drawfilterchips(float x, float y, float maxx)
    {
        static const char * const played[] = { "", "you: never played", "you: played", "you: has a run", "you: has the record" };
        static const char * const record[] = { "", "has a record", "no record" };
        static const char * const legacy[] = { "", "legacy: not beaten", "legacy: beaten" };
        struct { const char *var; const char * const *labels; } f[3] = { { "mapfilterplayed", played }, { "mapfilterrecord", record }, { "mapfilterlegacy", legacy } };
        loopi(3)
        {
            int v = ivar(f[i].var);
            if(!v) continue;
            const char *label = f[i].labels[v];
            float w = sbui::textwidth(label, pt(15)) + pt(48);
            if(x + w > maxx) break;
            box b(x, y, w, pt(34));
            sbui::fill(b, CHOSEN, 255, pt(17));
            sbui::text(label, b.x + pt(14), b.y + pt(8), pt(15), 0xFFFFFF);
            box xb(b.x + b.w - pt(30), b.y + pt(5), pt(24), pt(24));
            sbui::icon("x", xb.x + pt(4), xb.y + pt(4), pt(16), sbui::hovered(xb) ? 0xFFFFFF : 0xFFC9D6);
            if(sbui::clicked(xb)) { setvar(f[i].var, 0); rebuild = true; }
            x += w + pt(8);
        }
        return x;
    }

    static void drawthumbbanner(const box &b)
    {
        racethumbstatus s;
        racethumbsstatus(s);
        sbui::fill(b, CARD, 255, pt(12));
        sbui::outline(b, max(pt(1), 1.0f), CONTROLHOVER, 255, pt(12));
        sbui::icon("film", b.x + pt(16), b.y + (b.h - pt(26))/2, pt(26), PINK);
        float x = b.x + pt(58);
        if(s.left > 0)
        {
            sbui::text("downloading pictures", x, b.y + pt(10), pt(16), TEXT);
            defformatstring(progress, "%d / %d  -  %.1f of %.1f MB", s.got, s.total, s.gotbytes/1048576.0, s.totalbytes/1048576.0);
            float pw = sbui::textwidth(progress, pt(15));
            sbui::text(progress, b.x + b.w - pt(18) - pw, b.y + pt(11), pt(15), SUBTEXT);
            box track(x, b.y + b.h - pt(18), b.x + b.w - pt(18) - x, pt(6));
            sbui::fill(track, BAR, 255, pt(3));
            float f = s.totalbytes > 0 ? clamp(float(s.gotbytes)/s.totalbytes, 0.0f, 1.0f) : 0;
            if(f > 0) sbui::fill(box(track.x, track.y, max(track.w*f, pt(6)), track.h), PINK, 255, pt(3));
            return;
        }
        defformatstring(title, "%d maps have no picture", s.missing);
        defformatstring(size, "%.1f MB from the hub", s.missingbytes/1048576.0);
        sbui::text(title, x, b.y + pt(9), pt(16), TEXT);
        sbui::text(size, x, b.y + pt(31), pt(14), SUBTEXT);
        float nw = sbui::textwidth("not now", pt(15)) + pt(32), dw = sbui::textwidth("download", pt(15)) + pt(52);
        box nb(b.x + b.w - pt(14) - nw, b.y + (b.h - pt(36))/2, nw, pt(36));
        box db(nb.x - pt(8) - dw, nb.y, dw, pt(36));
        if(sbui::iconbutton(db, "disk", "download", pt(15), PINK, 0xFFFFFF, 0xEB7590)) sbui::run("racethumbsget");
        if(sbui::button(nb, "not now", pt(15), CONTROL, TEXT, CONTROLHOVER)) thumbsdismissed = true;
    }

    static bool showthumbbanner()
    {
        if(kind != KIND_RACE || !usepictures() || !hubconnected()) return false;
        racethumbstatus s;
        racethumbsstatus(s);
        return s.left > 0 || (s.missing > 0 && !thumbsdismissed);
    }

    static void drawbrowser(float w, float h, float top, float pad)
    {
        // the row under the bar: mode pills, filters, chips; count, random, view
        float y = top, x = pad;
        if(kind == KIND_FLAGRUN)
        {
            float pw = 0;
            int hit = sbui::pills(x, y + (pt(34) - pt(16)*1.7f)/2, flagmodenames, 3, flagmode, pt(16), &pw);
            if(hit >= 0 && hit != flagmode) { flagmode = hit; rebuild = true; }
            x += pw + pt(18);
        }
        // the hub's map lists have filters and two views; campaigns and Recent are lists of their own
        bool hublist = kind == KIND_FLAGRUN || kind == KIND_RACE;
        box fb(x, y, sbui::textwidth("filters", pt(16)) + pt(54), pt(34));
        if(hublist)
        {
            if(sbui::iconbutton(fb, "sort", "filters", pt(16), filtersopen ? CHOSEN : CONTROL, TEXT, filtersopen ? CHOSENHOVER : CONTROLHOVER))
            {
                filtersopen = !filtersopen;
                filtersopenedat = totalmillis;
            }
            x += fb.w + pt(10);
        }
        float rx = w - pad;
        static const char * const views[] = { "pictures", "list" };
        if(hublist)
        {
            float vw = sbui::pillswidth(views, 2, pt(16));
            rx -= vw;
            int hit = sbui::pills(rx, y + (pt(34) - pt(16)*1.7f)/2, views, 2, usepictures() ? 0 : 1, pt(16));
            if(hit >= 0) setvar(kind == KIND_FLAGRUN ? "flagrunmapgrid" : "racemapgrid", hit == 0 ? 1 : 0);
            rx -= pt(14);
        }
        float rw = sbui::textwidth("random", pt(16)) + pt(54);
        rx -= rw;
        if(sbui::iconbutton(box(rx, y, rw, pt(34)), "wand", "random", pt(16), CONTROL, TEXT, CONTROLHOVER) && entries.length())
        {
            vector<int> picks;
            loopv(entries) if(strcmp(entries[i].map, getclientmap()) || entries.length() == 1) picks.add(i);
            // its own generator: the game's random numbers belong to the simulation
            static uint state = 0;
            if(!state) state = (uint(time(NULL)) ^ (uint(totalmillis) << 16)) | 1;
            state ^= state << 13; state ^= state >> 17; state ^= state << 5;
            if(picks.length())
            {
                const mapentry &e = entries[picks[state % uint(picks.length())]];
                openpage(e.map, e.ekind, e.emode);
            }
        }
        defformatstring(count, "%d %s", entries.length(), kind == KIND_SP ? "campaigns" : "maps");
        float cw = sbui::textwidth(count, pt(16));
        rx -= cw + pt(16);
        sbui::text(count, rx, y + pt(7), pt(16), SUBTEXT);
        if(hublist) drawfilterchips(x, y, rx - pt(12));
        y += pt(34) + pt(14);

        if(showthumbbanner())
        {
            drawthumbbanner(box(pad, y, w - 2*pad, pt(56)));
            y += pt(56) + pt(14);
        }

        box area(pad, y, w - 2*pad, h - y - pt(16));
        bool popover = filtersopen && hublist;
        sbui::block(popover);
        if(entries.empty())
        {
            const char *why = kind == KIND_RECENT ? (search[0] ? "no maps match" : "no runs yet") : kind != KIND_SP && !hubconnected() ? "connect to the hub for the map lists" : "no maps match";
            sbui::text(why, pad + pt(6), y + pt(10), pt(19), SUBTEXT);
        }
        else if(usepictures()) drawpictures(area);
        else drawlist(area);
        sbui::block(false);
        if(popover) drawfilterpopover(fb.x, fb.y + fb.h + pt(8), fb);
    }

    // ---- a map's page ----

    static int64_t parseduration(const char *s)
    {
        int64_t total = 0, n = 0;
        for(; *s; s++)
        {
            if(*s >= '0' && *s <= '9') n = n*10 + (*s - '0');
            else if(*s == 'h') { total += n*3600000; n = 0; }
            else if(*s == 'm') { total += n*60000; n = 0; }
            else if(*s == 's') { total += n*1000; n = 0; }
        }
        return total;
    }

    static bool runbefore(const runline &a, const runline &b)
    {
        int c = 0;
        switch(runsort)
        {
            case RUNSORT_PLAYED: c = a.lengthms < b.lengthms ? -1 : a.lengthms > b.lengthms ? 1 : 0; break;
            case RUNSORT_IDLE: c = a.idlems < b.idlems ? -1 : a.idlems > b.idlems ? 1 : 0; break;
            default: return a.index < b.index; // the order statsattempts gave
        }
        if(runsortdesc) c = -c;
        return c ? c < 0 : a.index < b.index;
    }

    static void loadruns()
    {
        runs.setsize(0);
        const char *skind = statskind(pagekindof);
        bool fastest = runsort == RUNSORT_TIME;
        defformatstring(cmd, "statsattempts %s %s %d %d %d %d %d", escapestring(pagemap), skind, pagemode, runsfinished, pagekindof == KIND_FLAGRUN ? runsside : 0, fastest ? 1 : 0, runspbs);
        int n = execute(cmd);
        loopi(n)
        {
            runline &r = runs.add();
            r.index = i;
            #define RUNFIELD(name, dst) { defformatstring(f, "statsattemptfield %d " name, i); csstr(f, dst, sizeof(dst)); }
            RUNFIELD("date", r.date);
            RUNFIELD("time", r.time);
            RUNFIELD("runtime", r.runtime);
            RUNFIELD("length", r.length);
            RUNFIELD("idle", r.idle);
            RUNFIELD("replay", r.replay);
            #undef RUNFIELD
            defformatstring(f1, "statsattemptfield %d finished", i); r.finished = execute(f1);
            defformatstring(f2, "statsattemptfield %d pb", i); r.pb = execute(f2);
            defformatstring(f3, "statsattemptfield %d splices", i); r.splices = execute(f3);
            r.lengthms = parseduration(r.length);
            r.idlems = parseduration(r.idle);
        }
        bool reversed = (runsort == RUNSORT_DATE && !runsortdesc) || (runsort == RUNSORT_TIME && runsortdesc);
        if(reversed) loopi(runs.length()/2) swap(runs[i], runs[runs.length()-1-i]);
        if(runsort == RUNSORT_PLAYED || runsort == RUNSORT_IDLE) runs.sort(runbefore);
    }

    static void refreshpage()
    {
        const char *skind = statskind(pagekindof);
        defformatstring(m, "%s %s %d", escapestring(pagemap), skind, pagemode);
        defformatstring(c1, "statssummary %s pb", m); csstr(c1, pagepb, sizeof(pagepb));
        defformatstring(c2, "statssummary %s finished", m); pagefinished = execute(c2);
        defformatstring(c3, "statssummary %s attempts", m); pageattempts = execute(c3);
        defformatstring(c4, "statsaverage %s", m); csstr(c4, pageavg, sizeof(pageavg));
        defformatstring(c5, "statswatchpb %s 1", m); pagepbreplay = execute(c5) != 0;
        defformatstring(c6, "hubboard %s %d %s", escapestring(pagemap), pagemode, boardkind(pagekindof));
        execute(c6);
        loadruns();
    }

    static void openpage(const char *map, int k, int mode)
    {
        pagedirect = false;
        copystring(pagemap, map);
        pagekindof = k;
        pagemode = mode;
        filtersopen = false;
        refreshpage();
    }

    // hubboardinfo's field; the result stays valid for the next three calls
    static const char *boardinfo(const char *field)
    {
        static string bufs[4];
        static int next = 0;
        char *s = bufs[next];
        next = (next + 1)%4;
        defformatstring(cmd, "hubboardinfo %s", field);
        csstr(cmd, s, sizeof(string));
        return s;
    }

    static void drawstatcell(const char *label, const char *value, float x, float y, float size, int colour)
    {
        sbui::text(label, x, y, pt(14), SUBTEXT);
        sbui::text(value, x, y + pt(20), size, colour);
    }

    static void drawyoucard(const box &b)
    {
        sbui::fill(b, CARD, 255, pt(12));
        sbui::outline(b, max(pt(1), 1.0f), CONTROLHOVER, 255, pt(12));
        float x = b.x + pt(18), w = b.w - pt(36), y = b.y + pt(14);
        sbui::text("you", x, y, pt(18), TEXT);
        int rank = hubconnected() ? atoi(boardinfo("myrank")) : 0;
        if(rank)
        {
            defformatstring(r, "#%d on the board", rank);
            sbui::text(r, x + w - sbui::textwidth(r, pt(15)), y + pt(2), pt(15), rank == 1 ? GOLD : SUBTEXT);
        }
        y += pt(34);
        drawstatcell("PB", pagepb[0] ? pagepb : "-", x, y, pt(24), pagepb[0] ? GREEN : DIM);
        drawstatcell("avg of 10", pageavg[0] ? pageavg : "-", x + w/2, y, pt(24), pageavg[0] ? TEXT : DIM);
        y += pt(56);
        defformatstring(nr, "%d / %d", pagefinished, pageattempts);
        drawstatcell("runs finished", nr, x, y, pt(18), TEXT);
        y = max(y + pt(50), b.y + b.h - pt(48));
        sbui::fill(box(x, y, w, max(pt(1), 1.0f)), CONTROLHOVER);
        box link(x - pt(6), y + pt(6), w + pt(12), pt(34));
        bool over = sbui::hovered(link);
        if(over) sbui::fill(link, CONTROL, 255, pt(6));
        defformatstring(label, "your replays of %s", pagekindof == KIND_SP ? runlabel(pagemap) : pagemap);
        sbui::text(label, x, link.y + pt(8), pt(16), PINK, 255, w - pt(30));
        sbui::icon("chevronright", x + w - pt(16), link.y + pt(9), pt(16), PINK);
        if(sbui::clicked(link))
        {
            defformatstring(cmd, "replayfilter %s; replays mine", escapestring(pagemap));
            copystring(closecmd, cmd);
        }
    }

    static void drawboard(const box &b)
    {
        sbui::fill(b, CARD, 255, pt(12));
        sbui::outline(b, max(pt(1), 1.0f), CONTROLHOVER, 255, pt(12));
        float x = b.x + pt(16), w = b.w - pt(32), y = b.y + pt(14);
        sbui::text("board", x, y, pt(18), TEXT);
        sbui::text("witnessed times", x + w - sbui::textwidth("witnessed times", pt(15)), y + pt(2), pt(15), SUBTEXT);
        y += pt(36);
        if(!hubconnected()) { sbui::text("connect to the hub to see the board", x, y, pt(17), SUBTEXT); return; }
        if(!execute("hubboardinfo have")) { sbui::text("asking the hub..", x, y, pt(17), SUBTEXT); return; }
        float rankx = x + pt(8), timex = rankx + pt(66), namex = timex + pt(110), rowh = pt(34);
        const char *legacytime = boardinfo("legacytime");
        if(legacytime[0])
        {
            float lh = rowh + pt(28);
            box lb(x, y, w, lh);
            sbui::outline(lb, max(pt(1), 1.0f), 0x4A5468, 255, pt(8));
            chip(NULL, "legacy", rankx - pt(4), y + pt(6), LEGACY);
            sbui::text(legacytime, timex, y + pt(8), pt(17), TEXT);
            const char *name = boardinfo("legacyname"), *source = boardinfo("legacysource"), *diff = boardinfo("legacydiff");
            float bx = x + w - pt(6), buttonsx = bx;
            if(execute("hubboardinfo legacyghost")) buttonsx -= sbui::textwidth("ghost", pt(15)) + pt(52);
            if(execute("hubboardinfo legacydemo")) buttonsx -= sbui::textwidth("watch demo", pt(15)) + pt(52);
            sbui::text(name, namex, y + pt(8), pt(17), TEXT, 255, buttonsx - namex - pt(10));
            float nx = timex, ly = y + pt(36);
            sbui::text(source, nx, ly, pt(14), 0xA9B1C1);
            nx += sbui::textwidth(source, pt(14)) + pt(14);
            if(diff[0])
            {
                defformatstring(d, "#1 %s", diff);
                sbui::text(d, nx, ly, pt(14), diff[0] == '-' ? GREEN : RED);
                nx += sbui::textwidth(d, pt(14)) + pt(14);
            }
            if(execute("hubboardinfo legacylagrun")) chip(NULL, "lagrun", nx, ly - pt(4), GOLD);
            if(execute("hubboardinfo legacyghost"))
            {
                float gw = sbui::textwidth("ghost", pt(15)) + pt(46);
                bx -= gw;
                if(smallbutton(box(bx, y + pt(5), gw, pt(28)), "ghost", "ghost")) sbui::run("boardlegacy ghost");
                bx -= pt(6);
            }
            if(execute("hubboardinfo legacydemo"))
            {
                float dw = sbui::textwidth("watch demo", pt(15)) + pt(46);
                bx -= dw;
                if(smallbutton(box(bx, y + pt(5), dw, pt(28)), "film", "watch demo")) copystring(closecmd, "boardlegacy watch");
            }
            y += lh + pt(10);
        }
        int n = execute("hubboardinfo count");
        if(!n) { sbui::text("no witnessed times yet", x, y + pt(4), pt(17), SUBTEXT); return; }
        static const int medals[3] = { GOLD, 0xC9D1DE, 0xD9935B };
        string me;
        csstr("hubname", me, sizeof(me));
        float step = rowh + pt(2);
        box view(x, y, w, b.y + b.h - pt(10) - y);
        float off = sbui::scroll(51, view, n*step);
        sbui::beginclip(view);
        for(int i = max(int(off/step), 0); i < n; i++)
        {
            y = view.y + i*step - off;
            if(y > view.y + view.h) break;
            defformatstring(c1, "hubboardrow %d rank", i);
            int rank = execute(c1);
            string time, name;
            defformatstring(c2, "hubboardrow %d time", i); csstr(c2, time, sizeof(time));
            defformatstring(c3, "hubboardrow %d name", i); csstr(c3, name, sizeof(name));
            defformatstring(c4, "hubboardrow %d run", i);
            bool hasrun = execute(c4) != 0;
            bool mine = me[0] && !strcmp(name, me);
            box rb(x, y, w, rowh);
            if(mine) sbui::fill(rb, 0x1F2533, 255, pt(8));
            else if(i&1) sbui::fill(rb, 0x12151C, 255, pt(8));
            defformatstring(r, "#%d", rank);
            sbui::text(r, rankx, y + pt(7), pt(17), rank >= 1 && rank <= 3 ? medals[rank-1] : SUBTEXT);
            sbui::text(time, timex, y + pt(7), pt(17), TEXT);
            sbui::text(name, namex, y + pt(7), pt(17), mine ? GREEN : TEXT, 255, w - (namex - x) - pt(190));
            if(hasrun)
            {
                float gw = sbui::textwidth("ghost", pt(15)) + pt(46), ww = sbui::textwidth("watch", pt(15)) + pt(46);
                float bx = x + w - pt(6) - gw;
                defformatstring(ghost, "boardreplay %d ghost", i);
                if(smallbutton(box(bx, y + pt(3), gw, pt(28)), "ghost", "ghost")) sbui::run(ghost);
                bx -= ww + pt(6);
                defformatstring(watch, "boardreplay %d watch", i);
                if(smallbutton(box(bx, y + pt(3), ww, pt(28)), "play", "watch")) copystring(closecmd, watch);
            }
        }
        sbui::endclip();
    }

    static void drawruns(const box &b)
    {
        sbui::fill(b, CARD, 255, pt(12));
        sbui::outline(b, max(pt(1), 1.0f), CONTROLHOVER, 255, pt(12));
        float x = b.x + pt(16), w = b.w - pt(32), y = b.y + pt(14);
        float cx = x + sbui::textwidth("your runs", pt(18)) + pt(20);
        sbui::text("your runs", x, y + pt(4), pt(18), TEXT);
        bool changed = false;
        static const char * const finishedonly[] = { "finished" };
        static const char * const pbhistory[] = { "PB history" };
        float pw = 0;
        if(sbui::pills(cx, y, finishedonly, 1, runsfinished ? 0 : -1, pt(15), &pw) == 0) { runsfinished = !runsfinished; changed = true; }
        cx += pw + pt(6);
        if(sbui::pills(cx, y, pbhistory, 1, runspbs ? 0 : -1, pt(15), &pw) == 0) { runspbs = !runspbs; changed = true; }
        cx += pw + pt(20);
        if(pagekindof == KIND_FLAGRUN)
        {
            static const char * const sides[] = { "all", "1", "2" };
            sbui::text("flag", cx, y + pt(6), pt(15), SUBTEXT);
            cx += sbui::textwidth("flag", pt(15)) + pt(8);
            int hit = sbui::pills(cx, y, sides, 3, runsside, pt(15), &pw);
            if(hit >= 0 && hit != runsside) { runsside = hit; changed = true; }
        }
        y += pt(44);
        float gw = sbui::textwidth("ghost", pt(14)) + pt(44), cols = w - gw - pt(30);
        float datex = x + pt(8), timex = datex + cols*0.32f, tagx = timex + cols*0.19f, playedx = tagx + cols*0.1f, idlex = playedx + cols*0.19f, endx = x + cols;
        static const char * const heads[] = { "date", "time", "played", "longest idle" };
        static const int keys[] = { RUNSORT_DATE, RUNSORT_TIME, RUNSORT_PLAYED, RUNSORT_IDLE };
        float hx[5] = { datex, timex, playedx, idlex, endx };
        loopi(4)
        {
            bool on = runsort == keys[i];
            box hb(hx[i] - pt(6), y - pt(4), (i == 1 ? tagx : hx[i+1]) - hx[i] - pt(4), pt(26));
            { sbui::feedback hf = sbui::animate(hb, 0); if(hf.hover > 0) sbui::fill(hb, CONTROL, int(255*hf.hover), pt(6)); sbui::ripples(hb, pt(6)); }
            sbui::text(heads[i], hx[i], y, pt(15), on ? 0xFFFFFF : SUBTEXT);
            if(on) sbui::icon(runsortdesc ? "chevrondown" : "chevronup", hx[i] + sbui::textwidth(heads[i], pt(15)) + pt(6), y + pt(1), pt(15), PINK);
            if(sbui::clicked(hb))
            {
                if(!on) { runsort = keys[i]; runsortdesc = keys[i] == RUNSORT_DATE ? 1 : 0; }
                else runsortdesc = !runsortdesc;
                changed = true;
            }
        }
        if(changed) loadruns();
        y += pt(28);
        sbui::fill(box(x, y - pt(4), w, max(pt(1), 1.0f)), CONTROLHOVER);
        box view(x, y, w, b.y + b.h - pt(10) - y);
        if(runs.empty()) { sbui::text("no runs yet", datex, y + pt(8), pt(17), SUBTEXT); return; }
        float rowh = pt(32), off = sbui::scroll(50, view, runs.length()*rowh);
        sbui::beginclip(view);
        for(int i = max(int(off/rowh), 0); i < runs.length(); i++)
        {
            float ry = view.y + i*rowh - off;
            if(ry > view.y + view.h) break;
            const runline &r = runs[i];
            box rowbox(x, ry, w, rowh - pt(2));
            bool canplay = r.replay[0] != 0;
            box playbox(datex - pt(6), ry, playedx - datex, rowh);
            float rh = canplay ? sbui::animate(playbox, 0).hover : 0;
            if(rh > 0 || i&1) sbui::fill(rowbox, sbui::blend(i&1 ? 0x12151C : CARD, CONTROL, rh), rh > 0 || i&1 ? 255 : 0, pt(6));
            sbui::ripples(playbox, pt(6));
            string date;
            formatstring(date, "%s %s", r.date, r.time);
            sbui::text(date, datex, ry + pt(6), pt(16), canplay ? TEXT : DIM);
            sbui::text(r.runtime, timex, ry + pt(6), pt(16), r.finished ? GREEN : DIM);
            if(r.pb) sbui::text("PB", tagx, ry + pt(7), pt(14), GOLD);
            else if(r.splices) sbui::text("seg", tagx, ry + pt(7), pt(14), GOLD);
            sbui::text(r.length, playedx, ry + pt(6), pt(16), SUBTEXT);
            sbui::text(r.idle, idlex, ry + pt(6), pt(16), SUBTEXT);
            if(r.finished && canplay)
            {
                if(smallbutton(box(x + w - gw - pt(18), ry + pt(2), gw, pt(26)), "ghost", "ghost"))
                {
                    defformatstring(cmd, "ghostrace %s \"\"", escapestring(r.replay));
                    if(r.pb) formatstring(cmd, "ghostsource %s %s %s %d", r.splices ? "segpb" : "pb", escapestring(pagemap), statskind(pagekindof), pagemode);
                    sbui::run(cmd);
                }
            }
            if(canplay && sbui::clicked(playbox))
            {
                defformatstring(cmd, "statsplay %d", r.index);
                copystring(closecmd, cmd);
            }
        }
        sbui::endclip();
    }

    static void drawpage(float w, float h, float top, float pad)
    {
        float leftw = clamp(w*0.31f, pt(340), pt(440));
        box left(pad, top, leftw, h - top - pt(20));
        box right(pad + leftw + pt(20), top, w - 2*pad - leftw - pt(20), left.h);

        box pic(left.x, left.y, left.w, min(left.w*0.56f, max(left.h - pt(380), pt(90))));
        mappicture(pagemap, pic, pt(12));
        float y = pic.y + pic.h + pt(14);
        box playb(left.x, y, (left.w - pt(10))/2, pt(46)), raceb(playb.x + playb.w + pt(10), y, playb.w, pt(46));
        if(hubmapdownloading(pagemap)) sbui::button(playb, "getting the map..", pt(16), CONTROL, SUBTEXT, CONTROL);
        else
        {
            if(sbui::iconbutton(playb, "play", "play", pt(18), PINK, 0xFFFFFF, 0xEB7590))
            {
                defformatstring(cmd, "boardstart %s %d %s", escapestring(pagemap), pagemode, boardkind(pagekindof));
                if(!isconnected(false, false)) copystring(closecmd, cmd);
                else if(serverforcemap && pagekindof == KIND_RACE && onraceserver())
                {
                    defformatstring(say, "#forcemap %s", pagemap);
                    formatstring(closecmd, "say %s", escapestring(say));
                }
                else sbui::toast("leave the server to play a map here", 2);
            }
        }
        if(pagepbreplay)
        {
            if(sbui::iconbutton(raceb, "ghost", "race my PB", pt(17), CONTROLHOVER, TEXT, 0x3A4459))
            {
                defformatstring(cmd, "ghostsource pb %s %s %d", escapestring(pagemap), statskind(pagekindof), pagemode);
                sbui::run(cmd);
            }
            y += pt(56);
            if(sbui::iconbutton(box(left.x, y, left.w, pt(40)), "film", "watch my PB", pt(16), CONTROL, TEXT, CONTROLHOVER))
            {
                defformatstring(cmd, "statswatchpb %s %s %d", escapestring(pagemap), statskind(pagekindof), pagemode);
                copystring(closecmd, cmd);
            }
            y += pt(50);
        }
        else y += pt(60);
        drawyoucard(box(left.x, y, left.w, left.y + left.h - y));

        float boardh = max(right.h*0.6f, pt(200));
        drawboard(box(right.x, right.y, right.w, boardh));
        drawruns(box(right.x, right.y + boardh + pt(16), right.w, right.h - boardh - pt(16)));
    }

    // ---- the screen ----

    static void drawmaps(float w, float h)
    {
        if(rebuild || (!pagemap[0] && totalmillis - builtat > 1000)) buildentries();
        sbui::fill(box(0, 0, w, h), 0x10131A, 185);
        float barh = pt(96), pad = pt(24);
        box bar(0, 0, w, barh);
        sbui::fill(bar, BAR, 140);
        float rx = w - pad, cw = sbui::textwidth("close", pt(17)) + pt(56);
        rx -= cw;
        if(sbui::iconbutton(box(rx, pt(27), cw, pt(42)), "x", "close", pt(17), CONTROL, TEXT, CONTROLHOVER)) { sbui::closescreen(); return; }
        if((kind != KIND_SP && kind != KIND_RECENT) || pagemap[0])
        {
            float fw = sbui::textwidth("refresh", pt(17)) + pt(56);
            rx -= fw + pt(8);
            box fb(rx, pt(27), fw, pt(42));
            if(!hubconnected())
            {
                sbui::fill(fb, CONTROL, 120, pt(8));
                float tw = sbui::textwidth("refresh", pt(17)), ix = fb.x + (fb.w - tw - pt(17) - pt(10))/2;
                sbui::icon("refresh", ix, fb.y + (fb.h - pt(17))/2, pt(17), DIM);
                sbui::text("refresh", ix + pt(17) + pt(10), fb.y + (fb.h - pt(17))/2, pt(17), DIM);
                sbui::tooltip(fb, "refresh", "connect to the hub");
            }
            else if(sbui::iconbutton(fb, "refresh", "refresh", pt(17), CONTROL, TEXT, CONTROLHOVER))
            {
                // at most one ask every two seconds, however fast the clicks
                static int refreshedat = -100000;
                if(totalmillis - refreshedat >= 2000 && hubrefreshsummary())
                {
                    refreshedat = totalmillis;
                    if(pagemap[0]) refreshpage();
                }
            }
        }
        if(pagemap[0])
        {
            bool finished = false;
            loopv(runs) if(runs[i].finished) finished = true;
            if(finished)
            {
                float sw = sbui::textwidth("stats", pt(17)) + pt(56);
                rx -= sw + pt(8);
                if(sbui::iconbutton(box(rx, pt(27), sw, pt(42)), "stopwatch", "stats", pt(17), CONTROL, TEXT, CONTROLHOVER))
                {
                    defformatstring(cmd, "stats %s %s %d", escapestring(pagemap), statskind(pagekindof), pagemode);
                    sbui::run(cmd);
                    return;
                }
            }
            float bw = sbui::textwidth("maps", pt(17)) + pt(56);
            if(sbui::iconbutton(box(pad, pt(27), bw, pt(42)), "chevronleft", "maps", pt(17), CONTROL, TEXT, CONTROLHOVER)) { pagemap[0] = '\0'; rebuild = true; return; }
            float tx = pad + bw + pt(20);
            const char *title = pagekindof == KIND_SP ? runlabel(pagemap) : pagemap;
            sbui::text(title, tx, pt(14), pt(38), 0xFFFFFF, 255, pt(420));
            sbui::text(kindnames[pagekindof], tx, pt(62), pt(16), SUBTEXT);
            if(pagekindof == KIND_FLAGRUN)
            {
                float px = tx + max(sbui::textwidth(title, pt(38)), pt(140)) + pt(30);
                int chosen = pagemode == 12 ? 1 : pagemode == 17 ? 2 : 0;
                int hit = sbui::pills(px, pt(31), flagmodenames, 3, chosen, pt(16));
                if(hit >= 0 && hit != chosen) { pagemode = flagmodes[hit]; refreshpage(); }
            }
        }
        else
        {
            sbui::text("maps", pad, pt(14), pt(42), 0xFFFFFF);
            sbui::text("speedbraten", pad, pt(64), pt(16), SUBTEXT);
            float tx = pad + pt(160);
            box tb[NUMKINDS];
            loopi(NUMKINDS)
            {
                float tw = sbui::textwidth(kindnames[i], pt(17)) + pt(60);
                tb[i] = box(tx, pt(27), tw, pt(42));
                tx += tw + pt(6);
            }
            int hit = sbui::tabs(tb, NUMKINDS, kindnames, kindicons, kind, pt(17), max(pt(2), 1.0f));
            if(hit >= 0 && hit != kind) { kind = hit; rebuild = true; filtersopen = false; }
            tx += pt(20);
            float clearw = pt(42) + pt(6), fw = min(pt(360), rx - pt(20) - clearw - tx);
            if(fw > pt(80))
            {
                if(sbui::textfield(FIELD_SEARCH, box(tx, pt(27), fw, pt(42)), search, sizeof(search), "search", pt(17), sbui::FIELD_KEEPFOCUS)) rebuild = true;
                if(search[0] && sbui::iconbutton(box(tx + fw + clearw - pt(42), pt(27), pt(42), pt(42)), "x", "", pt(17), CONTROL, TEXT, CONTROLHOVER)) { search[0] = '\0'; rebuild = true; }
            }
        }
        sbui::fill(box(0, barh, w, pt(2)), PINK);
        float top = barh + pt(2) + pt(16);
        if(pagemap[0]) drawpage(w, h, top, pad);
        else drawbrowser(w, h, top, pad);
        if(closecmd[0])
        {
            string cmd;
            copystring(cmd, closecmd);
            closecmd[0] = '\0';
            if(!strncmp(cmd, "replayfilter", 12)) sbui::run(cmd);
            else sbui::closeandrun(cmd);
        }
    }

    static bool mapsback()
    {
        if(filtersopen) { filtersopen = false; return true; }
        if(!pagemap[0]) return false;
        pagemap[0] = '\0';
        rebuild = true;
        return !pagedirect;
    }

    // maps [flagrun|race|sp|recent]: opens the screen on that tab; with no tab it toggles
    static void mapscmd(const char *what)
    {
        const char *open = sbui::openscreenname();
        bool isopen = open && !strcmp(open, "maps");
        if(isopen && !pagemap[0] && (!what[0] || (!strcmp(what, "recent") && kind == KIND_RECENT))) { sbui::closescreen(); return; }
        if(!strcmp(what, "flagrun")) kind = KIND_FLAGRUN;
        else if(!strcmp(what, "race")) kind = KIND_RACE;
        else if(!strcmp(what, "sp") || !strcmp(what, "singleplayer")) kind = KIND_SP;
        else if(!strcmp(what, "recent")) kind = KIND_RECENT;
        pagemap[0] = '\0';
        filtersopen = false;
        rebuild = true;
        statsat = -1;
        mapaskboardsummary();
        if(!isopen) sbui::openscreen("maps");
    }
    ICOMMAND(maps, "s", (char *what), mapscmd(what));
    ICOMMAND(recent, "", (), mapscmd("recent"));

    bool mappageshown(const char *map)
    {
        const char *open = sbui::openscreenname();
        return open && !strcmp(open, "maps") && pagemap[0] && !strcasecmp(pagemap, map);
    }

    // mappage map kind mode: opens a map's page; kind flagrun, race or campaign
    static void mappagecmd(const char *map, const char *k, int mode)
    {
        if(!map[0]) return;
        int pk = !strcmp(k, "campaign") ? KIND_SP : !strcmp(k, "race") ? KIND_RACE : KIND_FLAGRUN;
        kind = pk;
        if(pk == KIND_FLAGRUN) flagmode = mode == 12 ? 1 : mode == 17 ? 2 : 0;
        mapaskboardsummary();
        openpage(map, pk, pk == KIND_FLAGRUN ? flagmodes[flagmode] : pk == KIND_RACE ? 0 : -3);
        const char *open = sbui::openscreenname();
        if(!open || strcmp(open, "maps"))
        {
            pagedirect = true;
            sbui::openscreen("maps");
        }
    }
    ICOMMAND(mappage, "ssi", (char *map, char *k, int *mode), mappagecmd(map, k, *mode));

    static struct mapsregister
    {
        mapsregister() { sbui::addscreen("maps", drawmaps, mapsback); }
    } mapsregistered;
}
