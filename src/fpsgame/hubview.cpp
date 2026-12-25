// The hub view (/hubview): every online hub player as a card in a grid, with search, filters and
// sorting; clicking a card offers to spectate them or join their lobby.

#include "game.h"
#include "sbcompat.h"
#include "inputs.h"
#include "hubproto.h"

extern int mainmenu;

namespace game
{
    using sbui::box;
    using sbui::pt;

    enum { FILTER_ALL = 0, FILTER_PLAYING, FILTER_LOBBY, FILTER_SERVERS, FILTER_IDLE, NUMFILTERS };
    enum { SORT_STATUS = 0, SORT_NAME, SORT_MAP, NUMSORTS };
    enum { STATE_PLAYING = 0, STATE_LOBBY, STATE_SERVER, STATE_IDLE, STATE_AWAY, NUMSTATES };

    static const char * const filternames[NUMFILTERS] = { "all", "playing", "my lobby", "on servers", "idle" };
    static const char * const sortnames[NUMSORTS] = { "Status", "Name", "Map" };
    static const char * const statenames[NUMSTATES] = { "playing", "your lobby", "on a game server", "in the menus", "away" };
    static const int statecolours[NUMSTATES] = { 0x1F6F5C, 0x8A6D12, 0x24477F, 0x2A3142, 0x23272F };

    static int hubfilter = FILTER_ALL, hubsort = SORT_STATUS;
    static string hubquery = "";
    static uint menufor = 0;
    static bool chatlobby = false;
    static string chatbuf = "";
    static float chatback = 0; // how far the chat is scrolled up from its newest line
    VARP(hubviewchat, 0, 1, 1);

    static int cardstate(const hubcardinfo &c)
    {
        if(c.away) return STATE_AWAY;
        if(c.inmylobby || c.me) return STATE_LOBBY;
        if(c.server[0]) return STATE_SERVER;
        if(c.playing) return STATE_PLAYING;
        return STATE_IDLE;
    }

    static bool containsnocase(const char *s, const char *sub)
    {
        if(!sub[0]) return true;
        for(; *s; s++)
        {
            int i = 0;
            while(sub[i] && s[i] && cubelower(s[i]) == cubelower(sub[i])) i++;
            if(!sub[i]) return true;
        }
        return false;
    }

    static bool shown(const hubcardinfo &c)
    {
        if(!containsnocase(c.name, hubquery) && !containsnocase(c.map, hubquery)) return false;
        int st = cardstate(c);
        switch(hubfilter)
        {
            case FILTER_PLAYING: return c.playing && !c.server[0];
            case FILTER_LOBBY: return c.me || c.inmylobby;
            case FILTER_SERVERS: return c.server[0] != '\0';
            case FILTER_IDLE: return st == STATE_IDLE || st == STATE_AWAY;
        }
        return true;
    }

    static bool cardorder(const hubcardinfo &a, const hubcardinfo &b)
    {
        int c = 0;
        if(hubsort == SORT_MAP) c = strcmp(a.map, b.map);
        else if(hubsort == SORT_STATUS) c = cardstate(a) - cardstate(b);
        if(!c) c = strcmp(a.name, b.name);
        return c < 0;
    }

    static const char *cardgame(const hubcardinfo &c)
    {
        static string s;
        if(!strcmp(c.kind, "race")) formatstring(s, "%s race", runlabel(c.map));
        else formatstring(s, "%s %s", runlabel(c.map), c.mode);
        return s;
    }

    static void cardlines(const hubcardinfo &c, string *lines)
    {
        loopi(4) lines[i][0] = '\0';
        if(c.server[0]) copystring(lines[0], cardgame(c));
        else if(c.playing) copystring(lines[0], cardgame(c));
        else copystring(lines[0], c.away & AWAY_DND ? "do not disturb" : "in the menus");
        int n = 1;
        if(c.replay) copystring(lines[n++], "watching a replay");
        else if(c.running || c.ms > 0) copystring(lines[n++], formatruntime(c.ms));
        if(c.pb >= 0) formatstring(lines[n++], "PB %s", formatruntime(c.pb));
        if(c.server[0]) formatstring(lines[n], "on %s", c.server);
        else if(c.following[0]) formatstring(lines[n], "with %s", c.following);
        else if(c.lobbysize > 1) formatstring(lines[n], "%d playing along", c.lobbysize - 1);
    }

    static void drawcard(const hubcardinfo &c, const box &b)
    {
        int st = cardstate(c);
        float r = pt(8);
        sbui::feedback f = sbui::animate(b, sbui::menuopen() ? 0 : 0.025f);
        sbui::pushscale(b, f.scale);
        sbui::fill(b, statecolours[st], st == STATE_AWAY ? 200 : 255, r);
        box pic(b.x, b.y, pt(120), b.h);
        defformatstring(path, "packages/base/%s.jpg", c.map);
        if(!c.map[0] || !sbui::image(path, pic, st == STATE_AWAY ? 160 : 255, r, sbui::LEFT))
        {
            sbui::fill(pic, 0x161A23, 255, r, sbui::LEFT);
            char initial[2] = { char(cubeupper(c.name[0])), '\0' };
            float size = pic.h*0.5f;
            sbui::text(initial, pic.x + (pic.w - sbui::textwidth(initial, size))/2, pic.y + (pic.h - size)/2, size, statecolours[st]);
        }
        float x = pic.x + pic.w + pt(12), w = b.x + b.w - x - pt(8);
        sbui::text(c.name, x, b.y + pt(6), pt(28), 0xFFFFFF, 255, c.away ? w - pt(48) : w);
        string lines[4];
        cardlines(c, lines);
        loopi(4) if(lines[i][0]) sbui::text(lines[i], x, b.y + pt(40) + i*pt(24), pt(20), 0xF2F4F8, 235, w);
        if(c.away)
        {
            const char *tag = c.away & AWAY_DND ? "dnd" : "afk";
            float tw = sbui::textwidth(tag, pt(16)) + pt(16);
            box t(b.x + b.w - tw - pt(8), b.y + pt(8), tw, pt(22));
            sbui::fill(t, 0x000000, 90, pt(11));
            sbui::text(tag, t.x + pt(8), t.y + pt(3), pt(16), 0xF2F4F8);
        }
        sbui::ripples(b, r);
        if(c.me) sbui::outline(b, max(pt(2), 1.0f), 0xF2F4F8, 255, r);
        else if(f.hover > 0) sbui::outline(b, max(pt(2), 1.0f), 0xF2F4F8, int(120*f.hover), r);
        sbui::popscale();
    }

    static void cardmenu(const vector<hubcardinfo> &cards)
    {
        const hubcardinfo *c = NULL;
        loopv(cards) if(cards[i].id == menufor) c = &cards[i];
        if(!c) return;
        const char *items[2];
        int actions[2], n = 0;
        string spec;
        if(c->server[0]) formatstring(spec, "join %s to spectate", c->server);
        else copystring(spec, "spectate");
        if(c->canspectate) { items[n] = spec; actions[n++] = 0; }
        if(c->canplayalong) { items[n] = "join their lobby"; actions[n++] = 1; }
        int chosen = sbui::menu(1, items, n, pt(22));
        if(chosen < 0) return;
        string cmd;
        if(actions[chosen] == 0) formatstring(cmd, c->server[0] ? "hubserverspectate %u" : "hubspectate %u", c->id);
        else formatstring(cmd, "hubplayalong %u", c->id);
        sbui::closeandrun(cmd);
    }

    static void drawchat(const box &panel)
    {
        float pad = pt(24), rowh = pt(38), size = pt(20), tabh = pt(30);
        sbui::fill(panel, 0x0B0D12, 170);
        sbui::fill(box(panel.x, panel.y, panel.w, max(pt(1), 1.0f)), 0x2A3142);
        bool inlobby = hubinlobby();
        if(!inlobby) chatlobby = false;

        float x = panel.x + pad, ty = panel.y + pt(8);
        static const char * const tabs[2] = { "#global", "#lobby" };
        loopi(inlobby ? 2 : 1)
        {
            bool on = chatlobby == (i == 1);
            if(sbui::button(box(x, ty, pt(140), tabh), tabs[i], pt(20), on ? 0xE05A7A : 0x1B2130, 0xF2F4F8, on ? 0xEE7A94 : 0x2A3142))
            {
                if(chatlobby != (i == 1)) chatback = 0;
                chatlobby = i == 1;
            }
            x += pt(144);
        }

        int scope = chatlobby ? HUBCHAT_LOBBY : HUBCHAT_GLOBAL;
        box msgs(panel.x, ty + tabh + pt(8), panel.w, panel.h - tabh - rowh - pt(36));
        const vector<hubchatline> &lines = hubchatlines();
        float timew = sbui::textwidth("00:00", size) + pt(10), width = msgs.w - 2*pad - pt(12) - timew, gap = pt(4), total = 0;
        vector<float> heights;
        loopv(lines)
        {
            float lh = lines[i].scope == scope ? sbui::textblock(lines[i].line, 0, 0, size, width, 0xF2F4F8, 255, false) : 0;
            heights.add(lh);
            if(lh > 0) total += lh + gap;
        }
        float maxback = max(total - msgs.h, 0.0f);
        chatback = clamp(chatback + sbui::wheeldistance(msgs), 0.0f, maxback);
        sbui::beginclip(msgs);
        float y = msgs.y + msgs.h + chatback;
        loopvrev(lines) if(heights[i] > 0)
        {
            y -= heights[i] + gap;
            if(y > msgs.y + msgs.h) continue;
            if(y + heights[i] < msgs.y) break;
            string stamp = "";
            struct tm *t = localtime(&lines[i].at);
            if(t) strftime(stamp, sizeof(stamp), "%H:%M", t);
            sbui::text(stamp, msgs.x + pad, y, size, 0x8A93A6);
            sbui::textblock(lines[i].line, msgs.x + pad + timew, y, size, width, 0xF2F4F8);
        }
        sbui::endclip();
        if(maxback > 0)
        {
            float barh = max(msgs.h*msgs.h/total, pt(20)), bary = msgs.y + (msgs.h - barh)*(1 - chatback/maxback);
            sbui::fill(box(msgs.x + msgs.w - pt(10), bary, pt(4), barh), 0xF2F4F8, 120, pt(2));
        }

        box field(panel.x + pad, panel.y + panel.h - rowh - pt(12), panel.w - 2*pad, rowh);
        sbui::textfield(2, field, chatbuf, sizeof(chatbuf), "", size, sbui::FIELD_KEEPFOCUS);
        if(sbui::submitted(2) && chatbuf[0])
        {
            if(!hubchat(chatbuf, chatlobby)) conoutf(CON_ERROR, "not connected to the hub");
            chatbuf[0] = '\0';
            chatback = 0;
        }
    }

    static void drawhubview(float w, float h)
    {
        sbui::fill(box(0, 0, w, h), 0x10131A, 185);
        vector<hubcardinfo> cards;
        hubcardlist(cards);

        sbui::zoom(1); // the hub's sizes are picked for zoom 1

        // top bar
        float pad = pt(24), y = pt(12);
        sbui::fill(box(0, 0, w, pt(80)), 0x0B0D12, 140);
        sbui::text("hub", pad, y, pt(44));
        defformatstring(online, "%d online", cards.length());
        sbui::text(online, pad, y + pt(44), pt(20), 0xC4CAD6);
        float x = pad + pt(170);
        sbui::text("Search", x, pt(30), pt(22));
        x += sbui::textwidth("Search", pt(22)) + pt(10);
        sbui::textfield(1, box(x, pt(22), pt(240), pt(38)), hubquery, sizeof(hubquery), "", pt(21));
        x += pt(240) + pt(20);
        loopi(NUMFILTERS)
        {
            float bw = sbui::textwidth(filternames[i], pt(20)) + pt(26);
            bool on = hubfilter == i;
            if(sbui::button(box(x, pt(22), bw, pt(38)), filternames[i], pt(20), on ? 0xE05A7A : 0x1B2130, 0xF2F4F8, on ? 0xEE7A94 : 0x2A3142)) hubfilter = i;
            x += bw + pt(6);
        }
        const char *status = NULL;
        string statusbuf;
        bool connected = hubconnected();
        if(connected) { copystring(statusbuf, "connected"); status = statusbuf; }
        else
        {
            char *s = executestr("hubstatus");
            copystring(statusbuf, s ? s : "not connected");
            delete[] s;
            status = statusbuf;
        }
        bool dnd = getvar("donotdisturb") != 0;
        const char *dndlabel = "do not disturb";
        float dw = sbui::textwidth(dndlabel, pt(20)) + pt(34);
        if(sbui::checkbox(box(x + pt(14), pt(22), dw, pt(38)), dndlabel, dnd, pt(20))) setvar("donotdisturb", dnd ? 1 : 0);
        x += pt(14) + dw + pt(20);
        float sw = min(sbui::textwidth(status, pt(20)) + pt(28), w - pad - x);
        if(sw > pt(60))
        {
            box sb(w - pad - sw, pt(22), sw, pt(38));
            sbui::fill(sb, connected ? 0x163322 : 0x3A1A1F, 255, pt(19));
            sbui::text(status, sb.x + pt(14), sb.y + pt(8), pt(20), connected ? 0x7EE2A8 : 0xFF8A8A, 255, sw - pt(28));
        }

        // sort tabs
        y = pt(88);
        x = pad;
        loopi(NUMSORTS)
        {
            bool on = hubsort == i;
            if(sbui::button(box(x, y, pt(150), pt(34)), sortnames[i], pt(22), on ? 0xE05A7A : 0x1B2130, 0xF2F4F8, on ? 0xEE7A94 : 0x2A3142)) hubsort = i;
            x += pt(154);
        }
        const char *chatlabel = "chat";
        float cbw = sbui::textwidth(chatlabel, pt(22)) + pt(40);
        bool chaton = hubviewchat != 0;
        if(sbui::button(box(w - pad - cbw, y, cbw, pt(34)), chatlabel, pt(22), chaton ? 0xE05A7A : 0x1B2130, 0xF2F4F8, chaton ? 0xEE7A94 : 0x2A3142)) hubviewchat = chaton ? 0 : 1;
        y += pt(34);
        sbui::fill(box(0, y, w, pt(2)), 0xE05A7A);
        y += pt(2);

        // cards
        vector<hubcardinfo> list;
        loopv(cards) if(shown(cards[i])) list.add(cards[i]);
        list.sort(cardorder);
        float legendh = pt(34), chath = hubviewchat ? max(pt(260), h*0.36f) : 0;
        float gridh = h - y - legendh - chath, gap = pt(10), cols = 4;
        float cw = (w - 2*pad - (cols - 1)*gap)/cols, ch = pt(142);
        int rows = (list.length() + 3)/4;
        box view(0, y, w, gridh);
        sbui::fill(view, 0x161A23, 60);
        float content = rows*(ch + gap) + 2*gap;
        float off = sbui::scroll(1, view, content);
        sbui::beginclip(view);
        loopv(list)
        {
            box b(pad + (i%4)*(cw + gap), y + gap + (i/4)*(ch + gap) - off, cw, ch);
            if(b.y + b.h < y || b.y > y + gridh) continue;
            drawcard(list[i], b);
            if(sbui::clicked(b) && (list[i].canspectate || list[i].canplayalong))
            {
                menufor = list[i].id;
                sbui::openmenu(1, b.x + pt(120), b.y + pt(40));
            }
        }
        if(list.empty()) sbui::text(connected ? "nobody here" : status, pad, y + pt(20), pt(20), 0xC4CAD6);
        sbui::endclip();

        if(hubviewchat) drawchat(box(0, h - chath, w, chath));

        // legend
        x = pad;
        float ly = y + gridh + pt(9);
        loopi(NUMSTATES)
        {
            sbui::fill(box(x, ly + pt(1), pt(16), pt(16)), statecolours[i], 255, pt(4));
            sbui::text(statenames[i], x + pt(22), ly, pt(18), 0xC4CAD6);
            x += pt(22) + sbui::textwidth(statenames[i], pt(18)) + pt(24);
        }

        cardmenu(cards);
    }

    ICOMMAND(hubview, "", (),
    {
        const char *open = sbui::openscreenname();
        if(open && !strcmp(open, "hubview")) sbui::closescreen();
        else sbui::openscreen("hubview");
    });

    static struct hubviewregister
    {
        hubviewregister()
        {
            sbui::addscreen("hubview", drawhubview);
            sbui::addcornerbutton("hub", "hubview", 10);
        }
    } hubviewregistered;
}
