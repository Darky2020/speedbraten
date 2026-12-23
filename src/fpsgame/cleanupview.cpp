// The replay cleanup screen (/cleanup): how many replays each folder holds, the cleanup rules as
// sentences with what each one matches, and the exact list a delete would remove. Rules only run
// from here; the scan and matching live in replayfile.cpp.
#include "game.h"
#include "sbcompat.h"

namespace game
{
    using sbui::box;
    using sbui::pt;

    static const int TEXT = 0xF2F4F8, SUBTEXT = 0xD5DAE3, DIM = 0x8A93A6, PINK = 0xE05A7A, CARD = 0x161A23, CONTROL = 0x1B2130,
                     CONTROLHOVER = 0x2A3142, BAR = 0x0B0D12, ROWSHADE = 0x12151C, RED = 0xFF8A8A, GREEN = 0x4ADE80;
    enum { MENU_CHIP = 40, MENU_DELETE = 41 };
    enum { F_RESULT = 0, F_KIND, F_COND, F_N, F_KEEP };

    static const char * const results[] = { "unfinished", "finished", "any" };
    static const char * const resultlabels[] = { "unfinished", "finished", "all" };
    static const char * const kinds[] = { "any", "flagrun", "race", "sp" };
    static const char * const kindlabels[] = { "all kinds of", "flagrun", "race", "campaign" };
    static const char * const conds[] = { "shorter", "idle", "notstarted", "outdated", "older", "keepbest" };
    static const char * const condlabels[] = { "shorter than", "with no input for over", "that never started", "made by an older build", "older than", "beyond the fastest" };
    static const char * const condunits[] = { "s", "s", NULL, NULL, "days", "per map" };
    static const int condpresets[6][6] = { { 3, 5, 10, 20, 30, 60 }, { 10, 30, 60, 120, 300, 600 }, {}, {}, { 7, 14, 30, 60, 90, 180 }, { 1, 3, 5, 10, 20, 50 } };
    static const int conddefaults[] = { 5, 30, 0, 0, 30, 10 };
    static const int keeppresets[] = { 50, 100, 200, 500, 1000 };

    static vector<cleanupfolder> folders;
    static vector<cleanuprule> rules;
    static vector<cleanupmatch> matches;
    static vector<int> rulecount;
    static vector<int64_t> rulebytes;
    static int scanwait = 0, menurule = -1, menufield = -1;
    static bool dirty = true;

    static int indexof(const char * const *list, int n, const char *s) { loopi(n) if(!strcmp(list[i], s)) return i; return 0; }

    static const char *megabytes(int64_t bytes)
    {
        static string buf[2];
        static int at = 0;
        at = (at + 1)%2;
        formatstring(buf[at], "%.1f MB", bytes/(1024.0*1024.0));
        return buf[at];
    }

    static int64_t matchedbytes()
    {
        int64_t t = 0;
        loopv(matches) t += matches[i].size;
        return t;
    }

    static void rematch()
    {
        cleanuprules(rules);
        cleanupmatches(matches, rulecount, rulebytes);
        dirty = false;
    }

    static void saverules()
    {
        setcleanuprules(rules);
        dirty = true;
    }

    // a word of a rule that opens a menu of its choices
    static float chip(const char *label, float x, float y, float size, int rule, int field, bool draw = true)
    {
        float w = sbui::textwidth(label, size) + pt(16), h = size*1.6f;
        if(!draw) return w;
        box b(x, y - (h - size)/2 - pt(1), w, h);
        bool open = sbui::menuopen() && menurule == rule && menufield == field;
        sbui::feedback f = sbui::animate(b, 0.04f);
        sbui::pushscale(b, f.scale);
        sbui::fill(b, open ? 0x8F2E49 : CONTROL, 255, pt(7));
        sbui::ripples(b, pt(7));
        sbui::outline(b, max(pt(1), 1.0f), open ? PINK : sbui::blend(CONTROLHOVER, PINK, f.hover), 255, pt(7));
        sbui::text(label, x + pt(8), y, size, TEXT);
        sbui::popscale();
        if(sbui::clicked(b)) { menurule = rule; menufield = field; sbui::openmenu(MENU_CHIP, b.x, b.y + b.h + pt(4)); }
        return w;
    }

    static float word(const char *s, float x, float y, float size, int colour = SUBTEXT)
    {
        sbui::text(s, x, y, size, colour);
        return sbui::textwidth(s, size) + pt(7);
    }

    static void badge(int n, float x, float y)
    {
        defformatstring(s, "%d", n);
        float w = max(sbui::textwidth(s, pt(13)) + pt(12), pt(22));
        sbui::fill(box(x, y, w, pt(22)), CONTROLHOVER, 255, pt(6));
        sbui::text(s, x + (w - sbui::textwidth(s, pt(13)))/2, y + pt(3), pt(13), TEXT);
    }

    // lays a rule's words out left to right, wrapping before a word that would cross limit
    struct flow
    {
        float left, limit, x, y, line;
        flow(float left, float limit, float y, float line) : left(left), limit(limit), x(left), y(y), line(line) {}
        void fit(float w) { if(x > left && x + w > limit) { x = left; y += line; } }
    };

    static void flowword(flow &f, const char *s, float size)
    {
        float w = sbui::textwidth(s, size) + pt(7);
        f.fit(w);
        f.x += word(s, f.x, f.y, size);
    }

    static void flowchip(flow &f, const char *label, float size, int rule, int field)
    {
        float w = chip(label, 0, 0, size, rule, field, false) + pt(6);
        f.fit(w);
        f.x += chip(label, f.x, f.y, size, rule, field) + pt(6);
    }

    static float drawrule(int i, float x, float y, float w)
    {
        const cleanuprule &r = rules[i];
        float size = pt(16), countw = pt(150), line = pt(34);
        int c = indexof(conds, 6, r.cond);
        // measured first so the row's shade can go under its words
        float rowh = pt(50);
        loopk(2)
        {
            flow f(x + pt(42), x + w - countw, y + pt(16), line);
            if(k)
            {
                sbui::fill(box(x, y, w, rowh), i&1 ? CARD : ROWSHADE, 255, pt(10));
                badge(i + 1, x + pt(10), y + pt(14));
                flowword(f, "delete", size);
                flowchip(f, resultlabels[indexof(results, 3, r.result)], size, i, F_RESULT);
                flowchip(f, kindlabels[indexof(kinds, 4, r.kind)], size, i, F_KIND);
                flowword(f, "runs", size);
                flowchip(f, condlabels[c], size, i, F_COND);
                if(condunits[c])
                {
                    defformatstring(n, "%d", r.n);
                    f.fit(chip(n, 0, 0, size, i, F_N, false) + pt(6) + sbui::textwidth(condunits[c], size));
                    f.x += chip(n, f.x, f.y, size, i, F_N) + pt(6);
                    f.x += word(condunits[c], f.x, f.y, size);
                }
                break;
            }
            float words[] = { sbui::textwidth("delete", size) + pt(7), chip(resultlabels[indexof(results, 3, r.result)], 0, 0, size, i, F_RESULT, false) + pt(6),
                              chip(kindlabels[indexof(kinds, 4, r.kind)], 0, 0, size, i, F_KIND, false) + pt(6), sbui::textwidth("runs", size) + pt(7),
                              chip(condlabels[c], 0, 0, size, i, F_COND, false) + pt(6), 0, 0 };
            int nwords = 5;
            if(condunits[c])
            {
                defformatstring(n, "%d", r.n);
                words[nwords++] = chip(n, 0, 0, size, i, F_N, false) + pt(6) + sbui::textwidth(condunits[c], size) + pt(7);
            }
            loopj(nwords) { f.fit(words[j]); f.x += words[j]; }
            rowh = f.y - y + pt(34);
        }
        float bx = x + w - pt(40);
        if(sbui::iconbutton(box(bx, y + (rowh - pt(30))/2, pt(30), pt(30)), "trash", "", pt(15), CONTROL, SUBTEXT, CONTROLHOVER))
        {
            rules.remove(i);
            saverules();
            return y + rowh + pt(6);
        }
        if(rulecount.inrange(i))
        {
            defformatstring(n, "%d", rulecount[i]);
            const char *mb = megabytes(rulebytes[i]);
            float nx = bx - pt(12) - max(sbui::textwidth(n, pt(16)) + sbui::textwidth(" replays", pt(14)), sbui::textwidth(mb, pt(13))), cy = y + (rowh - pt(42))/2;
            sbui::text(n, nx, cy, pt(16), rulecount[i] ? RED : DIM);
            sbui::text(" replays", nx + sbui::textwidth(n, pt(16)), cy + pt(2), pt(14), SUBTEXT);
            sbui::text(mb, nx, cy + pt(22), pt(13), DIM);
        }
        return y + rowh + pt(6);
    }

    static void drawrules(const box &card)
    {
        sbui::fill(card, CARD, 255, pt(12));
        float x = card.x + pt(16), w = card.w - pt(32), y = card.y + pt(14);
        sbui::text("rules", x, y, pt(18), TEXT);
        y += pt(36);
        float addy = card.y + card.h - pt(14) - pt(38), keepy = addy - pt(12) - pt(64);
        static float listh = 0;
        box view(x, y, w, keepy - pt(10) - y);
        float off = sbui::scroll(81, view, listh), ry = view.y - off;
        sbui::beginclip(view);
        loopv(rules) ry = drawrule(i, x, ry, listh > view.h ? w - pt(12) : w);
        sbui::endclip();
        listh = ry - (view.y - off);
        y = keepy;
        box row(x, y, w, pt(64));
        sbui::outline(row, max(pt(1), 1.0f), CONTROLHOVER, 255, pt(10));
        float tx = x + pt(42), ty = y + pt(12), size = pt(16);
        tx += word("keep only the newest", tx, ty, size);
        ident *keep = getident("replaymaxunfinished");
        int k = keep && keep->type == ID_VAR ? *keep->storage.i : 200;
        defformatstring(kn, "%d", k);
        tx += chip(kn, tx, ty, size, -1, F_KEEP) + pt(6);
        word("unfinished replays", tx, ty, size);
        sbui::text("always on, when a run is saved", x + pt(42), y + pt(38), pt(13), DIM);
        y = addy;
        float aw = sbui::textwidth("add rule", pt(16)) + pt(56);
        if(sbui::iconbutton(box(x, y, aw, pt(38)), "plus", "add rule", pt(16), CONTROLHOVER, TEXT, 0x3A4459))
        {
            cleanuprule &r = rules.add();
            copystring(r.kind, "any");
            copystring(r.result, "unfinished");
            copystring(r.cond, "shorter");
            r.n = conddefaults[0];
            saverules();
        }
    }

    static void drawfolders(float x, float y, float w)
    {
        if(folders.empty()) return;
        float gap = pt(10), tw = (w - gap*(folders.length() - 1))/folders.length(), th = pt(58);
        loopv(folders)
        {
            const cleanupfolder &f = folders[i];
            box b(x + i*(tw + gap), y, tw, th);
            sbui::fill(b, CARD, 255, pt(10));
            sbui::text(f.name, b.x + pt(12), b.y + pt(8), pt(14), f.touched ? SUBTEXT : DIM);
            if(!f.touched)
            {
                const char *tag = "not touched";
                float lw = sbui::textwidth(f.name, pt(14)) + pt(8), gw = sbui::textwidth(tag, pt(12)) + pt(10);
                sbui::outline(box(b.x + pt(12) + lw, b.y + pt(8), gw, pt(18)), max(pt(1), 1.0f), CONTROLHOVER, 255, pt(5));
                sbui::text(tag, b.x + pt(17) + lw, b.y + pt(9), pt(12), DIM);
            }
            defformatstring(n, "%d", f.count);
            sbui::text(n, b.x + pt(12), b.y + pt(28), pt(19), f.touched ? TEXT : DIM);
            sbui::text(megabytes(f.bytes), b.x + pt(20) + sbui::textwidth(n, pt(19)), b.y + pt(33), pt(13), DIM);
        }
    }

    static const char *matchdate(uint when)
    {
        static string buf;
        time_t t = time_t(when);
        strftime(buf, sizeof(buf), "%d %b %y", localtime(&t));
        return buf;
    }

    static void drawpreview(const box &card)
    {
        sbui::fill(card, CARD, 255, pt(12));
        float x = card.x + pt(16), w = card.w - pt(32), y = card.y + pt(14);
        sbui::text("would be deleted", x, y, pt(18), TEXT);
        const char *note = "a replay goes if any rule matches";
        sbui::text(note, x + w - sbui::textwidth(note, pt(13)), y + pt(4), pt(13), DIM);
        y += pt(36);
        float cols[8] = { x + pt(8), x + w*0.27f, x + w*0.41f, x + w*0.56f, x + w*0.69f, x + w*0.78f, x + w - pt(52), x + w };
        static const char * const heads[] = { "map", "kind", "date", "time", "length", "size", "rule" };
        loopi(7) sbui::text(heads[i], cols[i], y, pt(14), SUBTEXT);
        y += pt(24);
        sbui::fill(box(x, y, w, max(pt(1), 1.0f)), CONTROLHOVER);
        y += pt(4);
        float footh = pt(58);
        box view(x, y, w, card.y + card.h - footh - y);
        float rowh = pt(30);
        float off = sbui::scroll(80, view, matches.length()*rowh);
        sbui::beginclip(view);
        for(int i = max(int(off/rowh), 0); i < matches.length(); i++)
        {
            float ry = view.y + i*rowh - off;
            if(ry > view.y + view.h) break;
            const cleanupmatch &m = matches[i];
            if(i&1) sbui::fill(box(view.x, ry, view.w - pt(12), rowh), ROWSHADE, 255, pt(6));
            float ty = ry + pt(6), s = pt(14);
            sbui::text(m.map, cols[0], ty, s, TEXT, 255, cols[1] - cols[0] - pt(8));
            sbui::text(!strcmp(m.kind, "sp") ? "campaign" : m.kind, cols[1], ty, s, SUBTEXT);
            sbui::text(matchdate(m.date), cols[2], ty, s, SUBTEXT);
            sbui::text(m.finished ? formatruntime(m.runtime) : "unfinished", cols[3], ty, s, m.finished ? GREEN : DIM);
            defformatstring(len, "%ds", m.ticks*SIMTICK/1000);
            sbui::text(len, cols[4], ty, s, SUBTEXT);
            defformatstring(kb, "%d KB", (m.size + 1023)/1024);
            sbui::text(kb, cols[5], ty, s, SUBTEXT);
            badge(m.rule + 1, cols[6], ry + pt(4));
        }
        sbui::endclip();
        if(matches.empty()) sbui::text(rules.empty() ? "no rules" : "nothing matches", x + pt(8), view.y + pt(8), pt(15), SUBTEXT);
        float fy = card.y + card.h - footh;
        sbui::fill(box(x, fy, w, max(pt(1), 1.0f)), CONTROLHOVER);
        int64_t total = matchedbytes(), candidates = 0;
        loopv(folders) if(folders[i].touched) candidates += folders[i].count;
        defformatstring(n, "%d", matches.length());
        defformatstring(of, " of %d replays, %s", int(candidates), megabytes(total));
        sbui::text(n, x, fy + pt(16), pt(19), matches.length() ? RED : TEXT);
        sbui::text(of, x + sbui::textwidth(n, pt(19)), fy + pt(19), pt(15), SUBTEXT);
        if(matches.length())
        {
            defformatstring(del, "delete %d replays", matches.length());
            float dw = sbui::textwidth(del, pt(16)) + pt(56);
            box db(x + w - dw, fy + pt(10), dw, pt(40));
            if(sbui::iconbutton(db, "trash", del, pt(16), PINK, 0xFFFFFF, 0xEB7590)) sbui::openmenu(MENU_DELETE, db.x, db.y - pt(50));
        }
    }

    static void drawchipmenu()
    {
        if(menufield < 0) return;
        const char *items[8];
        string labels[8];
        int n = 0;
        if(menufield == F_KEEP) loopi(5) { formatstring(labels[i], "%d", keeppresets[i]); items[n++] = labels[i]; }
        else if(rules.inrange(menurule))
        {
            const cleanuprule &r = rules[menurule];
            int c = indexof(conds, 6, r.cond);
            switch(menufield)
            {
                case F_RESULT: loopi(3) items[n++] = resultlabels[i]; break;
                case F_KIND: loopi(4) items[n++] = kindlabels[i]; break;
                case F_COND: loopi(6) items[n++] = condlabels[i]; break;
                case F_N: loopi(6) { formatstring(labels[i], "%d %s", condpresets[c][i], condunits[c] ? condunits[c] : ""); items[n++] = labels[i]; } break;
            }
        }
        int chosen = sbui::menu(MENU_CHIP, items, n, pt(16));
        if(chosen < 0) return;
        if(menufield == F_KEEP) { defformatstring(cmd, "replaymaxunfinished %d", keeppresets[chosen]); execute(cmd); }
        else if(rules.inrange(menurule))
        {
            cleanuprule &r = rules[menurule];
            switch(menufield)
            {
                case F_RESULT: copystring(r.result, results[chosen]); break;
                case F_KIND: copystring(r.kind, kinds[chosen]); break;
                case F_COND: copystring(r.cond, conds[chosen]); r.n = conddefaults[chosen]; break;
                case F_N: r.n = condpresets[indexof(conds, 6, r.cond)][chosen]; break;
            }
            saverules();
        }
        menufield = -1;
    }

    static void drawcleanup(float w, float h)
    {
        sbui::zoom(1.15f);
        sbui::fill(box(0, 0, w, h), 0x10131A, 185);
        float barh = pt(96), pad = pt(24);
        sbui::fill(box(0, 0, w, barh), BAR, 140);
        float cw = sbui::textwidth("close", pt(17)) + pt(56);
        if(sbui::iconbutton(box(w - pad - cw, pt(27), cw, pt(42)), "x", "close", pt(17), CONTROL, TEXT, CONTROLHOVER)) { sbui::closescreen(); return; }
        sbui::text("replay cleanup", pad, pt(14), pt(42), 0xFFFFFF);
        sbui::text("speedbraten", pad, pt(64), pt(16), SUBTEXT);
        sbui::fill(box(0, barh, w, pt(2)), PINK);
        float top = barh + pt(2) + pt(14);
        if(!cleanuphasscan())
        {
            // the scan reads every replay, so the frame saying so is drawn first
            sbui::text("reading your replays..", pad, top + pt(10), pt(18), SUBTEXT);
            if(++scanwait > 1) { cleanupscanfiles(folders); scanwait = 0; dirty = true; }
            return;
        }
        if(dirty) rematch();
        drawfolders(pad, top, w - 2*pad);
        top += pt(58) + pt(14);
        float lw = (w - 2*pad - pt(16))*0.5f;
        drawrules(box(pad, top, lw, h - top - pt(20)));
        drawpreview(box(pad + lw + pt(16), top, w - 2*pad - lw - pt(16), h - top - pt(20)));
        drawchipmenu();
        defformatstring(confirm, "delete %d replays (%s)", matches.length(), megabytes(matchedbytes()));
        const char *items[1] = { confirm };
        if(sbui::menu(MENU_DELETE, items, 1, pt(16)) == 0)
        {
            cleanupdeletematched();
            matches.setsize(0);
        }
    }

    static void cleanupcmd()
    {
        dirty = true;
        scanwait = 0;
        menufield = -1;
        sbui::openscreen("cleanup");
    }
    ICOMMAND(cleanup, "", (), cleanupcmd());

    static struct cleanupregister
    {
        cleanupregister() { sbui::addscreen("cleanup", drawcleanup); }
    } cleanupregistered;
}
