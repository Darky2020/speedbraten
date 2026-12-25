// The stats screen (/stats): every map you played with its PB and play time, and for the chosen map
// a scatter of its finished runs with the PB line. The numbers come from stats.cpp.
#include "game.h"
#include "sbcompat.h"
#include "inputs.h"

extern int naturalsort(const char *a, const char *b);

namespace game
{
    using sbui::box;
    using sbui::pt;

    enum { SORT_MAP = 0, SORT_KIND, SORT_PB, SORT_FINISHED, SORT_PLAYED, SORT_LAST };
    enum { XRUN = 0, XDATE };

    static const int TEXT = 0xF2F4F8, SUBTEXT = 0xD5DAE3, DIM = 0x8A93A6, AXIS = 0x7C8496, PINK = 0xE05A7A, CHOSEN = 0x8F2E49,
                     CARD = 0x161A23, CONTROL = 0x1B2130, CONTROLHOVER = 0x2A3142, BAR = 0x0B0D12,
                     GRID = 0x232938, GREEN = 0x4ADE80;
    // flagrun, race, campaign: checked for colour-blind separation on CARD
    static const int kindcolours[3] = { 0xE05A7A, 0x5B9BE6, 0xB8892E };
    static const char * const kindtabs[4] = { "all", "flagrun", "race", "campaign" };
    static const char * const kindtabicons[4] = { "map", "flag", "stopwatch", "person" };

    static vector<statsmapline> lines;
    static vector<int> order;
    static int loadedversion = -1, kindfilter = 0, sortkey = SORT_FINISHED, sortdesc = 1;
    static string chosenmap = "", chosenkind = "";
    static int chosenmode = 0;
    static vector<statspoint> points;
    static int pointsversion = -1, xaxis = XRUN, rangedays = 0;
    static string closecmd = "", search = "";
    enum { FIELD_SEARCH = 1 };
    enum { MENU_WATCH = 1 };
    static int confirmid = -1;      // the attempt whose dot was clicked, watched once confirmed
    static string confirmlabel = "";
    static vector<int> picked; // ids of the attempts chosen by dragging a box over their dots
    static vector<int> preview; // what picked would become if the drag in progress ended now

    struct pickstats { int n, fastest, median, average, slowest; };
    static pickstats statsof(vector<int> &ids)
    {
        vector<int> t;
        loopv(points) if(ids.find(points[i].id) >= 0) t.add(points[i].runtime);
        pickstats s = { t.length(), 0, 0, 0, 0 };
        if(t.empty()) return s;
        t.sort();
        int64_t sum = 0;
        loopv(t) sum += t[i];
        int mid = t.length()/2;
        s.fastest = t[0];
        s.slowest = t.last();
        s.median = t.length()%2 ? t[mid] : (t[mid-1] + t[mid])/2;
        s.average = int(sum/t.length());
        return s;
    }
    static bool boxing = false, wasdown = false;
    static float boxx = 0, boxy = 0;

    static int kindindex(const char *kind) { return !strcmp(kind, "flagrun") ? 0 : !strcmp(kind, "race") ? 1 : 2; }

    static const char *kindlabel(const statsmapline &l)
    {
        static string buf;
        const char *mode = l.mode == 12 ? ", insta ctf" : l.mode == 17 ? ", effic ctf" : l.mode == 11 ? ", ctf" : "";
        formatstring(buf, "%s%s", !strcmp(l.kind, "sp") ? "campaign" : l.kind, mode);
        return buf;
    }

    static const char *maplabel(const statsmapline &l) { return !strcmp(l.kind, "sp") ? runlabel(l.map) : l.map; }

    // whether s contains text, ignoring case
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

    static const char *hoursminutes(int64_t ms)
    {
        static string buf;
        int m = int((ms + 30000)/60000);
        if(m >= 60) formatstring(buf, "%dh %02dm", m/60, m%60);
        else formatstring(buf, "%dm", m);
        return buf;
    }

    static const char *shortdate(int64_t when, bool withtime = false)
    {
        static string buf;
        time_t t = time_t(when);
        strftime(buf, sizeof(buf), withtime ? "%d %b %H:%M" : "%d %b", localtime(&t));
        return buf;
    }

    static bool linebefore(const int &a, const int &b)
    {
        const statsmapline &x = lines[a], &y = lines[b];
        int c = 0;
        switch(sortkey)
        {
            case SORT_KIND: c = strcmp(x.kind, y.kind); if(!c) c = x.mode - y.mode; break;
            case SORT_PB: c = (x.pb <= 0) != (y.pb <= 0) ? (x.pb <= 0 ? 1 : -1) : x.pb - y.pb; break;
            case SORT_FINISHED: c = x.finished - y.finished; break;
            case SORT_PLAYED: c = x.playedms < y.playedms ? -1 : x.playedms > y.playedms; break;
            case SORT_LAST: c = x.last < y.last ? -1 : x.last > y.last; break;
        }
        if(!c) c = naturalsort(x.map, y.map);
        else if(sortdesc) c = -c;
        return c < 0;
    }

    static bool chosen(const statsmapline &l) { return !strcmp(l.map, chosenmap) && !strcmp(l.kind, chosenkind) && l.mode == chosenmode; }

    static void choose(const statsmapline &l)
    {
        copystring(chosenmap, l.map);
        copystring(chosenkind, l.kind);
        chosenmode = l.mode;
        pointsversion = -1;
        picked.setsize(0);
    }

    static void buildorder()
    {
        order.setsize(0);
        loopv(lines)
        {
            if(lines[i].finished <= 0) continue;
            if(kindfilter && kindindex(lines[i].kind) != kindfilter - 1) continue;
            if(search[0] && !hascase(lines[i].map, search) && !hascase(maplabel(lines[i]), search)) continue;
            order.add(i);
        }
        order.sort(linebefore);
        // stats map kind -1: the first mode played of that map and kind
        if(chosenmode == -1) loopv(lines) if(!strcmp(lines[i].map, chosenmap) && !strcmp(lines[i].kind, chosenkind)) { chosenmode = lines[i].mode; break; }
        bool found = false;
        loopv(order) if(chosen(lines[order[i]])) { found = true; break; }
        if(!found)
        {
            if(order.length()) choose(lines[order[0]]);
            else chosenmap[0] = '\0';
        }
    }

    static void refresh()
    {
        if(loadedversion == statsversion()) return;
        loadedversion = statsversion();
        lines.setsize(0);
        statsmaplines(lines);
        // singleplayer runs: only the campaign (mode -3), not DMSP
        loopvrev(lines) if(!strcmp(lines[i].kind, "sp") && lines[i].mode != -3) lines.remove(i);
        buildorder();
    }

    static void loadpoints()
    {
        if(pointsversion == statsversion()) return;
        pointsversion = statsversion();
        points.setsize(0);
        if(chosenmap[0]) statspoints(chosenmap, chosenkind, chosenmode, points);
    }

    static void drawlist(const box &card)
    {
        sbui::fill(card, CARD, 255, pt(12));
        float x = card.x + pt(14), w = card.w - pt(28), y = card.y + pt(12);
        sbui::text("maps you played", x, y, pt(17), TEXT);
        defformatstring(n, "%d maps", order.length());
        sbui::text(n, x + w - sbui::textwidth(n, pt(14)), y + pt(3), pt(14), SUBTEXT);
        y += pt(36);
        float cols[6] = { x + pt(8), x + w*0.33f, x + w*0.56f, x + w*0.74f, x + w - pt(12), x + w };
        static const char * const heads[] = { "map", "kind", "PB", "finished" };
        static const int keys[] = { SORT_MAP, SORT_KIND, SORT_PB, SORT_FINISHED };
        loopi(4)
        {
            bool on = sortkey == keys[i];
            box hb(cols[i] - pt(6), y - pt(4), cols[i+1] - cols[i] - pt(4), pt(26));
            { sbui::feedback hf = sbui::animate(hb, 0); if(hf.hover > 0) sbui::fill(hb, CONTROL, int(255*hf.hover), pt(6)); sbui::ripples(hb, pt(6)); }
            sbui::text(heads[i], cols[i], y, pt(15), on ? 0xFFFFFF : SUBTEXT);
            if(on) sbui::icon(sortdesc ? "chevrondown" : "chevronup", cols[i] + sbui::textwidth(heads[i], pt(15)) + pt(5), y + pt(1), pt(15), PINK);
            if(sbui::clicked(hb))
            {
                if(!on) { sortkey = keys[i]; sortdesc = keys[i] == SORT_FINISHED ? 1 : 0; }
                else sortdesc = !sortdesc;
                buildorder();
            }
        }
        y += pt(28);
        box view(card.x + pt(8), y, card.w - pt(16), card.y + card.h - pt(10) - y);
        float rowh = pt(40), step = rowh + pt(3);
        float off = sbui::scroll(60, view, order.length()*step);
        sbui::beginclip(view);
        for(int i = max(int(off/step), 0); i < order.length(); i++)
        {
            float ry = view.y + i*step - off;
            if(ry > view.y + view.h) break;
            const statsmapline &l = lines[order[i]];
            box b(view.x, ry, view.w - pt(12), rowh);
            bool on = chosen(l);
            sbui::feedback rf = sbui::animate(b, 0);
            sbui::fill(b, on ? CHOSEN : sbui::blend(i&1 ? CARD : 0x12151C, CONTROL, rf.hover), 255, pt(8));
            sbui::ripples(b, pt(8));
            float ty = ry + pt(11);
            sbui::text(maplabel(l), cols[0], ty, pt(16), TEXT, 255, cols[1] - cols[0] - pt(10));
            sbui::text(kindlabel(l), cols[1], ty + pt(1), pt(14), on ? TEXT : SUBTEXT, 255, cols[2] - cols[1] - pt(10));
            sbui::text(l.pb > 0 ? formatruntime(l.pb) : "-", cols[2], ty, pt(16), l.pb > 0 ? GREEN : DIM);
            defformatstring(f, "%d / %d", l.finished, l.runs);
            sbui::text(f, cols[3], ty, pt(16), on ? TEXT : SUBTEXT);
            if(sbui::clicked(b)) choose(l);
        }
        sbui::endclip();
    }

    static void drawtile(const box &b, const char *label, const char *value, int colour)
    {
        sbui::fill(b, CARD, 255, pt(10));
        sbui::text(label, b.x + pt(14), b.y + pt(10), pt(14), SUBTEXT);
        float size = pt(22);
        while(size > pt(14) && sbui::textwidth(value, size) > b.w - pt(28)) size -= pt(1);
        sbui::text(value, b.x + pt(14), b.y + pt(30) + (pt(22) - size)*0.6f, size, colour, 255, b.w - pt(28));
    }

    struct plotscale
    {
        float L, R, T, B;
        double x0, x1;
        float ymin, ymax;
        float x(double v) const { return float(L + (R - L)*(v - x0)/(x1 - x0)); }
        float y(float v) const { return T + (B - T)*(1 - (min(v, ymax) - ymin)/(ymax - ymin)); }
    };

    // the y axis stops at the 90th percentile time; slower runs sit as markers on the top edge
    static void drawplot(const box &area, int colour)
    {
        int64_t from = rangedays ? int64_t(time(NULL)) - int64_t(rangedays)*86400 : 0;
        vector<int> shown;
        loopv(points) if(points[i].date >= from) shown.add(i);
        if(shown.empty())
        {
            sbui::text(points.empty() ? "no finished runs" : "no runs in this range", area.x + pt(70), area.y + pt(20), pt(16), SUBTEXT);
            return;
        }
        vector<int> times;
        loopv(shown) times.add(points[shown[i]].runtime);
        times.sort();
        float lo = times[0], cap = times[min(times.length() - 1, int(times.length()*0.9f))];
        if(cap <= lo) cap = lo*1.05f + 100;
        float ymin = lo - (cap - lo)*0.08f, ymax = cap + (cap - lo)*0.12f;
        float L = area.x + pt(70), R = area.x + area.w - pt(10), T = area.y + pt(10), B = area.y + area.h - pt(26);
        double x0, x1;
        if(xaxis == XRUN) { x0 = shown[0] + 1; x1 = shown.last() + 1; }
        else { x0 = points[shown[0]].date; x1 = points[shown.last()].date; }
        if(x1 <= x0) x1 = x0 + 1;
        plotscale sc = { L, R, T, B, x0, x1, ymin, ymax };
#define X(v) sc.x(v)
#define Y(v) sc.y(v)
        // a drag may start anywhere on the chart, axis labels included, so dots on the edges are easy to box
        box plot(area.x - pt(6), area.y - pt(16), area.w + pt(16), area.h + pt(28));
        float mx = sbui::mousex(), my = sbui::mousey();
        bool down = sbui::mousedown();
        if(down && !wasdown && plot.contains(mx, my) && !sbui::menuopen()) { boxing = true; boxx = mx; boxy = my; }
        wasdown = down;
        bool dragged = boxing && (fabs(mx - boxx) > pt(6) || fabs(my - boxy) > pt(6)), adding = (SDL_GetModState() & KMOD_SHIFT) != 0;
        float bx0 = clamp(min(boxx, mx), plot.x, plot.x + plot.w), bx1 = clamp(max(boxx, mx), plot.x, plot.x + plot.w),
              by0 = clamp(min(boxy, my), plot.y, plot.y + plot.h), by1 = clamp(max(boxy, my), plot.y, plot.y + plot.h);
        if(dragged)
        {
            preview.setsize(0);
            if(adding) loopv(picked) preview.add(picked[i]);
            loopv(shown)
            {
                const statspoint &p = points[shown[i]];
                float x = X(xaxis == XRUN ? shown[i] + 1 : p.date), y = p.runtime > ymax ? T : Y(p.runtime);
                if(p.replay && x >= bx0 && x <= bx1 && y >= by0 && y <= by1 && preview.find(p.id) < 0) preview.add(p.id);
            }
        }
        vector<int> &outlined = dragged ? preview : picked;
        loopk(5)
        {
            float v = ymin + (ymax - ymin)*k/4, y = Y(v);
            sbui::fill(box(L, y, R - L, max(pt(1), 1.0f)), GRID);
            const char *s = formatruntime(int(v));
            sbui::text(s, L - pt(8) - sbui::textwidth(s, pt(12)), y - pt(8), pt(12), AXIS);
        }
        loopk(6)
        {
            double v = x0 + (x1 - x0)*k/5;
            string s;
            if(xaxis == XRUN) formatstring(s, "run %d", int(v + 0.5));
            else copystring(s, shortdate(int64_t(v)));
            float tw = sbui::textwidth(s, pt(12)), x = X(v) - (k == 0 ? 0 : k == 5 ? tw : tw/2);
            sbui::text(s, x, B + pt(8), pt(12), AXIS);
        }
        float line = max(pt(2), 1.0f), best = 1e9f, px = -1, py = -1;
        loopv(shown)
        {
            const statspoint &p = points[shown[i]];
            if(i == 0) { loopj(shown[0]) best = min(best, float(points[j].runtime)); }
            float x = X(xaxis == XRUN ? shown[i] + 1 : p.date);
            float nb = min(best, float(p.runtime));
            if(px >= 0)
            {
                sbui::fill(box(px, py - line/2, x - px, line), GREEN);
                if(nb < best) { float y = Y(nb); sbui::fill(box(x - line/2, min(py, y) - line/2, line, fabs(y - py) + line), GREEN); py = y; }
            }
            else py = Y(nb);
            px = x;
            best = nb;
        }
        sbui::fill(box(px, py - line/2, R - px, line), GREEN);
        best = 1e9f;
        loopj(shown[0]) best = min(best, float(points[j].runtime));
        int hit = -1;
        loopv(shown)
        {
            const statspoint &p = points[shown[i]];
            bool pb = p.runtime < best;
            if(pb) best = p.runtime;
            float x = X(xaxis == XRUN ? shown[i] + 1 : p.date), r = pt(4);
            if(p.runtime > ymax) sbui::triangle(x - r, T + r*1.6f, x + r, T + r*1.6f, x, T, AXIS);
            else
            {
                float y = Y(p.runtime);
                sbui::fill(box(x - r - pt(1.5f), y - r - pt(1.5f), 2*r + pt(3), 2*r + pt(3)), CARD, 255, r + pt(1.5f));
                sbui::fill(box(x - r, y - r, 2*r, 2*r), pb ? GREEN : colour, 255, r);
            }
            float dy = p.runtime > ymax ? T : Y(p.runtime);
            if(outlined.find(p.id) >= 0) sbui::outline(box(x - r - pt(3), dy - r - pt(3), 2*r + pt(6), 2*r + pt(6)), max(pt(2), 1.0f), 0xFFFFFF, 255, r + pt(3));
            box hb(x - pt(7), dy - pt(7), pt(14), pt(14));
            if(sbui::hovered(hb)) hit = i;
            if(sbui::clicked(hb) && p.replay && !dragged && !adding)
            {
                confirmid = p.id;
                formatstring(confirmlabel, "watch %s", formatruntime(p.runtime));
                sbui::openmenu(MENU_WATCH, x + pt(10), dy + pt(10));
            }
        }
        if(dragged)
        {
            box sel(bx0, by0, bx1 - bx0, by1 - by0);
            sbui::fill(sel, PINK, 40, pt(4));
            sbui::outline(sel, max(pt(2), 1.0f), PINK, 255, pt(4));

            // the selection's numbers beside the cursor
            pickstats st = statsof(preview);
            string lines[5];
            int nl = 1;
            formatstring(lines[0], "%d %s", st.n, st.n == 1 ? "run" : "runs");
            if(st.n >= 2)
            {
                formatstring(lines[1], "fastest  %s", formatruntime(st.fastest));
                formatstring(lines[2], "median  %s", formatruntime(st.median));
                formatstring(lines[3], "average  %s", formatruntime(st.average));
                formatstring(lines[4], "slowest  %s", formatruntime(st.slowest));
                nl = 5;
            }
            else if(st.n == 1) { concformatstring(lines[0], "  %s", formatruntime(st.fastest)); }
            float tw = 0, lh = pt(20), pad = pt(10);
            loopi(nl) tw = max(tw, sbui::textwidth(lines[i], pt(14)));
            box tip(mx + pt(18), my + pt(18), tw + 2*pad, nl*lh + 2*pad - pt(4));
            if(tip.x + tip.w > area.x + area.w) tip.x = mx - pt(18) - tip.w;
            if(tip.y + tip.h > area.y + area.h) tip.y = my - pt(18) - tip.h;
            sbui::fill(tip, 0x0B0D12, 235, pt(8));
            loopi(nl) sbui::text(lines[i], tip.x + pad, tip.y + pad - pt(2) + i*lh, pt(14), i ? (i == 1 ? GREEN : TEXT) : 0xFFFFFF);
        }
        // a drag picks the dots in its box; with shift it adds them, and a click toggles one
        if(boxing && !down)
        {
            boxing = false;
            if(!adding && (dragged || hit < 0)) picked.setsize(0);
            if(dragged) loopv(shown)
            {
                const statspoint &p = points[shown[i]];
                float x = X(xaxis == XRUN ? shown[i] + 1 : p.date), y = p.runtime > ymax ? T : Y(p.runtime);
                if(p.replay && x >= bx0 && x <= bx1 && y >= by0 && y <= by1 && picked.find(p.id) < 0) picked.add(p.id);
            }
            else if(adding && hit >= 0 && points[shown[hit]].replay)
            {
                int id = points[shown[hit]].id, k = picked.find(id);
                if(k >= 0) picked.remove(k); else picked.add(id);
            }
        }
        if(hit >= 0 && !dragged)
        {
            const statspoint &p = points[shown[hit]];
            float x = X(xaxis == XRUN ? shown[hit] + 1 : p.date);
            box hb(x - pt(7), (p.runtime > ymax ? T : Y(p.runtime)) - pt(7), pt(14), pt(14));
            string title, body;
            copystring(title, formatruntime(p.runtime));
            formatstring(body, "run %d, %s", shown[hit] + 1, shortdate(p.date, true));
            if(p.side) concformatstring(body, ", flag %d", p.side);
            sbui::tooltip(hb, title, body, p.replay ? "click to watch" : NULL);
        }
    }
#undef X
#undef Y

    static void drawdetail(const box &area)
    {
        const statsmapline *l = NULL;
        loopv(lines) if(chosen(lines[i])) { l = &lines[i]; break; }
        if(!l) { sbui::text("finish a run to see it here", area.x, area.y + pt(10), pt(17), SUBTEXT); return; }
        loadpoints();
        int ki = kindindex(l->kind);
        float y = area.y;
        float bw = sbui::textwidth("map page", pt(16)) + pt(56), ww = 0;
        if(picked.length())
        {
            defformatstring(label, "watch %d", picked.length());
            ww = sbui::textwidth(label, pt(16)) + pt(56);
            if(sbui::iconbutton(box(area.x + area.w - bw - pt(12) - ww, y, ww, pt(40)), "play", label, pt(16), CHOSEN, 0xFFFFFF, 0xA3385A))
            {
                vector<char> cmd;
                const char *head = "statsblob [";
                cmd.put(head, strlen(head));
                loopv(picked) { defformatstring(id, "%d ", picked[i]); cmd.put(id, strlen(id)); }
                cmd.add(']');
                cmd.add('\0');
                picked.setsize(0);
                sbui::closeandrun(cmd.getbuf());
                return;
            }
            ww += pt(12);
        }
        sbui::text(maplabel(*l), area.x, y - pt(4), pt(30), 0xFFFFFF, 255, area.w - bw - ww - pt(16));
        sbui::text(kindlabel(*l), area.x, y + pt(34), pt(15), SUBTEXT);
        if(sbui::iconbutton(box(area.x + area.w - bw, y, bw, pt(40)), "map", "map page", pt(16), CONTROL, TEXT, CONTROLHOVER))
        {
            const char *k = !strcmp(l->kind, "sp") ? "campaign" : l->kind;
            defformatstring(cmd, "mappage %s %s %d", escapestring(l->map), k, l->mode);
            sbui::run(cmd);
            return;
        }
        y += pt(64);
        float th = pt(64);
        pickstats st = statsof(picked);
        if(st.n >= 2)
        {
            float tw = (area.w - 4*pt(10))/5;
            defformatstring(count, "%d", st.n);
            drawtile(box(area.x, y, tw, th), "selected", count, TEXT);
            drawtile(box(area.x + (tw + pt(10)), y, tw, th), "fastest", formatruntime(st.fastest), GREEN);
            drawtile(box(area.x + 2*(tw + pt(10)), y, tw, th), "median", formatruntime(st.median), TEXT);
            drawtile(box(area.x + 3*(tw + pt(10)), y, tw, th), "average", formatruntime(st.average), TEXT);
            drawtile(box(area.x + 4*(tw + pt(10)), y, tw, th), "slowest", formatruntime(st.slowest), TEXT);
        }
        else
        {
            int avg = 0, n = 0;
            for(int i = points.length() - 1; i >= 0 && n < 10; i--, n++) avg += points[i].runtime;
            float tw = (area.w - 3*pt(10))/4;
            drawtile(box(area.x, y, tw, th), "PB", l->pb > 0 ? formatruntime(l->pb) : "-", l->pb > 0 ? GREEN : DIM);
            drawtile(box(area.x + (tw + pt(10)), y, tw, th), "avg of 10", n ? formatruntime(avg/n) : "-", n ? TEXT : DIM);
            defformatstring(f, "%d / %d", l->finished, l->runs);
            drawtile(box(area.x + 2*(tw + pt(10)), y, tw, th), "finished", f, TEXT);
            drawtile(box(area.x + 3*(tw + pt(10)), y, tw, th), "time played", hoursminutes(l->playedms), TEXT);
        }
        y += th + pt(12);
        box card(area.x, y, area.w, area.y + area.h - y);
        sbui::fill(card, CARD, 255, pt(12));
        float cx = card.x + pt(16), cy = card.y + pt(14);
        sbui::text("finished runs", cx, cy + pt(4), pt(17), TEXT);
        static const char * const xs[] = { "by run", "by date" };
        static const char * const ranges[] = { "30 days", "90 days", "all" };
        static const int rangevals[] = { 30, 90, 0 };
        float rw = sbui::pillswidth(ranges, 3, pt(14)), xw = sbui::pillswidth(xs, 2, pt(14));
        float rx = card.x + card.w - pt(16) - rw;
        int rchosen = rangedays == 30 ? 0 : rangedays == 90 ? 1 : 2;
        int hit = sbui::pills(rx, cy, ranges, 3, rchosen, pt(14));
        if(hit >= 0) rangedays = rangevals[hit];
        hit = sbui::pills(rx - pt(12) - xw, cy, xs, 2, xaxis, pt(14));
        if(hit >= 0) xaxis = hit;
        float lx = cx + sbui::textwidth("finished runs", pt(17)) + pt(24), ly = cy + pt(7), d = pt(10);
        if(lx + pt(260) < rx - pt(12) - xw)
        {
            sbui::fill(box(lx, ly + pt(2), d, d), kindcolours[ki], 255, d/2);
            sbui::text("run", lx + d + pt(6), ly - pt(1), pt(14), SUBTEXT);
            lx += d + pt(6) + sbui::textwidth("run", pt(14)) + pt(16);
            sbui::fill(box(lx, ly + pt(2), d, d), GREEN, 255, d/2);
            sbui::text("new PB", lx + d + pt(6), ly - pt(1), pt(14), SUBTEXT);
            lx += d + pt(6) + sbui::textwidth("new PB", pt(14)) + pt(16);
            sbui::fill(box(lx, ly + pt(6), pt(16), max(pt(2), 1.0f)), GREEN);
            sbui::text("PB", lx + pt(22), ly - pt(1), pt(14), SUBTEXT);
        }
        drawplot(box(card.x + pt(6), cy + pt(44), card.w - pt(16), card.y + card.h - cy - pt(52)), kindcolours[ki]);
    }

    static void drawstats(float w, float h)
    {
        refresh();
        sbui::fill(box(0, 0, w, h), 0x10131A, 185);
        float barh = pt(96), pad = pt(24);
        sbui::fill(box(0, 0, w, barh), BAR, 140);
        float cw = sbui::textwidth("close", pt(17)) + pt(56);
        if(sbui::iconbutton(box(w - pad - cw, pt(27), cw, pt(42)), "x", "close", pt(17), CONTROL, TEXT, CONTROLHOVER)) { sbui::closescreen(); return; }
        sbui::text("stats", pad, pt(14), pt(42), 0xFFFFFF);
        sbui::text("speedbraten", pad, pt(64), pt(16), SUBTEXT);
        float tx = pad + pt(160);
        box tb[4];
        loopi(4)
        {
            float tw = sbui::textwidth(kindtabs[i], pt(17)) + pt(60);
            tb[i] = box(tx, pt(27), tw, pt(42));
            tx += tw + pt(6);
        }
        int hit = sbui::tabs(tb, 4, kindtabs, kindtabicons, kindfilter, pt(17), max(pt(2), 1.0f));
        if(hit >= 0 && hit != kindfilter) { kindfilter = hit; buildorder(); }
        float sx = tx + pt(24), sw = min(pt(300), w - pad - cw - pt(8) - pt(50) - sx);
        if(sw > pt(100))
        {
            sbui::icon("search", sx, pt(39), pt(18), TEXT);
            sx += pt(30);
            if(sbui::textfield(FIELD_SEARCH, box(sx, pt(27), sw - pt(30), pt(42)), search, sizeof(search), "map", pt(17), sbui::FIELD_KEEPFOCUS)) buildorder();
            if(search[0] && sbui::iconbutton(box(sx + sw - pt(24), pt(27), pt(42), pt(42)), "x", "", pt(17), CONTROL, TEXT, CONTROLHOVER)) { search[0] = '\0'; buildorder(); }
        }
        sbui::fill(box(0, barh, w, pt(2)), PINK);
        float top = barh + pt(2) + pt(16), lw = min(pt(520), (w - 2*pad)*0.42f);
        drawlist(box(pad, top, lw, h - top - pt(20)));
        drawdetail(box(pad + lw + pt(16), top, w - 2*pad - lw - pt(16), h - top - pt(20)));
        const char *items[] = { confirmlabel };
        if(sbui::menu(MENU_WATCH, items, 1, pt(17)) == 0) formatstring(closecmd, "statsplayid %d", confirmid);
        if(closecmd[0])
        {
            string cmd;
            copystring(cmd, closecmd);
            closecmd[0] = '\0';
            sbui::closeandrun(cmd);
        }
    }

    static bool statsback()
    {
        if(picked.length()) { picked.setsize(0); return true; }
        if(search[0]) { search[0] = '\0'; buildorder(); return true; }
        return false;
    }

    // stats: toggles the screen; stats map kind mode: opens it on that map
    static void statscmd(const char *map, const char *kind, int mode)
    {
        const char *open = sbui::openscreenname();
        bool isopen = open && !strcmp(open, "stats");
        if(!map[0] && isopen) { sbui::closescreen(); return; }
        if(map[0])
        {
            copystring(chosenmap, map);
            copystring(chosenkind, kind);
            chosenmode = mode;
            kindfilter = 0;
            search[0] = '\0';
        }
        loadedversion = pointsversion = -1;
        if(!isopen) sbui::openscreen("stats");
    }
    ICOMMAND(stats, "ssi", (char *map, char *kind, int *mode), statscmd(map, kind, *mode));

    static struct statsregister
    {
        statsregister() { sbui::addscreen("stats", drawstats, statsback); }
    } statsregistered;
}
