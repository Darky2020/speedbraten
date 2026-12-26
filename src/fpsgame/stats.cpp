// Run statistics: one row per started run in speedbraten.db (SQLite) in the home dir, written
// when the run ends. Runs with state loads (splices > 0) are a separate category from normal
// runs. Nothing here reads or changes simulation state beyond what the finished run reports.

#include "game.h"
#include "sbcompat.h"
#include "inputs.h"
#ifndef HEADLESS
#include "sqlite3.h"
#include "blake3.h"
#include "replayio.h"
#endif

namespace game
{
#ifdef HEADLESS
    void statsrecord(const inputrun &run, const replayinfo &info, const char *replay, const uchar *content) {}
    void statsreplaymoved(const char *from, const char *to) {}
    bool statspbreplay(const char *map, const char *kind, int mode, bool segmented, int &side, char *file) { return false; }
    void statspbreplays(vector<char *> &files) {}
    void statsassistedreplays(vector<char *> &files) {}
    bool statssplitcompare(const char *map, const char *kind, int mode, bool segmented, const char *set, vector<splittime> &pb, vector<splitsegment> &best, int &pbms) { pbms = -1; return false; }
    int statsversion() { return 0; }
    bool statshistory(uchar *head, int &count, int &attempts) { return false; }
    bool statsghostchoice(const char *map, const char *kind, int mode, char *source, char *file, char *label) { return false; }
    bool statssplitsofreplay(const char *file, const char *set, vector<splittime> &out) { return false; }
    bool statssplitchoice(const char *map, const char *kind, char *set) { return false; }
    void statssetsplitchoice(const char *map, const char *kind, const char *set) {}
    void statsrenamesplitset(const char *map, const char *kind, const char *from, const char *to) {}
    void statsrunsummary(const char *map, const char *kind, int mode, bool segmented, runsummary &out) { out = runsummary(); }
    void statsplayedmaps(const char *kind, int mode, vector<char *> &out) {}
    void statsmaplines(vector<statsmapline> &out) {}
    void statspoints(const char *map, const char *kind, int mode, vector<statspoint> &out) {}
    int statssidebest(const char *map, const char *kind, int mode, bool segmented, int side) { return -1; }
    void statssetghost(const char *map, const char *kind, int mode, const char *source, const char *file, const char *label) {}
#else
    static int changes = 0;
    // the number of attempts recorded: counted once (a full scan of the table), then kept up to date
    static int attemptcount = -1;
    // changes whenever a run is added, so callers can tell when a PB may have changed
    int statsversion() { return changes; }

    static sqlite3 *db = NULL;
    static bool dbfailed = false;

    static const char *SCHEMA =
        "CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value);"
        "INSERT OR IGNORE INTO meta VALUES('schema', 1);"
        "CREATE TABLE IF NOT EXISTS attempts("
        "  id INTEGER PRIMARY KEY,"
        "  date INTEGER NOT NULL,"   // unix time when the run ended
        "  map TEXT NOT NULL,"       // first map of the run
        "  mode INTEGER NOT NULL,"
        "  kind TEXT NOT NULL,"      // sp, flagrun or race
        "  finished INTEGER NOT NULL,"
        "  runtime INTEGER,"         // ms on the run timer, NULL unless finished
        "  ticks INTEGER NOT NULL,"  // ticks played
        "  splices INTEGER NOT NULL,"
        "  maps INTEGER NOT NULL,"
        "  mapcrc INTEGER, cfgcrc INTEGER,"
        "  idle INTEGER NOT NULL,"   // longest stretch of ticks without an input event
        "  replay TEXT);"            // replay file, NULL without one
        "CREATE INDEX IF NOT EXISTS attempts_map ON attempts(map, kind, finished);"
        "CREATE INDEX IF NOT EXISTS attempts_replay ON attempts(replay);"
        // the splits of a run in the order they fired, per split set ('' the default); prev is the
        // split before ('' at the start) and segment the ticks since it. A finished run's splits of
        // every set end with one named finish.
        "CREATE TABLE IF NOT EXISTS splits("
        "  attempt INTEGER NOT NULL REFERENCES attempts(id),"
        "  idx INTEGER NOT NULL, name TEXT NOT NULL, prev TEXT NOT NULL,"
        "  tick INTEGER NOT NULL, segment INTEGER NOT NULL, splitset TEXT NOT NULL DEFAULT '');"
        "CREATE INDEX IF NOT EXISTS splits_attempt ON splits(attempt);"
        // the ghost raced on a map, kind and mode when it is not the PB
        "CREATE TABLE IF NOT EXISTS ghosts("
        "  map TEXT NOT NULL, kind TEXT NOT NULL, mode INTEGER NOT NULL,"
        "  source TEXT NOT NULL, file TEXT, label TEXT,"
        "  PRIMARY KEY(map, kind, mode));"
        // the split set shown on a map and run kind when it is not the default
        "CREATE TABLE IF NOT EXISTS splitchoice("
        "  map TEXT NOT NULL, kind TEXT NOT NULL, splitset TEXT NOT NULL,"
        "  PRIMARY KEY(map, kind));";

    static bool dbexec(const char *sql)
    {
        char *err = NULL;
        if(sqlite3_exec(db, sql, NULL, NULL, &err) == SQLITE_OK) return true;
        conoutf(CON_ERROR, "stats: %s", err ? err : sqlite3_errmsg(db));
        sqlite3_free(err);
        return false;
    }

    static sqlite3 *statsdb()
    {
        if(db || dbfailed) return db;
        const char *file = findfile("speedbraten.db", "w");
        if(sqlite3_open_v2(file, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) != SQLITE_OK)
        {
            conoutf(CON_ERROR, "stats: could not open %s: %s", file, db ? sqlite3_errmsg(db) : "out of memory");
            sqlite3_close(db);
            db = NULL;
            dbfailed = true;
            return NULL;
        }
        sqlite3_busy_timeout(db, 1000);
        if(!dbexec("PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;") || !dbexec(SCHEMA))
        {
            sqlite3_close(db);
            db = NULL;
            dbfailed = true;
        }
        // databases from before the content column: their history chain used another summary
        // layout, so it starts over
        else
        {
            if(sqlite3_exec(db, "ALTER TABLE attempts ADD COLUMN content BLOB", NULL, NULL, NULL) == SQLITE_OK)
                dbexec("DELETE FROM meta WHERE key IN ('historyhead', 'historycount')");
            // a run with gamespeed, pause or fixedframe never counts as a PB or best segment
            sqlite3_exec(db, "ALTER TABLE attempts ADD COLUMN assisted INTEGER NOT NULL DEFAULT 0", NULL, NULL, NULL);
            // the flag a finished flagrun was taken from (runtimerflagside), NULL when not known
            sqlite3_exec(db, "ALTER TABLE attempts ADD COLUMN side INTEGER", NULL, NULL, NULL);
            // splits recorded before split sets belong to the default set
            sqlite3_exec(db, "ALTER TABLE splits ADD COLUMN splitset TEXT NOT NULL DEFAULT ''", NULL, NULL, NULL);
            // after the columns it covers exist: the replay browser lists assisted runs' replays
            dbexec("CREATE INDEX IF NOT EXISTS attempts_assisted ON attempts(replay) WHERE assisted AND replay IS NOT NULL");
        }
        return db;
    }

    static sqlite3_stmt *prepare(const char *sql)
    {
        if(!statsdb()) return NULL;
        sqlite3_stmt *st = NULL;
        if(sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        {
            conoutf(CON_ERROR, "stats: %s", sqlite3_errmsg(db));
            return NULL;
        }
        return st;
    }

    static void bindtext(sqlite3_stmt *st, int i, const char *s)
    {
        if(s) sqlite3_bind_text(st, i, s, -1, SQLITE_TRANSIENT);
        else sqlite3_bind_null(st, i);
    }

    // A category's runs are stored with the mode they were played in; a race's ffa and coop edit runs
    // are one category, so reads match rows on this instead of the mode column. t: a table alias
    // with its dot, or "".
    #define BOARDMODEOF(t) "(CASE WHEN " t "kind = 'race' THEN 0 ELSE " t "mode END)"

    static const char *runkindname(const replayinfo &info)
    {
        return info.race ? "race" : info.flagrun ? "flagrun" : "sp";
    }

    static void recordsplits(sqlite3_int64 attempt, const replayinfo &info)
    {
        sqlite3_stmt *st = prepare("INSERT INTO splits(attempt, idx, name, prev, tick, segment, splitset) VALUES(?, ?, ?, ?, ?, ?, ?)");
        if(!st) return;
        dbexec("BEGIN");
        loopk(splitsetcount())
        {
            vector<splittime> times;
            splitresults(k, times);
            if(info.finished)
            {
                splittime &f = times.add();
                copystring(f.name, "finish");
                f.tick = info.runtime / SIMTICK;
            }
            loopv(times)
            {
                sqlite3_bind_int64(st, 1, attempt);
                sqlite3_bind_int(st, 2, i);
                bindtext(st, 3, times[i].name);
                bindtext(st, 4, i ? times[i-1].name : "");
                sqlite3_bind_int(st, 5, times[i].tick);
                sqlite3_bind_int(st, 6, times[i].tick - (i ? times[i-1].tick : 0));
                bindtext(st, 7, splitsetname(k));
                sqlite3_step(st);
                sqlite3_reset(st);
            }
        }
        dbexec("COMMIT");
        sqlite3_finalize(st);
    }

    static void extendhistory(const replayinfo &info, const uchar *content);

    void statsrecord(const inputrun &run, const replayinfo &info, const char *replay, const uchar *content)
    {
        sqlite3_stmt *st = prepare("INSERT INTO attempts(date, map, mode, kind, finished, runtime, ticks, splices, maps, mapcrc, cfgcrc, idle, replay, content, assisted, side) "
                                   "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
        if(!st) return;
        const inputattempt &first = *run.attempts[0];
        sqlite3_bind_int64(st, 1, info.date);
        bindtext(st, 2, info.map);
        sqlite3_bind_int(st, 3, info.mode);
        bindtext(st, 4, runkindname(info));
        sqlite3_bind_int(st, 5, info.finished);
        if(info.finished) sqlite3_bind_int(st, 6, info.runtime);
        else sqlite3_bind_null(st, 6);
        sqlite3_bind_int(st, 7, info.ticks);
        sqlite3_bind_int(st, 8, info.splices);
        sqlite3_bind_int(st, 9, run.attempts.length());
        sqlite3_bind_int64(st, 10, first.mapcrc);
        if(first.hascfgcrc) sqlite3_bind_int64(st, 11, first.cfgcrc);
        else sqlite3_bind_null(st, 11);
        sqlite3_bind_int(st, 12, replaylongestidle(run));
        bindtext(st, 13, replay);
        if(content) sqlite3_bind_blob(st, 14, content, sbr2::HASHSIZE, SQLITE_TRANSIENT);
        else sqlite3_bind_null(st, 14);
        // a campaign run started after the campaign's first map doesn't count for PBs
        sqlite3_bind_int(st, 15, tellsassisted(run) || (run.attempts.length() && campaignmap(run.attempts[0]->map, NULL) > 0) ? 1 : 0);
        int side = info.flagrun && info.finished ? runtimerflagside() : 0;
        if(side) sqlite3_bind_int(st, 16, side);
        else sqlite3_bind_null(st, 16);
        bool added = sqlite3_step(st) == SQLITE_DONE;
        if(!added) conoutf(CON_ERROR, "stats: %s", sqlite3_errmsg(db));
        sqlite3_finalize(st);
        if(added) { recordsplits(sqlite3_last_insert_rowid(db), info); extendhistory(info, content); if(attemptcount >= 0) attemptcount++; }
        changes++;
    }

    // The history chain: head = BLAKE3(head || summary of the attempt) for every attempt
    // recorded here, kept in meta as historyhead (32 bytes) and historycount.
    bool statshistory(uchar *head, int &count, int &attempts)
    {
        memset(head, 0, 32);
        count = attempts = 0;
        sqlite3_stmt *st = prepare("SELECT key, value FROM meta WHERE key IN ('historyhead', 'historycount')");
        if(!st) return false;
        while(sqlite3_step(st) == SQLITE_ROW)
        {
            const char *key = (const char *)sqlite3_column_text(st, 0);
            if(!strcmp(key, "historycount")) count = sqlite3_column_int(st, 1);
            else if(sqlite3_column_bytes(st, 1) == 32) memcpy(head, sqlite3_column_blob(st, 1), 32);
        }
        sqlite3_finalize(st);
        if(attemptcount < 0)
        {
            st = prepare("SELECT COUNT(*) FROM attempts");
            if(!st) return false;
            if(sqlite3_step(st) == SQLITE_ROW) attemptcount = sqlite3_column_int(st, 0);
            sqlite3_finalize(st);
        }
        attempts = max(attemptcount, 0);
        return true;
    }

    // summary = var date, str map, str kind, svar mode, var finished, var runtime ms, var ticks,
    // var splices, content hash (32 bytes, zeros without an SBR2 replay)
    static void historysummary(vector<uchar> &out, uint date, const char *map, const char *kind, int mode, int finished, int runtime, int ticks, int splices, const uchar *content)
    {
        sbr2::byteswriter w(out);
        w.var(date);
        w.str(map);
        w.str(kind);
        w.svar(mode);
        w.var(finished);
        w.var(runtime);
        w.var(ticks);
        w.var(splices);
        uchar zero[32] = { 0 };
        w.bytes(content ? content : zero, 32);
    }

    static void historystep(uchar *head, const vector<uchar> &summary)
    {
        blake3_hasher h;
        blake3_hasher_init(&h);
        blake3_hasher_update(&h, head, 32);
        blake3_hasher_update(&h, summary.getbuf(), summary.length());
        blake3_hasher_finalize(&h, head, 32);
    }

    static void extendhistory(const replayinfo &info, const uchar *content)
    {
        uchar head[32];
        int count, attempts;
        if(!statshistory(head, count, attempts)) return;
        vector<uchar> summary;
        historysummary(summary, info.date, info.map, runkindname(info), info.mode, info.finished, info.finished ? info.runtime : 0, info.ticks, info.splices, content);
        historystep(head, summary);
        sqlite3_stmt *st = prepare("INSERT OR REPLACE INTO meta(key, value) VALUES('historyhead', ?), ('historycount', ?)");
        if(!st) return;
        sqlite3_bind_blob(st, 1, head, 32, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 2, count + 1);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }

    // the replay file of the fastest finished run with an existing replay; file is a string
    // side > 0: the fastest run taken from that flag, or failing that one whose flag isn't known;
    // side 0: the fastest of all. side is set to the found run's flag, 0 when not known.
    bool statspbreplay(const char *map, const char *kind, int mode, bool segmented, int &side, char *file)
    {
        sqlite3_stmt *st = prepare("SELECT replay, side FROM attempts WHERE map = ? AND kind = ? AND " BOARDMODEOF("") " = ? AND finished AND NOT assisted AND (splices > 0) = ? "
                                   "AND replay IS NOT NULL AND (?5 = 0 OR side = ?5 OR side IS NULL) ORDER BY ?5 > 0 AND side IS NULL, runtime, id LIMIT 1");
        if(!st) return false;
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        sqlite3_bind_int(st, 3, boardmode(kind, mode));
        sqlite3_bind_int(st, 4, segmented ? 1 : 0);
        sqlite3_bind_int(st, 5, side);
        bool found = sqlite3_step(st) == SQLITE_ROW;
        if(found)
        {
            copystring(file, (const char *)sqlite3_column_text(st, 0), MAXSTRLEN);
            side = sqlite3_column_int(st, 1);
        }
        sqlite3_finalize(st);
        return found;
    }

    // the replay files of the current PBs, normal and segmented, of every category that has one,
    // and the fastest run from each flag of a flagrun
    void statspbreplays(vector<char *> &files)
    {
        sqlite3_stmt *st = prepare(
            "SELECT a.replay FROM attempts a WHERE a.replay IS NOT NULL AND a.id = ("
            "  SELECT b.id FROM attempts b WHERE b.map = a.map AND b.kind = a.kind AND " BOARDMODEOF("b.") " = " BOARDMODEOF("a.")
            "  AND (b.splices > 0) = (a.splices > 0) AND b.side IS a.side AND b.finished AND NOT b.assisted ORDER BY b.runtime, b.id LIMIT 1)");
        if(!st) return;
        while(sqlite3_step(st) == SQLITE_ROW) files.add(newstring((const char *)sqlite3_column_text(st, 0)));
        sqlite3_finalize(st);
    }

    // the replay files of runs played with an aid that keeps them from counting as PBs
    void statsassistedreplays(vector<char *> &files)
    {
        sqlite3_stmt *st = prepare("SELECT replay FROM attempts WHERE assisted AND replay IS NOT NULL");
        if(!st) return;
        while(sqlite3_step(st) == SQLITE_ROW) files.add(newstring((const char *)sqlite3_column_text(st, 0)));
        sqlite3_finalize(st);
    }

    // The PB (fastest finished run of the category, the oldest of equal times): its run time (-1 without one); the
    // splits of the split set from the fastest run that recorded that set; the best time of every segment (previous
    // split, split) of the set over all runs of the category.
    bool statssplitcompare(const char *map, const char *kind, int mode, bool segmented, const char *set, vector<splittime> &pb, vector<splitsegment> &best, int &pbms)
    {
        pb.setsize(0);
        best.setsize(0);
        pbms = -1;
        sqlite3_stmt *pt = prepare("SELECT MIN(runtime) FROM attempts WHERE map = ? AND kind = ? AND " BOARDMODEOF("") " = ? AND finished AND NOT assisted AND (splices > 0) = ?");
        if(!pt) return false;
        bindtext(pt, 1, map);
        bindtext(pt, 2, kind);
        sqlite3_bind_int(pt, 3, boardmode(kind, mode));
        sqlite3_bind_int(pt, 4, segmented ? 1 : 0);
        if(sqlite3_step(pt) == SQLITE_ROW && sqlite3_column_type(pt, 0) != SQLITE_NULL) pbms = sqlite3_column_int(pt, 0);
        sqlite3_finalize(pt);
        sqlite3_stmt *st = prepare("SELECT s.name, s.tick FROM splits s WHERE s.splitset = ?1 AND s.attempt = (SELECT a.id FROM attempts a WHERE a.map = ?2 AND a.kind = ?3 "
                                   "AND " BOARDMODEOF("a.") " = ?4 AND a.finished AND NOT a.assisted AND (a.splices > 0) = ?5 "
                                   "AND EXISTS(SELECT 1 FROM splits x WHERE x.attempt = a.id AND x.splitset = ?1) ORDER BY a.runtime, a.id LIMIT 1) ORDER BY s.idx");
        if(!st) return false;
        bindtext(st, 1, set);
        bindtext(st, 2, map);
        bindtext(st, 3, kind);
        sqlite3_bind_int(st, 4, boardmode(kind, mode));
        sqlite3_bind_int(st, 5, segmented ? 1 : 0);
        while(sqlite3_step(st) == SQLITE_ROW)
        {
            splittime &t = pb.add();
            copystring(t.name, (const char *)sqlite3_column_text(st, 0));
            t.tick = sqlite3_column_int(st, 1);
        }
        sqlite3_finalize(st);
        st = prepare("SELECT s.prev, s.name, MIN(s.segment) FROM splits s JOIN attempts a ON a.id = s.attempt "
                     "WHERE a.map = ? AND a.kind = ? AND " BOARDMODEOF("a.") " = ? AND NOT a.assisted AND (a.splices > 0) = ? AND s.splitset = ? GROUP BY s.prev, s.name");
        if(!st) return false;
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        sqlite3_bind_int(st, 3, boardmode(kind, mode));
        sqlite3_bind_int(st, 4, segmented ? 1 : 0);
        bindtext(st, 5, set);
        while(sqlite3_step(st) == SQLITE_ROW)
        {
            splitsegment &g = best.add();
            copystring(g.prev, (const char *)sqlite3_column_text(st, 0));
            copystring(g.name, (const char *)sqlite3_column_text(st, 1));
            g.ticks = sqlite3_column_int(st, 2);
        }
        sqlite3_finalize(st);
        return true;
    }

    // statssummary map kind mode field: pb (formatted, "" without one), finished or attempts of
    // a category's normal runs
    ICOMMAND(statssummary, "ssis", (char *map, char *kind, int *mode, char *field),
    {
        runsummary s;
        statsrunsummary(map, kind, *mode, false, s);
        if(!strcmp(field, "pb")) result(s.pb >= 0 ? formatruntime(s.pb) : "");
        else if(!strcmp(field, "finished")) intret(s.finished);
        else if(!strcmp(field, "attempts")) intret(s.attempts);
        else result("");
    });

    // the fastest finished run taken from flag side (runtimerflagside), -1 without one
    int statssidebest(const char *map, const char *kind, int mode, bool segmented, int side)
    {
        sqlite3_stmt *st = prepare("SELECT MIN(runtime) FROM attempts WHERE map = ? AND kind = ? AND " BOARDMODEOF("") " = ? AND (splices > 0) = ? AND side = ? AND finished AND NOT assisted");
        if(!st) return -1;
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        sqlite3_bind_int(st, 3, boardmode(kind, mode));
        sqlite3_bind_int(st, 4, segmented ? 1 : 0);
        sqlite3_bind_int(st, 5, side);
        int ms = sqlite3_step(st) == SQLITE_ROW && sqlite3_column_type(st, 0) != SQLITE_NULL ? sqlite3_column_int(st, 0) : -1;
        sqlite3_finalize(st);
        return ms;
    }

    // the maps with any attempt, finished or not, in a kind and mode
    void statsplayedmaps(const char *kind, int mode, vector<char *> &out)
    {
        sqlite3_stmt *st = prepare("SELECT DISTINCT map FROM attempts WHERE kind = ? AND " BOARDMODEOF("") " = ?");
        if(!st) return;
        bindtext(st, 1, kind);
        sqlite3_bind_int(st, 2, boardmode(kind, mode));
        while(sqlite3_step(st) == SQLITE_ROW) out.add(newstring((const char *)sqlite3_column_text(st, 0)));
        sqlite3_finalize(st);
    }

    void statsmaplines(vector<statsmapline> &out)
    {
        sqlite3_stmt *st = prepare("SELECT map, kind, " BOARDMODEOF("") ", SUM(splices = 0), SUM(finished AND splices = 0),"
                                   "  MIN(CASE WHEN finished AND NOT assisted AND splices = 0 THEN runtime END), MAX(date), SUM(ticks) "
                                   "FROM attempts GROUP BY map, kind, " BOARDMODEOF(""));
        if(!st) return;
        while(sqlite3_step(st) == SQLITE_ROW)
        {
            statsmapline &m = out.add();
            copystring(m.map, (const char *)sqlite3_column_text(st, 0));
            copystring(m.kind, (const char *)sqlite3_column_text(st, 1));
            m.mode = sqlite3_column_int(st, 2);
            m.runs = sqlite3_column_int(st, 3);
            m.finished = sqlite3_column_int(st, 4);
            m.pb = sqlite3_column_type(st, 5) != SQLITE_NULL ? sqlite3_column_int(st, 5) : -1;
            m.last = sqlite3_column_int64(st, 6);
            m.playedms = sqlite3_column_int64(st, 7)*SIMTICK;
        }
        sqlite3_finalize(st);
    }

    void statspoints(const char *map, const char *kind, int mode, vector<statspoint> &out)
    {
        sqlite3_stmt *st = prepare("SELECT id, runtime, COALESCE(side, 0), date, replay IS NOT NULL AND replay != '' FROM attempts "
                                   "WHERE map = ? AND kind = ? AND " BOARDMODEOF("") " = ? AND finished AND NOT assisted AND splices = 0 AND runtime > 0 ORDER BY date, id");
        if(!st) return;
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        sqlite3_bind_int(st, 3, boardmode(kind, mode));
        while(sqlite3_step(st) == SQLITE_ROW)
        {
            statspoint &p = out.add();
            p.id = sqlite3_column_int(st, 0);
            p.runtime = sqlite3_column_int(st, 1);
            p.side = sqlite3_column_int(st, 2);
            p.date = sqlite3_column_int64(st, 3);
            p.replay = sqlite3_column_int(st, 4) != 0;
        }
        sqlite3_finalize(st);
    }

    void statsrunsummary(const char *map, const char *kind, int mode, bool segmented, runsummary &out)
    {
        out = runsummary();
        sqlite3_stmt *st = prepare("SELECT COUNT(*), SUM(finished), MIN(CASE WHEN finished AND NOT assisted THEN runtime END) "
                                   "FROM attempts WHERE map = ? AND kind = ? AND " BOARDMODEOF("") " = ? AND (splices > 0) = ?");
        if(!st) return;
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        sqlite3_bind_int(st, 3, boardmode(kind, mode));
        sqlite3_bind_int(st, 4, segmented ? 1 : 0);
        if(sqlite3_step(st) == SQLITE_ROW)
        {
            out.attempts = sqlite3_column_int(st, 0);
            out.finished = sqlite3_column_int(st, 1);
            if(sqlite3_column_type(st, 2) != SQLITE_NULL) out.pb = sqlite3_column_int(st, 2);
        }
        sqlite3_finalize(st);
        // the last finished run and the PB it was run against
        st = prepare("SELECT a.runtime, (SELECT MIN(b.runtime) FROM attempts b WHERE b.map = a.map AND b.kind = a.kind AND " BOARDMODEOF("b.") " = " BOARDMODEOF("a.") " "
                     "  AND (b.splices > 0) = (a.splices > 0) AND b.finished AND NOT b.assisted AND b.id < a.id) "
                     "FROM attempts a WHERE a.map = ? AND a.kind = ? AND " BOARDMODEOF("a.") " = ? AND (a.splices > 0) = ? AND a.finished ORDER BY a.date DESC, a.id DESC LIMIT 1");
        if(!st) return;
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        sqlite3_bind_int(st, 3, boardmode(kind, mode));
        sqlite3_bind_int(st, 4, segmented ? 1 : 0);
        if(sqlite3_step(st) == SQLITE_ROW)
        {
            out.last = sqlite3_column_int(st, 0);
            if(sqlite3_column_type(st, 1) != SQLITE_NULL) out.lastpb = sqlite3_column_int(st, 1);
        }
        sqlite3_finalize(st);
        st = prepare("SELECT AVG(runtime) FROM (SELECT runtime FROM attempts WHERE map = ? AND kind = ? AND " BOARDMODEOF("") " = ? AND (splices > 0) = ? "
                     "AND finished AND NOT assisted ORDER BY date DESC, id DESC LIMIT 10)");
        if(!st) return;
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        sqlite3_bind_int(st, 3, boardmode(kind, mode));
        sqlite3_bind_int(st, 4, segmented ? 1 : 0);
        if(sqlite3_step(st) == SQLITE_ROW && sqlite3_column_type(st, 0) != SQLITE_NULL) out.avg10 = int(sqlite3_column_double(st, 0) + 0.5);
        sqlite3_finalize(st);
    }

    // Writes the attempts in the history chain, oldest first: "SBR2-history 1", the count, then
    // per attempt the summary and the head after it, in hex. Anyone can recompute the chain
    // from 32 zero bytes and match it against the heads replays carry.
    static void statsexporthistory(const char *file)
    {
        uchar stored[32], head[32];
        int count = 0, attempts = 0;
        if(!statshistory(stored, count, attempts)) { conoutf(CON_ERROR, "statsexporthistory: no statistics database"); return; }
        sqlite3_stmt *st = prepare("SELECT date, map, kind, mode, finished, runtime, ticks, splices, content FROM "
                                   "(SELECT * FROM attempts ORDER BY id DESC LIMIT ?) ORDER BY id");
        if(!st) return;
        sqlite3_bind_int(st, 1, count);
        stream *f = openutf8file(path(file, true), "w");
        if(!f) { sqlite3_finalize(st); conoutf(CON_ERROR, "statsexporthistory: could not write %s", file); return; }
        f->printf("SBR2-history 1\n%d\n", count);
        memset(head, 0, sizeof(head));
        int n = 0;
        while(sqlite3_step(st) == SQLITE_ROW)
        {
            const uchar *content = sqlite3_column_bytes(st, 8) == 32 ? (const uchar *)sqlite3_column_blob(st, 8) : NULL;
            vector<uchar> summary;
            historysummary(summary, uint(sqlite3_column_int64(st, 0)), (const char *)sqlite3_column_text(st, 1), (const char *)sqlite3_column_text(st, 2),
                           sqlite3_column_int(st, 3), sqlite3_column_int(st, 4), sqlite3_column_int(st, 5), sqlite3_column_int(st, 6), sqlite3_column_int(st, 7), content);
            historystep(head, summary);
            vector<char> hex;
            hex.growbuf(summary.length()*2 + 1);
            sbr2::tohex(summary.getbuf(), summary.length(), hex.getbuf());
            string headhex;
            sbr2::tohex(head, 32, headhex);
            f->printf("%s %s\n", hex.getbuf(), headhex);
            n++;
        }
        sqlite3_finalize(st);
        delete f;
        bool match = n == count && !memcmp(head, stored, 32);
        conoutf(match ? CON_INFO : CON_ERROR, "statsexporthistory: wrote %d attempts to %s%s", n, file, match ? "" : " (they don't reproduce the stored head)");
    }
    COMMAND(statsexporthistory, "s");

    // a replay file was renamed or moved (to = NULL: deleted); its run keeps its row, and a ghost
    // chosen from it follows it or, once deleted, goes back to the PB
    void statsreplaymoved(const char *from, const char *to)
    {
        sqlite3_stmt *st = prepare("UPDATE attempts SET replay = ? WHERE replay = ?");
        if(!st) return;
        bindtext(st, 1, to);
        bindtext(st, 2, from);
        sqlite3_step(st);
        sqlite3_finalize(st);
        st = prepare(to ? "UPDATE ghosts SET file = ? WHERE file = ?" : "DELETE FROM ghosts WHERE file = ?");
        if(!st) return;
        if(to) { bindtext(st, 1, to); bindtext(st, 2, from); }
        else bindtext(st, 1, from);
        sqlite3_step(st);
        sqlite3_finalize(st);
        changes++;
    }

    // the splits recorded for the run saved as this replay; false if it has no run here
    bool statssplitsofreplay(const char *file, const char *set, vector<splittime> &out)
    {
        out.setsize(0);
        sqlite3_stmt *st = prepare("SELECT s.name, s.tick FROM splits s JOIN attempts a ON a.id = s.attempt WHERE a.replay = ? AND s.splitset = ? ORDER BY s.idx");
        if(!st) return false;
        bindtext(st, 1, file);
        bindtext(st, 2, set);
        while(sqlite3_step(st) == SQLITE_ROW)
        {
            splittime &t = out.add();
            copystring(t.name, (const char *)sqlite3_column_text(st, 0));
            t.tick = sqlite3_column_int(st, 1);
        }
        sqlite3_finalize(st);
        return out.length() > 0;
    }

    bool statsghostchoice(const char *map, const char *kind, int mode, char *source, char *file, char *label)
    {
        sqlite3_stmt *st = prepare("SELECT source, file, label FROM ghosts WHERE map = ? AND kind = ? AND " BOARDMODEOF("") " = ?");
        if(!st) return false;
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        sqlite3_bind_int(st, 3, boardmode(kind, mode));
        bool found = sqlite3_step(st) == SQLITE_ROW;
        if(found)
        {
            const char *s = (const char *)sqlite3_column_text(st, 0), *f = (const char *)sqlite3_column_text(st, 1), *l = (const char *)sqlite3_column_text(st, 2);
            copystring(source, s ? s : "pb", MAXSTRLEN);
            copystring(file, f ? f : "", MAXSTRLEN);
            copystring(label, l ? l : "", MAXSTRLEN);
        }
        sqlite3_finalize(st);
        return found;
    }

    void statssetghost(const char *map, const char *kind, int mode, const char *source, const char *file, const char *label)
    {
        sqlite3_stmt *st = prepare("DELETE FROM ghosts WHERE map = ? AND kind = ? AND " BOARDMODEOF("") " = ?");
        if(!st) return;
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        sqlite3_bind_int(st, 3, boardmode(kind, mode));
        sqlite3_step(st);
        sqlite3_finalize(st);
        st = prepare("INSERT INTO ghosts(map, kind, mode, source, file, label) VALUES(?, ?, ?, ?, ?, ?)");
        if(!st) return;
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        sqlite3_bind_int(st, 3, boardmode(kind, mode));
        bindtext(st, 4, source);
        bindtext(st, 5, file && file[0] ? file : NULL);
        bindtext(st, 6, label && label[0] ? label : NULL);
        if(sqlite3_step(st) != SQLITE_DONE) conoutf(CON_ERROR, "stats: %s", sqlite3_errmsg(db));
        sqlite3_finalize(st);
        changes++;
    }

    bool statssplitchoice(const char *map, const char *kind, char *set)
    {
        sqlite3_stmt *st = prepare("SELECT splitset FROM splitchoice WHERE map = ? AND kind = ?");
        if(!st) return false;
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        bool found = sqlite3_step(st) == SQLITE_ROW;
        if(found)
        {
            const char *s = (const char *)sqlite3_column_text(st, 0);
            copystring(set, s ? s : "", MAXSTRLEN);
        }
        sqlite3_finalize(st);
        return found;
    }

    void statssetsplitchoice(const char *map, const char *kind, const char *set)
    {
        sqlite3_stmt *st = prepare(set[0] ? "INSERT OR REPLACE INTO splitchoice(map, kind, splitset) VALUES(?, ?, ?)" : "DELETE FROM splitchoice WHERE map = ? AND kind = ?");
        if(!st) return;
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        if(set[0]) bindtext(st, 3, set);
        if(sqlite3_step(st) != SQLITE_DONE) conoutf(CON_ERROR, "stats: %s", sqlite3_errmsg(db));
        sqlite3_finalize(st);
    }

    void statsrenamesplitset(const char *map, const char *kind, const char *from, const char *to)
    {
        sqlite3_stmt *st = prepare("UPDATE splits SET splitset = ?3 WHERE splitset = ?4 AND attempt IN (SELECT id FROM attempts WHERE map = ?1 AND kind = ?2)");
        if(!st) return;
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        bindtext(st, 3, to);
        bindtext(st, 4, from);
        if(sqlite3_step(st) != SQLITE_DONE) conoutf(CON_ERROR, "stats: %s", sqlite3_errmsg(db));
        sqlite3_finalize(st);
        st = prepare("UPDATE splitchoice SET splitset = ?3 WHERE map = ?1 AND kind = ?2 AND splitset = ?4");
        if(!st) return;
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        bindtext(st, 3, to);
        bindtext(st, 4, from);
        if(sqlite3_step(st) != SQLITE_DONE) conoutf(CON_ERROR, "stats: %s", sqlite3_errmsg(db));
        sqlite3_finalize(st);
        changes++;
    }

    static const char *formatms(int ms)
    {
        static string buf;
        formatstring(buf, "%d:%02d.%03d", ms/60000, (ms/1000)%60, ms%1000);
        return buf;
    }

    static const char *formatduration(int64_t ms)
    {
        static string buf;
        int s = int(ms/1000);
        if(s >= 3600) formatstring(buf, "%dh %02dm", s/3600, (s/60)%60);
        else formatstring(buf, "%dm %02ds", s/60, s%60);
        return buf;
    }

    // flagruns are told apart by mode: effic ctf, insta ctf, and plain ctf without weapons
    static const char *kinddisplay(const char *kind, int mode)
    {
        if(!strcmp(kind, "flagrun"))
            return m_check(mode, M_EFFICIENCY) ? "effic flagrun" : m_check(mode, M_INSTA) ? "insta flagrun" : "weaponless flagrun";
        if(!strcmp(kind, "sp")) return m_check(mode, M_DMSP) ? "dmsp" : "sp";
        return kind;
    }

    // per map, kind and mode: normal runs and segmented runs counted apart
    struct mapstats
    {
        string map, kind;
        int mode, runs, finished, pb, segruns, segpb, avg10;
        int64_t ticks, last, pbdate;
    };
    static vector<mapstats> maplist;

    MOD(VARP, statskind, 0, 0, 4); // numbered like replayfilterkind
    MOD(VARP, statssort, 0, 0, 3); // 0 recently played, 1 map, 2 runs, 3 time played
    MOD(VARP, statspbonly, 0, 0, 1);
    MOD(VARP, statsflagmode, 0, 0, 3); // numbered like replayfilterflagmode
    extern int flagrunmodeof(int mode);

    static int64_t queryint64(const char *sql, const char *map, const char *kind, int mode, int64_t def)
    {
        sqlite3_stmt *st = prepare(sql);
        if(!st) return def;
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        sqlite3_bind_int(st, 3, boardmode(kind, mode));
        int64_t val = sqlite3_step(st) == SQLITE_ROW && sqlite3_column_type(st, 0) != SQLITE_NULL ? sqlite3_column_int64(st, 0) : def;
        sqlite3_finalize(st);
        return val;
    }
    static int queryint(const char *sql, const char *map, const char *kind, int mode, int def) { return int(queryint64(sql, map, kind, mode, def)); }

    static int statskindof(const mapstats &m)
    {
        if(!strcmp(m.kind, "race")) return 4;
        if(!strcmp(m.kind, "flagrun")) return 3;
        if(!strcmp(m.kind, "sp")) return m_check(m.mode, M_DMSP) ? 2 : 1;
        return 0;
    }

    static bool statsbymap(const mapstats &a, const mapstats &b)
    {
        int c = strcasecmp(a.map, b.map);
        return c ? c < 0 : a.last > b.last;
    }
    static bool statsbyruns(const mapstats &a, const mapstats &b) { return a.runs + a.segruns != b.runs + b.segruns ? a.runs + a.segruns > b.runs + b.segruns : a.last > b.last; }
    static bool statsbyplayed(const mapstats &a, const mapstats &b) { return a.ticks != b.ticks ? a.ticks > b.ticks : a.last > b.last; }

    // statsscan [map filter]: caches the per-map summary, most recently played first unless
    // statssort says otherwise; statskind and statspbonly narrow it down
    ICOMMAND(statsscan, "s", (char *filter),
    {
        maplist.setsize(0);
        sqlite3_stmt *st = prepare(
            "SELECT map, kind, " BOARDMODEOF("") ", SUM(splices = 0), SUM(finished AND splices = 0),"
            "  MIN(CASE WHEN finished AND NOT assisted AND splices = 0 THEN runtime END),"
            "  SUM(splices > 0), MIN(CASE WHEN finished AND NOT assisted AND splices > 0 THEN runtime END),"
            "  SUM(ticks), MAX(date) "
            "FROM attempts WHERE instr(lower(map), lower(?)) GROUP BY map, kind, " BOARDMODEOF("") " ORDER BY MAX(date) DESC");
        if(!st) { intret(0); return; }
        bindtext(st, 1, filter);
        while(sqlite3_step(st) == SQLITE_ROW)
        {
            mapstats &m = maplist.add();
            copystring(m.map, (const char *)sqlite3_column_text(st, 0));
            copystring(m.kind, (const char *)sqlite3_column_text(st, 1));
            m.mode = sqlite3_column_int(st, 2);
            m.runs = sqlite3_column_int(st, 3);
            m.finished = sqlite3_column_int(st, 4);
            m.pb = sqlite3_column_type(st, 5) != SQLITE_NULL ? sqlite3_column_int(st, 5) : -1;
            m.segruns = sqlite3_column_int(st, 6);
            m.segpb = sqlite3_column_type(st, 7) != SQLITE_NULL ? sqlite3_column_int(st, 7) : -1;
            m.ticks = sqlite3_column_int64(st, 8);
            m.last = sqlite3_column_int64(st, 9);
            if((statskind && statskindof(m) != statskind) || (statspbonly && m.pb < 0 && m.segpb < 0) ||
               (statskind == 3 && statsflagmode && flagrunmodeof(m.mode) != statsflagmode))
                maplist.pop();
        }
        sqlite3_finalize(st);
        loopv(maplist)
        {
            mapstats &m = maplist[i];
            m.avg10 = queryint("SELECT AVG(runtime) FROM (SELECT runtime FROM attempts WHERE map = ? AND kind = ? AND " BOARDMODEOF("") " = ? AND finished AND NOT assisted AND splices = 0 "
                               "ORDER BY date DESC, id DESC LIMIT 10)", m.map, m.kind, m.mode, -1);
            m.pbdate = queryint64("SELECT date FROM attempts WHERE map = ? AND kind = ? AND " BOARDMODEOF("") " = ? AND finished AND NOT assisted AND splices = 0 "
                                  "ORDER BY runtime, date, id LIMIT 1", m.map, m.kind, m.mode, -1);
        }
        if(statssort == 1) maplist.sort(statsbymap);
        else if(statssort == 2) maplist.sort(statsbyruns);
        else if(statssort == 3) maplist.sort(statsbyplayed);
        intret(maplist.length());
    });

    ICOMMAND(statsmapfield, "is", (int *i, char *field),
    {
        if(!maplist.inrange(*i)) { result(""); return; }
        const mapstats &m = maplist[*i];
        if(!strcmp(field, "map")) result(m.map);
        else if(!strcmp(field, "kind")) result(m.kind);
        else if(!strcmp(field, "mode")) intret(m.mode);
        else if(!strcmp(field, "kindname")) result(kinddisplay(m.kind, m.mode));
        else if(!strcmp(field, "runs")) intret(m.runs);
        else if(!strcmp(field, "finished")) intret(m.finished);
        else if(!strcmp(field, "pb")) result(m.pb >= 0 ? formatms(m.pb) : "-");
        else if(!strcmp(field, "pbdate"))
        {
            if(m.pbdate < 0) { result(""); return; }
            time_t t = time_t(m.pbdate);
            time_t now = time(NULL);
            tm when = *localtime(&t);
            int year = localtime(&now)->tm_year;
            string buf;
            strftime(buf, sizeof(buf), when.tm_year == year ? "%d %b" : "%d %b %y", &when);
            result(buf);
        }
        else if(!strcmp(field, "avg")) result(m.avg10 >= 0 ? formatms(m.avg10) : "-");
        else if(!strcmp(field, "segruns")) intret(m.segruns);
        else if(!strcmp(field, "segpb")) result(m.segpb >= 0 ? formatms(m.segpb) : "-");
        else if(!strcmp(field, "played")) result(formatduration(m.ticks*SIMTICK));
        else result("");
    });

    struct attemptstats
    {
        int64_t date;
        int finished, runtime, ticks, splices, idle, waspb, ispb;
        string replay;
    };
    static vector<attemptstats> attemptlist;

    // statsattempts map kind mode [finished side fastest pbs]: caches the newest 100 runs of a
    // map, or the fastest ones; finished keeps finished runs only, side those taken from that
    // flag (runtimerflagside), pbs those that were a PB when they were run
    ICOMMAND(statsattempts, "ssiiiii", (char *map, char *kind, int *mode, int *finished, int *side, int *fastest, int *pbs),
    {
        attemptlist.setsize(0);
        // a run was a PB if no earlier run of the same kind (segmented or not, from the same flag
        // when one is picked) was as fast
        char sql[1024];
        nformatstring(sql, sizeof(sql),
            "SELECT a.id, a.date, a.finished, a.runtime, a.ticks, a.splices, a.idle, a.replay, "
            "  a.finished AND NOT a.assisted AND NOT EXISTS (SELECT 1 FROM attempts b WHERE b.map = a.map AND b.kind = a.kind AND " BOARDMODEOF("b.") " = " BOARDMODEOF("a.") " "
            "    AND b.finished AND NOT b.assisted AND (b.splices > 0) = (a.splices > 0) AND (?4 = 0 OR b.side = ?4) "
            "    AND (b.date < a.date OR (b.date = a.date AND b.id < a.id)) AND b.runtime <= a.runtime) AS waspb "
            "FROM attempts a WHERE a.map = ?1 AND a.kind = ?2 AND " BOARDMODEOF("a.") " = ?3 AND (?4 = 0 OR a.side = ?4) AND (?5 = 0 OR a.finished) "
            "%s ORDER BY %s LIMIT 100",
            *pbs ? "AND waspb" : "", *fastest ? "a.finished DESC, a.runtime, a.id" : "a.date DESC, a.id DESC");
        sqlite3_stmt *st = prepare(sql);
        if(!st) { intret(0); return; }
        bindtext(st, 1, map);
        bindtext(st, 2, kind);
        sqlite3_bind_int(st, 3, boardmode(kind, *mode));
        sqlite3_bind_int(st, 4, *side);
        sqlite3_bind_int(st, 5, *finished || *pbs ? 1 : 0);
        int pbid[2];
        pbid[0] = pbid[1] = -1;
        vector<int> ids;
        while(sqlite3_step(st) == SQLITE_ROW)
        {
            attemptstats &a = attemptlist.add();
            ids.add(sqlite3_column_int(st, 0));
            a.date = sqlite3_column_int64(st, 1);
            a.finished = sqlite3_column_int(st, 2);
            a.runtime = sqlite3_column_int(st, 3);
            a.ticks = sqlite3_column_int(st, 4);
            a.splices = sqlite3_column_int(st, 5);
            a.idle = sqlite3_column_int(st, 6);
            const char *replay = (const char *)sqlite3_column_text(st, 7);
            copystring(a.replay, replay ? replay : "");
            a.waspb = sqlite3_column_int(st, 8);
            a.ispb = 0;
        }
        sqlite3_finalize(st);
        st = prepare("SELECT id, splices > 0 FROM attempts WHERE map = ?1 AND kind = ?2 AND " BOARDMODEOF("") " = ?3 AND (?4 = 0 OR side = ?4) "
                     "AND finished AND NOT assisted ORDER BY runtime, id");
        if(st)
        {
            bindtext(st, 1, map);
            bindtext(st, 2, kind);
            sqlite3_bind_int(st, 3, boardmode(kind, *mode));
            sqlite3_bind_int(st, 4, *side);
            while(sqlite3_step(st) == SQLITE_ROW)
            {
                int seg = sqlite3_column_int(st, 1);
                if(pbid[seg] < 0) pbid[seg] = sqlite3_column_int(st, 0);
            }
            sqlite3_finalize(st);
        }
        loopv(attemptlist) if(ids[i] == pbid[attemptlist[i].splices > 0 ? 1 : 0]) attemptlist[i].ispb = 1;
        intret(attemptlist.length());
    });

    ICOMMAND(statsattemptfield, "is", (int *i, char *field),
    {
        if(!attemptlist.inrange(*i)) { result(""); return; }
        const attemptstats &a = attemptlist[*i];
        if(!strcmp(field, "date") || !strcmp(field, "time"))
        {
            time_t t = time_t(a.date);
            tm *lt = localtime(&t);
            string buf;
            if(field[0] == 'd') formatstring(buf, "%04d-%02d-%02d", lt->tm_year + 1900, lt->tm_mon + 1, lt->tm_mday);
            else formatstring(buf, "%02d:%02d", lt->tm_hour, lt->tm_min);
            result(buf);
        }
        else if(!strcmp(field, "finished")) intret(a.finished);
        else if(!strcmp(field, "runtime")) result(a.finished ? formatms(a.runtime) : "DNF");
        else if(!strcmp(field, "length")) result(formatduration(int64_t(a.ticks)*SIMTICK));
        else if(!strcmp(field, "splices")) intret(a.splices);
        else if(!strcmp(field, "idle")) result(formatduration(int64_t(a.idle)*SIMTICK));
        else if(!strcmp(field, "replay")) result(a.replay);
        else if(!strcmp(field, "pb")) intret(a.ispb);
        else if(!strcmp(field, "waspb")) intret(a.waspb);
        else result("");
    });

    ICOMMAND(statsplay, "i", (int *i),
    {
        if(!attemptlist.inrange(*i) || !attemptlist[*i].replay[0]) return;
        defformatstring(cmd, "statsplay %d", *i);
        if(leaveservertowatch(cmd)) return;
        inputrun run;
        replayinfo info;
        if(!readreplay(attemptlist[*i].replay, &run, info)) { conoutf(CON_ERROR, "could not read %s", attemptlist[*i].replay); return; }
        viewinputrun(run, attemptlist[*i].replay);
    });

    // statsplayid id: watches the replay of the attempt with that id
    ICOMMAND(statsplayid, "i", (int *id),
    {
        defformatstring(cmd, "statsplayid %d", *id);
        if(leaveservertowatch(cmd)) return;
        sqlite3_stmt *st = prepare("SELECT replay FROM attempts WHERE id = ?");
        if(!st) return;
        sqlite3_bind_int(st, 1, *id);
        string file = "";
        if(sqlite3_step(st) == SQLITE_ROW && sqlite3_column_type(st, 0) != SQLITE_NULL) copystring(file, (const char *)sqlite3_column_text(st, 0));
        sqlite3_finalize(st);
        if(!file[0]) return;
        inputrun run;
        replayinfo info;
        if(!readreplay(file, &run, info)) { conoutf(CON_ERROR, "could not read %s", file); return; }
        viewinputrun(run, file);
    });

    // statsblob [id id ..]: watches the replays of these attempts together (blobwatch)
    static void statsblob(const char *list)
    {
        defformatstring(cmd, "statsblob %s", escapestring(list));
        if(leaveservertowatch(cmd)) return;
        sqlite3_stmt *st = prepare("SELECT replay FROM attempts WHERE id = ?");
        if(!st) return;
        vector<char *> ids, files;
        explodelist(list, ids);
        loopv(ids)
        {
            sqlite3_reset(st);
            sqlite3_bind_int(st, 1, parseint(ids[i]));
            if(sqlite3_step(st) == SQLITE_ROW && sqlite3_column_type(st, 0) != SQLITE_NULL) files.add(newstring((const char *)sqlite3_column_text(st, 0)));
        }
        sqlite3_finalize(st);
        vector<const char *> names;
        loopv(files) names.add(files[i]);
        if(names.length()) blobwatch(names);
        ids.deletearrays();
        files.deletearrays();
    }
    COMMAND(statsblob, "s");

    // statsaverage map kind mode: the average of a category's last 10 finished normal runs, "" without any
    ICOMMAND(statsaverage, "ssi", (char *map, char *kind, int *mode),
    {
        int avg = queryint("SELECT AVG(runtime) FROM (SELECT runtime FROM attempts WHERE map = ? AND kind = ? AND " BOARDMODEOF("") " = ? AND finished AND NOT assisted AND splices = 0 "
                           "ORDER BY date DESC, id DESC LIMIT 10)", map, kind, *mode, -1);
        result(avg >= 0 ? formatms(avg) : "");
    });

    // statswatchpb map kind mode [check]: watches the replay of a category's PB; with check, 1 if there is one
    ICOMMAND(statswatchpb, "ssii", (char *map, char *kind, int *mode, int *check),
    {
        string file;
        int side = 0;
        bool found = statspbreplay(map, kind, *mode, false, side, file);
        if(found) { stream *f = openrawfile(path(file, true), "rb"); found = f != NULL; delete f; }
        if(*check) { intret(found ? 1 : 0); return; }
        if(!found) return;
        defformatstring(cmd, "statswatchpb %s %s %d 0", escapestring(map), escapestring(kind), *mode);
        if(leaveservertowatch(cmd)) return;
        inputrun run;
        replayinfo info;
        if(!readreplay(file, &run, info)) { conoutf(CON_ERROR, "could not read %s", file); return; }
        viewinputrun(run, file);
    });
#endif
}
