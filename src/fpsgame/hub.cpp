// The hub: with hubhost set, the client keeps a channel to the hub (shared/hubproto.h), which
// knows who is online, holds the lobbies and carries chat. The hub's keys are learned the first
// time an address is used, as the witness's are; the hub also names the witness to use.

#include "game.h"
#include "sbcompat.h"
#include "inputs.h"
#include "replayio.h"
#include "hubproto.h"
#include "blake3.h"
#ifndef WIN32
#include <dirent.h>
#include <sys/stat.h>
#endif

extern bool findhubmapsfirst;
extern int naturalsort(const char *a, const char *b);
extern void reloadtexturefile(const char *name);

namespace game
{
    SVARP(hubhost, "141.95.67.191");
    VARP(hubport, 1, HUBPORT, 65535);
    SVARP(hubkey, ""); // the hub's channel public key, 64 hex digits
    SVARP(hubkeyfor, ""); // the "host:port" hubkey was learned from
    enum { HUBRETRY = 10000, FOLLOWDELAY = 1500, POSINTERVAL = 50, LOBBYMOVEMILLIS = 1000, VIEWENDMILLIS = 2000 };

    struct hubplayer
    {
        uint id, lobby;
        int state, mode;
        string name, map, kind;
        int away; // AWAY_ flags
        string server, serverhost; // the listed game server it is on, "" none
        int serverport, servercn; // servercn: its client number there
        bool running;
        int ms, best, pb, statat; // best, pb: -1 none; statat: totalmillis ms arrived at
    };
    struct hublobby
    {
        uint id, host;
        int mode;
        string map, kind;
        vector<uint> members, specs, watched; // watched[i]: the member specs[i] spectates
    };
    // the leaderboard the hub last sent: the one of the run being played, or one the menu asked for
    struct boardrow { int rank, ms, run; string name; };
    struct hubboard
    {
        string map, kind, legacyname, legacysource;
        int mode, myrank, myms, legacyms;
        int legacyfiles; // a bit per LEGACY_ file the hub has
        bool legacylagrun; // timed server-side, where lag made it faster than the run was
        vector<boardrow> rows;
        bool have;
        hubboard() : mode(0), myrank(0), myms(0), legacyms(0), legacyfiles(0), legacylagrun(false), have(false) { map[0] = kind[0] = legacyname[0] = legacysource[0] = '\0'; }
    };
    // the maps flagrun boards are kept for, as the hub last sent them
    static vector<char *> flagrunmaps, racemaps;

    // the servers the hub lists for online life: a life is only played on one of them
    struct hubserver { string host, label; ENetAddress addr; bool ok; };
    static vector<hubserver> hubservers;

    // the listed server at this address, its label; NULL if it isn't listed
    const char *hubserverlabel(const ENetAddress &a)
    {
        loopv(hubservers) if(hubservers[i].ok && hubservers[i].addr.host == a.host && hubservers[i].addr.port == a.port) return hubservers[i].label;
        return NULL;
    }
    static vector<uint> racemapcrcs; // per race map: its .ogz's and .cfg's CRC-32 on the hub, 0: not known / no .cfg
    static vector<int> racethumbsizes; // per race map: the size of its picture on the hub, 0: none
    // the board of the run being played (HUD, flag boards) and the one menus show (board page)
    static hubboard curboard, viewboard;
    static string viewmap = "", viewkind = "";
    static int viewmode = 0;
    static string boardaskedmap = "", boardaskedkind = "";
    static int boardaskedmode = 0;
    // when the board was last asked for, and when to ask again after a result was announced;
    // both waits are longer than the 30 s a hub may keep its boards before rebuilding them
    static int boardaskedat = 0, boardreaskat = 0, viewreaskat = 0;
    enum { BOARDREFRESH = 45000, BOARDAFTERRESULT = 35000 };

    static vector<hubplayer> hubplayers;
    static vector<hublobby> hublobbies;
    static uint hubmyid = 0;
    static string hubrefusal = "";
    static string hubmyname = "", hubaskedname = "", hubtarget = "", hubchangedat = "";
    static int hubretry = 0, hublaststate = WITNESS_IDLE, hubsentstate = -1, hubsentmode = 0;
    static int hubsentaway = -1, lastinputat = 0;
    enum { AFKMILLIS = 30000 };
    static string hubsentmap = "", hubsentkind = "";
    static string hubsentserver = ""; // "host port cn" of the listed server last told the hub, "" none
    static bool hubasking = false, hubchecking = false, hubkeychanged = false, hubwelcomed = false, hubreported = false;
    // The players the hub lists right after its welcome were already online: joins and leaves are told from
    // HUBLISTED ms after it on. How many are online is told once a game.
    enum { HUBLISTED = 1000 };
    static int hubwelcomedat = 0;
    static bool hublisted = false, hubcounttold = false;
    static uchar hubnewkey[32];

    static bool autolobbydue = true;
    // the lobby that was being watched when spectating ended with a map load, to rejoin on its map
    static uint rejoinlobby = 0;
    static uint playalonglobby = 0;
    static int playalongat = 0;
    enum { PLAYALONGWAIT = 5000 };
    static bool playalongreload = false; // load the lobby's map even if it is the one being replayed
    // a joined lobby whose map loads once the game server has let go of the player
    static uint lobbyloadpending = 0;
    // a host map change waiting for the follower's run to end, and when a run last ran
    static bool followpending = false;
    static int lastrunning = -FOLLOWDELAY;

    static bool hasmember(const hublobby &l, uint id) { loopv(l.members) if(l.members[i] == id) return true; return false; }
    static vector<hubchatline> chatlines; // the newest last
    static const int MAXCHATLINES = 100;

    static void addchatline(int scope, const char *fmt, ...) PRINTFARGS(2, 3);
    static void addchatline(int scope, const char *fmt, ...)
    {
        if(chatlines.length() >= MAXCHATLINES) chatlines.remove(0);
        hubchatline &l = chatlines.add();
        l.scope = scope == HUBCHAT_LOBBY ? HUBCHAT_LOBBY : HUBCHAT_GLOBAL;
        l.at = time(NULL);
        va_list args;
        va_start(args, fmt);
        vformatstring(l.line, fmt, args, sizeof(l.line));
        va_end(args);
    }

    const vector<hubchatline> &hubchatlines() { return chatlines; }

    static hubplayer *findplayer(uint id) { loopv(hubplayers) if(hubplayers[i].id == id) return &hubplayers[i]; return NULL; }
    static hublobby *findlobby(uint id) { loopv(hublobbies) if(hublobbies[i].id == id) return &hublobbies[i]; return NULL; }
    static bool hasspec(const hublobby &l, uint id) { loopv(l.specs) if(l.specs[i] == id) return true; return false; }
    // the lobby the player is in, as a member or as a spectator of one
    // the lobby one plays in or watches as a spectator
    static hublobby *mylobby() { loopv(hublobbies) if(hasmember(hublobbies[i], hubmyid) || hasspec(hublobbies[i], hubmyid)) return &hublobbies[i]; return NULL; }
    // the lobby one plays in; the listing of one only watched can lag behind the end of spectating
    static hublobby *memberlobby() { loopv(hublobbies) if(hasmember(hublobbies[i], hubmyid)) return &hublobbies[i]; return NULL; }
    static const char *playername(uint id) { hubplayer *p = findplayer(id); return p ? p->name : "?"; }

    // a time difference as "+0.518" or "-1:02.300"
    static const char *signedgap(int d)
    {
        static string s;
        int a = abs(d);
        if(a < 60000) formatstring(s, "%c%d.%03d", d < 0 ? '-' : '+', a/1000, a%1000);
        else formatstring(s, "%c%d:%02d.%03d", d < 0 ? '-' : '+', a/60000, (a/1000)%60, a%1000);
        return s;
    }

    // A board run's replay being downloaded into replays/downloaded/, then watched or raced as a ghost;
    // or a board's legacy record file (downloadlegacy >= 0).
    static uint downloadrun = 0;
    static int downloadlegacy = -1, downloadmode = 0;
    static bool downloadwatch = false;
    static string downloadfile = "", downloadlabel = "", downloadmap = "";
    static vector<uchar> downloaddata;
    static uint downloadshare = 0; // the shared replay being downloaded, 0 for none

    static void replaydownloadend()
    {
        downloadrun = 0;
        downloadshare = 0;
        downloadlegacy = -1;
        downloaddata.setsize(0);
    }

    static void shareend();

    static bool downloading() { return downloadrun || downloadlegacy >= 0 || downloadshare; }

    // adds a piece of the download; true once the whole file is saved
    static bool downloadpiece(int size, int offset, const uchar *data, int len)
    {
        if(!size) { replaydownloadend(); return false; }
        if(offset != downloaddata.length() || size > (16<<20) || offset + len > size)
        {
            conoutf(CON_ERROR, "the download went wrong");
            replaydownloadend();
            return false;
        }
        downloaddata.put(data, len);
        if(downloaddata.length() < size) return false;
        stream *f = openrawfile(path(downloadfile, true), "wb");
        bool ok = f && f->write(downloaddata.getbuf(), downloaddata.length()) == size_t(downloaddata.length());
        delete f;
        replaydownloadend();
        if(!ok) { conoutf(CON_ERROR, "could not save %s", downloadfile); return false; }
        conoutf("saved %s", downloadfile);
        return true;
    }

    // Watching needs the local game. On a game server, leaveservertowatch disconnects and runs the
    // watch command once the disconnect is through; the replay or demo that command starts takes
    // the server's address (watchleftserver) and connects back to it when it is left.
    static string watchafterleave = "", watchleaving = "", watchleft = "", watchdeferred = "";
    static int watchleaveat = 0;
    enum { WATCHLEAVEWAIT = 10000 };

    bool leaveservertowatch(const char *cmd, bool park)
    {
        // inside an online life's sim tick (a sleep, a bound key) the life's world is active and the
        // server's connection out of sight: the command runs again outside the tick
        if(lifelocal && !lifeparked) { copystring(watchdeferred, cmd); return true; }
        if(!remote) return false;
        if(park && onlinelifepark()) return false;
        const ENetAddress *a = connectedpeer();
        char ip[64];
        if(!a || enet_address_get_host_ip(a, ip, sizeof(ip)) < 0) return false;
        formatstring(watchleaving, "%s %d", ip, a->port);
        copystring(watchafterleave, cmd);
        watchleaveat = totalmillis;
        conoutf("\f2leaving the server to watch: you rejoin it afterwards");
        execute("disconnect");
        return true;
    }

    static void watchleaveupdate()
    {
        if(watchdeferred[0] && !lifelocal)
        {
            string cmd;
            copystring(cmd, watchdeferred);
            watchdeferred[0] = '\0';
            execute(cmd);
        }
        if(!watchafterleave[0]) return;
        if(remote) { if(totalmillis - watchleaveat > WATCHLEAVEWAIT) watchafterleave[0] = '\0'; return; }
        string cmd;
        copystring(cmd, watchafterleave);
        watchafterleave[0] = '\0';
        copystring(watchleft, watchleaving);
        execute(cmd);
        watchleft[0] = '\0';
    }

    const char *watchleftserver() { return watchleft; }

    void rejoinserver(const char *addr)
    {
        execute("disconnect");
        defformatstring(cmd, "connect %s", addr);
        execute(cmd);
    }

    static void useboardreplay(const char *file, bool watch, const char *label)
    {
        if(!watch)
        {
            defformatstring(cmd, "ghostrace %s", escapestring(file));
            concatstring(cmd, " ");
            concatstring(cmd, escapestring(label));
            execute(cmd);
            return;
        }
        defformatstring(cmd, "replaywatch %s", escapestring(file));
        execute(cmd);
    }

    static void shareddata(uint id, int size, int offset, const uchar *data, int len)
    {
        if(!downloadshare || id != downloadshare) return;
        if(downloadpiece(size, offset, data, len)) useboardreplay(downloadfile, downloadwatch, downloadlabel);
    }

    static void replaydata(uint run, int size, int offset, const uchar *data, int len)
    {
        if(!downloadrun || run != downloadrun) return;
        if(downloadpiece(size, offset, data, len)) useboardreplay(downloadfile, downloadwatch, downloadlabel);
    }

    // the legacy demo being watched, and the map to go back to when leaving it ("": disconnect)
    static string legacydemoname = "", legacyreturnmap = "", legacydemoholder = "", legacyreturnserver = "";
    static int legacyreturnmode = 0;
    static bool legacyreturnui = false;
    static bool legacydemoon = false, legacydemostarted = false; // started: the demo's map has loaded

    static bool legacydemoactive()
    {
        if(!legacydemoon) return false;
        if(m_demo || demoplayback) legacydemostarted = true;
        else if(legacydemostarted) legacydemoon = false;
        return legacydemoon && legacydemostarted;
    }

    static void playlegacydemo()
    {
        defformatstring(cmd, "demo %s", escapestring(legacydemoname));
        execute(cmd);
    }

    static void leavelegacydemo()
    {
        legacydemoon = false;
        uint spectated = spectatepausedtarget();
        if(legacyreturnserver[0]) rejoinserver(legacyreturnserver);
        else if(legacyreturnmap[0]) changemap(legacyreturnmap, legacyreturnmode);
        else execute("disconnect");
        hubspectateresume(spectated);
        if(legacyreturnui) sbui::returntoscreens();
        legacyreturnui = false;
    }

    // whether a demo player's name is the record holder's: the same ignoring case, else one that
    // holds it (a clan tag around it)
    static int holdermatch(const char *name, const char *holder)
    {
        if(!holder[0]) return 0;
        if(!strcasecmp(name, holder)) return 2;
        int n = strlen(name), h = strlen(holder);
        for(int i = 0; i + h <= n; i++) if(!strncasecmp(name + i, holder, h)) return 1;
        return 0;
    }

    // once a frame: a legacy record's demo follows its record holder once they are in it
    void legacydemoframe()
    {
        if(!legacydemoactive() || !demoplayback || followingplayer()) return;
        fpsent *best = NULL;
        int bestmatch = 0;
        loopv(players) if(players[i] != player1 && players[i]->state != CS_SPECTATOR)
        {
            int m = holdermatch(players[i]->name, legacydemoholder);
            if(m > bestmatch) { best = players[i]; bestmatch = m; }
        }
        if(!best) return;
        defformatstring(cmd, "follow %d", best->clientnum);
        execute(cmd);
    }

    bool legacydemokey(int code, bool isdown)
    {
        if(!legacydemoactive() || (code != SDLK_r && code != SDLK_BACKSPACE)) return false;
        if(isdown)
        {
            if(code == SDLK_r) playlegacydemo();
            else leavelegacydemo();
        }
        return true;
    }

    void drawlegacydemo(int w, int h)
    {
        if(!legacydemoactive()) return;
        defformatstring(line, "\f7legacy record demo   %s", demoplayback ? "\f7playing" : "\f3ended");
        const char *keys = "\f7R restart   \f7Backspace leave";
        const float scale = 0.4f;
        int lw = 0, lh = 0, kw = 0, kh = 0;
        text_bounds(line, lw, lh);
        text_bounds(keys, kw, kh);
        pushhudmatrix();
        hudmatrix.scale(scale, scale, 1);
        flushhudmatrix();
        int y = int(h*0.78f/scale) - lh;
        draw_text(line, int(w/2.0f/scale - lw/2.0f), y, 255, 255, 255, 230);
        draw_text(keys, int(w/2.0f/scale - kw/2.0f), y + lh, 255, 255, 255, 170);
        pophudmatrix();
    }

    // file: the ghost (raced) or the cut demo (played)
    static void uselegacyfile(int what, const char *file, const char *label)
    {
        if(what == LEGACY_GHOST) { useboardreplay(file, false, label); return; }
        defformatstring(cmd, "hublegacydemowatch %s", escapestring(file));
        if(leaveservertowatch(cmd, false)) return;
        if(!legacydemoactive())
        {
            spectatepause();
            copystring(legacyreturnmap, connected && !m_demo ? getclientmap() : "");
            copystring(legacyreturnserver, watchleftserver());
            legacyreturnmode = gamemode;
            legacyreturnui = sbui::claimreturn();
        }
        copystring(legacydemoholder, viewboard.legacyname);
        copystring(legacydemoname, file + strlen("demo/"));
        legacydemoname[max(int(strlen(legacydemoname)) - 4, 0)] = '\0';
        legacydemoon = true;
        legacydemostarted = false;
        playlegacydemo();
    }

    ICOMMAND(hublegacydemowatch, "s", (char *file), uselegacyfile(LEGACY_DEMO, file, ""));

    static void legacydata(const char *map, int mode, int what, int size, int offset, const uchar *data, int len)
    {
        if(downloadlegacy < 0 || what != downloadlegacy || mode != downloadmode || strcmp(map, downloadmap)) return;
        if(downloadpiece(size, offset, data, len)) uselegacyfile(what, downloadfile, downloadlabel);
    }

    // Maps a player lacks come from the hub, which serves the witness's copies. They are kept in
    // hubmaps/ in the home dir, which the engine searches before the player's own copies (with
    // hubmapsfirst 0, only when there is no other copy).
    MOD(VARFP, hubmapsfirst, 0, 1, 1, findhubmapsfirst = hubmapsfirst != 0);
    static string mapdownload = "";
    static int mapdownloadmode = INT_MAX; // the mode to load the map in once it is here, INT_MAX: none
    enum { MAPDOWNLOAD_LIFE = INT_MAX - 1 }; // mapdownloadmode: start a local life on the server's map once it is here
    static vector<uchar> mapdownloadcfg, mapdownloadogz;
    enum { MAPFILE_OGZ = 0, MAPFILE_CFG, MAXMAPFILE = 32<<20 };
    // a map version (hubgetmapversion) downloads like a map named by its hash; a hub older than
    // versions never answers, so the request gives up after a while without data
    static bool mapdownloadversion = false;
    static int mapdownloadat = 0;
    enum { MAPVERSIONWAIT = 15000 };

    static void mapdownloadend()
    {
        mapdownload[0] = '\0';
        mapdownloadmode = INT_MAX;
        mapdownloadversion = false;
        mapdownloadcfg.setsize(0);
        mapdownloadogz.setsize(0);
    }

    static bool hubmapname(const char *name)
    {
        if(!name[0] || strlen(name) > 64) return false;
        for(const char *c = name; *c; c++) if(!isalnum(uchar(*c)) && *c != '_' && *c != '-') return false;
        return true;
    }

    // writes beside the final name first, so a failed save leaves no half map; no data: removes it
    static bool savehubmapfile(const char *name, const char *ext, const vector<uchar> &data)
    {
        defformatstring(file, "hubmaps/packages/base/%s.%s", name, ext);
        defformatstring(partfile, "%s.part", file);
        string dst, part;
        copystring(dst, findfile(path(file, true), "w"));
        copystring(part, findfile(path(partfile, true), "w"));
        if(data.empty()) { remove(dst); return true; }
        stream *f = openrawfile(path(partfile, true), "wb");
        bool ok = f && f->write(data.getbuf(), data.length()) == size_t(data.length());
        delete f;
        if(ok) { remove(dst); ok = rename(part, dst) == 0; }
        if(!ok) remove(part);
        return ok;
    }

    static void mapversiondata(int size, int offset, const uchar *data, int len)
    {
        string hex;
        copystring(hex, mapdownload);
        vector<uchar> &buf = mapdownloadogz;
        if(!size) { mapdownloadend(); mapversionarrived(hex, false); return; }
        if(offset != buf.length() || size > MAXMAPFILE || offset + len > size)
        {
            mapdownloadend();
            mapversionarrived(hex, false);
            return;
        }
        buf.put(data, len);
        mapdownloadat = totalmillis;
        if(buf.length() < size) return;
        // a cfg is named by its hash over LF line ends
        bool same = false;
        loopi(2)
        {
            vector<uchar> bytes;
            bytes.put(buf.getbuf(), buf.length());
            if(i)
            {
                int n = 0;
                loopj(bytes.length()) if(bytes[j] != '\r' || j+1 >= bytes.length() || bytes[j+1] != '\n') bytes[n++] = bytes[j];
                if(n == bytes.length()) break;
                bytes.setsize(n);
            }
            uchar hash[32];
            blake3_hasher h;
            blake3_hasher_init(&h);
            blake3_hasher_update(&h, bytes.getbuf(), bytes.length());
            blake3_hasher_finalize(&h, hash, sizeof(hash));
            string got;
            sbr2::tohex(hash, 32, got);
            got[64] = '\0';
            if(!strcmp(got, hex)) { same = true; break; }
        }
        bool ok = false;
        if(same)
        {
            defformatstring(file, "mapversions/%s", hex);
            defformatstring(partfile, "%s.part", file);
            string dst, part;
            copystring(dst, findfile(path(file, true), "w"));
            copystring(part, findfile(path(partfile, true), "w"));
            stream *f = openrawfile(path(partfile, true), "wb");
            ok = f && f->write(buf.getbuf(), buf.length()) == size_t(buf.length());
            delete f;
            if(ok) { remove(dst); ok = rename(part, dst) == 0; }
            if(!ok) remove(part);
        }
        mapdownloadend();
        mapversionarrived(hex, ok);
    }

    static void mapdata(const char *name, int role, int size, int offset, const uchar *data, int len)
    {
        if(!mapdownload[0] || strcmp(name, mapdownload)) return;
        if(mapdownloadversion) { if(role == MAPFILE_OGZ) mapversiondata(size, offset, data, len); return; }
        if(role == MAPFILE_OGZ && !size) { mapdownloadend(); return; }
        vector<uchar> &buf = role == MAPFILE_CFG ? mapdownloadcfg : mapdownloadogz;
        if((role != MAPFILE_OGZ && role != MAPFILE_CFG) || offset != buf.length() || size > MAXMAPFILE || offset + len > size)
        {
            conoutf(CON_ERROR, "the download of %s went wrong", name);
            mapdownloadend();
            return;
        }
        int before = buf.length();
        buf.put(data, len);
        if(role == MAPFILE_OGZ && size >= (1<<20) && before*4/size != buf.length()*4/size && buf.length() < size)
            conoutf("hub: %s %.1f MB .. %d%%", name, size/float(1<<20), buf.length()*100/size);
        if(role != MAPFILE_OGZ || buf.length() < size) return;
        string got;
        copystring(got, name);
        int mode = mapdownloadmode;
        bool ok = savehubmapfile(got, "cfg", mapdownloadcfg) && savehubmapfile(got, "ogz", mapdownloadogz);
        mapdownloadend();
        if(!ok) { conoutf(CON_ERROR, "could not save the map %s", got); return; }
        conoutf("map %s saved from the hub", got);
        if(mode == MAPDOWNLOAD_LIFE) onlinelifemapready(got);
        else if(mode != INT_MAX) changemap(got, mode);
    }

    static bool hubready();
    static void puttext(sbr2::byteswriter &w, const char *s);
    static bool spectateanother(const char *why);
    // do not disturb: others' chat and comings and goings go to the full console only, lobby ghosts
    // and the record sound are left out; not saved, so every launch starts with it off
    MOD(VAR, donotdisturb, 0, 0, 1);
    static int quiettype(int type) { return donotdisturb ? CON_QUIET : type; }
    // while a replay renders, hub news stays out of the video
    static int renderquiettype(int type) { return replayrenderbusy() ? CON_QUIET : type; }
    static void sendstopspectate();
    static void spectatefollowup();

    // asks the hub for a map; mode: load it in that mode once it is here (INT_MAX: just keep it)
    static bool hubgetmap(const char *name, int mode)
    {
        if(mapdownload[0] || !hubready() || !hubmapname(name)) return false;
        vector<uchar> p;
        sbr2::byteswriter w(p);
        puttext(w, name);
        if(!hubsend(HM_GETMAP, p.getbuf(), p.length())) return false;
        copystring(mapdownload, name);
        mapdownloadmode = mode;
        conoutf("asking the hub for %s..", name);
        return true;
    }

    // asks the hub for a version of a map file by its BLAKE3 (hex); mapversionarrived hears how it went
    bool hubgetmapversion(const char *hex)
    {
        if(mapdownload[0] || !hubready() || strlen(hex) != 64) return false;
        vector<uchar> p;
        sbr2::byteswriter w(p);
        puttext(w, hex);
        if(!hubsend(HM_GETMAPVERSION, p.getbuf(), p.length())) return false;
        copystring(mapdownload, hex);
        mapdownloadversion = true;
        mapdownloadat = totalmillis;
        return true;
    }

    static bool havemap(const char *name)
    {
        defformatstring(file, "packages/base/%s.ogz", name);
        return fileexists(findfile(path(file, true), "r"), "r");
    }

    // the CRC-32 of the map file the game would load, 0 when there is none
    static uint mapfilecrc(const char *name, const char *ext)
    {
        defformatstring(file, "packages/base/%s.%s", name, ext);
        stream *f = openrawfile(path(file, true), "rb");
        if(!f) return 0;
        uint crc = crc32(0, NULL, 0);
        uchar buf[64<<10];
        for(size_t n; (n = f->read(buf, sizeof(buf))) > 0;) crc = crc32(crc, buf, uInt(n));
        delete f;
        return crc;
    }

    // whether the race map files the game would load differ from the hub's, which the witness
    // judges runs with: another version of the map, or on a filesystem that ignores case, the
    // hub's map whose name differs only in case
    static bool hubmapdiffers(const char *name)
    {
        loopv(racemaps) if(!strcmp(racemaps[i], name))
        {
            if(!racemapcrcs.inrange(2*i+1) || !racemapcrcs[2*i]) return false;
            uint ogz = mapfilecrc(name, "ogz");
            return ogz && (ogz != racemapcrcs[2*i] || mapfilecrc(name, "cfg") != racemapcrcs[2*i+1]);
        }
        return false;
    }

    // whether name should be fetched from the hub before it is played: missing, or differing from
    // the hub's copy (which then wins, unless hubmapsfirst is off)
    static bool hubmapwanted(const char *name)
    {
        if(!hubmapname(name) || !hubready()) return false;
        if(!havemap(name)) return true;
        if(!hubmapdiffers(name)) return false;
        if(!hubmapsfirst)
        {
            conoutf(CON_WARN, "your copy of %s differs from the hub's: runs on it will not count (hubmapsfirst 0)", name);
            return false;
        }
        conoutf("your copy of %s differs from the hub's", name);
        return true;
    }

    // a map change to a map this player lacks or has another version of: fetch it from the hub and
    // change map once it is here
    bool hubfetchmap(const char *name, int mode)
    {
        int gamemode = mode;
        if(m_demo || !hubmapwanted(name)) return false;
        return hubgetmap(name, mode);
    }

    // the same for a race server's map, which a local life plays once it is here
    bool hubfetchlifemap(const char *name)
    {
        return hubmapwanted(name) && hubgetmap(name, MAPDOWNLOAD_LIFE);
    }

    ICOMMAND(hubgetmap, "s", (char *name),
    {
        if(!hubmapname(name)) conoutf(CON_ERROR, "no map is named that");
        else if(mapdownload[0]) conoutf(CON_ERROR, "%s is already downloading", mapdownload);
        else if(!hubready()) conoutf(CON_ERROR, "connect to the hub to download maps");
        else hubgetmap(name, INT_MAX);
    });
    ICOMMAND(havemap, "s", (char *name), intret(havemap(name) ? 1 : 0));
    bool hubhavemap(const char *name) { return havemap(name); }
    bool hubmapdownloading(const char *name) { return mapdownload[0] && !strcmp(mapdownload, name); }

    // Race map pictures: small JPEGs the hub makes from the maps' screenshots, kept beside the hub's
    // maps as their previews (packages/base/<map>.jpg, as the loading screen and map menus look them up).
    // A picture is missing when there is none or its size differs from the hub's (a newer picture).
    static vector<char *> thumbqueue;
    static int thumbsasked = 0, thumbsgot = 0, thumbstotal = 0, thumbaskat = 0;
    static long long thumbsgotbytes = 0, thumbstotalbytes = 0;
    // the hub drops a player who sends more than MsgRate (30) messages a second
    enum { THUMBSINFLIGHT = 4, THUMBASKINTERVAL = 1000/15 };

    // the size of each race map's downloaded picture, by racemaps index, -1: not read yet. The maps
    // screen asks for the missing pictures every frame, and opening every file each time is slow.
    static vector<int> localthumbsizes;

    // all the sizes from one listing of the pictures' folder: opening hundreds of files at once stalls
    // where a virus scanner checks every open. Names are compared in lower case, as Windows and macOS
    // find files.
    static void readthumbsizes()
    {
        vector<char *> names;
        vector<int> sizes;
        defformatstring(dir, "%shubmaps%cpackages%cbase", homedir, PATHDIV, PATHDIV);
#ifdef WIN32
        defformatstring(pattern, "%s\\*.jpg", dir);
        WIN32_FIND_DATA fd;
        HANDLE find = FindFirstFile(pattern, &fd);
        if(find != INVALID_HANDLE_VALUE)
        {
            do { names.add(newstring(fd.cFileName)); sizes.add(int(fd.nFileSizeLow)); } while(FindNextFile(find, &fd));
            FindClose(find);
        }
#else
        if(DIR *d = opendir(dir))
        {
            while(struct dirent *de = readdir(d))
            {
                size_t len = strlen(de->d_name);
                if(len < 5 || strcasecmp(de->d_name + len - 4, ".jpg")) continue;
                defformatstring(file, "%s/%s", dir, de->d_name);
                struct stat st;
                if(stat(file, &st) == 0) { names.add(newstring(de->d_name)); sizes.add(int(st.st_size)); }
            }
            closedir(d);
        }
#endif
        hashtable<const char *, int> bysize;
        loopv(names)
        {
            for(char *c = names[i]; *c; c++) *c = tolower(*c);
            bysize[names[i]] = sizes[i];
        }
        localthumbsizes.setsize(0);
        loopv(racemaps)
        {
            defformatstring(name, "%s.jpg", racemaps[i]);
            for(char *c = name; *c; c++) *c = tolower(*c);
            int *size = bysize.access(name);
            localthumbsizes.add(size ? *size : 0);
        }
        names.deletearrays();
    }

    static int localthumbsize(int i)
    {
        if(localthumbsizes.empty() && racemaps.length()) readthumbsizes();
        while(localthumbsizes.length() <= i) localthumbsizes.add(-1);
        if(localthumbsizes[i] < 0)
        {
            defformatstring(file, "hubmaps/packages/base/%s.jpg", racemaps[i]);
            stream *f = openrawfile(path(file, true), "rb");
            localthumbsizes[i] = f ? int(f->size()) : 0;
            delete f;
        }
        return localthumbsizes[i];
    }

    static void missingthumbs(vector<int> &out)
    {
        loopv(racemaps) if(racethumbsizes.inrange(i) && racethumbsizes[i] > 0 && localthumbsize(i) != racethumbsizes[i]) out.add(i);
    }

    // "count bytes" of the race map pictures this player lacks
    ICOMMAND(racethumbsmissing, "", (),
    {
        vector<int> missing;
        missingthumbs(missing);
        long long bytes = 0;
        loopv(missing) bytes += racethumbsizes[missing[i]];
        defformatstring(s, "%d %lld", missing.length(), bytes);
        result(s);
    });

    static void askthumbs()
    {
        while(thumbsasked < THUMBSINFLIGHT && thumbqueue.length() && totalmillis - thumbaskat >= 0)
        {
            thumbaskat = totalmillis + THUMBASKINTERVAL;
            char *name = thumbqueue.remove(0);
            vector<uchar> p;
            sbr2::byteswriter w(p);
            puttext(w, name);
            delete[] name;
            if(!hubsend(HM_GETTHUMB, p.getbuf(), p.length())) { thumbqueue.deletearrays(); thumbsasked = 0; return; }
            thumbsasked++;
        }
    }

    // says once per launch when the hub knows of a newer release than this client; not in
    // development builds, whose version is a placeholder
    static void releasenotice(const char *tag, const char *page)
    {
        static bool told = false;
        ident *id = getident(SPEEDBRATEN_VERSIONVAR);
        const char *mine = id && id->type == ID_SVAR ? *id->storage.s : "";
        if(told || !mine[0] || mine[0] == '<' || !tag[0] || naturalsort(mine, tag) >= 0) return;
        told = true;
        conoutf(CON_GAMEINFO, "\f2speedbraten %s is out (you have %s): \f1%s", tag, mine, page);
    }

    static void thumbdata(const char *name, const uchar *data, int len)
    {
        if(thumbsasked <= 0) return;
        thumbsasked--;
        thumbsgot++;
        thumbsgotbytes += max(len, 0);
        bool valid = len > 0 && hubmapname(name);
        loopv(racemaps) if(!strcmp(racemaps[i], name))
        {
            valid = valid && racethumbsizes.inrange(i);
            if(localthumbsizes.inrange(i)) localthumbsizes[i] = -1;
            break;
        }
        if(valid)
        {
            defformatstring(file, "hubmaps/packages/base/%s.jpg", name);
            defformatstring(partfile, "%s.part", file);
            string dst, part;
            copystring(dst, findfile(path(file, true), "w"));
            copystring(part, findfile(path(partfile, true), "w"));
            stream *f = openrawfile(path(partfile, true), "wb");
            bool ok = f && f->write(data, len) == size_t(len);
            delete f;
            if(ok) { remove(dst); ok = rename(part, dst) == 0; }
            if(!ok) remove(part);
            defformatstring(preview, "packages/base/%s.jpg", name);
            if(ok) { reloadtexturefile(preview); sbui::imagechanged(preview); }
        }
        if(thumbsgot == thumbstotal) conoutf("map pictures: %d downloaded", thumbstotal);
        else if(thumbsgot % 100 == 0) conoutf("map pictures: %d/%d", thumbsgot, thumbstotal);
        askthumbs();
    }

    ICOMMAND(racethumbsget, "", (),
    {
        if(!hubready()) { conoutf(CON_ERROR, "connect to the hub to download map pictures"); return; }
        if(thumbqueue.length() || thumbsasked) return;
        vector<int> missing;
        missingthumbs(missing);
        loopv(missing) thumbqueue.add(newstring(racemaps[missing[i]]));
        thumbsgot = 0;
        thumbstotal = missing.length();
        thumbsgotbytes = thumbstotalbytes = 0;
        loopv(missing) thumbstotalbytes += racethumbsizes[missing[i]];
        askthumbs();
    });

    void racethumbsstatus(racethumbstatus &out)
    {
        vector<int> missing;
        missingthumbs(missing);
        out.missing = missing.length();
        out.missingbytes = 0;
        loopv(missing) out.missingbytes += racethumbsizes[missing[i]];
        out.left = thumbqueue.length() + thumbsasked;
        out.total = thumbstotal;
        out.got = thumbsgot;
        out.totalbytes = thumbstotalbytes;
        out.gotbytes = thumbsgotbytes;
    }
    // pictures still to come in the current download, 0 when none is running
    ICOMMAND(racethumbsleft, "", (), intret(thumbqueue.length() + thumbsasked));

    // whether the map browser opens the flagrun / race maps as pictures (1) or as a list (0)
    MOD(VARP, flagrunmapgrid, 0, 1, 1);
    MOD(VARP, racemapgrid, 0, 0, 1);

    // the hub's race maps for completing map names, downloaded or not (loading one downloads it)
    void hubmapcompletions(vector<char *> &files)
    {
        loopv(racemaps) files.add(newstring(racemaps[i]));
    }

    // the map browser: the hub's flagrun or race maps whose names contain a search text, any case
    static vector<char *> browsedmaps;

    static bool namecontains(const char *name, const char *text)
    {
        int n = strlen(text);
        for(const char *s = name; *s; s++)
        {
            int i = 0;
            while(i < n && s[i] && tolower(uchar(s[i])) == tolower(uchar(text[i]))) i++;
            if(i == n) return true;
        }
        return !n;
    }

    // a line of the hub's board summary: a board's record, the player's rank on it and its legacy
    // record, 0 for none
    struct boardsum { string map, kind; int mode, recordms, rank, legacyms; };
    static vector<boardsum> boardsums;
    static bool haveboardsums = false;
    static int boardsumsat = -100000;
    enum { BOARDSUMREFRESH = 30000 };

    static const boardsum *findboardsum(const char *map, const char *kind, int mode)
    {
        loopv(boardsums) if(boardsums[i].mode == mode && !strcmp(boardsums[i].map, map) && !strcmp(boardsums[i].kind, kind)) return &boardsums[i];
        return NULL;
    }

    // the map browser's filters, 0: any. Played: never played, played, has a run (on the board),
    // has the record; record: the board has one, has none; legacy: not beaten, beaten
    VAR(mapfilterplayed, 0, 0, 4);
    VAR(mapfilterrecord, 0, 0, 2);
    VAR(mapfilterlegacy, 0, 0, 2);

    // asks the hub for the board summary when the one held is older than BOARDSUMREFRESH
    void mapaskboardsummary()
    {
        if(!hubready() || totalmillis - boardsumsat < BOARDSUMREFRESH) return;
        boardsumsat = totalmillis;
        hubsend(HM_BOARDSUMMARY, NULL, 0);
    }
    COMMANDN(hubboardsummary, mapaskboardsummary, "");

    // asks for the board summary now, however recent the one held; false without a hub
    bool hubrefreshsummary()
    {
        if(!hubready()) return false;
        boardsumsat = totalmillis;
        return hubsend(HM_BOARDSUMMARY, NULL, 0);
    }

    static bool mapfilters(const char *map, const char *kind, int mode, const vector<char *> &played)
    {
        if(mapfilterplayed == 1 || mapfilterplayed == 2)
        {
            bool was = false;
            loopv(played) if(!strcmp(played[i], map)) { was = true; break; }
            if(was != (mapfilterplayed == 2)) return false;
        }
        if(!haveboardsums || (mapfilterplayed < 3 && !mapfilterrecord && !mapfilterlegacy)) return true;
        const boardsum *b = findboardsum(map, kind, mode);
        int recordms = b ? b->recordms : 0, rank = b ? b->rank : 0, legacyms = b ? b->legacyms : 0;
        if(mapfilterplayed == 3 && !rank) return false;
        if(mapfilterplayed == 4 && rank != 1) return false;
        if(mapfilterrecord && (recordms > 0) != (mapfilterrecord == 1)) return false;
        if(mapfilterlegacy && (!legacyms || (recordms > 0 && recordms < legacyms) != (mapfilterlegacy == 2))) return false;
        return true;
    }

    const vector<char *> &mapbrowselist(const char *kind, const char *text, int mode)
    {
        browsedmaps.deletearrays();
        const vector<char *> &maps = !strcmp(kind, "flagrun") ? flagrunmaps : racemaps;
        vector<char *> played;
        if(mapfilterplayed == 1 || mapfilterplayed == 2) statsplayedmaps(kind, mode, played);
        loopv(maps) if(namecontains(maps[i], text) && mapfilters(maps[i], kind, mode, played)) browsedmaps.add(newstring(maps[i]));
        played.deletearrays();
        return browsedmaps;
    }
    ICOMMAND(mapbrowse, "ssi", (char *kind, char *text, int *mode), intret(mapbrowselist(kind, text, *mode).length()));

    bool mapboardsum(const char *map, const char *kind, int mode, int &recordms, int &rank, int &legacyms)
    {
        const boardsum *b = haveboardsums ? findboardsum(map, kind, mode) : NULL;
        recordms = b ? b->recordms : 0;
        rank = b ? b->rank : 0;
        legacyms = b ? b->legacyms : 0;
        return b != NULL;
    }
    bool mapboardsumsready() { return haveboardsums; }
    // whether the hub sent the board summary the record and legacy filters need
    ICOMMAND(mapfiltersready, "", (), intret(haveboardsums ? 1 : 0));
    ICOMMAND(mapbrowsename, "i", (int *i), result(browsedmaps.inrange(*i) ? browsedmaps[*i] : ""));
    // a random one of the browsed maps other than the current one, "" if none; drawn from its own
    // generator, as the game's random numbers belong to the simulation
    ICOMMAND(mapbrowserandom, "", (),
    {
        static uint state = 0;
        if(!state) state = (uint(time(NULL)) ^ (uint(totalmillis) << 16)) | 1;
        vector<int> picks;
        loopv(browsedmaps) if(strcmp(browsedmaps[i], getclientmap()) || browsedmaps.length() == 1) picks.add(i);
        if(picks.empty()) { result(""); return; }
        state ^= state << 13; state ^= state >> 17; state ^= state << 5;
        result(browsedmaps[picks[state % uint(picks.length())]]);
    });

    static void hubreset()
    {
        hubplayers.setsize(0);
        hublobbies.setsize(0);
        hubmyid = 0;
        hubmyname[0] = hubaskedname[0] = hubsentmap[0] = hubrefusal[0] = '\0';
        hubsentstate = -1;
        hubsentaway = -1;
        hubsentserver[0] = '\0';
        hubwelcomed = hublisted = false;
        autolobbydue = true;
        rejoinlobby = 0;
        spectatepausedtarget();
        playalonglobby = 0;
        lobbyloadpending = 0;
        followpending = false;
        lobbyghostsclear();
        spectateend("lost the connection to the hub");
        curboard = viewboard = hubboard();
        replaydownloadend();
        shareend();
        mapdownloadend();
        thumbqueue.deletearrays();
        thumbsasked = 0;
        boardaskedmap[0] = '\0';
        boardreaskat = 0;
    }

    // text on the wire is UTF-8; the game keeps it in its own 8-bit encoding
    static void puttext(sbr2::byteswriter &w, const char *s)
    {
        int len = strlen(s);
        uchar *buf = new uchar[4*len + 1];
        size_t n = encodeutf8(buf, 4*len, (const uchar *)s, len);
        buf[n] = '\0';
        w.str((const char *)buf);
        delete[] buf;
    }

    static bool gettext(sbr2::bytesreader &r, char *dst, int size)
    {
        char buf[4096];
        if(!r.str(buf, sizeof(buf))) { dst[0] = '\0'; return false; }
        size_t n = decodeutf8((uchar *)dst, size - 1, (const uchar *)buf, strlen(buf));
        dst[n] = '\0';
        return true;
    }

    static void hubsendtext(int type, const char *s)
    {
        vector<uchar> p;
        sbr2::byteswriter w(p);
        puttext(w, s);
        hubsend(type, p.getbuf(), p.length());
    }

    // Sharing replays through the hub. replayshare sends SHARE with the file's size; once the hub
    // says go ahead the file goes out in pieces while the send queue has room, and the hub then
    // tells everyone else online. sharedrefresh / sharedplay read the hub's buffer of recent shares.
    enum { SHAREPIECE = 48<<10, SHAREQUEUE = 256<<10, SHAREMAX = 10<<20, SHAREWAIT = 10000 };
    static vector<uchar> sharefile;
    static int shareoffset = -1; // the next byte to send; -1 while waiting for the go-ahead
    static int shareasked = 0;   // when SHARE went out while waiting; 0 without a share
    static string sharename = "";

    struct sharedrow
    {
        uint id, at;
        string sharer, map, runner;
        int mode, flags, runtimems, size;
    };
    static vector<sharedrow> sharedrows;

    static void shareend()
    {
        sharefile.setsize(0);
        shareoffset = -1;
        shareasked = 0;
        sharename[0] = '\0';
    }

    static int sharetoasts = sbui::TOAST_NONE;

    static bool sharing() { return sharefile.length() > 0; }

    static void replayshare(const char *file)
    {
        if(!hubready()) { conoutf(CON_ERROR, "connect to the hub to share replays"); return; }
        if(sharing()) { conoutf(CON_ERROR, "a replay is still being shared"); return; }
        stream *f = openrawfile(path(file, true), "rb");
        if(!f) { conoutf(CON_ERROR, "could not open %s", file); return; }
        stream::offset len = f->size();
        if(len <= 0 || len > SHAREMAX) { delete f; conoutf(CON_ERROR, "replays over %d MB can't be shared", SHAREMAX>>20); return; }
        sharefile.growbuf(int(len));
        sharefile.setsize(int(f->read(sharefile.getbuf(), int(len))));
        delete f;
        if(sharefile.length() != int(len)) { shareend(); conoutf(CON_ERROR, "could not read %s", file); return; }
        vector<uchar> p;
        sbr2::byteswriter w(p);
        w.var(sharefile.length());
        if(!hubsend(HM_SHARE, p.getbuf(), p.length())) { shareend(); return; }
        const char *base = strrchr(file, '/');
        copystring(sharename, base ? base+1 : file);
        shareoffset = -1;
        shareasked = max(totalmillis, 1);
        sharetoasts = sbui::toastlevel();
        conoutf("sharing %s..", sharename);
    }
    ICOMMAND(replayshare, "s", (char *file), replayshare(file));

    static void shareupdate()
    {
        if(!sharing()) return;
        if(shareoffset < 0)
        {
            if(shareasked && totalmillis - shareasked > SHAREWAIT) { sbui::toastscope t(sharetoasts); conoutf(CON_ERROR, "this hub can't share replays yet"); shareend(); }
            return;
        }
        while(shareoffset < sharefile.length() && hubqueued() < SHAREQUEUE)
        {
            int n = min(int(SHAREPIECE), sharefile.length() - shareoffset);
            vector<uchar> p;
            sbr2::byteswriter w(p);
            w.var(shareoffset);
            w.bytes(sharefile.getbuf() + shareoffset, n);
            if(!hubsend(HM_SHAREDATA, p.getbuf(), p.length())) { shareend(); return; }
            shareoffset += n;
        }
    }

    static void sharestate(int state, uint id)
    {
        if(!sharing()) return;
        if(state == SHARE_SEND) { shareoffset = 0; shareasked = 0; return; }
        sbui::toastscope t(sharetoasts);
        if(state == SHARE_DONE) conoutf("\f0shared %s with the hub", sharename);
        else conoutf(CON_ERROR, "the hub refused %s", sharename);
        shareend();
    }

    static bool getsharedrow(sbr2::bytesreader &r, sharedrow &row)
    {
        row.id = uint(r.var());
        gettext(r, row.sharer, sizeof(row.sharer));
        row.at = uint(r.var());
        gettext(r, row.map, sizeof(row.map));
        row.mode = int(r.svar());
        row.flags = int(r.var());
        gettext(r, row.runner, sizeof(row.runner));
        row.runtimems = int(r.var());
        row.size = int(r.var());
        return r.ok;
    }

    // "Inko's forge flagrun (1:23.456)" or "Inko's forge run (unfinished)"
    static const char *sharedtitle(const sharedrow &row)
    {
        static string s;
        const char *kind = row.flags & SHARED_RACE ? "race" : row.flags & SHARED_FLAGRUN ? "flagrun" : "run";
        formatstring(s, "%s's %s %s (%s)", row.runner[0] ? row.runner : "someone", row.map, kind, row.flags & SHARED_FINISHED ? formatruntime(row.runtimems) : "unfinished");
        return s;
    }


    // "effic ctf, 15.4 KB, 5 min ago, shared by Inko"
    static const char *sharedinfo(const sharedrow &row)
    {
        static string s;
        string size, ago;
        if(row.size >= 1000*1000) formatstring(size, "%.1f MB", row.size/1e6);
        else formatstring(size, "%.1f KB", row.size/1e3);
        long long secs = max((long long)time(NULL) - (long long)row.at, 0LL);
        if(secs < 60) copystring(ago, "just now");
        else if(secs < 3600) formatstring(ago, "%d min ago", int(secs/60));
        else if(secs < 86400) formatstring(ago, "%d h ago", int(secs/3600));
        else formatstring(ago, "%d days ago", int(secs/86400));
        formatstring(s, "%s, %s, %s, shared by %s", server::modename(row.mode, "?"), size, ago, row.sharer);
        return s;
    }

    // ASCII spellings of the game's non-ASCII letters (cube2unichars), so names in file names stay readable
    static const char * const cubeascii[256] =
    {
        NULL, "A", "A", "A", "A", "A", "A", "AE", "C", NULL, NULL, NULL, NULL, NULL, "E", "E",
        "E", "E", "I", "I", "I", "I", "N", "O", "O", "O", "O", "O", "O", "U", "U", "U",
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, "U",
        "Y", "ss", "a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i",
        "i", "i", "n", "o", "o", "o", "o", "o", "o", "u", "u", "u", "u", "y", "y", "A",
        "a", "C", "c", "C", "c", "D", "d", "E", "e", "E", "e", "G", "g", "I", "i", "L",
        "l", "N", "n", "N", "n", "O", "o", "OE", "oe", "R", "r", "S", "s", "S", "s", "S",
        "s", "T", "t", "U", "u", "U", "u", "Y", "Z", "z", "Z", "z", "Z", "z", "E", "B",
        "G", "D", "Zh", "Z", "I", "Y", "L", "P", "U", "F", "Ts", "Ch", "Sh", "Shch", "", "Y",
        "", "E", "Yu", "Ya", "b", "v", "g", "d", "zh", "z", "i", "y", "k", "l", "m", "n",
        "p", "t", "f", "ts", "ch", "sh", "shch", "", "y", "", "e", "yu", "ya", "e", "G", "g",
    };

    // where a shared replay is saved: "replays/downloaded/forge_0-04-830_Inko_shared12.sbr"
    static void sharedfile(const sharedrow &row, char *file, int len)
    {
        string runtime, runner;
        if(row.flags & SHARED_FINISHED) copystring(runtime, formatruntime(row.runtimems));
        else copystring(runtime, "dnf");
        for(char *c = runtime; *c; c++) if(*c == ':' || *c == '.') *c = '-';
        int n = 0;
        for(const uchar *c = (const uchar *)row.runner; *c && n < MAXSTRLEN-5; c++)
        {
            if(isalnum(*c) || *c == '-' || *c == '_') runner[n++] = *c;
            else if(cubeascii[*c]) for(const char *t = cubeascii[*c]; *t; t++) runner[n++] = *t;
        }
        runner[n] = '\0';
        if(!n) copystring(runner, "someone");
        nformatstring(file, len, "replays/downloaded/%s_%s_%s_shared%u.sbr", row.map, runtime, runner, row.id);
        for(char *c = file + strlen("replays/downloaded/"); *c; c++) if(*c == '/' || *c == '\\') *c = '_';
    }

    static void sharedlisted(vector<sharedrow> &rows)
    {
        sharedrows.setsize(0);
        sharedrows.move(rows);
    }

    static void askshared()
    {
        if(hubready()) hubsend(HM_SHAREDLIST, NULL, 0);
    }
    static void sharedannounce(const sharedrow &row)
    {
        conoutf(renderquiettype(CON_INFO), "\f2%s shared %s: /sharedlist to watch it", row.sharer, sharedtitle(row));
        askshared();
    }

    ICOMMAND(sharedrefresh, "", (), askshared());
    ICOMMAND(sharednum, "", (), intret(sharedrows.length()));
    ICOMMAND(sharedfield, "is", (int *i, char *field),
    {
        if(!sharedrows.inrange(*i)) { result(""); return; }
        const sharedrow &row = sharedrows[*i];
        if(!strcmp(field, "title")) result(sharedtitle(row));
        else if(!strcmp(field, "sharer")) result(row.sharer);
        else if(!strcmp(field, "map")) result(row.map);
        else if(!strcmp(field, "runner")) result(row.runner);
        else if(!strcmp(field, "finished")) intret(row.flags & SHARED_FINISHED ? 1 : 0);
        else if(!strcmp(field, "time")) result(row.flags & SHARED_FINISHED ? formatruntime(row.runtimems) : "");
        else if(!strcmp(field, "size")) intret(row.size);
        else if(!strcmp(field, "info")) result(sharedinfo(row));
        else result("");
    });

    // sharedplay n: watches the n-th replay of the last list (1 = newest), downloading it first
    static void sharedplay(int n)
    {
        if(!sharedrows.inrange(n-1)) { conoutf(CON_ERROR, "no shared replay %d", n); return; }
        const sharedrow &row = sharedrows[n-1];
        string file;
        sharedfile(row, file, sizeof(file));
        if(stream *f = openrawfile(path(file, true), "rb")) { delete f; useboardreplay(file, true, sharedtitle(row)); return; }
        if(downloading()) { conoutf(CON_ERROR, "a replay is already downloading"); return; }
        if(!hubready()) { conoutf(CON_ERROR, "connect to the hub to download replays"); return; }
        vector<uchar> p;
        sbr2::byteswriter w(p);
        w.var(row.id);
        if(!hubsend(HM_SHAREDGET, p.getbuf(), p.length())) return;
        downloadshare = row.id;
        downloadwatch = true;
        copystring(downloadfile, file);
        copystring(downloadlabel, sharedtitle(row));
        downloaddata.setsize(0);
        conoutf("downloading %s..", sharedtitle(row));
    }
    ICOMMAND(sharedplay, "i", (int *n), sharedplay(*n));

    // the kind of run the loaded map is played as
    static const char *runkind()
    {
        if(!clientmap[0]) return "";
        if(m_sp) return m_dmsp ? "dmsp" : "campaign";
        if(flagrunrules()) return "flagrun";
        if(racerules()) return "race";
        return "";
    }

    const char *hubrunkind() { return runkind(); }

    // "flagrun, effic ctf": a flagrun or race names its mode too, since each mode is its own record
    static const char *kindormode(const char *kind, int mode)
    {
        static string buf;
        if(!kind[0]) return server::modename(mode, "?");
        if(strcmp(kind, "flagrun") && strcmp(kind, "race")) return kind;
        formatstring(buf, "%s, %s", kind, server::modename(mode, "?"));
        return buf;
    }

    // A lobby names the map its host's run started on: a campaign run that goes on to its next
    // map stays the same lobby, and a member anywhere in that run is on it.
    static const char *runmap() { const inputattempt *a = inputrunfirst(); return a && a->map[0] ? a->map : clientmap; }
    // the mode the run is played in, which lobbies keep, and the one its board is kept under
    static int runplaymode() { const inputattempt *a = inputrunfirst(); return a && a->map[0] ? a->mode : gamemode; }
    static int runmode() { return boardmode(runkind(), runplaymode()); }
    // the last run outlives a disconnect, so the menu is never on a map
    static bool onlobbymap(const hublobby &l) { return clientmap[0] && !strcmp(l.map, runmap()) && l.mode == runplaymode(); }

    // loads a lobby's map with the rules its host plays it under, unless it is already loaded
    static void loadlobbymap(const hublobby &l, bool force = false)
    {
        if(!force && onlobbymap(l)) return;
        server::forcenextflagrun(!strcmp(l.kind, "flagrun") ? 1 : 0);
        server::forcenextracerules(!strcmp(l.kind, "race") ? 1 : 0);
        changemap(l.map, l.mode);
    }

    // a key, button or wheel turn of the player's own: they are not away
    void hubinputseen() { lastinputat = totalmillis; }

    static void sendaway()
    {
        int away = (donotdisturb ? AWAY_DND : 0) | (totalmillis - lastinputat > AFKMILLIS ? AWAY_AFK : 0);
        if(away == hubsentaway) return;
        vector<uchar> p;
        sbr2::byteswriter w(p);
        w.var(away);
        if(hubsend(HM_AWAY, p.getbuf(), p.length())) hubsentaway = away;
    }

    static void sendstatus()
    {
        int state = clientmap[0] ? HUBSTATE_PLAYING : HUBSTATE_MENU, mode = clientmap[0] ? gamemode : 0;
        // the kind "replay": watching a replay file, which the hub passes on like any kind; a race
        // server's game is a race, whose rules the server keeps
        const char *kind = replayviewon() ? "replay" : onraceserver() ? "race" : runkind();
        if(state == hubsentstate && mode == hubsentmode && !strcmp(clientmap, hubsentmap) && !strcmp(kind, hubsentkind)) return;
        vector<uchar> p;
        sbr2::byteswriter w(p);
        w.var(state);
        puttext(w, clientmap);
        w.svar(mode);
        w.str(kind);
        if(!hubsend(HM_STATUS, p.getbuf(), p.length())) return;
        hubsentstate = state;
        hubsentmode = mode;
        copystring(hubsentmap, clientmap);
        copystring(hubsentkind, kind);
        autolobbydue = true;
        lobbyghostsclear();
    }

    // the listed server the player is on (the server world's connection), NULL none
    static const hubserver *onserver()
    {
        const ENetAddress *a = remote ? connectedpeer() : NULL;
        if(a) loopv(hubservers) if(hubservers[i].ok && hubservers[i].addr.host == a->host && hubservers[i].addr.port == a->port) return &hubservers[i];
        return NULL;
    }

    static void sendserver()
    {
        const hubserver *s = player1->clientnum >= 0 ? onserver() : NULL;
        string cur = "";
        if(s) formatstring(cur, "%s %d %d", s->host, s->addr.port, player1->clientnum);
        if(!strcmp(cur, hubsentserver)) return;
        vector<uchar> p;
        sbr2::byteswriter w(p);
        w.str(s ? s->host : "");
        w.var(s ? s->addr.port : 0);
        w.svar(s ? player1->clientnum : 0);
        if(hubsend(HM_SERVER, p.getbuf(), p.length())) copystring(hubsentserver, cur);
    }

    // Spectating a hub player on a game server: join it, go spectator, follow them.
    static struct { bool active; uint id; string name, label; int since, askedat; } serverspec = { false };
    static const int SERVERSPECMILLIS = 20000;

    bool hubjoiningtospectate() { return serverspec.active; }

    static void serverspecupdate()
    {
        if(!serverspec.active) return;
        hubplayer *p = findplayer(serverspec.id);
        if(!p || !p->server[0] || totalmillis - serverspec.since > SERVERSPECMILLIS)
        {
            conoutf(CON_ERROR, "couldn't spectate %s on %s", serverspec.name, serverspec.label);
            serverspec.active = false;
            return;
        }
        const hubserver *s = onserver();
        if(!s || strcmp(s->host, p->serverhost) || s->addr.port != p->serverport || player1->clientnum < 0) return;
        if(player1->state != CS_SPECTATOR)
        {
            if(totalmillis - serverspec.askedat >= 1000) { serverspec.askedat = totalmillis; execute("spectator 1"); }
            return;
        }
        fpsent *d = getclient(p->servercn);
        if(!d || strcmp(d->name, serverspec.name))
        {
            d = NULL;
            loopv(players) if(players[i] != player1 && !strcmp(players[i]->name, serverspec.name)) { d = players[i]; break; }
        }
        if(!d) return;
        defformatstring(cmd, "follow %d", d->clientnum);
        execute(cmd);
        serverspec.active = false;
    }

    static void mapmessage(int type, const char *map, int mode)
    {
        vector<uchar> p;
        sbr2::byteswriter w(p);
        puttext(w, map);
        w.svar(mode);
        w.str(runkind());
        hubsend(type, p.getbuf(), p.length());
    }

    // player1's position for the other lobby members' ghosts, while others are there to see it
    static void sendpos()
    {
        static int lastsent = 0;
        if(totalmillis - lastsent < POSINTERVAL || remote || spectating() || inputreplayactive() || player1->state != CS_ALIVE || !runkind()[0]) return;
        hublobby *l = memberlobby();
        if(!l || l->members.length() < 2) return;
        lastsent = totalmillis;
        ghostsample g;
        sampleplayer(g, 0);
        float yaw = fmodf(g.yaw, 360);
        if(yaw < 0) yaw += 360;
        vector<uchar> p;
        sbr2::byteswriter w(p);
        w.svar(int(roundf(g.o.x*16)));
        w.svar(int(roundf(g.o.y*16)));
        w.svar(int(roundf(g.o.z*16)));
        w.var(uint(yaw/360*65536) & 0xFFFF);
        w.var(uint(clamp((g.pitch + 90)/180, 0.0f, 1.0f)*65535));
        w.var(uint(g.flags));
        hubsend(HM_POS, p.getbuf(), p.length());
    }

    // A race, flagrun or campaign map opens a lobby with the player as host, or moves the
    // player's lobby to it; loading something else leaves the lobby. Playing the map of the
    // lobby one follows keeps following it.
    static void autolobby()
    {
        if(!autolobbydue || !hubmyname[0] || inputreplayactive() || spectating()) return;
        // a lobby join on its way (play along) decides the lobby; a refused one is given up on
        if(playalonglobby)
        {
            if(totalmillis - playalongat < PLAYALONGWAIT) return;
            playalonglobby = 0;
            playalongreload = false;
        }
        autolobbydue = false;
        hublobby *l = memberlobby();
        const char *kind = runkind();
        uint rejoin = rejoinlobby;
        rejoinlobby = 0;
        // a demo or the menu is a pause: the lobby stays, its spectators wait
        if(!kind[0]) { if(l && clientmap[0] && !m_demo && !demoplayback) hubsend(HM_LOBBYLEAVE, NULL, 0); return; }
        hublobby *watched = !l && rejoin ? findlobby(rejoin) : NULL;
        if(watched && onlobbymap(*watched) && !strcmp(watched->kind, kind))
        {
            vector<uchar> p;
            sbr2::byteswriter w(p);
            w.var(watched->id);
            hubsend(HM_LOBBYJOIN, p.getbuf(), p.length());
            return;
        }
        bool same = l && onlobbymap(*l) && (l->host != hubmyid || !strcmp(l->kind, kind));
        if(same) return;
        if(l && l->host == hubmyid) mapmessage(HM_LOBBYMAP, runmap(), runplaymode());
        else mapmessage(HM_LOBBYCREATE, runmap(), runplaymode());
    }

    static void lobbychanged(const hublobby &before, const hublobby &now, bool wasmine)
    {
        bool mine = hasmember(now, hubmyid);
        if(!mine || now.host == hubmyid) return;
        if(wasmine && !strcmp(before.map, now.map) && before.mode == now.mode) return;
        if(onlobbymap(now)) return;
        if(!now.map[0]) return;
        bool running = false;
        runtimerticks(running);
        if(running) conoutf("\f2%s picked %s (%s): you follow when this run ends", playername(now.host), runlabel(now.map), kindormode(now.kind, now.mode));
        followpending = true;
    }

    static void lobbyloadupdate()
    {
        if(!lobbyloadpending || remote) return;
        hublobby *l = findlobby(lobbyloadpending);
        lobbyloadpending = 0;
        if(l && hasmember(*l, hubmyid) && l->map[0] && !spectating()) loadlobbymap(*l, true);
    }

    // follows the host's map once the player's run has been over for FOLLOWDELAY
    static void followupdate()
    {
        bool running = false;
        runtimerticks(running);
        if(running) lastrunning = totalmillis;
        if(!followpending || inputreplayactive() || spectating()) return;
        hublobby *l = memberlobby();
        if(!l || l->host == hubmyid || !l->map[0] || remote || onlobbymap(*l)) { followpending = false; return; }
        if(running || totalmillis - lastrunning < FOLLOWDELAY) return;
        followpending = false;
        conoutf("\f2following %s to %s (%s)", playername(l->host), runlabel(l->map), kindormode(l->kind, l->mode));
        loadlobbymap(*l);
    }

    // tells the hub when the player has stopped playing runs for a while (the menu, a replay, a
    // demo), so that its spectators wait instead of watching the last one; map loads stop the view
    // only briefly
    static void sendviewend()
    {
        static bool sent = true;
        static int stoppedat = 0;
        if(hubviewing() && hubstreaming()) { sent = false; stoppedat = 0; return; }
        if(sent) return;
        if(!stoppedat) { stoppedat = totalmillis; return; }
        if(totalmillis - stoppedat < VIEWENDMILLIS) return;
        if(hubsend(HM_VIEWEND, NULL, 0)) sent = true;
    }

    // the run timer for the lobby's scoreboard
    static void sendruntime()
    {
        static bool sentrunning = false;
        static int sentat = 0;
        static uint sentlobby = 0;
        hublobby *l = mylobby();
        if(!l || !hasmember(*l, hubmyid) || inputreplayactive() || spectating()) { sentlobby = 0; return; }
        bool running = false;
        int ms = runtimerticks(running)*SIMTICK;
        if(l->id == sentlobby && running == sentrunning && (!running || totalmillis - sentat < 1000)) return;
        vector<uchar> p;
        sbr2::byteswriter w(p);
        w.var(running ? 1 : 0);
        w.var(max(ms, 0));
        if(!hubsend(HM_RUNTIME, p.getbuf(), p.length())) return;
        sentrunning = running;
        sentat = totalmillis;
        sentlobby = l->id;
    }

    // "joined the lobby" and the like, as a game server prints them, for the lobby one is in
    static void lobbycomings(const hublobby &before, const hublobby &now)
    {
        bool mine = hasmember(before, hubmyid) || hasspec(before, hubmyid);
        if(!mine || !(hasmember(now, hubmyid) || hasspec(now, hubmyid))) return;
        loopv(now.members) if(now.members[i] != hubmyid && !hasmember(before, now.members[i]) && !hasspec(before, now.members[i]))
        {
            conoutf(quiettype(CON_INFO), "\f1[lobby] \f0%s\f2 joined the lobby", playername(now.members[i]));
            addchatline(HUBCHAT_LOBBY, "\f0%s\f7 joined the lobby", playername(now.members[i]));
        }
        loopv(now.specs) if(now.specs[i] != hubmyid && !hasspec(before, now.specs[i]))
        {
            uint t = now.watched[i];
            if(t == hubmyid) conoutf(quiettype(CON_INFO), "\f1[lobby] \f0%s\f2 is spectating you", playername(now.specs[i]));
            else conoutf(quiettype(CON_INFO), "\f1[lobby] \f0%s\f2 is spectating %s", playername(now.specs[i]), playername(t));
        }
        loopv(before.members) if(before.members[i] != hubmyid && !hasmember(now, before.members[i]) && !hasspec(now, before.members[i]))
        {
            conoutf(quiettype(CON_INFO), "\f1[lobby] \f0%s\f2 left the lobby", playername(before.members[i]));
            addchatline(HUBCHAT_LOBBY, "\f0%s\f7 left the lobby", playername(before.members[i]));
        }
        loopv(before.specs) if(before.specs[i] != hubmyid && !hasspec(now, before.specs[i]))
            conoutf(quiettype(CON_INFO), "\f1[lobby] \f0%s\f2 %s", playername(before.specs[i]), hasmember(now, before.specs[i]) ? "joined the lobby" : "stopped spectating");
    }

    static void askboard(const char *map, int mode, const char *kind)
    {
        vector<uchar> p;
        sbr2::byteswriter w(p);
        puttext(w, map);
        w.svar(mode);
        w.str(kind);
        if(!hubsend(HM_BOARD, p.getbuf(), p.length())) return;
        copystring(boardaskedmap, map);
        copystring(boardaskedkind, kind);
        boardaskedmode = mode;
        boardaskedat = totalmillis;
    }

    // The board of the run being played: asked for whenever that changes, again a while after a
    // result on it was announced (a hub may answer from boards built before the result), and
    // every BOARDREFRESH outside a run.
    static void boardupdate()
    {
        const char *kind = runkind();
        if(!kind[0] || remote) return;
        bool same = !strcmp(boardaskedmap, runmap()) && boardaskedmode == runmode() && !strcmp(boardaskedkind, kind);
        bool running = false;
        runtimerticks(running);
        if(same && boardreaskat && totalmillis - boardreaskat >= 0) boardreaskat = 0;
        else if(same && (running || totalmillis - boardaskedat < BOARDREFRESH)) return;
        askboard(runmap(), runmode(), kind);
    }

    static bool isboard(const hubboard &b, const char *map, int mode, const char *kind) { return b.have && !strcmp(b.map, map) && b.mode == mode && !strcmp(b.kind, kind); }

    // the board the menus show (hubboard), asked for again after a result on it like the run's
    static void askview()
    {
        if(!viewmap[0] || !hubready()) return;
        vector<uchar> p;
        sbr2::byteswriter w(p);
        puttext(w, viewmap);
        w.svar(viewmode);
        w.str(viewkind);
        hubsend(HM_BOARD, p.getbuf(), p.length());
    }

    static void viewupdate()
    {
        if(viewreaskat && totalmillis - viewreaskat >= 0) { viewreaskat = 0; askview(); }
    }

    // row i of the witnessed board of the run being played: false past its end or while not known
    bool hubboardrow(int i, int &rank, int &ms, const char *&name)
    {
        if(!hubhost[0] || remote || !isboard(curboard, runmap(), runmode(), runkind()) || !curboard.rows.inrange(i)) return false;
        rank = curboard.rows[i].rank;
        ms = curboard.rows[i].ms;
        name = curboard.rows[i].name;
        return true;
    }

    // the player's own place on that board: false when not on it or while it isn't known
    // the legacy record against the witnessed #1: "-0.518" (faster), "+0.120", or "" without both
    static const char *legacydiff(const hubboard &b)
    {
        if(!b.legacyms || b.rows.empty() || b.rows[0].rank != 1) return "";
        return signedgap(b.legacyms - b.rows[0].ms);
    }
    const char *hubboardlegacydiff()
    {
        if(!hubhost[0] || remote || !isboard(curboard, runmap(), runmode(), runkind())) return "";
        return legacydiff(curboard);
    }
    bool hubboardlegacy(int &ms, const char *&name, const char *&source, bool &lagrun)
    {
        if(!hubhost[0] || remote || !isboard(curboard, runmap(), runmode(), runkind()) || !curboard.legacyms) return false;
        ms = curboard.legacyms;
        name = curboard.legacyname;
        source = curboard.legacysource;
        lagrun = curboard.legacylagrun;
        return true;
    }
    bool hubboardmine(int &rank, int &ms)
    {
        if(!hubhost[0] || remote || !isboard(curboard, runmap(), runmode(), runkind()) || !curboard.myrank) return false;
        rank = curboard.myrank;
        ms = curboard.myms;
        return true;
    }

    // "#1 0:07.656 name" for the HUD, while the board of the run being played is known
    const char *hubboardhud()
    {
        static string buf;
        if(!hubhost[0] || remote || !isboard(curboard, runmap(), runmode(), runkind()) || curboard.rows.empty()) return NULL;
        formatstring(buf, "#1 %s %s", formatruntime(curboard.rows[0].ms), curboard.rows[0].name);
        return buf;
    }

    static void hubmessages()
    {
        int type;
        vector<uchar> p;
        while(hubreceive(type, p))
        {
            sbr2::bytesreader r(p.getbuf(), p.length());
            switch(type)
            {
                case -1:
                    hubreset();
                    copystring(hubaskedname, ownname());
                    hubsendtext(HM_HELLO, ownname());
                    break;
                case HM_WELCOME:
                {
                    uint id = uint(r.var());
                    string name = "", why = "";
                    gettext(r, name, sizeof(name));
                    gettext(r, why, sizeof(why));
                    if(!r.ok) break;
                    // a new hub session: only this hub's server list counts, none if it sends none
                    hubservers.setsize(0);
                    hubmyid = id;
                    copystring(hubrefusal, why);
                    if(strcmp(name, hubmyname) && name[0]) { conoutf("\f0hub: you are %s", name); autolobbydue = true; }
                    copystring(hubmyname, name);
                    if(why[0]) conoutf(CON_ERROR, "hub: %s", why);
                    else if(!name[0]) conoutf(CON_ERROR, "hub: pick a name to chat and join lobbies");
                    if(!hubwelcomed) hubwelcomedat = totalmillis;
                    hubwelcomed = true;
                    break;
                }
                case HM_WITNESS:
                {
                    string host = "";
                    r.str(host, sizeof(host));
                    int port = int(r.var());
                    uchar keys[64];
                    r.bytes(keys, 64);
                    if(r.ok && host[0]) witnessfromhub(host, port, keys, keys + 32);
                    break;
                }
                case HM_PLAYER:
                {
                    hubplayer q;
                    q.id = uint(r.var());
                    q.running = false;
                    q.ms = q.statat = 0;
                    q.best = q.pb = -1;
                    gettext(r, q.name, sizeof(q.name));
                    q.state = int(r.var());
                    gettext(r, q.map, sizeof(q.map));
                    q.mode = int(r.svar());
                    q.lobby = uint(r.var());
                    gettext(r, q.kind, sizeof(q.kind));
                    q.away = r.left() ? int(r.var()) : 0;
                    q.server[0] = q.serverhost[0] = '\0';
                    q.serverport = q.servercn = 0;
                    if(r.left())
                    {
                        gettext(r, q.server, sizeof(q.server));
                        gettext(r, q.serverhost, sizeof(q.serverhost));
                        q.serverport = int(r.var());
                        q.servercn = int(r.svar());
                    }
                    if(!r.ok) break;
                    hubplayer *old = findplayer(q.id);
                    // a player's numbers belong to its lobby; a new lobby sends its own
                    if(old && old->lobby == q.lobby)
                    {
                        q.running = old->running; q.ms = old->ms; q.best = old->best; q.pb = old->pb; q.statat = old->statat;
                        *old = q;
                    }
                    else if(old)
                    {
                        *old = q;
                    }
                    else
                    {
                        hubplayers.add(q);
                        if(hublisted && q.id != hubmyid && q.name[0])
                        {
                            conoutf(quiettype(CON_INFO), "\f1[hub] \f0%s\f2 joined the hub", q.name);
                            addchatline(HUBCHAT_GLOBAL, "\f0%s\f7 joined", q.name);
                        }
                    }
                    if(q.id == spectatingid() && q.name[0]) spectaterename(q.name);
                    break;
                }
                case HM_GONE:
                {
                    uint id = uint(r.var());
                    loopv(hubplayers) if(hubplayers[i].id == id)
                    {
                        if(hublisted && hubplayers[i].name[0])
                        {
                            conoutf(quiettype(CON_INFO), "\f1[hub] \f0%s\f2 left the hub", hubplayers[i].name);
                            addchatline(HUBCHAT_GLOBAL, "\f0%s\f7 left", hubplayers[i].name);
                        }
                        hubplayers.remove(i);
                        break;
                    }
                    break;
                }
                case HM_LOBBY:
                {
                    hublobby l;
                    l.id = uint(r.var());
                    l.host = uint(r.var());
                    gettext(r, l.map, sizeof(l.map));
                    l.mode = int(r.svar());
                    int n = int(r.var());
                    for(int i = 0; i < n && r.ok && i < 256; i++) l.members.add(uint(r.var()));
                    gettext(r, l.kind, sizeof(l.kind));
                    if(r.left()) { int n = int(r.var()); for(int i = 0; i < n && r.ok && i < 256; i++) { l.specs.add(uint(r.var())); l.watched.add(uint(r.var())); } }
                    if(!r.ok) break;
                    hublobby *old = findlobby(l.id);
                    bool wasmine = old && hasmember(*old, hubmyid);
                    if(old && hubwelcomed) lobbycomings(*old, l);
                    if(hubwelcomed && playalonglobby != l.id) lobbychanged(old ? *old : l, l, wasmine);
                    if(playalonglobby == l.id && hasmember(l, hubmyid))
                    {
                        playalonglobby = 0;
                        if(l.map[0] && remote) lobbyloadpending = l.id;
                        else if(l.map[0]) loadlobbymap(l, playalongreload);
                        playalongreload = false;
                    }
                    if(old) { old->host = l.host; old->mode = l.mode; copystring(old->map, l.map); copystring(old->kind, l.kind); old->members.setsize(0); old->members.put(l.members.getbuf(), l.members.length()); old->specs.setsize(0); old->specs.put(l.specs.getbuf(), l.specs.length()); old->watched.setsize(0); old->watched.put(l.watched.getbuf(), l.watched.length()); }
                    else
                    {
                        hublobby &added = hublobbies.add();
                        added.id = l.id; added.host = l.host; added.mode = l.mode; copystring(added.map, l.map); copystring(added.kind, l.kind);
                        added.members.put(l.members.getbuf(), l.members.length());
                        added.specs.put(l.specs.getbuf(), l.specs.length());
                        added.watched.put(l.watched.getbuf(), l.watched.length());
                    }
                    break;
                }
                case HM_LOBBYGONE:
                {
                    uint id = uint(r.var());
                    loopv(hublobbies) if(hublobbies[i].id == id) { hublobbies.remove(i); break; }
                    break;
                }
                case HM_CHATFROM:
                {
                    int scope = int(r.var());
                    uint from = uint(r.var());
                    string name = "";
                    gettext(r, name, sizeof(name));
                    char text[1024] = "";
                    gettext(r, text, sizeof(text));
                    if(!r.ok) break;
                    addchatline(scope, "%s%s%s:\f7 %s", scope == HUBCHAT_DISCORD ? "\f1[discord] " : "", from == hubmyid ? "\f0" : "\f1", name, text);
                    conoutf(from != hubmyid ? quiettype(CON_CHAT) : CON_CHAT, "\f1[%s] %s:\f0 %s", scope == HUBCHAT_LOBBY ? "lobby" : scope == HUBCHAT_DISCORD ? "discord" : "global", name, text);
                    break;
                }
                case HM_FINISHED:
                {
                    r.var();
                    string name = "", map = "", kind = "";
                    gettext(r, name, sizeof(name));
                    gettext(r, map, sizeof(map));
                    int mode = int(r.svar());
                    gettext(r, kind, sizeof(kind));
                    int ms = int(r.var());
                    if(r.ok)
                    {
                        conoutf(renderquiettype(CON_GAMEINFO), "\f1[lobby] \f2%s finished %s (%s) in \f0%s", name, runlabel(map), kindormode(kind, mode), formatruntime(ms));
                        addchatline(HUBCHAT_LOBBY, "\f0%s\f7 finished %s (%s) in \f2%s", name, runlabel(map), kindormode(kind, mode), formatruntime(ms));
                    }
                    break;
                }
                case HM_POSFROM:
                {
                    uint id = uint(r.var());
                    ghostsample g;
                    g.tick = 0;
                    g.o.x = r.svar()/16.0f;
                    g.o.y = r.svar()/16.0f;
                    g.o.z = r.svar()/16.0f;
                    g.yaw = r.var()*360.0f/65536;
                    g.pitch = r.var()*180.0f/65535 - 90;
                    g.flags = int(r.var());
                    if(r.ok && id != hubmyid && findplayer(id)) lobbyghostsample(id, playername(id), g);
                    break;
                }
                case HM_SPECRUN:
                {
                    uint target = uint(r.var()), run = uint(r.var());
                    string map = "", kind = "";
                    gettext(r, map, sizeof(map));
                    int mode = int(r.svar());
                    gettext(r, kind, sizeof(kind));
                    bool chained = r.var() != 0;
                    if(r.ok && target == spectatingid()) spectaterun(run, map, mode, kind, chained);
                    break;
                }
                case HM_SPECDATA:
                {
                    uint run = uint(r.var());
                    int offset = int(r.var());
                    if(r.ok) spectatedata(run, offset, r.p, r.left());
                    break;
                }
                case HM_SPECWAIT:
                {
                    uint target = uint(r.var());
                    if(r.ok && target == spectatingid()) spectatewait();
                    break;
                }
                case HM_SPECEND:
                {
                    uint target = uint(r.var());
                    string why = "";
                    gettext(r, why, sizeof(why));
                    if(r.ok && target == spectatingid() && !spectateanother(why)) { spectateend(why); autolobbydue = true; }
                    break;
                }
                case HM_RESULT:
                {
                    string name = "", map = "", kind = "";
                    gettext(r, name, sizeof(name));
                    gettext(r, map, sizeof(map));
                    int mode = int(r.svar());
                    gettext(r, kind, sizeof(kind));
                    int ms = int(r.var());
                    bool record = r.var() != 0;
                    int beat = int(r.var()) - 1;
                    if(!r.ok) break;
                    string prev = "", legacyname = "", legacysource = "";
                    int rank = 0, legacyms = 0;
                    bool legacylagrun = false;
                    if(r.left())
                    {
                        gettext(r, prev, sizeof(prev));
                        rank = int(r.var());
                        if(r.var())
                        {
                            gettext(r, legacyname, sizeof(legacyname));
                            legacyms = int(r.var());
                            gettext(r, legacysource, sizeof(legacysource));
                            if(r.left()) legacylagrun = r.var() != 0;
                        }
                        if(!r.ok) { prev[0] = '\0'; rank = legacyms = 0; }
                    }
                    string board, time, details;
                    if(!strcmp(kind, "flagrun")) formatstring(board, "%s %s", map, server::modename(mode, "?"));
                    else if(!strcmp(kind, "race")) formatstring(board, "%s race", map);
                    else copystring(board, runlabel(map));
                    copystring(time, formatruntime(ms));
                    if(beat < 0) copystring(details, "first witnessed time");
                    else
                    {
                        formatstring(details, "%s%s\f4", ms < beat ? "\f0" : "\f3", signedgap(ms - beat));
                        if(record && prev[0]) { concatstring(details, ", prev "); concatstring(details, prev); }
                        else if(!record && rank) { defformatstring(place, ", #%d", rank); concatstring(details, place); }
                    }
                    conoutf(renderquiettype(CON_GAMEINFO), "%s  \f7%s  \f0%s  \f2%s  \f4(%s)", record ? "\f3NEW RECORD!!" : "\f2PB", board, name, time, details);
                    addchatline(record ? HUBCHAT_GLOBAL : HUBCHAT_LOBBY, "%s \f0%s\f7 %s on %s \f4(%s)", record ? "\f2[record]" : "\f2[pb]", name, time, board, details);
                    if(legacyms)
                    {
                        string legacytime;
                        copystring(legacytime, formatruntime(legacyms));
                        conoutf(renderquiettype(CON_GAMEINFO), "\f6LEGACY RECORD BEATEN!!  \f7%s  \f0%s  \f2%s  \f4(%s %s, %s%s, %s%s\f4)", board, name, time, legacyname, legacytime, legacysource, legacylagrun ? ", \f6lagrun\f4" : "",
                                ms < legacyms ? "\f0" : "\f3", signedgap(ms - legacyms));
                        addchatline(HUBCHAT_GLOBAL, "\f6[legacy beaten] \f0%s\f7 %s on %s \f4(%s %s)", name, time, board, legacyname, legacytime);
                        if(!donotdisturb) playsound(S_ITEMSPAWN);
                    }
                    else if(record && !donotdisturb) playsound(S_FLAGSCORE);
                    int bmode = boardmode(kind, mode);
                    if(isboard(curboard, map, bmode, kind))
                    {
                        askboard(map, bmode, kind);
                        boardreaskat = totalmillis + BOARDAFTERRESULT;
                    }
                    if(!strcmp(viewmap, map) && viewmode == bmode && !strcmp(viewkind, kind))
                    {
                        askview();
                        viewreaskat = totalmillis + BOARDAFTERRESULT;
                    }
                    break;
                }
                case HM_LOBBYSTAT:
                {
                    uint id = uint(r.var());
                    bool running = r.var() != 0;
                    int ms = int(r.var()), best = int(r.var()) - 1, pb = int(r.var()) - 1;
                    hubplayer *q = findplayer(id);
                    if(!r.ok || !q) break;
                    q->running = running; q->ms = ms; q->best = best; q->pb = pb; q->statat = totalmillis;
                    break;
                }
                case HM_BOARDROWS:
                {
                    hubboard b;
                    gettext(r, b.map, sizeof(b.map));
                    b.mode = int(r.svar());
                    gettext(r, b.kind, sizeof(b.kind));
                    int n = int(r.var());
                    for(int i = 0; i < n && r.ok && i < 100; i++)
                    {
                        boardrow &row = b.rows.add();
                        row.rank = int(r.var());
                        gettext(r, row.name, sizeof(row.name));
                        row.ms = int(r.var());
                        row.run = 0;
                    }
                    b.myrank = int(r.var());
                    b.myms = int(r.var());
                    loopv(b.rows) if(r.left()) b.rows[i].run = int(r.var());
                    if(r.left() && r.var())
                    {
                        gettext(r, b.legacyname, sizeof(b.legacyname));
                        b.legacyms = int(r.var());
                        gettext(r, b.legacysource, sizeof(b.legacysource));
                        if(r.left()) b.legacyfiles = int(r.var());
                        if(r.left()) b.legacylagrun = r.var() != 0;
                    }
                    if(!r.ok) break;
                    b.have = true;
                    if(!strcmp(b.map, boardaskedmap) && b.mode == boardaskedmode && !strcmp(b.kind, boardaskedkind)) curboard = b;
                    if(!strcmp(b.map, viewmap) && b.mode == viewmode && !strcmp(b.kind, viewkind)) viewboard = b;
                    break;
                }
                case HM_FLAGRUNMAPS:
                {
                    vector<char *> maps;
                    int n = int(r.var());
                    for(int i = 0; i < n && r.ok && i < 1000; i++)
                    {
                        string m;
                        gettext(r, m, sizeof(m));
                        maps.add(newstring(m));
                    }
                    if(!r.ok) { maps.deletearrays(); break; }
                    flagrunmaps.deletearrays();
                    loopv(maps) flagrunmaps.add(maps[i]);
                    break;
                }
                case HM_RACEMAPS:
                {
                    vector<char *> maps;
                    int n = int(r.var());
                    for(int i = 0; i < n && r.ok && i < 10000; i++)
                    {
                        string m;
                        gettext(r, m, sizeof(m));
                        maps.add(newstring(m));
                    }
                    if(!r.ok) { maps.deletearrays(); break; }
                    racemaps.deletearrays();
                    loopv(maps) racemaps.add(maps[i]);
                    racemapcrcs.setsize(0);
                    loopv(racemaps) loopj(2) racemapcrcs.add(r.left() ? uint(r.var()) : 0);
                    racethumbsizes.setsize(0);
                    localthumbsizes.setsize(0);
                    loopv(racemaps) racethumbsizes.add(r.left() ? int(r.var()) : 0);
                    if(!r.ok) { racemapcrcs.setsize(0); racethumbsizes.setsize(0); }
                    break;
                }
                case HM_SERVERS:
                {
                    vector<hubserver> list;
                    int n = int(r.var());
                    for(int i = 0; i < n && r.ok && i < 1000; i++)
                    {
                        hubserver &s = list.add();
                        gettext(r, s.host, sizeof(s.host));
                        int port = int(r.var());
                        gettext(r, s.label, sizeof(s.label));
                        s.ok = r.ok && port > 0 && port < 65536 && enet_address_set_host(&s.addr, s.host) >= 0;
                        s.addr.port = port;
                    }
                    if(r.ok) { hubservers.setsize(0); loopv(list) hubservers.add(list[i]); }
                    break;
                }
                case HM_THUMBDATA:
                {
                    string name;
                    gettext(r, name, sizeof(name));
                    if(r.ok) thumbdata(name, r.p, r.left());
                    break;
                }
                case HM_SHARESTATE:
                {
                    int state = int(r.var());
                    uint id = uint(r.var());
                    if(r.ok) sharestate(state, id);
                    break;
                }
                case HM_SHARED:
                {
                    sharedrow row;
                    if(getsharedrow(r, row)) sharedannounce(row);
                    break;
                }
                case HM_SHAREDROWS:
                {
                    vector<sharedrow> rows;
                    int n = int(r.var());
                    for(int i = 0; i < n && r.ok && i < 100; i++) getsharedrow(r, rows.add());
                    if(r.ok) sharedlisted(rows);
                    break;
                }
                case HM_SHAREDDATA:
                {
                    uint id = uint(r.var());
                    int size = int(r.var()), offset = int(r.var());
                    if(r.ok) shareddata(id, size, offset, r.p, r.left());
                    break;
                }
                case HM_REPLAYDATA:
                {
                    uint run = uint(r.var());
                    int size = int(r.var()), offset = int(r.var());
                    if(r.ok) replaydata(run, size, offset, r.p, r.left());
                    break;
                }
                case HM_LEGACYDATA:
                {
                    string map, kind;
                    gettext(r, map, sizeof(map));
                    int mode = int(r.svar());
                    gettext(r, kind, sizeof(kind));
                    int what = int(r.var()), size = int(r.var()), offset = int(r.var());
                    if(r.ok) legacydata(map, mode, what, size, offset, r.p, r.left());
                    break;
                }
                case HM_BOARDSUMMARYDATA:
                {
                    vector<boardsum> sums;
                    int n = int(r.var());
                    for(int i = 0; i < n && r.ok && i < 20000; i++)
                    {
                        boardsum &b = sums.add();
                        gettext(r, b.map, sizeof(b.map));
                        gettext(r, b.kind, sizeof(b.kind));
                        b.mode = int(r.svar());
                        b.recordms = int(r.var());
                        b.rank = int(r.var());
                        b.legacyms = int(r.var());
                    }
                    if(!r.ok) break;
                    boardsums.setsize(0);
                    boardsums.move(sums);
                    haveboardsums = true;
                    if(identexists("sb_scanmaps")) execute("sb_scanmaps");
                    break;
                }
                case HM_MAPDATA:
                {
                    char name[MAXSTRLEN] = "";
                    gettext(r, name, sizeof(name));
                    int role = int(r.var()), size = int(r.var()), offset = int(r.var());
                    if(r.ok) mapdata(name, role, size, offset, r.p, r.left());
                    break;
                }
                case HM_RELEASE:
                {
                    string tag = "";
                    char page[MAXSTRLEN] = "";
                    gettext(r, tag, sizeof(tag));
                    gettext(r, page, sizeof(page));
                    if(r.ok) releasenotice(tag, page);
                    break;
                }
                case HM_NOTICE:
                {
                    char text[1024] = "";
                    gettext(r, text, sizeof(text));
                    if(r.ok) conoutf("\f2hub: %s", text);
                    break;
                }
            }
        }
    }

    static void savehubkey(const char *addr, const uchar *key)
    {
        string hex;
        sbr2::tohex(key, 32, hex);
        setsvar("hubkey", hex);
        setsvar("hubkeyfor", addr);
    }

    // once a game, how many players the hub has and who, a few by name
    enum { HUBNAMESTOLD = 8 };
    static void tellonline()
    {
        hublisted = true;
        if(hubcounttold) return;
        hubcounttold = true;
        int n = 0;
        vector<char> names;
        loopv(hubplayers) if(hubplayers[i].name[0])
        {
            if(n < HUBNAMESTOLD)
            {
                if(names.length()) names.put(", ", 2);
                const char *name = hubplayers[i].id == hubmyid ? "you" : hubplayers[i].name;
                names.put(name, strlen(name));
            }
            n++;
        }
        names.add('\0');
        if(n > HUBNAMESTOLD) conoutf("\f1[hub] \f2%d players online: %s and %d more", n, names.getbuf(), n - HUBNAMESTOLD);
        else if(n > 1) conoutf("\f1[hub] \f2%d players online: %s", n, names.getbuf());
        else conoutf("\f1[hub] \f2nobody else is online");
    }

    // keeps the channel open while hubhost is set; mirrors witnessupdate's key handling
    void hubspectateafterleave();

    void hubupdate()
    {
        watchleaveupdate();
        if(mapdownloadversion && totalmillis - mapdownloadat > MAPVERSIONWAIT)
        {
            string hex;
            copystring(hex, mapdownload);
            mapdownloadend();
            mapversionarrived(hex, false);
        }
        defformatstring(addr, "%s:%d", hubhost, hubport);
        uchar key[32], learned[32];
        bool known = !strcmp(hubkeyfor, addr) && sbr2::fromhex(hubkey, key, 32);
        if(hublearnedkey(learned))
        {
            if(hubasking || !known)
            {
                savehubkey(addr, learned);
                conoutf("\f0hub key saved for %s", addr);
                known = sbr2::fromhex(hubkey, key, 32);
                hubretry = totalmillis;
            }
            else if(memcmp(learned, key, 32))
            {
                hubkeychanged = true;
                copystring(hubchangedat, addr);
                memcpy(hubnewkey, learned, 32);
                conoutf(CON_ERROR, "the hub at %s shows a different key than the one saved: check it in the speedrun menu (hub tab)", addr);
            }
            hubasking = hubchecking = false;
        }
        if(hubkeychanged && strcmp(hubchangedat, addr)) hubkeychanged = false;
        const char *target = hubhost[0] && !hubkeychanged ? addr : "";
        int state = hubstate();
        if(strcmp(target, hubtarget))
        {
            copystring(hubtarget, target);
            hubconnect("", hubport, NULL, SPEEDBRATEN_CLIENT);
            hubreset();
            hubasking = hubchecking = false;
            hubretry = totalmillis;
            state = hubstate();
        }
        const char *why = huberror();
        bool refused = state == WITNESS_CLOSED && known && !hubchecking && (!strncmp(why, "handshake refused", 17) || strstr(why, "during the handshake"));
        if(state == WITNESS_CLOSED && hublaststate != WITNESS_CLOSED && hubtarget[0] && !refused && !hubchecking)
        {
            if(hublaststate == WITNESS_OPEN) conoutf(CON_ERROR, "lost the connection to the hub: %s", why);
            else if(!hubreported) conoutf(CON_ERROR, "can't reach the hub at %s: %s", addr, why);
            hubreported = true;
            hubreset();
        }
        if(state == WITNESS_OPEN) hubreported = false;
        hublaststate = state;
        if(hubtarget[0] && (state == WITNESS_IDLE || state == WITNESS_CLOSED) && (totalmillis - hubretry >= 0 || refused))
        {
            if(!known || refused)
            {
                hubasking = !known;
                hubchecking = known;
                hubconnect(hubhost, hubport, NULL, SPEEDBRATEN_CLIENT);
            }
            else hubconnect(hubhost, hubport, key, SPEEDBRATEN_CLIENT);
            hubretry = totalmillis + HUBRETRY;
        }
        hubmessages();
        if(hubstate() == WITNESS_OPEN && hubwelcomed)
        {
            if(!hublisted && totalmillis - hubwelcomedat >= HUBLISTED) tellonline();
            if(strcmp(ownname(), hubaskedname))
            {
                copystring(hubaskedname, ownname());
                hubsendtext(HM_SETNAME, ownname());
            }
            if(spectating() && ongameserver()) hubspectateleave();
            hubspectateafterleave();
            sendviewend();
            sendstatus();
            sendserver();
            serverspecupdate();
            sendaway();
            askthumbs();
            autolobby();
            lobbyloadupdate();
            followupdate();
            sendpos();
            sendruntime();
            shareupdate();
            boardupdate();
            viewupdate();
            spectatefollowup();
            spectateupdate();
        }
    }

    static bool hubready() { return hubstate() == WITNESS_OPEN && hubwelcomed; }

    static bool betterbest(const hubplayer *a, const hubplayer *b)
    {
        if((a->best < 0) != (b->best < 0)) return b->best < 0;
        return a->best < b->best;
    }

    // the best finished run of each category since the game started, for the local scoreboard
    struct sessionbest { string map, kind; int mode, ms; };
    static vector<sessionbest> sessionbests;

    static sessionbest *findsessionbest(const char *map, const char *kind, int mode)
    {
        loopv(sessionbests) if(sessionbests[i].mode == mode && !strcmp(sessionbests[i].map, map) && !strcmp(sessionbests[i].kind, kind)) return &sessionbests[i];
        return NULL;
    }

    static void notesessionbest(int runtime)
    {
        if(inputreplayactive() || !runkind()[0]) return;
        sessionbest *b = findsessionbest(runmap(), runkind(), runmode());
        if(!b)
        {
            b = &sessionbests.add();
            copystring(b->map, runmap());
            copystring(b->kind, runkind());
            b->mode = runmode();
            b->ms = runtime;
        }
        else b->ms = min(b->ms, runtime);
    }

    // "effic ctf flagrun on dust2", "race on nadefly", or a campaign's or map's name
    static const char *localboardtitle()
    {
        static string buf;
        const char *kind = runkind();
        if(!strcmp(kind, "flagrun")) formatstring(buf, "%s flagrun on %s", server::modename(runmode(), "?"), runmap());
        else if(!strcmp(kind, "race")) formatstring(buf, "race on %s", runmap());
        else copystring(buf, runlabel(runmap()));
        return buf;
    }

    // TAB in a run away from a lobby: the lobby's columns with the player alone
    // the statistics of the run being played's category, looked up again when it or they change
    static const runsummary &currentsummary()
    {
        static runsummary summary;
        static string summarykey = "";
        const char *statskind = runtimerkindname();
        if(!statskind) { summary = runsummary(); summarykey[0] = '\0'; return summary; }
        bool segmented = inputsplicecount() > 0;
        defformatstring(key, "%s %s %d %d %d", runmap(), statskind, runmode(), segmented ? 1 : 0, statsversion());
        if(strcmp(key, summarykey))
        {
            copystring(summarykey, key);
            statsrunsummary(runmap(), statskind, runmode(), segmented, summary);
        }
        return summary;
    }

    // TAB's table of one's own numbers on the map being played, under the players: finished runs of
    // attempts, the last run and the average of the last 10, then the place on its board and the
    // board's record
    static void scoreboardstats(g3d_gui &g)
    {
        extern int runtimerpbcolour;
        if(!runtimerkindname()) return;
        const runsummary &s = currentsummary();
        bool board = curboard.have && isboard(curboard, runmap(), runmode(), runkind());
        #define statcolumn(title, b) { g.pushlist(); g.text(title, COL_GRAY); b; g.poplist(); g.space(2); }
        g.space(.75f);
        g.pushlist();
        statcolumn("runs", g.textf("%d\f4/\f7%d", COL_WHITE, NULL, s.finished, s.attempts));
        statcolumn("last", g.text(s.last >= 0 ? formatruntime(s.last) : "-", s.last >= 0 && s.last == s.pb ? runtimerpbcolour : COL_WHITE));
        statcolumn("avg 10", g.text(s.avg10 >= 0 ? formatruntime(s.avg10) : "-", COL_WHITE));
        if(board)
        {
            static const int medals[3] = { 0xFFD700, 0xC0C0C0, 0xCD7F32 };
            int rank = curboard.myrank;
            string place;
            if(rank) formatstring(place, "#%d", rank);
            else copystring(place, "-");
            statcolumn("board", g.text(place, rank >= 1 && rank <= 3 ? medals[rank-1] : rank ? COL_WHITE : COL_GRAY));
            if(curboard.rows.length() && curboard.rows[0].rank == 1)
            {
                g.pushlist();
                g.text("record", COL_GRAY);
                g.pushlist();
                g.text(formatruntime(curboard.rows[0].ms), COL_YELLOW);
                g.space(1);
                g.text(curboard.rows[0].name, COL_WHITE);
                g.poplist();
                g.poplist();
            }
        }
        g.poplist();
        #undef statcolumn
    }

    static bool localscoreboard(g3d_gui &g)
    {
        const char *kind = runkind(), *statskind = runtimerkindname();
        if(!kind[0] || !statskind) return false;
        const runsummary &summary = currentsummary();
        const sessionbest *best = findsessionbest(runmap(), kind, runmode());
        bool running = false;
        int ms = runtimerticks(running)*SIMTICK;
        extern int highlightscore;
        int colour = highlightscore ? COL_YELLOW : COL_WHITE;
        #define rightjustified(b) { g.pushlist(); g.spring(); b; g.poplist(); }

        g.space(.25f);
        g.titlef("%s", COL_WHITE, NULL, localboardtitle());
        g.space(.75f);
        g.pushlist();
        g.pushlist(); g.text("name", COL_GRAY); g.text(player1->name, colour); g.poplist();
        g.space(2);
        g.pushlist(); g.text("map", COL_GRAY); g.text(runlabel(runmap()), colour); g.poplist();
        g.space(2);
        g.pushlist();
        g.strut(6);
        rightjustified(g.text("time", COL_GRAY));
        rightjustified(g.text(running || ms > 0 ? formatruntime(ms) : "-", running ? colour : COL_GRAY));
        g.poplist();
        g.space(2);
        g.pushlist();
        g.strut(6);
        rightjustified(g.text("session", COL_GRAY));
        rightjustified(g.text(best ? formatruntime(best->ms) : "-", colour));
        g.poplist();
        g.space(2);
        g.pushlist();
        g.strut(6);
        rightjustified(g.text("PB", COL_GRAY));
        rightjustified(g.text(summary.pb >= 0 ? formatruntime(summary.pb) : "-", colour));
        g.poplist();
        g.poplist();
        scoreboardstats(g);
        g.space(.25f);
        #undef rightjustified
        return true;
    }

    // TAB while in a lobby: its players with their run numbers, then its spectators; in a run
    // outside one, the same for the player alone
    bool hubscoreboard(g3d_gui &g)
    {
        if(remote) return false;
        hublobby *l = hubready() ? mylobby() : NULL;
        if(!l) return localscoreboard(g);
        extern int highlightscore;
        vector<hubplayer *> rows;
        loopv(l->members) if(hubplayer *p = findplayer(l->members[i])) rows.add(p);
        rows.sort(betterbest);

        g.space(.25f);
        g.titlef("%s's lobby", COL_WHITE, NULL, playername(l->host));
        g.pushlist();
        g.spring();
        g.text(kindormode(l->kind, l->mode), COL_WHITE);
        g.space(3);
        g.text(runlabel(l->map), COL_WHITE);
        g.spring();
        g.poplist();
        g.space(.75f);

        #define rowcolor(p) (p->id == hubmyid && highlightscore ? COL_YELLOW : COL_WHITE)
        #define rightjustified(b) { g.pushlist(); g.spring(); b; g.poplist(); }
        g.pushlist();

        g.pushlist();
        g.text("name", COL_GRAY);
        loopv(rows)
        {
            const hubplayer *p = rows[i];
            g.pushlist();
            g.text(p->name, p->id == l->host ? COL_MASTER : rowcolor(p));
            if(p->away & (AWAY_DND|AWAY_AFK)) g.textf(" %s", COL_GRAY, NULL, p->away & AWAY_DND ? "dnd" : "afk");
            g.poplist();
        }
        g.poplist();

        g.space(2);
        g.pushlist();
        g.text("map", COL_GRAY);
        loopv(rows)
        {
            const hubplayer *p = rows[i];
            bool menu = p->state == HUBSTATE_MENU || !p->map[0];
            g.text(menu ? "menu" : runlabel(p->map), menu || strcmp(p->map, l->map) ? COL_GRAY : rowcolor(p));
        }
        g.poplist();

        g.space(2);
        g.pushlist();
        g.strut(6);
        rightjustified(g.text("time", COL_GRAY));
        loopv(rows)
        {
            hubplayer *p = rows[i];
            bool running = p->running;
            int ms = p->ms;
            if(p->id == hubmyid && !spectating()) ms = runtimerticks(running)*SIMTICK;
            else if(running) ms += totalmillis - p->statat;
            if(running || ms > 0) rightjustified(g.text(formatruntime(ms), running ? rowcolor(p) : COL_GRAY))
            else rightjustified(g.text("-", COL_GRAY))
        }
        g.poplist();

        g.space(2);
        g.pushlist();
        g.strut(6);
        rightjustified(g.text("session", COL_GRAY));
        loopv(rows) rightjustified(g.text(rows[i]->best >= 0 ? formatruntime(rows[i]->best) : "-", rowcolor(rows[i])));
        g.poplist();

        g.space(2);
        g.pushlist();
        g.strut(6);
        rightjustified(g.text("PB", COL_GRAY));
        loopv(rows) rightjustified(g.text(rows[i]->pb >= 0 ? formatruntime(rows[i]->pb) : "-", rowcolor(rows[i])));
        g.poplist();

        g.poplist();

        extern int showspectators;
        if(showspectators && l->specs.length())
        {
            g.space(.75f);
            g.textf("%d spectator%s", COL_GRAY, NULL, l->specs.length(), l->specs.length() != 1 ? "s" : "");
            loopv(l->specs)
            {
                if((i%3) == 0) { g.pushlist(); g.text("", COL_WHITE, 0); }
                hubplayer *p = findplayer(l->specs[i]);
                if(p) g.text(p->name, rowcolor(p));
                if(i+1 < l->specs.length() && (i+1)%3) g.space(1);
                else g.poplist();
            }
        }
        #undef rowcolor
        #undef rightjustified
        scoreboardstats(g);
        g.space(.25f);
        return true;
    }

    // the game being played goes to the hub for spectators: on a run map, not a replay
    bool hubstreaming() { return hubready() && !remote && !lifesession && !inputreplayactive() && runkind()[0]; }

    static void sendchat(int scope, const char *text)
    {
        vector<uchar> p;
        sbr2::byteswriter w(p);
        w.var(scope);
        puttext(w, text);
        hubsend(HM_CHAT, p.getbuf(), p.length());
    }

    // say and sayteam away from a game server: say talks to everyone on the hub, sayteam to the lobby
    bool hubchat(const char *text, bool lobby)
    {
        if(!hubready() || !hubmyname[0]) return false;
        if(lobby && !mylobby()) { conoutf(CON_ERROR, "not in a lobby: say talks to everyone"); return true; }
        sendchat(lobby ? HUBCHAT_LOBBY : HUBCHAT_GLOBAL, text);
        return true;
    }

    void hubrunfinished(int runtime)
    {
        notesessionbest(max(runtime, 0));
        if(!hubready() || !memberlobby() || spectating() || inputreplayactive()) return;
        vector<uchar> p;
        sbr2::byteswriter w(p);
        puttext(w, runmap());
        w.svar(runplaymode());
        w.str(runkind());
        w.var(max(runtime, 0));
        hubsend(HM_FINISH, p.getbuf(), p.length());
    }

    ICOMMAND(hubsay, "C", (char *text), { if(hubready()) sendchat(HUBCHAT_GLOBAL, text); else conoutf(CON_ERROR, "not connected to the hub"); });
    ICOMMAND(hublobbysay, "C", (char *text), { if(hubready()) sendchat(HUBCHAT_LOBBY, text); else conoutf(CON_ERROR, "not connected to the hub"); });

    ICOMMAND(hubstatus, "", (),
    {
        int state = hubstate();
        if(!hubhost[0]) result("off");
        else if(hubkeychanged) result("the hub shows a different key");
        else if(hubasking && state == WITNESS_CONNECTING) result("asking for the hub's key");
        else if(state == WITNESS_OPEN) result("connected");
        else if(state == WITNESS_CONNECTING) result("connecting");
        else if(state == WITNESS_CLOSED) { defformatstring(why, "not connected: %s", huberror()); result(why); }
        else result("not connected");
    });
    ICOMMAND(hubstatuscolour, "", (),
    {
        int state = hubstate();
        result(!hubhost[0] ? "\f4" : hubkeychanged || state == WITNESS_CLOSED ? "\f3" : state == WITNESS_OPEN ? "\f0" : state == WITNESS_CONNECTING ? "\f2" : "\f4");
    });
    ICOMMAND(hubkeychanged, "", (), intret(hubkeychanged ? 1 : 0));
    ICOMMAND(hubnewkey, "", (), { string hex = ""; if(hubkeychanged) sbr2::tohex(hubnewkey, 32, hex); result(hex); });
    ICOMMAND(hubtrustnewkey, "", (),
    {
        if(!hubkeychanged) return;
        defformatstring(addr, "%s:%d", hubhost, hubport);
        savehubkey(addr, hubnewkey);
        hubkeychanged = false;
        conoutf("\f0hub key saved for %s", addr);
    });
    ICOMMAND(hubforgetkey, "", (),
    {
        setsvar("hubkey", "");
        setsvar("hubkeyfor", "");
        hubkeychanged = false;
        hubtarget[0] = '\0';
    });

    ICOMMAND(hubname, "", (), result(hubmyname));
    ICOMMAND(hubnamerefusal, "", (), result(hubrefusal));
    ICOMMAND(hubmyid, "", (), intret(int(hubmyid)));
    ICOMMAND(hubplayers, "", (),
    {
        vector<char> buf;
        loopv(hubplayers) if(hubplayers[i].name[0])
        {
            defformatstring(id, "%s%u", buf.length() ? " " : "", hubplayers[i].id);
            buf.put(id, strlen(id));
        }
        buf.add('\0');
        result(buf.getbuf());
    });
    ICOMMAND(hubplayer, "is", (int *id, char *field),
    {
        hubplayer *p = findplayer(uint(*id));
        if(!p) { result(""); return; }
        if(!strcmp(field, "name")) result(p->name);
        else if(!strcmp(field, "map")) result(p->map);
        else if(!strcmp(field, "mode")) result(server::modename(p->mode, ""));
        else if(!strcmp(field, "kind")) result(p->kind);
        else if(!strcmp(field, "away")) result(p->away & AWAY_DND ? "dnd" : p->away & AWAY_AFK ? "afk" : "");
        else if(!strcmp(field, "lobby")) intret(int(p->lobby));
        else if(!strcmp(field, "playing")) intret(p->state != HUBSTATE_MENU ? 1 : 0);
        else if(!strcmp(field, "server")) result(p->server);
        else if(!strcmp(field, "lobbysize")) { hublobby *l = findlobby(p->lobby); intret(l ? l->members.length() : 0); }
        else if(!strcmp(field, "following")) { hublobby *l = findlobby(p->lobby); result(l && l->host != p->id ? playername(l->host) : ""); }
        else result("");
    });
    void hubcardlist(vector<hubcardinfo> &out)
    {
        hublobby *mine = memberlobby();
        bool watching = spectatingname()[0] != '\0';
        loopv(hubplayers) if(hubplayers[i].name[0])
        {
            hubplayer *p = &hubplayers[i];
            hublobby *l = findlobby(p->lobby);
            hubcardinfo &c = out.add();
            c.id = p->id;
            c.name = p->name;
            c.map = p->map;
            c.kind = p->kind;
            c.mode = server::modename(p->mode, "");
            c.server = p->server;
            c.following = l && l->host != p->id ? playername(l->host) : "";
            c.lobbysize = l ? l->members.length() : 0;
            c.me = p->id == hubmyid;
            c.inmylobby = mine && l == mine && !c.me;
            c.playing = p->state != HUBSTATE_MENU;
            c.replay = c.playing && !strcmp(p->kind, "replay");
            c.away = p->away;
            c.running = p->running;
            c.ms = p->ms;
            if(c.replay) { c.running = false; c.ms = 0; }
            else if(c.me && !spectating()) c.ms = runtimerticks(c.running)*SIMTICK;
            else if(c.running) c.ms += totalmillis - p->statat;
            c.best = p->best;
            c.pb = p->pb;
            c.canplayalong = p->lobby && !c.me && (!mine || p->lobby != mine->id || watching);
            c.canspectate = c.playing && !c.replay && !c.me;
        }
    }
    bool hubinlobby() { return mylobby() != NULL; }
    bool hubconnected() { return hubhost[0] && hubstate() == WITNESS_OPEN; }

    ICOMMAND(hublobbies, "", (),
    {
        vector<char> buf;
        loopv(hublobbies)
        {
            defformatstring(id, "%s%u", buf.length() ? " " : "", hublobbies[i].id);
            buf.put(id, strlen(id));
        }
        buf.add('\0');
        result(buf.getbuf());
    });
    ICOMMAND(hublobby, "is", (int *id, char *field),
    {
        hublobby *l = findlobby(uint(*id));
        if(!l) { result(""); return; }
        if(!strcmp(field, "host")) result(playername(l->host));
        else if(!strcmp(field, "map")) result(runlabel(l->map));
        else if(!strcmp(field, "mode")) result(server::modename(l->mode, ""));
        else if(!strcmp(field, "kind")) result(l->kind);
        else if(!strcmp(field, "count")) intret(l->members.length());
        else if(!strcmp(field, "members") || !strcmp(field, "spectators"))
        {
            const vector<uint> &ids = field[0] == 'm' ? l->members : l->specs;
            vector<char> buf;
            loopvj(ids)
            {
                const char *n = playername(ids[j]);
                if(buf.length()) buf.put(", ", 2);
                buf.put(n, strlen(n));
            }
            buf.add('\0');
            result(buf.getbuf());
        }
        else result("");
    });
    // hubboard [map mode kind]: asks for a leaderboard; without arguments the run being played's
    // hubboard [map mode kind]: asks for a board for the menus, by default the run being played's
    ICOMMAND(hubboard, "sis", (char *map, int *mode, char *kind),
    {
        if(map[0]) { copystring(viewmap, map); viewmode = *mode; copystring(viewkind, kind); }
        else if(runkind()[0]) { copystring(viewmap, runmap()); viewmode = runmode(); copystring(viewkind, runkind()); }
        else return;
        if(isboard(curboard, viewmap, viewmode, viewkind)) viewboard = curboard;
        else if(!isboard(viewboard, viewmap, viewmode, viewkind)) viewboard = hubboard();
        askview();
    });
    // the kinds of board a map has: "campaign", "flagrun" or "race", or "flagrun race" before the
    // hub has sent its flagrun maps
    static const char *boardkinds(const char *map)
    {
        if(campaignfirst(map)) return "campaign";
        if(flagrunmaps.empty()) return "flagrun race";
        loopv(flagrunmaps) if(!strcmp(flagrunmaps[i], map)) return "flagrun";
        return "race";
    }
    ICOMMAND(boardkinds, "s", (char *map), result(boardkinds(map)));

    // board [map]: the map page (mapview.cpp) of a map, in the category of the run being played
    // when the map has it, else ctf flagrun or race; a campaign map shows its campaign's board
    ICOMMAND(board, "s", (char *map),
    {
        string name;
        copystring(name, map[0] ? map : runmap());
        if(!name[0]) { conoutf(CON_ERROR, "board: name a map"); return; }
        if(!map[0] && mappageshown(name)) { sbui::closescreen(); return; }
        if(const char *first = campaignfirst(name))
        {
            defformatstring(cmd, "mappage %s campaign -3", escapestring(first)); // -3: SP
            execute(cmd);
            return;
        }
        const char *kinds = boardkinds(name);
        const char *kind = runkind();
        bool current = (!strcmp(kind, "flagrun") || !strcmp(kind, "race")) && strstr(kinds, kind);
        if(!current) kind = strstr(kinds, "flagrun") ? "flagrun" : "race";
        defformatstring(cmd, "mappage %s %s %d", escapestring(name), kind, current ? runmode() : !strcmp(kind, "flagrun") ? 11 : 0); // 11: ctf
        execute(cmd);
    });
    // boardstart map mode kind: loads the map with flagrun or race rules for this game only
    ICOMMAND(boardstart, "sis", (char *map, int *mode, char *kind),
    {
        if(remote || !map[0]) return;
        server::forcenextflagrun(!strcmp(kind, "flagrun") ? 1 : 0);
        server::forcenextracerules(!strcmp(kind, "race") ? 1 : 0);
        changemap(map, *mode);
    });
    ICOMMAND(hubboardinfo, "s", (char *field),
    {
        const hubboard &b = viewboard;
        if(!strcmp(field, "have")) intret(b.have ? 1 : 0);
        else if(!b.have) result("");
        else if(!strcmp(field, "map")) result(runlabel(b.map));
        else if(!strcmp(field, "kind")) result(kindormode(b.kind, b.mode));
        else if(!strcmp(field, "count")) intret(b.rows.length());
        else if(!strcmp(field, "myrank")) intret(b.myrank);
        else if(!strcmp(field, "mytime")) result(b.myrank ? formatruntime(b.myms) : "");
        else if(!strcmp(field, "legacyname")) result(b.legacyms ? b.legacyname : "");
        else if(!strcmp(field, "legacytime")) result(b.legacyms ? formatruntime(b.legacyms) : "");
        else if(!strcmp(field, "legacysource")) result(b.legacyms ? b.legacysource : "");
        else if(!strcmp(field, "legacydiff")) result(legacydiff(b));
        else if(!strcmp(field, "legacylagrun")) intret(b.legacyms && b.legacylagrun ? 1 : 0);
        else if(!strcmp(field, "legacyghost")) intret(b.legacyms && b.legacyfiles&(1<<LEGACY_GHOST) ? 1 : 0);
        else if(!strcmp(field, "legacydemo")) intret(b.legacyms && b.legacyfiles&(1<<LEGACY_DEMO) ? 1 : 0);
        else result("");
    });
    ICOMMAND(hubboardrow, "is", (int *i, char *field),
    {
        if(!viewboard.rows.inrange(*i)) { result(""); return; }
        const boardrow &row = viewboard.rows[*i];
        if(!strcmp(field, "rank")) intret(row.rank);
        else if(!strcmp(field, "name")) result(row.name);
        else if(!strcmp(field, "time")) result(formatruntime(row.ms));
        else if(!strcmp(field, "run")) intret(row.run);
        else result("");
    });

    // boardreplay i watch|ghost: watches or races the replay of row i of the menus' board, downloading
    // it from the hub the first time
    ICOMMAND(boardreplay, "is", (int *i, char *action),
    {
        if(!viewboard.rows.inrange(*i)) return;
        const boardrow &row = viewboard.rows[*i];
        bool watch = !strcmp(action, "watch");
        if(!row.run) { conoutf(CON_ERROR, "update the hub to download board replays"); return; }
        string time;
        copystring(time, formatruntime(row.ms));
        for(char *c = time; *c; c++) if(*c == ':' || *c == '.') *c = '-';
        string file;
        formatstring(file, "replays/downloaded/%s_%s_run%d.sbr", viewboard.map, time, row.run);
        for(char *c = file + strlen("replays/downloaded/"); *c; c++) if(*c == '/' || *c == '\\') *c = '_';
        defformatstring(label, "%s %s", row.name, formatruntime(row.ms));
        if(stream *f = openrawfile(path(file, true), "rb")) { delete f; useboardreplay(file, watch, label); return; }
        if(downloading()) { conoutf(CON_ERROR, "a replay is already downloading"); return; }
        if(!hubready()) { conoutf(CON_ERROR, "connect to the hub to download replays"); return; }
        vector<uchar> p;
        sbr2::byteswriter w(p);
        w.var(row.run);
        if(!hubsend(HM_REPLAY, p.getbuf(), p.length())) return;
        downloadrun = row.run;
        downloadwatch = watch;
        copystring(downloadfile, file);
        copystring(downloadlabel, label);
        downloaddata.setsize(0);
        conoutf("downloading %s's run (%s)..", row.name, formatruntime(row.ms));
    });

    // boardlegacy watch|ghost: plays the menus' board's legacy record demo, or races its ghost,
    // downloading it from the hub the first time
    ICOMMAND(boardlegacy, "s", (char *action),
    {
        const hubboard &b = viewboard;
        int what = !strcmp(action, "watch") ? LEGACY_DEMO : LEGACY_GHOST;
        if(!b.legacyms || !(b.legacyfiles & (1<<what))) return;
        string file;
        formatstring(file, what == LEGACY_DEMO ? "demo/legacy_%s_%d.dmo" : "replays/downloaded/legacy_%s_%d.sbg", b.map, b.mode);
        for(char *c = file + strlen(what == LEGACY_DEMO ? "demo/" : "replays/downloaded/"); *c; c++) if(*c == '/' || *c == '\\') *c = '_';
        defformatstring(label, "%s %s", b.legacyname, formatruntime(b.legacyms));
        if(stream *f = openrawfile(path(file, true), "rb")) { delete f; uselegacyfile(what, file, label); return; }
        if(downloading()) { conoutf(CON_ERROR, "a replay is already downloading"); return; }
        if(!hubready()) { conoutf(CON_ERROR, "connect to the hub to download the legacy record"); return; }
        vector<uchar> p;
        sbr2::byteswriter w(p);
        puttext(w, b.map);
        w.svar(b.mode);
        w.str(b.kind);
        w.var(what);
        if(!hubsend(HM_LEGACY, p.getbuf(), p.length())) return;
        downloadlegacy = what;
        downloadmode = b.mode;
        copystring(downloadmap, b.map);
        downloadwatch = what == LEGACY_DEMO;
        copystring(downloadfile, file);
        copystring(downloadlabel, label);
        downloaddata.setsize(0);
        conoutf("downloading %s's legacy record..", b.legacyname);
    });

    ICOMMAND(hubmylobby, "", (), { hublobby *l = memberlobby(); intret(l ? int(l->id) : 0); });
    ICOMMAND(hubishost, "", (), { hublobby *l = memberlobby(); intret(l && l->host == hubmyid ? 1 : 0); });

    ICOMMAND(hubcreatelobby, "", (),
    {
        if(!hubready()) { conoutf(CON_ERROR, "not connected to the hub"); return; }
        if(spectating()) { conoutf(CON_ERROR, "stop spectating first"); return; }
        mapmessage(HM_LOBBYCREATE, runmap(), clientmap[0] ? runplaymode() : 0);
    });
    ICOMMAND(hubjoin, "i", (int *id),
    {
        if(!hubready()) { conoutf(CON_ERROR, "not connected to the hub"); return; }
        if(spectating()) { conoutf(CON_ERROR, "stop spectating first"); return; }
        vector<uchar> p;
        sbr2::byteswriter w(p);
        w.var(uint(*id));
        hubsend(HM_LOBBYJOIN, p.getbuf(), p.length());
    });
    static void spectateplayer(const hubplayer &p)
    {
        spectatebegin(p.id, p.name, clientmap, gamemode, runkind());
        followpending = false;
        vector<uchar> b;
        sbr2::byteswriter w(b);
        w.var(p.id);
        hubsend(HM_SPECTATE, b.getbuf(), b.length());
        conoutf("\f2waiting for %s's run", p.name);
    }
    // the lobby the spectated player was last seen playing in, 0 before
    static uint speclobby = 0;

    // watches another player of the lobby the spectated one played in, if there is one
    static bool spectateanother(const char *why)
    {
        hublobby *l = speclobby ? findlobby(speclobby) : NULL;
        if(!l || !hubready()) return false;
        uint gone = spectatingid();
        hubplayer *next = NULL;
        loopv(l->members) if(l->members[i] != gone && l->members[i] != hubmyid)
        {
            hubplayer *p = findplayer(l->members[i]);
            if(p && (!next || p->id < next->id)) next = p;
        }
        if(!next) return false;
        conoutf("\f2%s: spectating %s instead", why, next->name);
        spectateplayer(*next);
        return true;
    }

    // once a frame while spectating: when the spectated player stops playing in their lobby (they
    // left it, or started spectating someone), another player of that lobby is watched
    static void spectatefollowup()
    {
        static int outsince = 0;
        if(!spectating()) { speclobby = 0; outsince = 0; return; }
        uint target = spectatingid();
        loopv(hublobbies) if(hasmember(hublobbies[i], target)) { speclobby = hublobbies[i].id; outsince = 0; return; }
        if(!speclobby) return;
        // a move between lobbies arrives as a leave, then a join
        if(!outsince) outsince = totalmillis;
        if(totalmillis - outsince < LOBBYMOVEMILLIS) return;
        outsince = 0;
        hubplayer *p = findplayer(target);
        defformatstring(why, "%s stopped playing", p ? p->name : "the player");
        if(spectateanother(why)) return;
        speclobby = 0;
        conoutf("\f2stopped spectating: %s", why);
        sendstopspectate();
        spectatestop();
        autolobbydue = true;
    }

    ICOMMAND(hubserverspectate, "i", (int *id),
    {
        if(!hubready()) { conoutf(CON_ERROR, "not connected to the hub"); return; }
        hubplayer *p = findplayer(uint(*id));
        if(!p || p->id == hubmyid || !p->server[0]) { conoutf(CON_ERROR, "no such player on a server"); return; }
        serverspec.active = true;
        serverspec.id = p->id;
        copystring(serverspec.name, p->name);
        copystring(serverspec.label, p->server);
        serverspec.since = totalmillis;
        serverspec.askedat = 0;
        const hubserver *s = onserver();
        if(s && !strcmp(s->host, p->serverhost) && s->addr.port == p->serverport) return;
        conoutf("\f2joining %s to spectate %s", p->server, p->name);
        defformatstring(cmd, "connect %s %d", p->serverhost, p->serverport);
        execute(cmd);
    });
    // the hub player to spectate once the game server has been left (disconnecting takes a moment)
    static uint specafterleave = 0;
    void hubspectateafterleave()
    {
        if(!specafterleave || ongameserver()) return;
        hubplayer *p = hubready() ? findplayer(specafterleave) : NULL;
        specafterleave = 0;
        if(p) spectateplayer(*p);
    }
    ICOMMAND(hubspectate, "i", (int *id),
    {
        if(!hubready()) { conoutf(CON_ERROR, "not connected to the hub"); return; }
        hubplayer *p = findplayer(uint(*id));
        if(!p || p->id == hubmyid) { conoutf(CON_ERROR, "no such player"); return; }
        if(ongameserver()) { specafterleave = p->id; execute("disconnect"); return; }
        spectateplayer(*p);
    });
    // nextfollow while spectating a hub player: the next (dir 1) or previous (dir -1) other player
    // in a lobby, by hub id
    bool hubspectatenext(int dir)
    {
        if(!spectating()) return false;
        if(!hubready()) return true;
        const hubplayer *best = NULL, *wrap = NULL;
        uint cur = spectatingid();
        loopv(hubplayers)
        {
            const hubplayer &p = hubplayers[i];
            if(!p.lobby || p.id == hubmyid || p.id == cur) continue;
            if(dir > 0 ? p.id > cur && (!best || p.id < best->id) : p.id < cur && (!best || p.id > best->id)) best = &p;
            if(!wrap || (dir > 0 ? p.id < wrap->id : p.id > wrap->id)) wrap = &p;
        }
        if(!best) best = wrap;
        if(best) spectateplayer(*best);
        return true;
    }
    static void sendstopspectate()
    {
        if(!hubready()) return;
        vector<uchar> b;
        sbr2::byteswriter w(b);
        w.var(0);
        hubsend(HM_SPECTATE, b.getbuf(), b.length());
    }
    ICOMMAND(hubstopspectate, "", (),
    {
        if(!spectating()) return;
        sendstopspectate();
        spectatestop();
        autolobbydue = true;
    });
    // spectates again the player watched before a replay was opened, if they are still on the hub
    void hubspectateresume(uint target)
    {
        hubplayer *p = target && hubready() && !remote ? findplayer(target) : NULL;
        if(!p || p->id == hubmyid) return;
        spectateresume(p->id, p->name);
        vector<uchar> b;
        sbr2::byteswriter w(b);
        w.var(p->id);
        hubsend(HM_SPECTATE, b.getbuf(), b.length());
        conoutf("\f2waiting for %s's run", p->name);
    }
    bool hubdonotdisturb() { return donotdisturb != 0; }

    void hubspectateleave()
    {
        if(!spectating()) return;
        conoutf("\f2stopped spectating %s", spectatingname());
        rejoinlobby = speclobby;
        sendstopspectate();
        spectatequit();
        autolobbydue = true;
    }
    ICOMMAND(hubspectating, "", (), result(spectatingname()));
    ICOMMAND(hubspectatebehind, "", (), { defformatstring(s, "%.1f", spectatebehind()); result(s); });
    ICOMMAND(hubspectatewaiting, "", (), intret(spectatewaiting() ? 1 : 0));

    // join the lobby the player is in and load its map
    static void playalong(uint id)
    {
        if(!hubready()) { conoutf(CON_ERROR, "not connected to the hub"); return; }
        hubplayer *p = findplayer(id);
        if(!p || !p->lobby) { conoutf(CON_ERROR, "that player isn't playing a map"); return; }
        if(ongameserver()) execute("disconnect");
        playalonglobby = p->lobby;
        playalongat = totalmillis;
        // back on one's own map first: the join may be refused
        if(spectating()) { sendstopspectate(); spectatestop(); playalongreload = true; }
        vector<uchar> b;
        sbr2::byteswriter w(b);
        w.var(p->lobby);
        hubsend(HM_LOBBYJOIN, b.getbuf(), b.length());
    }
    ICOMMAND(hubplayalong, "i", (int *id), playalong(uint(*id)));

    // a local game in a hub lobby, played or watched
    ICOMMAND(hublobbygame, "", (), intret(!remote && hubready() && (spectating() || mylobby()) ? 1 : 0));

    // whom the main menu's spectator button watches: the lobby's host, or for the host the next
    // member by hub id
    static const hubplayer *lobbyspectarget()
    {
        if(remote || !hubready()) return NULL;
        hublobby *l = memberlobby();
        if(!l) return NULL;
        if(l->host != hubmyid && hasmember(*l, l->host))
        {
            const hubplayer *host = findplayer(l->host);
            if(host) return host;
        }
        const hubplayer *next = NULL, *wrap = NULL;
        loopv(l->members)
        {
            const hubplayer *p = findplayer(l->members[i]);
            if(!p || p->id == hubmyid) continue;
            if(p->id > hubmyid && (!next || p->id < next->id)) next = p;
            if(!wrap || p->id < wrap->id) wrap = p;
        }
        return next ? next : wrap;
    }
    ICOMMAND(hubcanspectatelobby, "", (), intret(!remote && hubready() && (spectating() || lobbyspectarget()) ? 1 : 0));
    ICOMMAND(hubtogglelobbyspectator, "", (),
    {
        if(spectating()) { playalong(spectatingid()); return; }
        const hubplayer *p = lobbyspectarget();
        if(p) spectateplayer(*p);
    });
    ICOMMAND(hubleave, "", (),
    {
        if(!hubready()) return;
        if(spectating()) { sendstopspectate(); spectatestop(); autolobbydue = true; }
        else hubsend(HM_LOBBYLEAVE, NULL, 0);
    });
    // the host: make the map being played the lobby's map
    ICOMMAND(hubsetlobbymap, "", (),
    {
        if(!hubready() || !clientmap[0]) return;
        mapmessage(HM_LOBBYMAP, runmap(), runplaymode());
    });
    ICOMMAND(hubgo, "", (),
    {
        hublobby *l = mylobby();
        if(!l || !l->map[0]) { conoutf(CON_ERROR, "you aren't in a lobby with a map"); return; }
        if(spectating()) { conoutf(CON_ERROR, "stop spectating first"); return; }
        if(remote) { conoutf(CON_ERROR, "leave the game server first"); return; }
        loadlobbymap(*l);
    });
    ICOMMAND(hubreport, "is", (int *id, char *reason),
    {
        if(!hubready()) return;
        vector<uchar> p;
        sbr2::byteswriter w(p);
        w.var(uint(*id));
        puttext(w, reason);
        hubsend(HM_REPORT, p.getbuf(), p.length());
    });
}
