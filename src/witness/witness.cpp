// sauer_witness: receives replays while they are played and signs what it received. Clients
// connect over the Noise channel (shared/noise.h, messages in shared/witnessproto.h) and stream
// each run's replay file as it is written. For every run the witness
//   - parses the bytes as they arrive (sbr2::streamreader) and keeps them in a file,
//   - checks that every map attempt uses a seed it handed out,
//   - checks every TICK commitment against the state hash stored for that tick,
//   - bounds how far the run's ticks fall behind or run ahead of its own clock,
//   - signs each segment's chain head as it closes and the content hash once END arrives.
// Every finished run is then re-simulated by sauer_resim (one at a time, in its own process)
// with the leaderboard rules and, for a flagrun or race life, a check of the life's saved
// start; the witness signs the verdict and sends it to the player if still connected.
// Sessions, runs, seeds, signatures and verdicts are recorded in witness.db (SQLite).
//
//   sauer_witness -d<data dir> -s<signing seed file> [-c<channel key file>] [-p<port>]
//                 [-e<sauer_resim> -r<game data dir> [-o<overrides dir>] [-k<package dir>] [-R]]
//
// Without -e and -r runs are signed but get no verdict. -R judges every finished run again.
// -k: an extra package dir for sauer_resim (absolute), e.g. the hub's race maps.
//
// The channel key file holds the X25519 private key in hex; it is created if missing. The
// signing seed comes from server/cmd/witnesskeys.

#include "cube.h"
#include "noise.h"
#include "witnessproto.h"
#include "replayio.h"
#include "sqlite3.h"
#include "blake3.h"

#include <sys/time.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/statvfs.h>
#include <sys/resource.h>
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>

void conoutfv(int type, const char *fmt, va_list args)
{
    vfprintf(stdout, fmt, args);
    fputc('\n', stdout);
    fflush(stdout);
}

void fatal(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fputc('\n', stderr);
    exit(EXIT_FAILURE);
}

namespace witness
{
    enum { MAXCONNECTIONS = 256, MAXPERADDRESS = 4, HANDSHAKETIMEOUT = 10000 };
    // A run's ticks may fall behind the witness's clock by up to LAG ms (frame hitches) and run
    // ahead of it by up to LEAD ms. With BEATs both are proven from the witness's own clock: a
    // TICK returning beat b was played after b was sent, and the run started before its RUNSTART
    // arrived, so network delay can't make a run look slow or fast. Clients without BEATs are
    // measured by arrival times. BEATKEEP beats are remembered (64 s).
    enum { LAG = 2000, LEAD = 500, BEATKEEP = 256 };
    // a run whose player gives no input for this many ticks (30 s) is no longer watched
    enum { AFKTICKS = 6000 };
    // the input event type of a setting change (INPUT_SETTING in fpsgame/game.h), which isn't the player's doing
    enum { EVENT_SETTING = 6 };
    enum { EVENT_CONTROLS = 0 }; // INPUT_CONTROLS

    static uchar channelkey[noise::KEYLEN], signingseed[32];
    static string datadir = "", resimexe = "", resimdata = "", resimoverrides = "", resimpackages = "";
    enum { RESIMCPU = 600, RESIMWALL = 900 }; // seconds
    static sqlite3 *db = NULL;
    static unsigned long long signcounter = 0;

    static unsigned long long nowus()
    {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        return (unsigned long long)tv.tv_sec * 1000000 + tv.tv_usec;
    }

    static void tohexstr(const uchar *p, int n, char *out) { sbr2::tohex(p, n, out); out[2*n] = '\0'; }

    static bool exec(const char *sql)
    {
        char *err = NULL;
        if(sqlite3_exec(db, sql, NULL, NULL, &err) == SQLITE_OK) return true;
        conoutf("witness.db: %s", err ? err : "error");
        sqlite3_free(err);
        return false;
    }

    // runs the statement with its parameters bound in order (integers as long long, text as
    // char *); returns the new row id for inserts
    static long long run(const char *sql, const char *types, ...)
    {
        sqlite3_stmt *st = NULL;
        if(sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) { conoutf("witness.db: %s", sqlite3_errmsg(db)); return -1; }
        va_list args;
        va_start(args, types);
        for(int i = 0; types[i]; i++) switch(types[i])
        {
            case 'i': sqlite3_bind_int64(st, i+1, va_arg(args, long long)); break;
            case 's': sqlite3_bind_text(st, i+1, va_arg(args, const char *), -1, SQLITE_TRANSIENT); break;
            case 'b': { const uchar *p = va_arg(args, const uchar *); int n = va_arg(args, int); sqlite3_bind_blob(st, i+1, p, n, SQLITE_TRANSIENT); break; }
        }
        va_end(args);
        int rc = sqlite3_step(st);
        sqlite3_finalize(st);
        if(rc != SQLITE_DONE) { conoutf("witness.db: %s", sqlite3_errmsg(db)); return -1; }
        return sqlite3_last_insert_rowid(db);
    }

    // Limits per install and per address, counted from witness.db so a restart doesn't reset
    // them; -l<name>=<value> sets one (bytes for the byte limits).
    static struct { const char *name; long long value; } limits[] =
    {
        { "runbytes", 16LL << 20 }, { "runsperminute", 60 }, { "runsperhour", 3000 }, { "addressrunsperminute", 120 },
        { "bytesperday", 200LL << 20 }, { "addressbytesperday", 500LL << 20 }, { "newinstallsperday", 5 },
        { "queued", 20 }, { "freedisk", 1LL << 30 }
    };
    enum { L_RUNBYTES = 0, L_RUNSPERMINUTE, L_RUNSPERHOUR, L_ADDRESSRUNSPERMINUTE, L_BYTESPERDAY, L_ADDRESSBYTESPERDAY, L_NEWINSTALLS, L_QUEUED, L_FREEDISK };
    static long long limit(int i) { return limits[i].value; }

    static bool setlimit(const char *arg)
    {
        const char *eq = strchr(arg, '=');
        if(!eq) return false;
        for(size_t i = 0; i < sizeof(limits)/sizeof(limits[0]); i++)
            if(size_t(eq - arg) == strlen(limits[i].name) && !strncmp(arg, limits[i].name, eq - arg)) { limits[i].value = atoll(eq + 1); return true; }
        return false;
    }

    static long long scalar(const char *sql, const char *types, ...)
    {
        sqlite3_stmt *st = NULL;
        if(sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) return 0;
        va_list args;
        va_start(args, types);
        for(int i = 0; types[i]; i++) switch(types[i])
        {
            case 'i': sqlite3_bind_int64(st, i+1, va_arg(args, long long)); break;
            case 's': sqlite3_bind_text(st, i+1, va_arg(args, const char *), -1, SQLITE_TRANSIENT); break;
        }
        va_end(args);
        long long v = sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_int64(st, 0) : 0;
        sqlite3_finalize(st);
        return v;
    }

    static long long freedisk()
    {
        struct statvfs fs;
        return statvfs(datadir, &fs) ? -1 : (long long)fs.f_bavail * (long long)fs.f_frsize;
    }

    enum { MINUTE = 60*1000, HOUR = 60*MINUTE, DAY = 24*HOUR };

    // for databases made before the column existed
    static bool addcolumn(const char *table, const char *column)
    {
        defformatstring(sql, "ALTER TABLE %s ADD COLUMN %s", table, column);
        sqlite3_exec(db, sql, NULL, NULL, NULL);
        return true;
    }

    static bool opendb()
    {
        defformatstring(file, "%s/witness.db", datadir);
        if(sqlite3_open(file, &db) != SQLITE_OK) return false;
        return exec("PRAGMA journal_mode=WAL;"
            "CREATE TABLE IF NOT EXISTS sessions(id INTEGER PRIMARY KEY, session TEXT, installkey TEXT, address TEXT, build TEXT, started INTEGER, ended INTEGER);"
            "CREATE TABLE IF NOT EXISTS seeds(session INTEGER, seed INTEGER, issued INTEGER, used INTEGER);"
            "CREATE TABLE IF NOT EXISTS runs(id INTEGER PRIMARY KEY, session INTEGER, runid INTEGER, installkey TEXT, kind INTEGER, starttick INTEGER, started INTEGER, "
            "file TEXT, bytes INTEGER DEFAULT 0, segments INTEGER DEFAULT 0, content TEXT, finished INTEGER DEFAULT 0, violations INTEGER DEFAULT 0, maxlagms INTEGER DEFAULT 0, "
            "seedsok INTEGER DEFAULT 1, stop TEXT, refused TEXT, ended INTEGER);"
            "CREATE TABLE IF NOT EXISTS signatures(run INTEGER, scope INTEGER, segment INTEGER, recvus INTEGER, payload BLOB);"
            "CREATE TABLE IF NOT EXISTS prints(hash INTEGER, run INTEGER);"
            "CREATE INDEX IF NOT EXISTS prints_hash ON prints(hash);"
            "CREATE INDEX IF NOT EXISTS prints_run ON prints(run);"
            "CREATE TABLE IF NOT EXISTS flags(id INTEGER PRIMARY KEY, run INTEGER, kind TEXT, other INTEGER, matched INTEGER, total INTEGER, created INTEGER, reviewed INTEGER DEFAULT 0, note TEXT);") &&
            addcolumn("runs", "verdict TEXT") && addcolumn("runs", "reason TEXT") && addcolumn("runs", "resim TEXT") && addcolumn("sessions", "nonce TEXT") && addcolumn("runs", "judged INTEGER") && addcolumn("runs", "follows INTEGER") &&
            addcolumn("runs", "map TEXT") && addcolumn("runs", "player TEXT") && addcolumn("sessions", "host TEXT") &&
            addcolumn("runs", "runkind TEXT") && addcolumn("runs", "mode INTEGER") && addcolumn("runs", "runtimems INTEGER") && addcolumn("sessions", "installpub TEXT") &&
            addcolumn("runs", "reachedend INTEGER") &&
            sqlite3_exec(db, "CREATE TABLE IF NOT EXISTS installs(installkey TEXT PRIMARY KEY, host TEXT, firstseen INTEGER);"
                "CREATE TABLE IF NOT EXISTS bests(map TEXT, runkind TEXT, mode INTEGER, installkey TEXT, runtimems INTEGER, run INTEGER, achieved INTEGER, PRIMARY KEY(map, runkind, mode, installkey));"
                "CREATE TABLE IF NOT EXISTS events(id INTEGER PRIMARY KEY, run INTEGER UNIQUE, installpub TEXT, player TEXT, map TEXT, runkind TEXT, mode INTEGER, runtimems INTEGER, record INTEGER, previous INTEGER, created INTEGER);"
                "CREATE INDEX IF NOT EXISTS runs_install ON runs(installkey, started);"
                "CREATE INDEX IF NOT EXISTS runs_session ON runs(session);"
                "CREATE INDEX IF NOT EXISTS sessions_host ON sessions(host);"
                "CREATE INDEX IF NOT EXISTS installs_host ON installs(host, firstseen);", NULL, NULL, NULL) == SQLITE_OK;
    }

    static vector<long long> resimqueue;

    // Copy detection: a run's aim fingerprints are hashes of every 8 consecutive aim changes
    // (yaw and pitch float bits, without ticks). Human aim doesn't repeat bit for bit, so a run
    // that shares most of its fingerprints with an earlier run of another install is flagged
    // for review (table flags). Unchanged aim, like a map's spawn direction, gives none.
    enum { PRINTLEN = 8, PRINTMIN = 8 };
    struct aimtrail
    {
        uint aim[2*PRINTLEN];
        int count;
        bool have;
        aimtrail() : count(0), have(false) {}
    };

    static void aimprints(sbr2::bytesreader &b, aimtrail &t, vector<unsigned long long> &out, int &lo, vector<int> *ticks = NULL, vector<int> *types = NULL)
    {
        lo = int(b.var());
        b.var();
        int n = int(b.var()), tick = lo;
        if(!b.ok || n < 0 || n > b.left()) { b.ok = false; return; }
        vector<int> t1, ty;
        loopi(n) { tick += int(b.var()); t1.add(tick); }
        loopi(n) ty.add(b.u8());
        loopi(n) b.u8();
        vector<uint> yaws, pitches;
        uint yaw = 0, pitch = 0;
        loopi(n) if(ty[i] == EVENT_CONTROLS) { yaw += uint(int(b.svar())); yaws.add(yaw); }
        loopi(n) if(ty[i] == EVENT_CONTROLS) { pitch += uint(int(b.svar())); pitches.add(pitch); }
        if(ticks) *ticks = t1;
        if(types) *types = ty;
        if(!b.ok) return;
        loopv(yaws)
        {
            if(t.have && t.aim[2*((t.count+PRINTLEN-1)%PRINTLEN)] == yaws[i] && t.aim[2*((t.count+PRINTLEN-1)%PRINTLEN)+1] == pitches[i]) continue;
            t.have = true;
            t.aim[2*(t.count%PRINTLEN)] = yaws[i];
            t.aim[2*(t.count%PRINTLEN)+1] = pitches[i];
            t.count++;
            if(t.count < PRINTLEN) continue;
            unsigned long long h = 14695981039346656037ULL;
            loopj(PRINTLEN) loopk(2)
            {
                uint v = t.aim[2*((t.count+j)%PRINTLEN)+k];
                loopl(4) { h ^= (v >> (8*l)) & 0xFF; h *= 1099511628211ULL; }
            }
            out.add(h);
        }
    }

    // -F<percent>: every run that reaches the finish is checked against the stored fingerprints, but only those
    // of valid runs within that many percent of their map's record are kept, as a copy is only worth making of
    // a run near the record. Slower runs lose theirs once judged, or once a new record leaves them behind.
    // -F0: no fingerprints and no copy check. -F-1: keep those of every finished run.
    static int printkeep = 10;

    static void storeprints(long long row, const vector<unsigned long long> &prints)
    {
        if(prints.empty() || !printkeep) return;
        sqlite3_exec(db, "BEGIN", NULL, NULL, NULL);
        sqlite3_stmt *st = NULL;
        if(sqlite3_prepare_v2(db, "INSERT INTO prints(hash, run) VALUES(?, ?)", -1, &st, NULL) == SQLITE_OK)
        {
            loopv(prints)
            {
                sqlite3_bind_int64(st, 1, (long long)prints[i]);
                sqlite3_bind_int64(st, 2, row);
                sqlite3_step(st);
                sqlite3_reset(st);
            }
            sqlite3_finalize(st);
        }
        sqlite3_exec(db, "COMMIT", NULL, NULL, NULL);
    }

    // Drops the fingerprints of judged runs that no longer qualify (see printkeep): of one map, kind and mode, or of
    // every run with map NULL. Runs without a verdict yet, or unverified, keep theirs.
    static void pruneprints(const char *map = NULL, const char *runkind = NULL, long long mode = 0)
    {
        if(printkeep < 0) return;
        const char *keep =
            "r.verdict = 'valid' AND IFNULL(r.runtimems, 0) > 0 AND r.runtimems * 100 <= "
            "IFNULL((SELECT MIN(b.runtimems) FROM bests b WHERE b.map = r.map AND b.runkind = r.runkind AND (r.runkind = 'race' OR b.mode = r.mode)), 0) * (100 + ?1)";
        if(map)
        {
            char sql[1024];
            nformatstring(sql, sizeof(sql), "DELETE FROM prints WHERE run IN (SELECT r.id FROM runs r WHERE r.map = ?2 AND r.runkind = ?3 AND (?3 = 'race' OR r.mode = ?4) "
                "AND r.verdict IN ('valid', 'rejected') AND NOT (%s))", keep);
            run(sql, "issi", (long long)printkeep, map, runkind, mode);
        }
        else
        {
            char sql[1024];
            nformatstring(sql, sizeof(sql), "DELETE FROM prints WHERE run IN (SELECT r.id FROM runs r WHERE r.verdict IN ('valid', 'rejected') AND NOT (%s))", keep);
            run(sql, "i", (long long)printkeep);
        }
    }

    static void checkcopy(long long row);
    static bool rowtext(const char *sql, long long row, int columns, char (*out)[MAXSTRLEN]);
    // the game's mode numbers for single player campaign and DMSP
    enum { MODE_SP = -3, MODE_DMSP = -2 };

    // the map, the player's name and the kind of run, for the review dashboard and the bests
    static void noteheader(long long row, const vector<uchar> &meta)
    {
        string map = "", player = "";
        long long mode = 0, flagrun = 0, race = 0;
        sbr2::kvfind(meta, "map", NULL, map, sizeof(map));
        sbr2::kvfind(meta, "player", NULL, player, sizeof(player));
        sbr2::kvfind(meta, "mode", &mode);
        sbr2::kvfind(meta, "flagrun", &flagrun);
        sbr2::kvfind(meta, "race", &race);
        const char *kind = race ? "race" : flagrun ? "flagrun" : mode == MODE_DMSP ? "dmsp" : mode == MODE_SP ? "campaign" : "";
        run("UPDATE runs SET map = ?, player = ?, runkind = ?, mode = ? WHERE id = ?", "sssii", map, player, kind, mode, row);
    }

    // A valid run faster than the install's best on its map and kind is a PB, and faster than
    // every install's best a record (races of every mode share one board); each goes into events, which the hub reads.
    // runtimems: 0 for a run that didn't finish
    static void notebest(long long row, long long runtimems)
    {
        string r[5];
        if(runtimems <= 0 || !rowtext("SELECT IFNULL(r.map, ''), IFNULL(r.runkind, ''), IFNULL(r.mode, 0), r.installkey, IFNULL(s.installpub, '') FROM runs r JOIN sessions s ON s.id = r.session WHERE r.id = ?", row, 5, r)) return;
        if(!r[0][0] || !r[1][0] || scalar("SELECT COUNT(*) FROM events WHERE run = ?", "i", row)) return;
        long long mode = atoll(r[2]);
        long long pb = scalar("SELECT IFNULL(MIN(runtimems), -1) FROM bests WHERE map = ? AND runkind = ? AND (runkind = 'race' OR mode = ?) AND installkey = ?", "ssis", r[0], r[1], mode, r[3]);
        long long record = scalar("SELECT IFNULL(MIN(runtimems), -1) FROM bests WHERE map = ? AND runkind = ? AND (runkind = 'race' OR mode = ?)", "ssi", r[0], r[1], mode);
        if(pb >= 0 && runtimems >= pb) return;
        bool isrecord = record < 0 || runtimems < record;
        long long now = nowus()/1000;
        run("INSERT OR REPLACE INTO bests(map, runkind, mode, installkey, runtimems, run, achieved) VALUES(?, ?, ?, ?, ?, ?, ?)", "ssisiii", r[0], r[1], mode, r[3], runtimems, row, now);
        run("INSERT INTO events(run, installpub, player, map, runkind, mode, runtimems, record, previous, created) SELECT ?, ?, player, map, runkind, mode, ?, ?, ?, ? FROM runs WHERE id = ?", "isiiiii",
            row, r[4], runtimems, (long long)(isrecord ? 1 : 0), isrecord ? record : pb, now, row);
    }

    struct witnessrun
    {
        long long row;
        int runid, kind, starttick, maxlagms, violations, inpslo, segticks;
        unsigned long long t0;
        bool seedsok, done;
        string refused;
        sbr2::streamreader reader;
        int seenchunks, bytes;
        stream *file;
        vector<int> committedticks;
        vector<uint> committedhashes;
        hashtable<int, uint> stored; // tick -> combined state hash, from the HASH chunks
        vector<vector<uchar> > signatures;
        int livepid; // the re-simulation playing the run while it streams, 0 without one
        bool reachedend; // its RSLT says it finished
        int lastinput; // tick of the player's last input event, or of the attempt's start
        long long follows; // the row of the run this one continues (the next run of a life), -1 if none
        bool ended;        // its END was taken
        bool beats;        // the client returns BEATs: real time is proven from them
        long long startlo, starthi; // the run (or its current map) started between these, -1 if unknown
        uint lastbeat;     // the newest BEAT the client returned
        aimtrail trail;
        vector<unsigned long long> prints; // fingerprints not stored yet

        witnessrun() : row(-1), runid(0), kind(0), starttick(0), maxlagms(0), violations(0), inpslo(0), segticks(0), t0(0), seedsok(true), done(false), seenchunks(0), bytes(0), file(NULL), livepid(0), reachedend(false), lastinput(0), follows(-1), ended(false), beats(false), startlo(-1), starthi(-1), lastbeat(0) { refused[0] = '\0'; }
        ~witnessrun() { DELETEP(file); }
    };

    struct client
    {
        ENetSocket sock;
        ENetAddress address;
        string addressname, build, host;
        long long connected; // ms since the epoch
        noise::handshake *hs;
        noise::cipherstate send, recv;
        bool open, closing, answered; // answered: closes once the key reply is sent
        vector<uchar> in, out;
        uchar session[16], nonce[16], installid[sbr2::signature::INSTALLKEYID];
        string installhex;
        long long sessionrow;
        vector<uint> seeds;     // handed out, in order
        vector<bool> seedsused;
        vector<witnessrun *> runs;
        uint beats;                     // BEATs sent; beat n was sent at beatsent[n % BEATKEEP]
        long long beatsent[BEATKEEP];

        client() : sock(ENET_SOCKET_NULL), connected(0), hs(NULL), open(false), closing(false), answered(false), sessionrow(-1), beats(0) { addressname[0] = build[0] = installhex[0] = '\0'; }
        ~client() { DELETEP(hs); runs.deletecontents(); if(sock != ENET_SOCKET_NULL) enet_socket_destroy(sock); }
    };
    static vector<client *> clients;

    static void frame(client &c, const vector<uchar> &msg)
    {
        c.out.add(uchar(msg.length() >> 8));
        c.out.add(uchar(msg.length()));
        c.out.put(msg.getbuf(), msg.length());
    }

    static void sendmsg(client &c, int type, const vector<uchar> &payload)
    {
        if(!c.open || c.closing) return;
        vector<uchar> plain, msg;
        plain.add(uchar(type));
        plain.put(payload.getbuf(), payload.length());
        if(!c.send.encrypt(NULL, 0, plain.getbuf(), plain.length(), msg)) { c.closing = true; return; }
        frame(c, msg);
    }

    static uint newseed(client &c)
    {
        uint seed = 0;
        while(!seed) noise::randombytes((uchar *)&seed, sizeof(seed));
        c.seeds.add(seed);
        c.seedsused.add(false);
        run("INSERT INTO seeds(session, seed, issued, used) VALUES(?, ?, ?, 0)", "iii", c.sessionrow, (long long)seed, (long long)(nowus()/1000));
        return seed;
    }

    // when the witness sent beat n, -1 if it never did or no longer remembers
    static long long beatsentat(const client &c, uint n)
    {
        if(!n || n > c.beats || c.beats - n >= BEATKEEP) return -1;
        return c.beatsent[n % BEATKEEP];
    }

    static void sendbeat(client &c)
    {
        c.beats++;
        c.beatsent[c.beats % BEATKEEP] = (long long)nowus();
        vector<uchar> p;
        sbr2::byteswriter(p).var(c.beats);
        sendmsg(c, WM_BEAT, p);
    }

    static void sendseed(client &c)
    {
        vector<uchar> p;
        sbr2::byteswriter(p).u32(newseed(c));
        sendmsg(c, WM_SEED, p);
    }

    // After a run stops, the client may already have spent its seed on a map start it can no longer stream (the
    // next map of a stopped campaign run), and only a streamed run's seed is replaced; without another, every
    // later map would play unwitnessed. Unused seeds per session are capped.
    enum { MAXSPARESEEDS = 16 };
    static void spareseed(client &c)
    {
        int unused = 0;
        loopv(c.seedsused) if(!c.seedsused[i]) unused++;
        if(unused < MAXSPARESEEDS) sendseed(c);
    }

    static void livestart(client &c, witnessrun &r);
    static void livecontinue(client &c, witnessrun &r);
    static void releaseidle(long long session);
    static void queuebatch(long long row);
    static void livemore(witnessrun &r);
    static void liveend(witnessrun &r);
    static void liveabandon(witnessrun &r);

    // the run is no longer watched; its file stays as far as it got
    static void closerun(witnessrun &r, const char *why)
    {
        if(r.done) return;
        r.done = true;
        DELETEP(r.file);
        liveabandon(r);
        run("UPDATE runs SET stop = ?, violations = ?, maxlagms = ?, ended = ? WHERE id = ?", "siiii", why, (long long)r.violations, (long long)r.maxlagms, (long long)(nowus()/1000), r.row);
    }

    static void stoprun(client &c, witnessrun &r, const char *why)
    {
        if(r.done) return;
        closerun(r, why);
        vector<uchar> p;
        sbr2::byteswriter w(p);
        w.var(r.runid);
        w.str(why);
        sendmsg(c, WM_RUNSTOP, p);
        spareseed(c);
        conoutf("%s: run %d stopped by the witness: %s", c.addressname, r.runid, why);
    }

    static void refuse(client &c, witnessrun &r, const char *why)
    {
        if(r.refused[0] || r.done) return;
        copystring(r.refused, why);
        r.done = true;
        liveabandon(r);
        run("UPDATE runs SET refused = ?, ended = ? WHERE id = ?", "sii", why, (long long)(nowus()/1000), r.row);
        vector<uchar> p;
        sbr2::byteswriter w(p);
        w.var(r.runid);
        w.str(why);
        sendmsg(c, WM_RUNERROR, p);
        spareseed(c);
        conoutf("%s: run %d refused: %s", c.addressname, r.runid, why);
    }

    static void sign(client &c, witnessrun &r, int scope, int segment, const uchar *hash, const vector<uchar> &extras)
    {
        sbr2::signature s;
        s.scope = scope;
        s.segment = segment;
        memcpy(s.session, c.session, sizeof(s.session));
        memcpy(s.nonce, c.nonce, sizeof(s.nonce));
        memcpy(s.installkey, c.installid, sizeof(s.installkey));
        s.counter = ++signcounter;
        s.recvus = nowus();
        memcpy(s.hash, hash, sbr2::HASHSIZE);
        s.extras = extras;
        s.sign(signingseed);
        vector<uchar> payload;
        s.write(payload);
        run("INSERT INTO signatures(run, scope, segment, recvus, payload) VALUES(?, ?, ?, ?, ?)", "iiiib", r.row, (long long)scope, (long long)segment, (long long)s.recvus, payload.getbuf(), payload.length());
        r.signatures.add(payload);
        vector<uchar> msg;
        sbr2::byteswriter w(msg);
        w.var(r.runid);
        w.bytes(payload.getbuf(), payload.length());
        sendmsg(c, WM_SIGN, msg);
    }

    static bool checkcommitments(client &c, witnessrun &r, int below)
    {
        for(int i = 0; i < r.committedticks.length(); i++)
        {
            int tick = r.committedticks[i];
            if(tick >= below) continue;
            uint *want = r.stored.access(tick);
            if(!want || *want != r.committedhashes[i])
            {
                defformatstring(why, "the state hash committed for tick %d (%08x) does not match the replay (%s%08x)", tick, r.committedhashes[i], want ? "" : "none, ", want ? *want : 0);
                refuse(c, r, why);
                return false;
            }
            r.committedticks.remove(i);
            r.committedhashes.remove(i--);
        }
        return true;
    }

    // A client keeps playing the map it loaded when its connection drops, so after it reconnects (the witness
    // may have restarted) its lives carry a seed from an earlier session of the same install.
    enum { EARLIERSEEDHOURS = 24 };
    static bool earlierseed(const client &c, uint seed)
    {
        long long since = (long long)(nowus()/1000) - EARLIERSEEDHOURS*3600LL*1000;
        return scalar("SELECT COUNT(*) FROM seeds d JOIN sessions s ON s.id = d.session WHERE d.seed = ? AND s.installkey = ? AND d.issued > ?",
                      "isi", (long long)seed, c.installhex, since) > 0;
    }

    // a newly parsed chunk of a run's file
    static void handlechunk(client &c, witnessrun &r, const sbr2::chunk &ch)
    {
        sbr2::bytesreader b(ch.data.getbuf(), ch.data.length());
        if(!memcmp(ch.type, "META", 4)) noteheader(r.row, ch.data);
        else if(!memcmp(ch.type, "ATTM", 4))
        {
            string map;
            int index = int(b.var());
            b.str(map, sizeof(map));
            b.u32(); b.u8(); b.u32();
            uint seed = b.u32();
            string team;
            b.str(team, sizeof(team));
            b.svar(); b.var(); b.var();
            r.lastinput = int(b.var());
            // The next map of a chained run counts its ticks from 0 again: its state hashes are
            // its own, and its time is measured from now, without the map change's loading.
            if(index > 0 && b.ok)
            {
                if(!checkcommitments(c, r, INT_MAX)) return;
                r.stored.clear();
                r.committedticks.setsize(0);
                r.committedhashes.setsize(0);
                r.t0 = nowus();
                r.starttick = r.lastinput;
                r.starthi = (long long)r.t0;
                r.startlo = beatsentat(c, r.lastbeat);
            }
            int found = c.seeds.find(seed);
            if(!b.ok || (found < 0 && !earlierseed(c, seed))) { r.seedsok = false; run("UPDATE runs SET seedsok = 0 WHERE id = ?", "i", r.row); }
            else if(found >= 0 && !c.seedsused[found]) { c.seedsused[found] = true; run("UPDATE seeds SET used = ? WHERE session = ? AND seed = ?", "iii", (long long)(nowus()/1000), c.sessionrow, (long long)seed); sendseed(c); }
            r.segticks = 0;
            if(r.livepid) livemore(r);
            else livestart(c, r);
        }
        else if(!memcmp(ch.type, "INPS", 4))
        {
            sbr2::bytesreader head(ch.data.getbuf(), ch.data.length());
            r.inpslo = int(head.var());
            r.segticks = int(head.var());
            // a new segment shows the run was still played at its first tick
            if(r.inpslo - r.lastinput > AFKTICKS) { stoprun(c, r, "no input for 30 seconds"); return; }
            vector<int> ticks, types;
            int lo = 0;
            aimprints(b, r.trail, r.prints, lo, &ticks, &types);
            loopv(ticks) if(i < types.length() && types[i] != EVENT_SETTING) r.lastinput = max(r.lastinput, ticks[i]);
        }
        else if(!memcmp(ch.type, "HASH", 4))
        {
            int n = int(b.var()), tick = r.inpslo;
            if(!b.ok || n < 0 || n > b.left()) { refuse(c, r, "unreadable HASH chunk"); return; }
            vector<int> ticks;
            loopi(n) { tick += int(b.var()); ticks.add(tick); }
            loopi(n) r.stored[ticks[i]] = b.u32();
        }
        else if(!memcmp(ch.type, "SEGE", 4))
        {
            if(!checkcommitments(c, r, r.inpslo + r.segticks)) return;
            int index = r.reader.heads.length() / sbr2::HASHSIZE - 1;
            vector<uchar> none;
            sign(c, r, sbr2::signature::SEGMENT, index, &r.reader.heads[index * sbr2::HASHSIZE], none);
            run("UPDATE runs SET segments = ? WHERE id = ?", "ii", (long long)(index + 1), r.row);
            // the hub passes closed segments on to spectators from the file
            if(r.file) r.file->flush();
            livemore(r);
        }
        else if(!memcmp(ch.type, "RSLT", 4))
        {
            r.reachedend = b.u8() != 0;
        }
        else if(!memcmp(ch.type, "END ", 4))
        {
            if(!checkcommitments(c, r, INT_MAX)) return;
            vector<uchar> extras;
            sbr2::kvwriter kv;
            kv.boolean("realtime", r.violations == 0);
            kv.var("violations", r.violations);
            kv.var("maxlagms", r.maxlagms);
            kv.boolean("seedsok", r.seedsok);
            kv.build(extras);
            sign(c, r, sbr2::signature::FINAL, 0, r.reader.content, extras);
            r.done = r.ended = true;
            string hex;
            tohexstr(r.reader.content, sbr2::HASHSIZE, hex);
            run("UPDATE runs SET finished = 1, content = ?, violations = ?, maxlagms = ?, ended = ?, reachedend = ? WHERE id = ?", "siiiii", hex, (long long)r.violations, (long long)r.maxlagms, (long long)(nowus()/1000), (long long)(r.reachedend ? 1 : 0), r.row);
            if(r.file)
            {
                loopv(r.signatures) { vector<uchar> chunk; sbr2::appendchunk(chunk, "sIGN", r.signatures[i]); r.file->write(chunk.getbuf(), chunk.length()); }
                DELETEP(r.file);
            }
            conoutf("%s: run %d signed: %d segments, %d bytes, %s, %d violations, max lag %d ms", c.addressname, r.runid, r.reader.segment, r.bytes, r.seedsok ? "witness seeds" : "unknown seed", r.violations, r.maxlagms);
            if(r.reachedend && printkeep)
            {
                storeprints(r.row, r.prints);
                checkcopy(r.row);
            }
            r.prints.setsize(0);
            if(r.livepid) liveend(r);
            else if(resimexe[0]) queuebatch(r.row);
        }
    }

    // why the client can't start another run now, or NULL
    static const char *runlimit(client &c)
    {
        long long now = nowus()/1000, disk = freedisk();
        if(disk >= 0 && disk < limit(L_FREEDISK)) { conoutf("the disk is nearly full (%lld MB free): new runs are refused", disk >> 20); return "the witness is out of storage"; }
        if(scalar("SELECT COUNT(*) FROM runs WHERE installkey = ? AND started > ?", "si", c.installhex, now - MINUTE) >= limit(L_RUNSPERMINUTE)) return "too many runs this minute";
        if(scalar("SELECT COUNT(*) FROM runs WHERE installkey = ? AND started > ?", "si", c.installhex, now - HOUR) >= limit(L_RUNSPERHOUR)) return "too many runs this hour";
        if(scalar("SELECT COUNT(*) FROM runs r JOIN sessions s ON s.id = r.session WHERE s.host = ? AND r.started > ?", "si", c.host, now - MINUTE) >= limit(L_ADDRESSRUNSPERMINUTE)) return "too many runs from this address this minute";
        if(scalar("SELECT COALESCE(SUM(bytes), 0) FROM runs WHERE installkey = ? AND started > ?", "si", c.installhex, now - DAY) >= limit(L_BYTESPERDAY)) return "too much data today";
        if(scalar("SELECT COALESCE(SUM(r.bytes), 0) FROM runs r JOIN sessions s ON s.id = r.session WHERE s.host = ? AND r.started > ?", "si", c.host, now - DAY) >= limit(L_ADDRESSBYTESPERDAY)) return "too much data from this address today";
        return NULL;
    }

    // A new run can only continue the newest one, so older runs that are over are freed: each holds its
    // stream reader's buffers and decompression context, megabytes over a long session.
    static void freeoldruns(client &c)
    {
        for(int i = c.runs.length() - 3; i >= 0; i--) if(c.runs[i]->done && !c.runs[i]->livepid) delete c.runs.remove(i);
    }

    static witnessrun *findrun(client &c, int runid)
    {
        loopv(c.runs) if(c.runs[i]->runid == runid) return c.runs[i];
        return NULL;
    }

    static void handlemessage(client &c, int type, const uchar *p, int len)
    {
        sbr2::bytesreader b(p, len);
        int runid = int(b.var());
        if(!b.ok) { c.closing = true; return; }
        witnessrun *r = findrun(c, runid);
        switch(type)
        {
            case WM_RUNSTART:
            {
                if(r) { c.closing = true; return; }
                loopv(c.runs) if(!c.runs[i]->done) closerun(*c.runs[i], "a new run started");
                freeoldruns(c);
                int kind = int(b.var()), starttick = int(b.var()), continues = kind == WITNESSRUN_CHAIN ? int(b.var()) : -1;
                bool beats = b.left() > 0;
                uint beat = beats ? uint(b.var()) : 0;
                witnessrun *before = continues >= 0 ? findrun(c, continues) : NULL;
                loopv(c.runs) if(c.runs[i]->runid > continues) before = NULL;
                if(continues < 0) releaseidle(c.sessionrow);
                const char *toomuch = runlimit(c);
                r = c.runs.add(new witnessrun);
                r->runid = runid;
                r->kind = kind;
                r->starttick = starttick;
                r->t0 = nowus();
                r->beats = beats;
                r->starthi = (long long)r->t0;
                r->startlo = beatsentat(c, beat);
                r->lastbeat = beat;
                defformatstring(dir, "%s/runs/%s", datadir, c.installhex);
                mkdir(dir, 0755);
                defformatstring(file, "%s/%lld-%d.sbr", dir, c.sessionrow, runid);
                r->file = openrawfile(file, "wb");
                r->row = run("INSERT INTO runs(session, runid, installkey, kind, starttick, started, file) VALUES(?, ?, ?, ?, ?, ?, ?)", "iisiiis",
                    c.sessionrow, (long long)runid, c.installhex, (long long)r->kind, (long long)r->starttick, (long long)(r->t0/1000), file);
                if(toomuch) { refuse(c, *r, toomuch); DELETEP(r->file); break; }
                if(continues >= 0)
                {
                    if(!before || !before->ended) { refuse(c, *r, "it continues a run the witness did not see end"); break; }
                    r->follows = before->row;
                    run("UPDATE runs SET follows = ? WHERE id = ?", "ii", before->row, r->row);
                    livecontinue(c, *r);
                }
                break;
            }
            case WM_DATA:
            {
                if(!r || r->done) return;
                int n = b.left();
                if(r->bytes + n > limit(L_RUNBYTES)) { refuse(c, *r, "the run is too long"); DELETEP(r->file); return; }
                r->bytes += n;
                if(r->file) r->file->write(b.p, n);
                if(!r->reader.feed(b.p, n, sbr2::KNOWNCHUNKS)) { refuse(c, *r, r->reader.error); return; }
                while(r->seenchunks < r->reader.chunks.length() && !r->done) handlechunk(c, *r, *r->reader.chunks[r->seenchunks++]);
                run("UPDATE runs SET bytes = ? WHERE id = ?", "ii", (long long)r->bytes, r->row);
                break;
            }
            case WM_TICK:
            {
                if(!r || r->done) return;
                int tick = int(b.var());
                uint hash = b.u32();
                uint beat = b.left() > 0 ? uint(b.var()) : 0;
                if(!b.ok) { c.closing = true; return; }
                long long now = (long long)nowus(), played = (long long)(tick - r->starttick) * 5000;
                if(r->beats)
                {
                    if(beat > r->lastbeat) r->lastbeat = beat;
                    long long after = beatsentat(c, beat);
                    if(after >= 0)
                    {
                        long long slow = (after - r->starthi - played) / 1000;
                        if(slow > LAG) r->violations++;
                        r->maxlagms = max(r->maxlagms, int(slow));
                    }
                    if(r->startlo >= 0 && (played - (now - r->startlo)) / 1000 > LEAD) r->violations++;
                }
                else
                {
                    long long lag = (now - ((long long)r->t0 + played)) / 1000;
                    if(lag > LAG || lag < -LEAD) r->violations++;
                    r->maxlagms = max(r->maxlagms, int(lag));
                }
                uint *want = r->stored.access(tick);
                if(want && *want != hash)
                {
                    defformatstring(why, "the state hash committed for tick %d (%08x) does not match the replay (%08x)", tick, hash, *want);
                    refuse(c, *r, why);
                }
                else if(!want) { r->committedticks.add(tick); r->committedhashes.add(hash); }
                break;
            }
            case WM_STOP:
            {
                if(!r || r->done) return;
                string reason;
                b.str(reason, sizeof(reason));
                closerun(*r, reason);
                spareseed(c);
                conoutf("%s: run %d stopped: %s", c.addressname, runid, reason);
                break;
            }
            default: c.closing = true; return;
        }
    }

    static void handshakemessage(client &c, const uchar *msg, int len)
    {
        vector<uchar> payload;
        if(!c.hs->readmessage(msg, len, payload)) { conoutf("%s: handshake refused", c.addressname); c.closing = true; return; }
        if(c.hs->step == 1)
        {
            noise::randombytes(c.session, sizeof(c.session));
            noise::randombytes(c.nonce, sizeof(c.nonce));
            copystring(c.host, c.addressname);
            char *port = strrchr(c.host, ':');
            if(port) *port = '\0';
            c.sessionrow = run("INSERT INTO sessions(session, address, host, started) VALUES(?, ?, ?, ?)", "sssi", "", c.addressname, c.host, (long long)(nowus()/1000));
            vector<uchar> hello, out;
            sbr2::byteswriter w(hello);
            w.u8(WITNESSPROTO);
            w.bytes(c.session, sizeof(c.session));
            w.bytes(c.nonce, sizeof(c.nonce));
            w.u64(nowus());
            w.u32(newseed(c));
            if(!c.hs->writemessage(hello.getbuf(), hello.length(), out)) { c.closing = true; return; }
            frame(c, out);
            return;
        }
        payload.add('\0');
        copystring(c.build, (const char *)payload.getbuf());
        c.hs->split(c.send, c.recv);
        sbr2::installkeyid(c.hs->remotestatic(), c.installid);
        tohexstr(c.installid, sizeof(c.installid), c.installhex);
        long long now = nowus()/1000;
        if(!scalar("SELECT COUNT(*) FROM installs WHERE installkey = ?", "s", c.installhex))
        {
            if(scalar("SELECT COUNT(*) FROM installs WHERE host = ? AND firstseen > ?", "si", c.host, now - DAY) >= limit(L_NEWINSTALLS))
            {
                conoutf("%s: refused: too many new installs from this address today", c.addressname);
                run("DELETE FROM sessions WHERE id = ?", "i", c.sessionrow);
                c.sessionrow = -1;
                c.closing = true;
                return;
            }
            run("INSERT INTO installs(installkey, host, firstseen) VALUES(?, ?, ?)", "ssi", c.installhex, c.host, now);
        }
        string sessionhex;
        tohexstr(c.session, sizeof(c.session), sessionhex);
        string noncehex;
        tohexstr(c.nonce, sizeof(c.nonce), noncehex);
        string installpub;
        tohexstr(c.hs->remotestatic(), 32, installpub);
        run("UPDATE sessions SET session = ?, nonce = ?, installkey = ?, build = ?, installpub = ? WHERE id = ?", "sssssi", sessionhex, noncehex, c.installhex, c.build, installpub, c.sessionrow);
        DELETEP(c.hs);
        c.open = true;
        conoutf("%s: session %s, player %s, %s", c.addressname, sessionhex, c.installhex, c.build);
    }

    // An empty first frame asks for the witness's public keys, which a client saves the first
    // time it uses an address: "SBRW", u8 version, the channel key, the signing key.
    static void answerkeys(client &c)
    {
        vector<uchar> reply;
        reply.put((const uchar *)"SBRW", 4);
        reply.add(1);
        uchar pub[32];
        noise::publickey(channelkey, pub);
        reply.put(pub, 32);
        sbr2::publickey(signingseed, pub);
        reply.put(pub, 32);
        frame(c, reply);
        c.answered = c.closing = true;
    }

    static void handleinput(client &c)
    {
        int pos = 0;
        while(!c.closing && c.in.length() - pos >= 2)
        {
            int len = (c.in[pos] << 8) | c.in[pos+1];
            if(c.in.length() - pos - 2 < len) break;
            const uchar *msg = c.in.getbuf() + pos + 2;
            if(!c.open && !len && c.hs && c.hs->step == 0) { answerkeys(c); pos += 2; break; }
            if(!c.open) handshakemessage(c, msg, len);
            else
            {
                vector<uchar> plain;
                if(!c.recv.decrypt(NULL, 0, msg, len, plain) || plain.empty()) { conoutf("%s: damaged or replayed message", c.addressname); c.closing = true; break; }
                handlemessage(c, plain[0], plain.getbuf() + 1, plain.length() - 1);
            }
            pos += 2 + len;
        }
        c.in.remove(0, pos);
        if(c.in.length() > 2*noise::MAXMESSAGE) c.closing = true;
    }

    static void dropclient(int i)
    {
        client &c = *clients[i];
        loopvj(c.runs) if(!c.runs[j]->done)
        {
            witnessrun &r = *c.runs[j];
            DELETEP(r.file);
            liveabandon(r);
            run("UPDATE runs SET stop = 'disconnected', violations = ?, maxlagms = ?, ended = ? WHERE id = ?", "iiii", (long long)r.violations, (long long)r.maxlagms, (long long)(nowus()/1000), r.row);
        }
        if(c.sessionrow >= 0) run("UPDATE sessions SET ended = ? WHERE id = ?", "ii", (long long)(nowus()/1000), c.sessionrow);
        releaseidle(c.sessionrow);
        conoutf("%s: disconnected", c.addressname);
        delete clients.remove(i);
    }

    // Re-simulations, one sauer_resim -L process each, playing one or more runs in turn. Its
    // stdin says when the file it plays has grown ("more") and when it is final ("end"); after a
    // run's JSON line it waits for the next run of the same life, which it plays on from the
    // state the run ended in ("next\t<file>\t<json file>"), or for EOF. A live job plays runs
    // while they stream; a batch job plays finished files (one batch job at a time, from
    // resimqueue), a run that continues others after them.
    struct jobrun
    {
        long long row;
        string out;
        bool judge, ended;
        unsigned long long since; // when the run ended, or when its batch job started
    };
    struct resimjob
    {
        pid_t pid;
        int input;               // the write end of its stdin, -1 once closed
        bool live;
        long long session, lastrow; // live: the session it plays for, and the last run it was given
        vector<jobrun> runs;     // waiting for their JSON line, in order
        unsigned long long idle; // live: since when it has had no run to play, 0 while it has one
        unsigned long long told; // when it was last given input
    };
    static vector<resimjob *> resimjobs;
    static int maxlive = 4;
    enum { CHAINWAIT = 5 }; // seconds a live job waits for the next run of the life
    enum { LIVESTALL = 600 }; // seconds a live job may go without input while none of its runs has ended

    static bool jsonfield(const char *json, const char *key, char *out, int outlen)
    {
        defformatstring(pattern, "\"%s\":", key);
        const char *p = strstr(json, pattern);
        if(!p) return false;
        p += strlen(pattern);
        int n = 0;
        if(*p == '"') { p++; while(p[n] && p[n] != '"' && n < outlen-1) n++; }
        else while(p[n] && p[n] != ',' && p[n] != '}' && n < outlen-1) n++;
        memcpy(out, p, n);
        out[n] = '\0';
        return true;
    }

    static bool rowtext(const char *sql, long long row, int columns, char (*out)[MAXSTRLEN])
    {
        sqlite3_stmt *st = NULL;
        if(sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) return false;
        sqlite3_bind_int64(st, 1, row);
        bool found = sqlite3_step(st) == SQLITE_ROW;
        if(found) loopi(columns) { const unsigned char *t = sqlite3_column_text(st, i); copystring(out[i], t ? (const char *)t : ""); }
        sqlite3_finalize(st);
        return found;
    }

    // after a run ended: does it repeat an earlier run of another install?
    static void checkcopy(long long row)
    {
        sqlite3_stmt *st = NULL;
        const char *sql =
            "SELECT p2.run, COUNT(DISTINCT p1.hash), (SELECT COUNT(DISTINCT hash) FROM prints WHERE run = ?1) FROM prints p1 "
            "JOIN prints p2 ON p2.hash = p1.hash AND p2.run != p1.run JOIN runs r1 ON r1.id = p1.run JOIN runs r2 ON r2.id = p2.run "
            "WHERE p1.run = ?1 AND r2.installkey != r1.installkey AND r2.started <= r1.started GROUP BY p2.run ORDER BY 2 DESC LIMIT 1";
        if(sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) return;
        sqlite3_bind_int64(st, 1, row);
        long long other = -1;
        int matched = 0, total = 0;
        if(sqlite3_step(st) == SQLITE_ROW) { other = sqlite3_column_int64(st, 0); matched = sqlite3_column_int(st, 1); total = sqlite3_column_int(st, 2); }
        sqlite3_finalize(st);
        if(other < 0 || matched < PRINTMIN || matched*4 < total) return;
        run("INSERT INTO flags(run, kind, other, matched, total, created) VALUES(?, 'copy', ?, ?, ?, ?)", "iiiii", row, other, (long long)matched, (long long)total, (long long)(nowus()/1000));
        conoutf("run %lld: its aim matches run %lld (%d of %d fingerprints), flagged for review", row, other, matched, total);
    }

    // -P: fingerprints and header for runs stored before the witness took them, then the copy
    // check; run times and bests from earlier valid verdicts, without announcing them
    static void backfillprints()
    {
        vector<long long> rows;
        vector<bool> needprints;
        sqlite3_stmt *st = NULL;
        if(sqlite3_prepare_v2(db, "SELECT id, ?1 AND IFNULL(runtimems, 0) > 0 AND id NOT IN (SELECT DISTINCT run FROM prints) FROM runs WHERE map IS NULL OR runkind IS NULL OR (?1 AND IFNULL(runtimems, 0) > 0 AND id NOT IN (SELECT DISTINCT run FROM prints)) ORDER BY started", -1, &st, NULL) != SQLITE_OK) return;
        sqlite3_bind_int(st, 1, printkeep ? 1 : 0);
        while(sqlite3_step(st) == SQLITE_ROW) { rows.add(sqlite3_column_int64(st, 0)); needprints.add(sqlite3_column_int(st, 1) != 0); }
        sqlite3_finalize(st);
        loopv(rows)
        {
            string f[1];
            if(!rowtext("SELECT file FROM runs WHERE id = ?", rows[i], 1, f)) continue;
            stream *in = openrawfile(f[0], "rb");
            if(!in) continue;
            vector<uchar> buf;
            uchar chunk[65536];
            for(size_t n; (n = in->read(chunk, sizeof(chunk))) > 0;) buf.put(chunk, int(n));
            delete in;
            sbr2::streamreader rd;
            rd.feed(buf.getbuf(), buf.length(), sbr2::KNOWNCHUNKS);
            aimtrail t;
            vector<unsigned long long> prints;
            loopvj(rd.chunks) if(!memcmp(rd.chunks[j]->type, "META", 4)) { noteheader(rows[i], rd.chunks[j]->data); break; }
            loopvj(rd.chunks) if(!memcmp(rd.chunks[j]->type, "INPS", 4))
            {
                sbr2::bytesreader b(rd.chunks[j]->data.getbuf(), rd.chunks[j]->data.length());
                int lo = 0;
                aimprints(b, t, prints, lo);
            }
            if(needprints[i]) storeprints(rows[i], prints);
        }
        loopv(rows) if(needprints[i]) checkcopy(rows[i]);
        conoutf("fingerprints and headers for %d earlier runs", rows.length());
        run("UPDATE runs SET runtimems = CASE WHEN json_extract(resim, '$.finished') THEN json_extract(resim, '$.runtime_ms') ELSE 0 END WHERE runtimems IS NULL AND json_valid(resim)", "");
        run("INSERT OR IGNORE INTO bests(map, runkind, mode, installkey, runtimems, run, achieved) "
            "SELECT map, runkind, mode, installkey, MIN(runtimems), id, judged FROM runs WHERE verdict = 'valid' AND runtimems > 0 AND map != '' AND runkind != '' GROUP BY map, runkind, mode, installkey", "");
        conoutf("bests: %lld", scalar("SELECT COUNT(*) FROM bests", ""));
    }

    static resimjob *findjob(pid_t pid)
    {
        loopv(resimjobs) if(resimjobs[i]->pid == pid) return resimjobs[i];
        return NULL;
    }

    static void jobout(long long row, char *out)
    {
        nformatstring(out, MAXSTRLEN, "%s/resimhome/resim-%lld.json", datadir, row);
    }

    static bool runfile(long long row, char *file)
    {
        string f[1];
        if(!rowtext("SELECT file FROM runs WHERE id = ?", row, 1, f)) return false;
        copystring(file, f[0], MAXSTRLEN);
        return true;
    }

    // Map versions: every race map file the witness has had, as <data dir>/mapversions/<BLAKE3 hex>
    // (a cfg hashed over LF line ends, as replays record it). sauer_resim -m loads each run's maps
    // in the version the run recorded, so a map updated in place keeps its earlier runs verifiable.
    // The files are copies, not links: a map overwritten in place must not change a stored version.
    static string mapversions = "";

    static bool readwhole(const char *file, vector<uchar> &out)
    {
        FILE *f = fopen(file, "rb");
        if(!f) return false;
        uchar buf[65536];
        size_t n;
        while((n = fread(buf, 1, sizeof(buf), f)) > 0) out.put(buf, int(n));
        bool ok = !ferror(f);
        fclose(f);
        return ok;
    }

    // 1: stored, 0: already stored, -1: failed
    static int storemapversion(const char *file, bool text, string &hex)
    {
        vector<uchar> data;
        if(!readwhole(file, data)) return -1;
        int len = data.length();
        if(text)
        {
            int n = 0;
            loopi(len) if(data[i] != '\r' || i+1 >= len || data[i+1] != '\n') data[n++] = data[i];
            len = n;
        }
        uchar hash[32];
        blake3_hasher h;
        blake3_hasher_init(&h);
        blake3_hasher_update(&h, data.getbuf(), len);
        blake3_hasher_finalize(&h, hash, sizeof(hash));
        tohexstr(hash, 32, hex);
        defformatstring(dest, "%s/%s", mapversions, hex);
        struct stat st;
        if(!stat(dest, &st)) return 0;
        data.setsize(0);
        if(!readwhole(file, data)) return -1;
        defformatstring(tmp, "%s.tmp", dest);
        FILE *f = fopen(tmp, "wb");
        if(!f) return -1;
        bool ok = fwrite(data.getbuf(), 1, data.length(), f) == size_t(data.length());
        if(fclose(f)) ok = false;
        if(!ok || rename(tmp, dest)) { unlink(tmp); return -1; }
        return 1;
    }

    static bool mapfilename(const char *name, bool &text)
    {
        const char *dot = strrchr(name, '.');
        if(!dot || dot == name) return false;
        text = !strcmp(dot, ".cfg");
        return text || !strcmp(dot, ".ogz");
    }

    // stores the race maps' files that are new or changed since the last scan
    static void scanmapversions()
    {
        struct stamp { string name; long long size, mtime; };
        static vector<stamp> seen;
        if(!resimpackages[0] || !mapversions[0]) return;
        defformatstring(dir, "%s/packages/base", resimpackages);
        DIR *d = opendir(dir);
        if(!d) return;
        int files = 0, stored = 0, failed = 0;
        while(dirent *e = readdir(d))
        {
            bool text;
            if(!mapfilename(e->d_name, text)) continue;
            defformatstring(file, "%s/%s", dir, e->d_name);
            struct stat st;
            if(stat(file, &st) || !S_ISREG(st.st_mode)) continue;
            files++;
            stamp *s = NULL;
            loopv(seen) if(!strcmp(seen[i].name, e->d_name)) { s = &seen[i]; break; }
            if(s && s->size == (long long)st.st_size && s->mtime == (long long)st.st_mtime) continue;
            string hex;
            int got = storemapversion(file, text, hex);
            if(got < 0) { failed++; continue; }
            if(got > 0) { stored++; conoutf("map versions: stored %s as %s", e->d_name, hex); }
            if(!s) { s = &seen.add(); copystring(s->name, e->d_name); }
            s->size = st.st_size;
            s->mtime = st.st_mtime;
        }
        closedir(d);
        if(stored || failed) conoutf("map versions: %d race map files, %d new versions stored%s", files, stored, failed ? ", some could not be stored" : "");
    }

    static void pollmapversions()
    {
        static long long last = 0;
        long long now = (long long)(nowus() / 1000);
        if(now - last < 60000) return;
        last = now;
        scanmapversions();
    }

    static resimjob *startjob(const char *file, const char *out, bool live)
    {
        defformatstring(home, "%s/resimhome", datadir);
        mkdir(home, 0700);
        uchar pub[32];
        sbr2::publickey(signingseed, pub);
        string pubhex;
        tohexstr(pub, 32, pubhex);
        defformatstring(qarg, "-q%s", home);
        defformatstring(oarg, "-o%s", resimoverrides);
        defformatstring(karg, "-k%s", resimpackages);
        defformatstring(varg, "-V%s", pubhex);
        defformatstring(marg, "-m%s", mapversions);
        int fds[2] = { -1, -1 };
        if(pipe(fds) < 0) { conoutf("judge for %s not started: pipe: %s", file, strerror(errno)); return NULL; }
        pid_t pid = fork();
        if(pid < 0) { conoutf("judge for %s not started: fork: %s", file, strerror(errno)); close(fds[0]); close(fds[1]); return NULL; }
        if(!pid)
        {
            struct rlimit cpu = { RESIMCPU, RESIMCPU };
            setrlimit(RLIMIT_CPU, &cpu);
            setpriority(PRIO_PROCESS, 0, 10);
            int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0600), null = open("/dev/null", O_RDWR);
            dup2(fds[0], 0);
            close(fds[0]);
            close(fds[1]);
            if(fd >= 0) dup2(fd, 1);
            if(null >= 0) dup2(null, 2);
            if(chdir(resimdata) < 0) _exit(3);
            const char *argv[10];
            int n = 0;
            argv[n++] = resimexe;
            argv[n++] = qarg;
            if(resimoverrides[0]) argv[n++] = oarg;
            if(resimpackages[0]) argv[n++] = karg;
            argv[n++] = varg;
            if(mapversions[0]) argv[n++] = marg;
            argv[n++] = "-L";
            argv[n++] = file;
            argv[n] = NULL;
            execv(resimexe, (char * const *)argv);
            _exit(3);
        }
        close(fds[0]);
        fcntl(fds[1], F_SETFD, FD_CLOEXEC);
        fcntl(fds[1], F_SETFL, fcntl(fds[1], F_GETFL) | O_NONBLOCK);
        resimjob *job = new resimjob;
        job->pid = pid;
        job->input = fds[1];
        job->live = live;
        job->session = job->lastrow = -1;
        job->idle = 0;
        job->told = nowus();
        resimjobs.add(job);
        return job;
    }

    static void addrun(resimjob &job, long long row, bool judge, bool ended)
    {
        jobrun &r = job.runs.add();
        r.row = row;
        jobout(row, r.out);
        r.judge = judge;
        r.ended = ended;
        r.since = nowus();
        job.lastrow = row;
        job.idle = 0;
    }

    static int livejobs()
    {
        int n = 0;
        loopv(resimjobs) if(resimjobs[i]->live) n++;
        return n;
    }

    static void closeinput(resimjob &job);

    // The pipe doesn't block: a judge that stopped reading its input is killed rather than the witness
    // waiting on it. Its runs then go to batch jobs like those of any live judge that fails.
    static void tell(resimjob &job, const char *line)
    {
        if(job.input < 0) return;
        job.told = nowus();
        int len = strlen(line);
        if(write(job.input, line, len) == len) return;
        conoutf("judge %d stopped reading its input: killed", int(job.pid));
        kill(job.pid, SIGKILL);
        closeinput(job);
    }

    static void closeinput(resimjob &job)
    {
        if(job.input >= 0) close(job.input);
        job.input = -1;
    }

    static void tellnext(resimjob &job, long long row)
    {
        string file, out;
        if(!runfile(row, file)) return;
        jobout(row, out);
        defformatstring(line, "next\t%s\t%s\n", file, out);
        tell(job, line);
    }

    // a finished run, after the runs it continues, in one process
    static void startbatch(long long row)
    {
        vector<long long> chain;
        for(long long at = row; at >= 0 && chain.length() < 10000;)
        {
            chain.add(at);
            string follows[1];
            at = rowtext("SELECT follows FROM runs WHERE id = ?", at, 1, follows) && follows[0][0] ? atoll(follows[0]) : -1;
        }
        string file, out;
        if(!runfile(chain.last(), file)) return;
        jobout(chain.last(), out);
        resimjob *job = startjob(file, out, false);
        if(!job) return;
        for(int i = chain.length()-1; i >= 0; i--)
        {
            if(i < chain.length()-1) tellnext(*job, chain[i]);
            tell(*job, "end\n");
            addrun(*job, chain[i], i == 0, true);
        }
        closeinput(*job);
    }

    static void livestart(client &c, witnessrun &r)
    {
        if(!resimexe[0] || r.done || !r.file || r.follows >= 0 || livejobs() >= maxlive) return;
        r.file->flush();
        string file, out;
        if(!runfile(r.row, file)) return;
        jobout(r.row, out);
        resimjob *job = startjob(file, out, true);
        if(!job) return;
        job->session = c.sessionrow;
        addrun(*job, r.row, true, false);
        r.livepid = job->pid;
    }

    // the next run of a life: the job that played the run it continues plays it on
    static void livecontinue(client &c, witnessrun &r)
    {
        loopv(resimjobs)
        {
            resimjob &job = *resimjobs[i];
            if(!job.live || job.input < 0 || job.session != c.sessionrow || job.lastrow != r.follows) continue;
            if(r.file) r.file->flush();
            tellnext(job, r.row);
            addrun(job, r.row, true, false);
            r.livepid = job.pid;
            return;
        }
    }

    // a live job that has played its runs isn't kept for a session that starts something else
    static void releaseidle(long long session)
    {
        loopv(resimjobs) if(resimjobs[i]->live && resimjobs[i]->session == session && resimjobs[i]->runs.empty()) closeinput(*resimjobs[i]);
    }

    static jobrun *livejobrun(witnessrun &r, resimjob *&job)
    {
        job = r.livepid ? findjob(r.livepid) : NULL;
        if(job) loopv(job->runs) if(job->runs[i].row == r.row) return &job->runs[i];
        return NULL;
    }

    static void livemore(witnessrun &r)
    {
        resimjob *job = NULL;
        if(!livejobrun(r, job) || !r.file) return;
        r.file->flush();
        tell(*job, "more\n");
    }

    // after the file is final: closed, with the witness's signatures
    static void liveend(witnessrun &r)
    {
        resimjob *job = NULL;
        jobrun *run = livejobrun(r, job);
        r.livepid = 0;
        if(!run) { if(resimexe[0]) queuebatch(r.row); return; }
        tell(*job, "end\n");
        run->ended = true;
        run->since = nowus();
    }

    // the run stopped streaming: its job ends once it has written the runs before it
    static void liveabandon(witnessrun &r)
    {
        resimjob *job = NULL;
        jobrun *run = livejobrun(r, job);
        r.livepid = 0;
        if(!run) return;
        unlink(run->out);
        job->runs.remove(int(run - job->runs.getbuf()));
        closeinput(*job);
    }

    static client *sessionclient(long long sessionrow)
    {
        loopv(clients) if(clients[i]->sessionrow == sessionrow && clients[i]->open) return clients[i];
        return NULL;
    }

    // the verdict on a finished run, signed over its content hash
    // busy: judged unverified without a re-simulation, for that reason
    static void finishresim(const jobrun &job, bool live, int status, bool timedout, const char *busy = NULL)
    {
        long long row = job.row;
        char json[8192] = "";
        stream *in = openrawfile(job.out, "rb");
        if(in) { size_t n = in->read(json, sizeof(json) - 1); json[n] = '\0'; delete in; }
        string ok = "", desync = "", runtime = "", recorded = "", failed = "", missing = "", lifestart = "", ticks = "", finished = "";
        bool read = jsonfield(json, "ok", ok, sizeof(ok)) && jsonfield(json, "rules_failed", failed, sizeof(failed));
        jsonfield(json, "desync_tick", desync, sizeof(desync));
        jsonfield(json, "runtime_ms", runtime, sizeof(runtime));
        jsonfield(json, "recorded_runtime_ms", recorded, sizeof(recorded));
        jsonfield(json, "missing_files", missing, sizeof(missing));
        jsonfield(json, "lifestart", lifestart, sizeof(lifestart));
        jsonfield(json, "ticks", ticks, sizeof(ticks));
        jsonfield(json, "finished", finished, sizeof(finished));
        long long finishedms = !strcmp(finished, "true") ? atoi(runtime) : 0;
        string failednames = "";
        jsonfield(json, "failed", failednames, sizeof(failednames));
        // the judge's model_mismatch array, as "a, b"
        string models = "";
        if(const char *list = strstr(json, "\"model_mismatch\":["))
        {
            int n = 0;
            for(const char *p = list + strlen("\"model_mismatch\":["); *p && *p != ']' && n < MAXSTRLEN - 3; p++)
            {
                if(*p == '"') continue;
                if(*p == ',') { models[n++] = ','; models[n++] = ' '; }
                else models[n++] = *p;
            }
            models[n] = '\0';
        }
        string info[7];
        if(!rowtext("SELECT r.runid, r.content, r.violations, r.seedsok, r.session, s.session, s.nonce || ' ' || r.installkey FROM runs r JOIN sessions s ON s.id = r.session WHERE r.id = ?", row, 7, info)) return;
        const char *verdict = "valid";
        string reason = "", follows[1] = { "" }, before[2] = { "", "" };
        rowtext("SELECT follows FROM runs WHERE id = ?", row, 1, follows);
        if(busy) { verdict = "unverified"; copystring(reason, busy); }
        else if(timedout || !read || (WIFEXITED(status) && WEXITSTATUS(status) >= 2))
        {
            verdict = "unverified";
            copystring(reason, timedout ? "re-simulation timed out" : "re-simulation could not play the file");
        }
        else if(atoi(missing) > 0) { verdict = "unverified"; copystring(reason, "a map file is not available"); }
        else if(strstr(failednames, "data")) { verdict = "rejected"; copystring(reason, "the map files differ from the witness's copies"); }
        else if(strcmp(ok, "true"))
        {
            verdict = "rejected";
            if(atoi(desync) && models[0]) formatstring(reason, "the replay desynced at tick %s; your copies of these map models differ from the witness's: %s", desync, models);
            else if(atoi(desync)) formatstring(reason, "the replay desynced at tick %s", desync);
            else formatstring(reason, "the re-simulated run (%s ms) differs from the recorded one (%s ms)", runtime, recorded);
        }
        else if(atoi(failed) > 0) { verdict = "rejected"; formatstring(reason, "rules: %s", failednames); }
        else if(!strcmp(lifestart, "chained") != (follows[0][0] != 0)) { verdict = "unverified"; copystring(reason, "the run it continues was not re-simulated before it"); }
        else if(strcmp(lifestart, "ok") && strcmp(lifestart, "skipped") && strcmp(lifestart, "chained")) { verdict = "rejected"; formatstring(reason, "life start differs: %s", lifestart); }
        else if(atoi(info[2]) > 0) { verdict = "rejected"; copystring(reason, "not played in real time"); }
        else if(!atoi(info[3])) { verdict = "rejected"; copystring(reason, "a seed did not come from the witness"); }

        if(follows[0][0] && !strcmp(verdict, "valid") && rowtext("SELECT verdict, reason FROM runs WHERE id = ?", atoll(follows[0]), 2, before) && strcmp(before[0], "valid"))
        {
            verdict = !strcmp(before[0], "rejected") ? "rejected" : "unverified";
            formatstring(reason, "the run it continues is %s", before[0][0] ? before[0] : "not judged");
        }

        sbr2::signature sig;
        sig.scope = sbr2::signature::VERDICT;
        char *space = strchr(info[6], ' ');
        if(space) *space = '\0';
        sbr2::fromhex(info[5], sig.session, sizeof(sig.session));
        sbr2::fromhex(info[6], sig.nonce, sizeof(sig.nonce));
        if(space) sbr2::fromhex(space + 1, sig.installkey, sizeof(sig.installkey));
        sbr2::fromhex(info[1], sig.hash, sbr2::HASHSIZE);
        sig.counter = ++signcounter;
        sig.recvus = nowus();
        sbr2::kvwriter kv;
        kv.str("verdict", verdict);
        if(reason[0]) kv.str("reason", reason);
        if(models[0]) kv.str("models", models);
        kv.var("runtimems", atoi(runtime));
        kv.var("ticks", atoi(ticks));
        kv.build(sig.extras);
        sig.sign(signingseed);
        vector<uchar> payload;
        sig.write(payload);
        run("INSERT INTO signatures(run, scope, segment, recvus, payload) VALUES(?, ?, 0, ?, ?)", "iiib", row, (long long)sig.scope, (long long)sig.recvus, payload.getbuf(), payload.length());
        run("UPDATE runs SET verdict = ?, reason = ?, resim = ?, judged = ?, runtimems = ? WHERE id = ?", "sssiii", verdict, reason, json, (long long)(nowus()/1000), finishedms, row);
        // the JSON is kept in runs.resim
        unlink(job.out);
        if(!strcmp(verdict, "valid")) notebest(row, finishedms);
        string group[3];
        if(rowtext("SELECT IFNULL(map, ''), IFNULL(runkind, ''), IFNULL(mode, 0) FROM runs WHERE id = ?", row, 3, group))
        {
            if(group[0][0] && group[1][0]) pruneprints(group[0], group[1], atoll(group[2]));
            else if(printkeep >= 0) run("DELETE FROM prints WHERE run = ?", "i", row);
        }
        string file[1];
        if(strcmp(verdict, "unverified") && rowtext("SELECT file FROM runs WHERE id = ?", row, 1, file))
        {
            stream *f = openrawfile(file[0], "ab");
            if(f) { vector<uchar> chunk; sbr2::appendchunk(chunk, "sIGN", payload); f->write(chunk.getbuf(), chunk.length()); delete f; }
        }
        client *c = sessionclient(atoll(info[4]));
        if(c)
        {
            vector<uchar> msg;
            sbr2::byteswriter w(msg);
            w.var(atoi(info[0]));
            w.bytes(payload.getbuf(), payload.length());
            sendmsg(*c, WM_SIGN, msg);
        }
        conoutf("run %lld (session %s, run %s): %s%s%s (%s, %.1f s)", row, info[4], info[0], verdict, reason[0] ? ": " : "", reason,
            live ? "live, after the end" : "re-simulated", (nowus() - job.since) / 1e6);
    }

    // a finished run for the batch queue; one that ended before its finish is left unjudged once
    // its install already has its share there
    static void queuebatch(long long row)
    {
        string key[1];
        int queued = 0;
        if(scalar("SELECT COUNT(*) FROM runs WHERE id = ? AND reachedend = 1", "i", row)) { resimqueue.add(row); return; }
        if(rowtext("SELECT installkey FROM runs WHERE id = ?", row, 1, key))
            loopv(resimqueue) { string other[1]; if(rowtext("SELECT installkey FROM runs WHERE id = ?", resimqueue[i], 1, other) && !strcmp(other[0], key[0])) queued++; }
        if(queued < limit(L_QUEUED)) { resimqueue.add(row); return; }
        jobrun run;
        run.row = row;
        run.out[0] = '\0';
        run.judge = run.ended = true;
        run.since = nowus();
        finishresim(run, false, 0, false, "the witness is busy");
    }

    static void forgetlive(pid_t pid)
    {
        loopv(clients) loopvj(clients[i]->runs) if(clients[i]->runs[j]->livepid == pid) clients[i]->runs[j]->livepid = 0;
    }

    static bool jsonready(const char *out)
    {
        stream *f = openrawfile(out, "rb");
        if(!f) return false;
        stream::offset size = f->size();
        char last = 0;
        bool ready = size > 0 && f->seek(size - 1, SEEK_SET) && f->read(&last, 1) == 1 && last == '\n';
        delete f;
        return ready;
    }

    static void harvest(resimjob &job)
    {
        while(job.runs.length() && job.runs[0].ended && jsonready(job.runs[0].out))
        {
            jobrun run = job.runs.remove(0);
            if(run.judge) finishresim(run, job.live, 0, false);
            if(job.runs.empty()) job.idle = nowus();
        }
    }

    static void resimslice()
    {
        bool batch = false;
        loopv(resimjobs)
        {
            resimjob &job = *resimjobs[i];
            harvest(job);
            int status = 0;
            bool exited = waitpid(job.pid, &status, WNOHANG) == job.pid, timedout = false;
            loopvj(job.runs) if(job.runs[j].ended && nowus() - job.runs[j].since > (unsigned long long)RESIMWALL * 1000000) timedout = true;
            bool anyended = false;
            loopvj(job.runs) if(job.runs[j].ended) anyended = true;
            if(!exited && job.live && !anyended && nowus() - job.told > (unsigned long long)LIVESTALL * 1000000)
            {
                conoutf("live judge %d got no input for %d s: killed", int(job.pid), int(LIVESTALL));
                timedout = true;
            }
            if(!exited && !timedout)
            {
                if(!job.live) batch = true;
                else if(job.input >= 0 && job.idle && nowus() - job.idle > (unsigned long long)CHAINWAIT * 1000000) closeinput(job);
                continue;
            }
            if(timedout && !exited) { kill(job.pid, SIGKILL); waitpid(job.pid, &status, 0); }
            if(!timedout) harvest(job);
            forgetlive(job.pid);
            loopvj(job.runs)
            {
                const jobrun &run = job.runs[j];
                // a live job that stopped leaves its runs to batch jobs, once they have ended
                if(job.live) { if(run.ended) { conoutf("run %lld: live re-simulation failed, re-simulating the finished file", run.row); queuebatch(run.row); } }
                else if(run.judge) finishresim(run, false, status, timedout);
            }
            closeinput(job);
            delete resimjobs.remove(i--);
        }
        if(!batch && resimqueue.length()) startbatch(resimqueue.remove(0));
    }

    // Runs streamed with a seed from an earlier session of their install, before the witness accepted those, are
    // checked again at start: their seeds are read from their files, and finished ones are judged again.
    static void recheckseeds()
    {
        sqlite3_stmt *st = NULL;
        if(sqlite3_prepare_v2(db, "SELECT id, installkey, started, file, finished FROM runs WHERE seedsok = 0", -1, &st, NULL) != SQLITE_OK) return;
        vector<long long> ok, rejudge;
        while(sqlite3_step(st) == SQLITE_ROW)
        {
            long long row = sqlite3_column_int64(st, 0), started = sqlite3_column_int64(st, 2);
            const char *install = (const char *)sqlite3_column_text(st, 1), *file = (const char *)sqlite3_column_text(st, 3);
            if(!install || !file) continue;
            stream *f = openrawfile(file, "rb");
            if(!f) continue;
            vector<uchar> buf;
            buf.growbuf(int(f->size()));
            buf.advance(int(f->read(buf.getbuf(), buf.capacity())));
            delete f;
            sbr2::streamreader reader;
            reader.feed(buf.getbuf(), buf.length(), sbr2::KNOWNCHUNKS);
            int seeds = 0, known = 0;
            loopv(reader.chunks) if(!memcmp(reader.chunks[i]->type, "ATTM", 4))
            {
                sbr2::bytesreader b(reader.chunks[i]->data.getbuf(), reader.chunks[i]->data.length());
                string map;
                b.var();
                b.str(map, sizeof(map));
                b.u32(); b.u8(); b.u32();
                uint seed = b.u32();
                if(!b.ok) continue;
                seeds++;
                if(scalar("SELECT COUNT(*) FROM seeds d JOIN sessions s ON s.id = d.session WHERE d.seed = ? AND s.installkey = ? AND d.issued <= ? AND d.issued > ?",
                          "isii", (long long)seed, install, started, started - EARLIERSEEDHOURS*3600LL*1000) > 0) known++;
            }
            if(!seeds || known < seeds) continue;
            ok.add(row);
            if(sqlite3_column_int(st, 4)) rejudge.add(row);
        }
        sqlite3_finalize(st);
        loopv(ok) run("UPDATE runs SET seedsok = 1 WHERE id = ?", "i", ok[i]);
        loopv(rejudge) if(resimqueue.find(rejudge[i]) < 0) resimqueue.add(rejudge[i]);
        if(ok.length()) conoutf("%d runs used a seed from an earlier session of their install: accepted, %d finished ones judged again", ok.length(), rejudge.length());
    }

    // all: every finished run (after a change to the rules), otherwise those without a verdict
    static void queueunjudged(bool all)
    {
        sqlite3_stmt *st = NULL;
        const char *sql = all ? "SELECT id FROM runs WHERE finished = 1 ORDER BY id" : "SELECT id FROM runs WHERE finished = 1 AND (verdict IS NULL OR verdict = 'unverified') ORDER BY id";
        if(sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) return;
        while(sqlite3_step(st) == SQLITE_ROW) resimqueue.add(sqlite3_column_int64(st, 0));
        sqlite3_finalize(st);
        if(resimqueue.length()) conoutf("%d finished runs queued for re-simulation", resimqueue.length());
    }

    // Runs to judge again on request: an empty file named after the run in <data dir>/rejudge
    // (the leaderboard's dashboard writes them). Checked every few seconds; the file goes once the
    // run is queued.
    static void pollrejudge()
    {
        static long long last = 0;
        long long now = (long long)(nowus() / 1000);
        if(now - last < 5000) return;
        last = now;
        defformatstring(dir, "%s/rejudge", datadir);
        DIR *d = opendir(dir);
        if(!d) return;
        while(dirent *e = readdir(d))
        {
            char *end = NULL;
            long long row = strtoll(e->d_name, &end, 10);
            if(!e->d_name[0] || *end || row <= 0) continue;
            defformatstring(file, "%s/%s", dir, e->d_name);
            unlink(file);
            if(!scalar("SELECT COUNT(*) FROM runs WHERE id = ? AND finished = 1", "i", row)) { conoutf("run %lld can't be judged again: it isn't a finished run", row); continue; }
            if(resimqueue.find(row) < 0) resimqueue.add(row);
            conoutf("run %lld queued to be judged again (asked from the dashboard)", row);
        }
        closedir(d);
    }

    static bool loadhexfile(const char *file, uchar *out, int n, bool create)
    {
        stream *f = openrawfile(file, "rb");
        if(f)
        {
            char buf[256] = "";
            f->read(buf, sizeof(buf) - 1);
            delete f;
            char *e = buf + strlen(buf);
            while(e > buf && isspace(uchar(e[-1]))) *--e = '\0';
            return sbr2::fromhex(buf, out, n);
        }
        if(!create || !noise::randombytes(out, n)) return false;
        f = openrawfile(file, "wb");
        if(!f) return false;
        string hex;
        tohexstr(out, n, hex);
        f->printf("%s\n", hex);
        delete f;
        chmod(file, 0600);
        return true;
    }

    static int serve(int port)
    {
        ENetAddress address;
        address.host = ENET_HOST_ANY;
        address.port = port;
        ENetSocket listener = enet_socket_create(ENET_SOCKET_TYPE_STREAM);
        if(listener == ENET_SOCKET_NULL || enet_socket_set_option(listener, ENET_SOCKOPT_REUSEADDR, 1) < 0 ||
           enet_socket_bind(listener, &address) < 0 || enet_socket_listen(listener, 16) < 0)
        {
            conoutf("could not listen on port %d", port);
            return 1;
        }
        enet_socket_set_option(listener, ENET_SOCKOPT_NONBLOCK, 1);
        uchar pub[noise::KEYLEN];
        noise::publickey(channelkey, pub);
        string pubhex;
        tohexstr(pub, noise::KEYLEN, pubhex);
        uchar signpub[32];
        sbr2::publickey(signingseed, signpub);
        string signhex;
        tohexstr(signpub, 32, signhex);
        conoutf("witness listening on port %d; channel key %s; signing key %s", port, pubhex, signhex);
        const uchar prologue[] = "speedbraten/1 witness";
        for(;;)
        {
            ENetSocketSet readset, writeset;
            ENET_SOCKETSET_EMPTY(readset);
            ENET_SOCKETSET_EMPTY(writeset);
            ENetSocket maxsock = listener;
            ENET_SOCKETSET_ADD(readset, listener);
            loopv(clients)
            {
                client &c = *clients[i];
                ENET_SOCKETSET_ADD(readset, c.sock);
                if(c.out.length()) ENET_SOCKETSET_ADD(writeset, c.sock);
                maxsock = max(maxsock, c.sock);
            }
            if(resimexe[0]) { pollrejudge(); pollmapversions(); resimslice(); }
            bool anyopen = false;
            loopv(clients) if(clients[i]->open) anyopen = true;
            if(enet_socketset_select(maxsock, &readset, &writeset, resimjobs.length() || resimqueue.length() ? 100 : anyopen ? WITNESSBEATMS : 1000) < 0) continue;
            long long now = (long long)(nowus() / 1000);
            static long long lastbeat = 0;
            if(now - lastbeat >= WITNESSBEATMS)
            {
                lastbeat = now;
                loopv(clients) if(clients[i]->open && !clients[i]->closing) sendbeat(*clients[i]);
            }
            if(ENET_SOCKETSET_CHECK(readset, listener))
            {
                ENetAddress from;
                ENetSocket s = enet_socket_accept(listener, &from);
                int same = 0;
                loopv(clients) if(clients[i]->address.host == from.host) same++;
                if(s != ENET_SOCKET_NULL && (clients.length() >= MAXCONNECTIONS || same >= MAXPERADDRESS)) { enet_socket_destroy(s); s = ENET_SOCKET_NULL; }
                if(s != ENET_SOCKET_NULL)
                {
                    client *c = clients.add(new client);
                    c->sock = s;
                    c->address = from;
                    c->connected = now;
                    enet_socket_set_option(s, ENET_SOCKOPT_NONBLOCK, 1);
                    char ip[64] = "";
                    enet_address_get_host_ip(&from, ip, sizeof(ip));
                    formatstring(c->addressname, "%s:%d", ip, from.port);
                    c->hs = new noise::handshake(false, prologue, sizeof(prologue) - 1, channelkey, NULL);
                }
            }
            loopv(clients)
            {
                client &c = *clients[i];
                if(ENET_SOCKETSET_CHECK(readset, c.sock))
                {
                    uchar buf[65536];
                    ENetBuffer eb;
                    eb.data = buf;
                    eb.dataLength = sizeof(buf);
                    int n = enet_socket_receive(c.sock, NULL, &eb, 1);
                    if(n <= 0) c.closing = true;
                    else { c.in.put(buf, n); handleinput(c); }
                }
                if(c.out.length() && ENET_SOCKETSET_CHECK(writeset, c.sock))
                {
                    ENetBuffer eb;
                    eb.data = c.out.getbuf();
                    eb.dataLength = c.out.length();
                    int n = enet_socket_send(c.sock, NULL, &eb, 1);
                    // a dead socket stays writable to select(): keeping its output would keep the
                    // client, and the loop, from ever settling
                    if(n < 0) { c.closing = true; c.out.setsize(0); }
                    else c.out.remove(0, n);
                }
                if(!c.open && now - c.connected > HANDSHAKETIMEOUT) c.closing = true;
                if(c.closing && (!c.out.length() || (!c.open && !c.answered))) dropclient(i--);
            }
        }
        return 0;
    }
}

int main(int argc, char **argv)
{
    using namespace witness;
    const char *seedfile = NULL, *keyfile = NULL;
    int port = WITNESSPORT;
    bool rejudge = false, backfill = false;
    vector<const char *> imports;
    for(int i = 1; i < argc; i++) if(argv[i][0] == '-') switch(argv[i][1])
    {
        case 'd': copystring(datadir, &argv[i][2]); break;
        case 's': seedfile = &argv[i][2]; break;
        case 'c': keyfile = &argv[i][2]; break;
        case 'p': port = atoi(&argv[i][2]); break;
        case 'e': copystring(resimexe, &argv[i][2]); break;
        case 'r': copystring(resimdata, &argv[i][2]); break;
        case 'o': copystring(resimoverrides, &argv[i][2]); break;
        case 'k': copystring(resimpackages, &argv[i][2]); break;
        case 'R': rejudge = true; break;
        case 'j': maxlive = max(atoi(&argv[i][2]), 0); break;
        case 'P': backfill = true; break;
        case 'F': printkeep = argv[i][2] ? atoi(&argv[i][2]) : -1; break;
        case 'l': if(!setlimit(&argv[i][2])) fatal("unknown limit: %s", &argv[i][2]); break;
        case 'I': imports.add(&argv[i][2]); break;
    }
    if(datadir[0] && imports.length())
    {
        mkdir(datadir, 0700);
        formatstring(mapversions, "%s/mapversions", datadir);
        mkdir(mapversions, 0700);
        int failed = 0;
        loopv(imports)
        {
            bool text;
            string hex;
            int got = mapfilename(imports[i], text) ? storemapversion(imports[i], text, hex) : -1;
            if(got < 0) { failed++; conoutf("%s: not stored (not a readable .ogz or .cfg)", imports[i]); }
            else conoutf("%s: %s %s", imports[i], got ? "stored as" : "already stored as", hex);
        }
        return failed ? 1 : 0;
    }
    if(!datadir[0] || !seedfile) fatal("usage: sauer_witness -d<data dir> -s<signing seed file> [-c<channel key file>] [-p<port>] [-e<sauer_resim> -r<game data dir> [-o<overrides>] [-k<extra package dir, e.g. race maps>] [-j<live re-simulations>] [-R]] [-P] [-F<percent of the record to keep aim fingerprints within, 10; 0 none, -1 every finished run>] [-l<limit>=<value>]\n       sauer_witness -d<data dir> -I<map file>...: stores map versions and exits");
    mkdir(datadir, 0700);
    defformatstring(runsdir, "%s/runs", datadir);
    mkdir(runsdir, 0700);
    if(!loadhexfile(seedfile, signingseed, 32, false)) fatal("could not read the signing seed from %s", seedfile);
    defformatstring(defaultkey, "%s/channel.key", datadir);
    if(!loadhexfile(keyfile ? keyfile : defaultkey, channelkey, noise::KEYLEN, true)) fatal("could not read or create the channel key");
    if(!opendb()) fatal("could not open %s/witness.db", datadir);
    if(resimexe[0] && !resimdata[0]) fatal("-e needs -r<game data dir> to run sauer_resim in");
    if(datadir[0] != '/') { char cwd[4096]; if(getcwd(cwd, sizeof(cwd))) { defformatstring(abs, "%s/%s", cwd, datadir); copystring(datadir, abs); } }
    if(backfill) backfillprints();
    if(printkeep > 0)
    {
        long long before = scalar("SELECT COUNT(*) FROM prints", "");
        pruneprints();
        long long after = scalar("SELECT COUNT(*) FROM prints", "");
        if(after < before) conoutf("dropped %lld aim fingerprints of slower or invalid runs, kept %lld", before - after, after);
    }
    if(resimexe[0] && resimpackages[0])
    {
        formatstring(mapversions, "%s/mapversions", datadir);
        mkdir(mapversions, 0700);
        scanmapversions();
    }
    if(resimexe[0]) queueunjudged(rejudge);
    recheckseeds();
    signal(SIGPIPE, SIG_IGN);
    if(enet_initialize() < 0) fatal("could not initialise networking");
    return serve(port);
}
