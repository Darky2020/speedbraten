// Splits: named points of a run, defined per map and run kind in split sets: splits/<map>_<kind>.cfg
// is the default set, splits/<map>_<kind>@<set>.cfg the others (per file, the player's own in the
// home dir wins over the one in the override dir). A split fires once per run, in any order:
// entering a zone, picking up or using a given entity, a cubescript condition turning true, or a
// map script calling splithere. A split may have several triggers (definitions sharing its name);
// the first to happen fires it. Split times are run timer ticks. Every set records its times each
// run; the HUD shows the chosen set's, compared with the PB run's splits and the best time of each
// segment of that set.

#include "game.h"
#include "sbcompat.h"
#include "inputs.h"

namespace game
{
    enum { SPLIT_ZONE = 0, SPLIT_PICKUP, SPLIT_TELEPORT, SPLIT_WHEN, SPLIT_SCRIPT };
    static const char * const splittypes[] = { "zone", "pickup", "teleport", "when", "script" };

    struct splitdef
    {
        string name;
        int type, ent;
        vec lo, hi;
        string expr;
    };
    static vector<splitdef> defs;

    struct splithit
    {
        int def, tick, millis; // millis: totalmillis when it fired, for the HUD fade
    };
    static vector<splithit> hits;

    // defs and hits above belong to the chosen set; the map's other sets fire beside it
    struct splitset
    {
        string name;
        vector<splitdef> defs;
        vector<splithit> hits;
    };
    static vector<splitset> othersets;
    static string chosenset = ""; // "" the default set
    static int unsaved = 0;          // edits to the shown set since it was loaded or saved
    static int hoverdef = -1;        // the split the editor panel points at, drawn highlighted

    // set 0 is the chosen one
    static int setcount() { return 1 + othersets.length(); }
    static vector<splitdef> &setdefs(int s) { return s ? othersets[s-1].defs : defs; }
    static vector<splithit> &sethits(int s) { return s ? othersets[s-1].hits : hits; }
    static const char *setname(int s) { return s ? othersets[s-1].name : chosenset; }

    MOD(VARP, splithud, 0, 1, 1);
    MOD(VARP, splitlist, 0, 0, 1);
    MOD(VARP, splitshowzones, 0, 0, 1);
    // ms the split lines stay after the last split before fading out; 0 keeps them
    MOD(VARP, splitfade, 0, 3000, 600000);
    enum { SPLITFADEMS = 500 };
    // the run kind whose splits are edited in edit mode or while no run is timed: sp, flagrun, race
    MOD(VARP, spliteditkind, 0, 1, 2);
    static const char * const editkinds[] = { "sp", "flagrun", "race" };

    static string defskey = "", splitkind = "", splitmap = "";
    static int lasttick = -1;

    static int finddef(const char *name)
    {
        loopv(defs) if(!strcmp(defs[i].name, name)) return i;
        return -1;
    }

    // another trigger of the split with that name, kept beside its others
    static splitdef &adddef(const char *name, int type)
    {
        int at = defs.length();
        loopvrev(defs) if(!strcmp(defs[i].name, name)) { at = i + 1; break; }
        splitdef &d = defs.insert(at, splitdef());
        copystring(d.name, name);
        d.type = type;
        d.ent = -1;
        d.lo = d.hi = vec(0, 0, 0);
        d.expr[0] = '\0';
        return d;
    }

    // definitions, as written in a split file
    static void splitzone(const char *name, float x1, float y1, float z1, float x2, float y2, float z2)
    {
        splitdef &d = adddef(name, SPLIT_ZONE);
        d.lo = vec(min(x1, x2), min(y1, y2), min(z1, z2));
        d.hi = vec(max(x1, x2), max(y1, y2), max(z1, z2));
    }
    ICOMMAND(splitzone, "sffffff", (char *name, float *x1, float *y1, float *z1, float *x2, float *y2, float *z2), splitzone(name, *x1, *y1, *z1, *x2, *y2, *z2));
    ICOMMAND(splitpickup, "si", (char *name, int *ent), adddef(name, SPLIT_PICKUP).ent = *ent);
    ICOMMAND(splitteleport, "si", (char *name, int *ent), adddef(name, SPLIT_TELEPORT).ent = *ent);
    ICOMMAND(splitwhen, "ss", (char *name, char *expr), copystring(adddef(name, SPLIT_WHEN).expr, expr));
    ICOMMAND(splitscript, "s", (char *name), adddef(name, SPLIT_SCRIPT));

    static void splitfilebase(char *dst, const char *map, const char *kind)
    {
        string m;
        copystring(m, map);
        for(char *c = m; *c; c++) if(*c == '/' || *c == '\\') *c = '_';
        nformatstring(dst, MAXSTRLEN, "%s_%s", m, kind);
    }

    static void splitfilename(char *dst, const char *map, const char *kind, const char *set)
    {
        string base;
        splitfilebase(base, map, kind);
        if(set[0]) nformatstring(dst, MAXSTRLEN, "splits/%s@%s.cfg", base, set);
        else nformatstring(dst, MAXSTRLEN, "splits/%s.cfg", base);
    }

    static bool sortsetnames(const char *a, const char *b) { return strcmp(a, b) < 0; }

    // whether the set has a file, the player's own or a shipped one
    static bool setfileexists(const char *map, const char *kind, const char *set)
    {
        string file;
        splitfilename(file, map, kind, set);
        defformatstring(home, "%s%s", homedir, file);
        defformatstring(shipped, "%s%s", overridedir, file);
        return (homedir[0] && fileexists(home, "r")) || (overridedir[0] && fileexists(shipped, "r"));
    }

    // a set's definitions, read into out
    static void loadset(const char *map, const char *kind, const char *set, vector<splitdef> &out)
    {
        vector<splitdef> keep;
        keep.move(defs);
        string file;
        splitfilename(file, map, kind, set);
        defformatstring(home, "%s%s", homedir, file);
        if(homedir[0] && fileexists(home, "r")) execfile(home, false);
        else
        {
            defformatstring(shipped, "%s%s", overridedir, file);
            if(overridedir[0] && fileexists(shipped, "r")) execfile(shipped, false);
        }
        out.move(defs);
        defs.move(keep);
    }

    // the names of the map's sets other than the default, from the split files there are
    static void listsets(const char *map, const char *kind, vector<char *> &names)
    {
        string base;
        splitfilebase(base, map, kind);
        defformatstring(prefix, "%s@", base);
        int plen = strlen(prefix);
        vector<char *> files;
        listfiles("splits", "cfg", files);
        loopv(files)
        {
            const char *f = files[i];
            if(strncmp(f, prefix, plen) || !f[plen] || !strcmp(f + plen, "default")) continue;
            bool dup = false;
            loopvj(names) if(!strcmp(names[j], f + plen)) { dup = true; break; }
            if(!dup) names.add(newstring(f + plen));
        }
        files.deletearrays();
    }

    static void loaddefs(const char *map, const char *kind)
    {
        unsaved = 0;
        defs.setsize(0);
        hits.setsize(0);
        othersets.setsize(0);
        copystring(splitmap, map);
        copystring(splitkind, kind);
        vector<char *> names;
        listsets(map, kind, names);
        names.sort(sortsetnames);
        // the plain file's set, "default", is there while its file is, or when the map has no sets at all
        bool havedefault = setfileexists(map, kind, "") || names.empty();
        string chosen = "";
        if(statssplitchoice(map, kind, chosen))
        {
            bool known = false;
            loopv(names) if(!strcmp(names[i], chosen)) known = true;
            if(!known) chosen[0] = '\0';
        }
        if(!chosen[0] && !havedefault) copystring(chosen, names[0]);
        copystring(chosenset, chosen);
        vector<splitdef> shown;
        loadset(map, kind, chosenset, shown);
        defs.move(shown);
        if(chosenset[0] && havedefault)
        {
            splitset &d = othersets.add();
            d.name[0] = '\0';
            loadset(map, kind, "", d.defs);
        }
        loopv(names) if(strcmp(names[i], chosenset))
        {
            splitset &o = othersets.add();
            copystring(o.name, names[i]);
            loadset(map, kind, names[i], o.defs);
        }
        names.deletearrays();
    }

    // writes the shown set to its file in the home dir
    static bool savechosenset()
    {
        if(!splitmap[0]) { conoutf(CON_ERROR, "splitsave: no map"); return false; }
        string file;
        splitfilename(file, splitmap, splitkind, chosenset);
        stream *f = openutf8file(path(file, true), "w");
        if(!f) { conoutf(CON_ERROR, "splitsave: could not write %s", file); return false; }
        f->printf("// splits of %s (%s)%s%s, any order\n", splitmap, splitkind, chosenset[0] ? ", set " : "", chosenset);
        loopv(defs)
        {
            const splitdef &d = defs[i];
            switch(d.type)
            {
                case SPLIT_ZONE: f->printf("splitzone %s %g %g %g %g %g %g\n", escapestring(d.name), d.lo.x, d.lo.y, d.lo.z, d.hi.x, d.hi.y, d.hi.z); break;
                case SPLIT_PICKUP: f->printf("splitpickup %s %d\n", escapestring(d.name), d.ent); break;
                case SPLIT_TELEPORT: f->printf("splitteleport %s %d\n", escapestring(d.name), d.ent); break;
                case SPLIT_WHEN: f->printf("splitwhen %s [%s]\n", escapestring(d.name), d.expr); break;
                case SPLIT_SCRIPT: f->printf("splitscript %s\n", escapestring(d.name)); break;
            }
        }
        delete f;
        unsaved = 0;
        conoutf("saved %d splits to %s", defs.length(), file);
        return true;
    }
    ICOMMAND(splitsave, "", (), savechosenset());

    // editing: a zone from the selection, the item or teleport under the cursor, a script split;
    // an existing split's name adds a trigger to it
    static bool newsplitname(const char *cmd, const char *name)
    {
        if(!name[0]) { conoutf(CON_ERROR, "%s: give the split a name", cmd); return false; }
        return true;
    }

    static bool splitaddzone(const char *name)
    {
        vec lo, hi;
        if(!newsplitname("splitaddzone", name)) return false;
        if(!editmode || !getselbox(lo, hi)) { conoutf(CON_ERROR, "splitaddzone: select an area in edit mode first"); return false; }
        if(lo.x >= hi.x || lo.y >= hi.y || lo.z >= hi.z) { conoutf(CON_ERROR, "splitaddzone: the selection is empty; drag a box first"); return false; }
        splitdef &d = adddef(name, SPLIT_ZONE);
        d.lo = lo;
        d.hi = hi;
        unsaved++;
        conoutf("added zone split %s (%s splits of %s; splitsave to keep it)", name, splitkind, splitmap);
        return true;
    }
    // the add commands return 1 when the split was added
    ICOMMAND(splitaddzone, "s", (char *name), intret(splitaddzone(name) ? 1 : 0));
    ICOMMAND(splitaddwhen, "ss", (char *name, char *expr),
    {
        if(!newsplitname("splitaddwhen", name)) { intret(0); return; }
        if(!expr[0]) { conoutf(CON_ERROR, "splitaddwhen: give the condition"); intret(0); return; }
        copystring(adddef(name, SPLIT_WHEN).expr, expr);
        unsaved++;
        conoutf("added condition split %s: fires once [%s] is true (splitsave to keep it)", name, expr);
        intret(1);
    });
    ICOMMAND(splitaddscript, "s", (char *name),
    {
        if(!newsplitname("splitaddscript", name)) { intret(0); return; }
        adddef(name, SPLIT_SCRIPT);
        unsaved++;
        conoutf("added script split %s (the map script fires it with splithere; splitsave to keep it)", name);
        intret(1);
    });
    ICOMMAND(splitaddent, "s", (char *name),
    {
        const vector<extentity *> &ents = entities::getents();
        int n = getenthover();
        intret(0);
        if(!newsplitname("splitaddent", name)) return;
        if(!editmode || !ents.inrange(n)) { conoutf(CON_ERROR, "splitaddent: point at an item or teleport in edit mode first"); return; }
        int type = ents[n]->type;
        if(type == TELEPORT) adddef(name, SPLIT_TELEPORT).ent = n;
        else if(type >= I_SHELLS && type <= I_QUAD) adddef(name, SPLIT_PICKUP).ent = n;
        else { conoutf(CON_ERROR, "splitaddent: entity %d is not an item or teleport", n); return; }
        unsaved++;
        conoutf("added %s split %s on entity %d (splitsave to keep it)", type == TELEPORT ? "teleport" : "pickup", name, n);
        intret(1);
    });
    // the set chooser: the plain file's set is listed as "default", first
    ICOMMAND(splitsets, "", (),
    {
        vector<const char *> names;
        bool havedefault = false;
        loopk(setcount()) { if(setname(k)[0]) names.add(setname(k)); else havedefault = true; }
        names.sort(sortsetnames);
        vector<char> buf;
        if(havedefault) buf.put("default", 7);
        loopv(names) { if(buf.length()) buf.add(' '); const char *e = escapestring(names[i]); buf.put(e, strlen(e)); }
        buf.add('\0');
        result(buf.getbuf());
    });
    ICOMMAND(splitsetchosen, "", (), result(chosenset[0] ? chosenset : "default"));
    ICOMMAND(splitsetchoose, "s", (char *name),
    {
        const char *want = strcmp(name, "default") ? name : "";
        if(!splitmap[0] || !strcmp(want, chosenset)) return;
        int k = -1;
        loopv(othersets) if(!strcmp(othersets[i].name, want)) { k = i; break; }
        if(k < 0) { conoutf(CON_ERROR, "no split set %s on %s (%s)", name, splitmap, splitkind); return; }
        splitset &o = othersets[k];
        vector<splitdef> d;
        vector<splithit> h;
        d.move(defs);
        h.move(hits);
        defs.move(o.defs);
        hits.move(o.hits);
        string was;
        copystring(was, chosenset);
        copystring(chosenset, o.name);
        copystring(o.name, was);
        o.defs.move(d);
        o.hits.move(h);
        statssetsplitchoice(splitmap, splitkind, chosenset);
        unsaved = 0;
    });
    // the set a name stands for: "default" is the plain file's set
    static const char *setkey(const char *name) { return strcmp(name, "default") ? name : ""; }

    // a name a new or renamed set can take
    static bool freesetname(const char *cmd, const char *name)
    {
        if(!splitmap[0]) { conoutf(CON_ERROR, "%s: no map", cmd); return false; }
        if(!name[0]) { conoutf(CON_ERROR, "%s: give the set a name", cmd); return false; }
        for(const char *c = name; *c; c++) if(!isalnum(*c) && *c != '-' && *c != '_') { conoutf(CON_ERROR, "%s: use letters, digits, - and _ only", cmd); return false; }
        const char *key = setkey(name);
        bool taken = !strcmp(key, chosenset);
        loopv(othersets) if(!strcmp(othersets[i].name, key)) taken = true;
        if(taken) { conoutf(CON_ERROR, "%s: %s exists", cmd, name); return false; }
        return true;
    }

    // a new, empty set of the current map and kind, shown from now on; splitsave writes its file
    ICOMMAND(splitsetnew, "s", (char *name),
    {
        intret(0);
        if(!freesetname("splitsetnew", name)) return;
        splitset &o = othersets.add();
        copystring(o.name, chosenset);
        o.defs.move(defs);
        o.hits.move(hits);
        copystring(chosenset, setkey(name));
        statssetsplitchoice(splitmap, splitkind, chosenset);
        unsaved = 0;
        conoutf("new split set %s (%s splits of %s; add splits and save them to keep it)", name, splitkind, splitmap);
        intret(1);
    });
    // renames the shown set: its home file and its recorded times go with it
    ICOMMAND(splitsetrename, "s", (char *name),
    {
        intret(0);
        if(!freesetname("splitsetrename", name)) return;
        string oldname;
        string oldfile;
        copystring(oldname, chosenset);
        splitfilename(oldfile, splitmap, splitkind, oldname);
        copystring(chosenset, setkey(name));
        if(!savechosenset()) { copystring(chosenset, oldname); return; }
        defformatstring(oldhome, "%s%s", homedir, oldfile);
        if(homedir[0] && fileexists(oldhome, "r")) remove(oldhome);
        statsrenamesplitset(splitmap, splitkind, oldname, chosenset);
        conoutf("renamed split set %s to %s", oldname[0] ? oldname : "default", name);
        intret(1);
    });
    // deletes the shown set's own file (its recorded times stay) and shows another set
    ICOMMAND(splitsetdelete, "", (),
    {
        if(!splitmap[0]) return;
        string file;
        splitfilename(file, splitmap, splitkind, chosenset);
        defformatstring(home, "%s%s", homedir, file);
        if(homedir[0] && fileexists(home, "r")) remove(home);
        const char *gone = chosenset[0] ? chosenset : "default";
        if(setfileexists(splitmap, splitkind, chosenset)) conoutf(CON_WARN, "deleted your copy of split set %s; the shipped one is used again", gone);
        else conoutf("deleted split set %s", gone);
        defs.setsize(0);
        hits.setsize(0);
        if(othersets.length())
        {
            splitset &o = othersets[0];
            copystring(chosenset, o.name);
            defs.move(o.defs);
            hits.move(o.hits);
            othersets.remove(0);
        }
        else chosenset[0] = '\0';
        statssetsplitchoice(splitmap, splitkind, chosenset);
        unsaved = 0;
    });
    ICOMMAND(splitremove, "i", (int *i), { if(defs.inrange(*i)) { defs.remove(*i); unsaved++; } });
    // renames every trigger of row i's split; a name in use joins the two splits
    static void splitrename(int i, const char *name)
    {
        if(!defs.inrange(i) || !name[0] || !strcmp(defs[i].name, name)) return;
        string old;
        copystring(old, defs[i].name);
        vector<splitdef> moved;
        loopvrev(defs) if(!strcmp(defs[i].name, old)) moved.insert(0, defs.remove(i));
        loopv(moved)
        {
            splitdef &d = adddef(name, moved[i].type);
            d = moved[i];
            copystring(d.name, name);
        }
        unsaved++;
    }
    ICOMMAND(splitrename, "is", (int *i, char *name), splitrename(*i, name));
    ICOMMAND(splitcount, "", (), intret(defs.length()));
    ICOMMAND(splitfield, "is", (int *i, char *field),
    {
        if(!defs.inrange(*i)) { result(""); return; }
        const splitdef &d = defs[*i];
        if(!strcmp(field, "name")) result(d.name);
        else if(!strcmp(field, "type")) result(splittypes[d.type]);
        else if(!strcmp(field, "desc"))
        {
            string buf;
            switch(d.type)
            {
                case SPLIT_ZONE: formatstring(buf, "zone %.0f %.0f %.0f - %.0f %.0f %.0f", d.lo.x, d.lo.y, d.lo.z, d.hi.x, d.hi.y, d.hi.z); break;
                case SPLIT_PICKUP: formatstring(buf, "pickup of entity %d", d.ent); break;
                case SPLIT_TELEPORT: formatstring(buf, "teleport %d", d.ent); break;
                case SPLIT_WHEN: formatstring(buf, "when [%s]", d.expr); break;
                default: copystring(buf, "called by the map script"); break;
            }
            result(buf);
        }
        else result("");
    });

    static int runtimerticksnow() { bool running; return runtimerticks(running); }

    static bool hasfired(int set, int def)
    {
        const vector<splitdef> &ds = setdefs(set);
        const vector<splithit> &hs = sethits(set);
        loopv(hs) if(ds.inrange(hs[i].def) && !strcmp(ds[hs[i].def].name, ds[def].name)) return true;
        return false;
    }

    static void fire(int set, int def)
    {
        bool running;
        int t = runtimerticks(running);
        if(!running || !setdefs(set).inrange(def) || hasfired(set, def)) return;
        splithit &h = sethits(set).add();
        h.def = def;
        h.tick = t;
        h.millis = totalmillis;
    }

    // feet position at the end of the previous tick, so a zone thinner than one tick's movement
    // is not stepped over; a longer jump than MAXSTEP (teleport, respawn) is not swept
    static vec lastfeet(0, 0, 0);
    static bool havelastfeet = false;
    static const float MAXSTEP = 64;

    // prints the entity index of every item player1 picks up and every teleport it uses
    MOD(VARP, splitlog, 0, 0, 1);

    void splitentityused(int n, fpsent *d, bool teleport)
    {
        if(d != player1) return;
        if(teleport) havelastfeet = false;
        if(splitlog)
        {
            const vector<extentity *> &ents = entities::getents();
            if(ents.inrange(n)) conoutf("\f4split log: %s entity %d (%s) at %.3f s", teleport ? "teleport" : "picked up", n, entities::entname(ents[n]->type), runtimerticksnow()*SIMTICK/1000.0f);
        }
        loopk(setcount())
        {
            const vector<splitdef> &ds = setdefs(k);
            loopv(ds) if(ds[i].ent == n && ds[i].type == (teleport ? SPLIT_TELEPORT : SPLIT_PICKUP)) fire(k, i);
        }
    }

    // called by map scripts: fires in every set that has the split; the default set gets it when missing
    ICOMMAND(splithere, "s", (char *name),
    {
        loopk(setcount())
        {
            vector<splitdef> &ds = setdefs(k);
            int i = -1;
            loopvj(ds) if(!strcmp(ds[j].name, name)) { i = j; break; }
            if(i < 0 && !setname(k)[0])
            {
                splitdef &d = ds.add();
                copystring(d.name, name);
                d.type = SPLIT_SCRIPT;
                d.ent = -1;
                d.lo = d.hi = vec(0, 0, 0);
                d.expr[0] = '\0';
                i = ds.length()-1;
            }
            if(i >= 0) fire(k, i);
        }
    });

    // helpers for splitwhen conditions
    extern int numkilled;
    ICOMMAND(splitkills, "", (), intret(numkilled));
    ICOMMAND(splittriggered, "i", (int *tag),
    {
        const vector<extentity *> &ents = entities::getents();
        loopv(ents) if(ents[i]->attr4 == *tag && ents[i]->type == MAPMODEL && ((fpsentity *)ents[i])->triggerstate == TRIGGERED) { intret(1); return; }
        intret(0);
    });

    int splitsetcount() { return setcount(); }
    const char *splitsetname(int set) { return set >= 0 && set < setcount() ? setname(set) : ""; }

    void splitresults(int set, vector<splittime> &out)
    {
        out.setsize(0);
        if(set < 0 || set >= setcount()) return;
        const vector<splitdef> &ds = setdefs(set);
        const vector<splithit> &hs = sethits(set);
        loopv(hs) if(ds.inrange(hs[i].def))
        {
            splittime &t = out.add();
            copystring(t.name, ds[hs[i].def].name);
            t.tick = hs[i].tick;
        }
    }

    // what the HUD compares against, refreshed when the run's category or the statistics change
    static vector<splittime> pbsplits;
    static vector<splitsegment> bestsegs;
    static string comparekey = "", comparedset = "";
    static int pbms = -1;
    static int flagpbms = -1; // a flagrun's PB from the flag of this run, -1: none or not a flagrun

    static void refreshcomparison(const char *map, const char *kind, int mode)
    {
        bool segmented = inputsplicecount() > 0;
        int side = !strcmp(kind, "flagrun") ? runtimerflagside() : 0;
        defformatstring(key, "%s %s %d %d %d %d %s", map, kind, mode, segmented ? 1 : 0, side, statsversion(), chosenset);
        if(!strcmp(key, comparekey)) return;
        // a finished run stays compared with the PB it was run against, not with itself
        if(runtimerfinished() && comparekey[0] && strcmp(chosenset, comparedset) == 0) return;
        copystring(comparekey, key);
        copystring(comparedset, chosenset);
        statssplitcompare(map, kind, mode, segmented, chosenset, pbsplits, bestsegs, pbms);
        flagpbms = side > 0 ? statssidebest(map, kind, mode, segmented, side) : -1;
    }

    static bool insidebox(const vec &p, const vec &lo, const vec &hi)
    {
        return p.x >= lo.x && p.x <= hi.x && p.y >= lo.y && p.y <= hi.y && p.z >= lo.z && p.z <= hi.z;
    }

    // whether the segment a-b touches the box (slab test)
    // entry: where along a-b the box is first touched, 0..1
    static bool segmenthitsbox(const vec &a, const vec &b, const vec &lo, const vec &hi, float *entry = NULL)
    {
        float t0 = 0, t1 = 1;
        loopi(3)
        {
            float d = b[i] - a[i];
            if(fabs(d) < 1e-6f) { if(a[i] < lo[i] || a[i] > hi[i]) return false; continue; }
            float n = (lo[i] - a[i]) / d, f = (hi[i] - a[i]) / d;
            if(n > f) swap(n, f);
            t0 = max(t0, n);
            t1 = min(t1, f);
            if(t0 > t1) return false;
        }
        if(entry) *entry = t0;
        return true;
    }

    // the chosen ghost replay's splits: recorded ones for a run of this player, else the zones
    // rebuilt from its ghost path; with its finish
    static vector<splittime> ghostsplits;
    static bool ghostcompare = false;
    static string ghostcomparekey = "";

    static void zonesfrompath(const vector<ghostsample> &samples, const vector<int> &maps)
    {
        vec eye(0, 0, player1->eyeheight);
        loopv(defs) if(defs[i].type == SPLIT_ZONE)
        {
            const splitdef &d = defs[i];
            int tick = -1;
            loopvj(samples)
            {
                vec b = vec(samples[j].o).sub(eye);
                if(j && maps[j-1] == maps[j])
                {
                    vec a = vec(samples[j-1].o).sub(eye);
                    float entry;
                    if(segmenthitsbox(a, b, d.lo, d.hi, &entry)) { tick = int(ceilf(samples[j-1].tick + entry*(samples[j].tick - samples[j-1].tick))); break; }
                }
                else if(insidebox(b, d.lo, d.hi)) { tick = samples[j].tick; break; }
            }
            if(tick < 0) continue;
            splittime *t = NULL;
            loopvj(ghostsplits) if(!strcmp(ghostsplits[j].name, d.name)) t = &ghostsplits[j];
            if(t) { t->tick = min(t->tick, tick); continue; }
            t = &ghostsplits.add();
            copystring(t->name, d.name);
            t->tick = tick;
        }
    }

    static void refreshghostcomparison()
    {
        const char *file;
        const vector<ghostsample> *samples;
        const vector<int> *maps;
        int runtime;
        if(!ghostchosenreplay(file, samples, maps, runtime)) { ghostcompare = false; ghostcomparekey[0] = '\0'; return; }
        defformatstring(key, "%s|%s|%d|%s", file, defskey, statsversion(), chosenset);
        if(ghostcompare && !strcmp(key, ghostcomparekey)) return;
        copystring(ghostcomparekey, key);
        ghostcompare = true;
        if(statssplitsofreplay(file, chosenset, ghostsplits)) return;
        ghostsplits.setsize(0);
        zonesfrompath(*samples, *maps);
        if(runtime >= 0)
        {
            splittime &f = ghostsplits.add();
            copystring(f.name, "finish");
            f.tick = runtime / SIMTICK;
        }
    }

    static int ghosttick(const char *name)
    {
        if(!ghostcompare) return -1;
        loopv(ghostsplits) if(!strcmp(ghostsplits[i].name, name)) return ghostsplits[i].tick;
        return -1;
    }

    // How the finished run compares: a new PB (or the first finish), faster than the chosen ghost
    // replay without being a PB, or slower than both. Matching a time counts as beating it.
    int splitsfinishresult()
    {
        if(!runtimerfinished()) return FINISH_NONE;
        bool running;
        int t = runtimerticks(running);
        if(pbms < 0 || t <= pbms/SIMTICK) return FINISH_PB;
        const char *file;
        const vector<ghostsample> *s;
        const vector<int> *maps;
        int ghostms;
        if(ghostchosenreplay(file, s, maps, ghostms) && ghostms >= 0 && t <= ghostms/SIMTICK) return FINISH_FASTER;
        return FINISH_SLOWER;
    }
    ICOMMAND(runfinishresult, "", (), intret(splitsfinishresult()));

    void splittick()
    {
        const inputattempt *first = inputrunfirst();
        const char *kind = runtimerkindname(), *map = first ? first->map : "";
        bool editing = editmode || !kind;
        if(editing)
        {
            kind = editkinds[clamp(spliteditkind, 0, 2)];
            map = getclientmap();
        }
        if(!map[0]) { defs.setsize(0); hits.setsize(0); defskey[0] = '\0'; splitmap[0] = '\0'; return; }
        defformatstring(key, "%s %s", map, kind);
        if(strcmp(key, defskey)) { copystring(defskey, key); loaddefs(map, kind); }
        if(editing) return;
        refreshcomparison(first->map, kind, first->mode);
        refreshghostcomparison();

        bool running;
        int t = runtimerticks(running);
        // a state load or a new run moves the clock back
        if(t < lasttick)
        {
            havelastfeet = false;
            loopk(setcount())
            {
                vector<splithit> &hs = sethits(k);
                if(t <= 1) hs.setsize(0);
                else while(hs.length() && hs.last().tick > t) hs.pop();
            }
        }
        lasttick = t;
        if(!running || player1->state != CS_ALIVE) { havelastfeet = false; return; }
        vec feet = player1->feetpos();
        bool sweep = havelastfeet && lastfeet.dist(feet) <= MAXSTEP;
        loopk(setcount())
        {
            const vector<splitdef> &ds = setdefs(k);
            loopv(ds) if(!hasfired(k, i))
            {
                const splitdef &d = ds[i];
                if(d.type == SPLIT_ZONE)
                {
                    if(sweep ? segmenthitsbox(lastfeet, feet, d.lo, d.hi) : insidebox(feet, d.lo, d.hi)) fire(k, i);
                }
                else if(d.type == SPLIT_WHEN && d.expr[0] && execute(d.expr)) fire(k, i);
            }
        }
        lastfeet = feet;
        havelastfeet = true;
    }

    // zones as wire boxes, in edit mode or with splitshowzones
    void rendersplitzones()
    {
        if(!editmode && !splitshowzones) return;
        loopv(defs) if(defs[i].type == SPLIT_ZONE)
        {
            const splitdef &d = defs[i];
            bool hover = i == hoverdef;
            int color = hover ? 0xE05A7A : hasfired(0, i) ? 0x40FF80 : 0xFFC040;
            vec c[8];
            loopj(8) c[j] = vec(j&1 ? d.hi.x : d.lo.x, j&2 ? d.hi.y : d.lo.y, j&4 ? d.hi.z : d.lo.z);
            static const int edges[12][2] = { {0,1}, {2,3}, {4,5}, {6,7}, {0,2}, {1,3}, {4,6}, {5,7}, {0,4}, {1,5}, {2,6}, {3,7} };
            loopj(12) particle_flare(c[edges[j][0]], c[edges[j][1]], 1, PART_STREAK, color, hover ? 1.2f : 0.5f);
            particle_textcopy(vec(d.lo).add(d.hi).mul(0.5f), d.name, PART_TEXT, 1, color, 3.0f);
        }
    }

    static int pbtick(const char *name)
    {
        loopv(pbsplits) if(!strcmp(pbsplits[i].name, name)) return pbsplits[i].tick;
        return -1;
    }

    static int bestsegment(const char *prev, const char *name)
    {
        loopv(bestsegs) if(!strcmp(bestsegs[i].prev, prev) && !strcmp(bestsegs[i].name, name)) return bestsegs[i].ticks;
        return -1;
    }

    // sum of the best segments along the PB's order of splits, -1 if one is missing
    static int sumofbest()
    {
        int sum = 0;
        loopv(pbsplits)
        {
            int b = bestsegment(i ? pbsplits[i-1].name : "", pbsplits[i].name);
            if(b < 0) return -1;
            sum += b;
        }
        return pbsplits.length() ? sum : -1;
    }

    static void formattime(char *dst, int ticks)
    {
        int ms = ticks*SIMTICK;
        nformatstring(dst, MAXSTRLEN, "%d:%02d.%03d", ms/60000, (ms/1000)%60, ms%1000);
    }

    static void formatdelta(char *dst, int ticks)
    {
        int ms = abs(ticks)*SIMTICK;
        nformatstring(dst, MAXSTRLEN, "%s%s%d.%03d", ticks > 0 ? "\f3+" : ticks < 0 ? "\f0-" : "\f7", "", ms/1000, ms%1000);
    }

    // one HUD line for hit i: name, time (yellow for a new best segment), delta to the PB's
    // split, delta to the best time of the segment
    static void hitline(int i, char *dst)
    {
        const splithit &h = hits[i];
        const char *name = defs[h.def].name, *prev = i ? defs[hits[i-1].def].name : "";
        string t, d1 = "", d2 = "";
        formattime(t, h.tick);
        int pb = pbtick(name), gt = ghosttick(name);
        if(pb >= 0) { string d; formatdelta(d, h.tick - pb); formatstring(d1, "  \f7pb %s", d); }
        if(gt >= 0) { string d; formatdelta(d, h.tick - gt); concformatstring(d1, "  \f7%s %s", ghostname(), d); }
        int best = bestsegment(prev, name), seg = h.tick - (i ? hits[i-1].tick : 0);
        if(best >= 0) { string d; formatdelta(d, seg - best); formatstring(d2, "  \f7best %s", d); }
        nformatstring(dst, MAXSTRLEN, "\f7%s %s%s%s%s", name, best >= 0 && seg < best ? "\f2" : "", t, d1, d2);
    }

    extern float runtimerscale, runtimerx, runtimery;
    extern bool ghostdelta(int &delta);
    extern const char *ghostname();

    // the split HUD's lines and their alpha
    // the settings preview's splits: three hits, the last a new best segment
    static void previewlines(vector<char *> &lines, vector<int> &alphas)
    {
        if(!splithud) return;
        static const char * const names[3] = { "split 1", "split 2", "split 3" };
        static const int ms[3] = { 3210, 6480, 9905 }, pbms[3] = { -120, 45, -210 }, bestms[3] = { 40, 15, -35 };
        loopi(3)
        {
            if(!splitlist && i < 2) continue;
            string t, d1, d2, pb, best, l;
            formattime(t, ms[i]/SIMTICK);
            formatdelta(d1, pbms[i]/SIMTICK);
            formatdelta(d2, bestms[i]/SIMTICK);
            formatstring(pb, "  \f7pb %s", d1);
            formatstring(best, "  \f7best %s", d2);
            formatstring(l, "\f7%s %s%s%s%s", names[i], bestms[i] < 0 ? "\f2" : "", t, pb, best);
            lines.add(newstring(l));
        }
        if(splitlist)
        {
            string s, l;
            formattime(s, 9720/SIMTICK);
            formatstring(l, "\f4sum of best %s", s);
            lines.add(newstring(l));
        }
        while(alphas.length() < lines.length()) alphas.add(255);
    }

    static void hudlines(vector<char *> &lines, vector<int> &alphas)
    {
        if(hudpreview) { previewlines(lines, alphas); return; }
        if(!runtimerkindname()) return;
        int alpha = 255;
        if(splitfade && hits.length())
        {
            int age = totalmillis - hits.last().millis - splitfade;
            if(age > 0) alpha = int(255 * clamp(1 - age / float(SPLITFADEMS), 0.0f, 1.0f));
        }
        if(!splithud || !alpha) {}
        else if(splitlist)
        {
            loopv(hits) if(defs.inrange(hits[i].def)) { string l; hitline(i, l); lines.add(newstring(l)); }
            int sob = sumofbest();
            if(sob >= 0) { string s, l; formattime(s, sob); formatstring(l, "\f4sum of best %s", s); lines.add(newstring(l)); }
        }
        else if(hits.length() && defs.inrange(hits.last().def))
        {
            string l;
            hitline(hits.length()-1, l);
            lines.add(newstring(l));
        }
        while(alphas.length() < lines.length()) alphas.add(alpha);
        bool running;
        int t = runtimerticks(running);
        int gt = ghosttick("finish");
        if(splithud && runtimerfinished() && (pbms >= 0 || gt >= 0))
        {
            string ft, l;
            formattime(ft, t);
            formatstring(l, "\f7finish %s%s", pbms >= 0 && t <= pbms/SIMTICK ? "\f2" : "", ft);
            // a flagrun is compared with the PB from its own flag as well when the map's PB is from the other
            bool flagpb = flagpbms >= 0 && flagpbms != pbms;
            if(flagpb) { string d; formatdelta(d, t - flagpbms/SIMTICK); concformatstring(l, "  \f7flag pb %s", d); }
            if(pbms >= 0) { string d; formatdelta(d, t - pbms/SIMTICK); concformatstring(l, "  \f7%s %s", flagpb ? "map pb" : "pb", d); }
            if(gt >= 0 && !(flagpb && gt == flagpbms/SIMTICK)) { string g; formatdelta(g, t - gt); concformatstring(l, "  \f7%s %s", ghostname(), g); }
            lines.insert(0, newstring(l));
            alphas.insert(0, 255);
        }
        int delta;
        if(ghostdelta(delta)) { string d, l; formatdelta(d, delta); formatstring(l, "\f4%s %s", ghostname(), d); lines.add(newstring(l)); alphas.add(255); }
    }

    // the split lines' text size, relative to the run timer's
    MOD(FVARP, splitscale, 0.5, 1.0, 3.0);

    void drawsplitlines(int w, int h)
    {
        vector<char *> lines;
        vector<int> alphas;
        hudlines(lines, alphas);
        if(lines.empty()) return;

        const float scale = runtimerscale * 0.45f * splitscale;
        pushhudmatrix();
        hudmatrix.scale(scale, scale, 1);
        flushhudmatrix();
        int zw = 0, zh = 0;
        text_bounds("0", zw, zh);
        float y = runtimery * h / scale + zh * runtimerscale / scale;
        loopv(lines)
        {
            int tw = 0, th = 0;
            text_bounds(lines[i], tw, th);
            draw_text(lines[i], int(runtimerx * w / scale - tw/2.0f), int(y), 255, 255, 255, alphas[i]);
            hudeditarea("runtimer", runtimerx*w - tw*scale/2, y*scale, runtimerx*w + tw*scale/2, (y + th)*scale);
            y += th;
        }
        pophudmatrix();
        lines.deletearrays();
    }

    // the stats panel: PB, last finished run and run counts of the run's category, right-aligned
    // at runstatsx with its top at runstatsy
    MOD(VARP, runstats, 0, 0, 1);
    MOD(FVARP, runstatsscale, 0.5, 1.0, 2.0);
    MOD(FVARP, runstatsx, 0.0, 0.985, 1.0);
    MOD(FVARP, runstatsy, 0.0, 0.32, 1.0);

    static runsummary summary;
    static string summarykey = "";

    void drawrunstats(int w, int h)
    {
        const char *kind = runtimerkindname();
        if(!runstats || (!kind && !hudpreview)) return;
        const char *labels[3] = { "PB", "last", "runs" };
        string values[3];
        if(hudpreview)
        {
            copystring(values[0], formatruntime(12004));
            string d;
            formatdelta(d, 215/SIMTICK);
            formatstring(values[1], "%s  %s", formatruntime(12219), d);
            copystring(values[2], "41 / 63");
        }
        else
        {
        const inputattempt *first = inputrunfirst();
        const char *map = first ? first->map : getclientmap();
        int mode = first ? first->mode : gamemode;
        bool segmented = inputsplicecount() > 0;
        defformatstring(key, "%s %s %d %d %d", map, kind, mode, segmented ? 1 : 0, statsversion());
        if(strcmp(key, summarykey))
        {
            copystring(summarykey, key);
            statsrunsummary(map, kind, mode, segmented, summary);
        }

        copystring(values[0], summary.pb >= 0 ? formatruntime(summary.pb) : "-");
        if(summary.last < 0) copystring(values[1], "-");
        else
        {
            copystring(values[1], formatruntime(summary.last));
            if(summary.lastpb >= 0)
            {
                string d;
                formatdelta(d, (summary.last - summary.lastpb)/SIMTICK);
                concformatstring(values[1], "  %s", d);
            }
        }
        formatstring(values[2], "%d / %d", summary.finished, summary.attempts);
        }

        const float scale = 0.45f*runstatsscale;
        int valuew = 0, lineh = 0;
        loopi(3)
        {
            int tw = 0, th = 0;
            text_bounds(values[i], tw, th);
            valuew = max(valuew, tw);
            lineh = max(lineh, th);
        }
        int gap = 0, gh = 0;
        text_bounds("  ", gap, gh);
        float right = runstatsx*w/scale, valuex = right - valuew, y = runstatsy*h/scale;
        pushhudmatrix();
        hudmatrix.scale(scale, scale, 1);
        flushhudmatrix();
        float left = valuex;
        loopi(3)
        {
            int lw = 0, lh = 0;
            text_bounds(labels[i], lw, lh);
            left = min(left, valuex - gap - lw);
            draw_text(labels[i], int(valuex - gap - lw), int(y), 160, 160, 160, 255);
            draw_text(values[i], int(valuex), int(y), 255, 255, 255, 255);
            y += lineh;
        }
        pophudmatrix();
        hudeditarea("runstats", left*scale, runstatsy*h, right*scale, y*scale);
    }

    void drawsplits(int w, int h)
    {
        drawrunstats(w, h);
        drawpracticehud(w, h);
        drawsplitlines(w, h);
    }

    // harness: the current run's splits as "name tick" pairs
    ICOMMAND(splittimes, "", (),
    {
        vector<char> buf;
        loopv(hits) if(defs.inrange(hits[i].def))
        {
            defformatstring(s, "%s%s %d", buf.length() ? " " : "", defs[hits[i].def].name, hits[i].tick);
            buf.put(s, strlen(s));
        }
        buf.add('\0');
        result(buf.getbuf());
    });
}

namespace game
{
    // harness: the split HUD's lines, joined with " | "
    ICOMMAND(splithudtext, "", (),
    {
        vector<char *> lines;
        vector<int> alphas;
        hudlines(lines, alphas);
        vector<char> buf;
        loopv(lines)
        {
            if(i) buf.put(" | ", 3);
            filtertext(lines[i], lines[i], false, false, strlen(lines[i]));
            buf.put(lines[i], strlen(lines[i]));
        }
        buf.add('\0');
        lines.deletearrays();
        result(buf.getbuf());
    });

    // the split editor (/splitedit): a panel at the right of the world, so zones can be selected and
    // items aimed at while it is up; Tab moves the mouse between the world and the panel
    namespace splitpanel
    {
        using sbui::box;
        using sbui::pt;

        static const int TEXT = 0xF2F4F8, SUBTEXT = 0xD5DAE3, PINK = 0xE05A7A, CHOSEN = 0x8F2E49, CARD = 0x161A23,
                         CONTROL = 0x1B2130, CONTROLHOVER = 0x2A3142, ROWSHADE = 0x12151C;
        enum { F_NAME = 60, F_SETNAME, F_RENAME, F_CONDITION };
        enum { M_SET = 60, M_DELSET };
        enum { SET_NONE = 0, SET_NEW, SET_RENAME };

        static string newname = "", setname = "", renamed = "", condition = "";
        static bool addingcondition = false;
        static int renaming = -1, setedit = SET_NONE;
        static bool fieldstarted = false;

        static void runwith(const char *fmt, const char *arg)
        {
            defformatstring(cmd, fmt, escapestring(arg));
            sbui::run(cmd);
        }

        static void describe(const splitdef &d, char *buf)
        {
            switch(d.type)
            {
                case SPLIT_ZONE: copystring(buf, "zone", MAXSTRLEN); break;
                case SPLIT_PICKUP: nformatstring(buf, MAXSTRLEN, "item %d", d.ent); break;
                case SPLIT_TELEPORT: nformatstring(buf, MAXSTRLEN, "teleport %d", d.ent); break;
                case SPLIT_WHEN: copystring(buf, "condition", MAXSTRLEN); break;
                default: copystring(buf, "map script", MAXSTRLEN); break;
            }
        }

        // the name typed, else the first free "splitN"
        static void nextname(char *out)
        {
            if(newname[0]) { copystring(out, newname, MAXSTRLEN); return; }
            for(int n = defs.length() + 1;; n++)
            {
                nformatstring(out, MAXSTRLEN, "split%d", n);
                if(finddef(out) < 0) return;
            }
        }

        // a field that takes the keyboard when it first shows; it must be focused before it is drawn,
        // or the frame ends with the focus undrawn and drops it
        static void startfield(int id)
        {
            if(!fieldstarted) { sbui::focusfield(id); fieldstarted = true; }
        }
        // false once the field was submitted or lost the keyboard
        static bool editing(int id) { return !sbui::submitted(id) && sbui::hasfocus(id); }

        static void tag(const char *s, float x, float y)
        {
            float w = sbui::textwidth(s, pt(12)) + pt(12);
            sbui::outline(box(x, y, w, pt(20)), max(pt(1), 1.0f), CONTROLHOVER, 255, pt(5));
            sbui::text(s, x + pt(6), y + pt(2), pt(12), SUBTEXT);
        }

        static float drawsets(float x, float y, float w)
        {
            const char *shown = chosenset[0] ? chosenset : "default";
            float h = pt(36), bw = pt(36), gap = pt(6);
            if(setedit != SET_NONE)
            {
                startfield(F_SETNAME);
                sbui::textfield(F_SETNAME, box(x, y, w, h), setname, sizeof(setname), setedit == SET_NEW ? "new set name" : "set name", pt(15));
                if(sbui::submitted(F_SETNAME) && setname[0]) runwith(setedit == SET_NEW ? "splitsetnew %s" : "splitsetrename %s", setname);
                if(!editing(F_SETNAME)) setedit = SET_NONE;
                return y + h + pt(10);
            }
            box chooser(x, y, w - 3*(bw + gap), h);
            sbui::fill(chooser, sbui::hovered(chooser) || sbui::menuopen() ? CONTROLHOVER : CONTROL, 255, pt(8));
            defformatstring(label, "set: %s", shown);
            sbui::text(label, chooser.x + pt(10), y + pt(9), pt(15), TEXT, 255, chooser.w - pt(36));
            sbui::icon("chevrondown", chooser.x + chooser.w - pt(26), y + pt(10), pt(16), SUBTEXT);
            if(sbui::clicked(chooser)) sbui::openmenu(M_SET, chooser.x, y + h + pt(4));
            float bx = chooser.x + chooser.w + gap;
            if(sbui::iconbutton(box(bx, y, bw, h), "plus", "", pt(15), CONTROL, TEXT, CONTROLHOVER)) { setedit = SET_NEW; setname[0] = '\0'; fieldstarted = false; }
            if(sbui::iconbutton(box(bx + bw + gap, y, bw, h), "pencil", "", pt(15), CONTROL, TEXT, CONTROLHOVER)) { setedit = SET_RENAME; copystring(setname, shown); fieldstarted = false; }
            if(sbui::iconbutton(box(bx + 2*(bw + gap), y, bw, h), "trash", "", pt(15), CONTROL, TEXT, CONTROLHOVER)) sbui::openmenu(M_DELSET, bx, y + h + pt(4));
            return y + h + pt(10);
        }

        static void drawlist(const box &view)
        {
            float rowh = pt(40);
            static float off = 0;
            off = sbui::scroll(61, view, defs.length()*rowh);
            sbui::beginclip(view);
            hoverdef = -1;
            int number = 0;
            loopv(defs)
            {
                if(!i || strcmp(defs[i-1].name, defs[i].name)) number++;
                float y = view.y + i*rowh - off;
                if(y + rowh < view.y || y > view.y + view.h) continue;
                box row(view.x, y, view.w - (defs.length()*rowh > view.h ? pt(12) : 0), rowh - pt(4));
                if(sbui::hovered(row)) hoverdef = i;
                sbui::fill(row, hoverdef == i ? CONTROLHOVER : i&1 ? CARD : ROWSHADE, 255, pt(8));
                if(hoverdef == i) sbui::outline(row, max(pt(1), 1.0f), PINK, 255, pt(8));
                defformatstring(n, "%d", number);
                float bw = max(sbui::textwidth(n, pt(12)) + pt(10), pt(22));
                sbui::fill(box(row.x + pt(8), y + pt(7), bw, pt(22)), CONTROLHOVER, 255, pt(6));
                sbui::text(n, row.x + pt(8) + (bw - sbui::textwidth(n, pt(12)))/2, y + pt(10), pt(12), TEXT);
                float tx = row.x + pt(16) + bw, right = row.x + row.w - 2*pt(30) - pt(12);
                if(renaming == i)
                {
                    startfield(F_RENAME);
                    sbui::textfield(F_RENAME, box(tx, y + pt(3), right - tx, pt(30)), renamed, sizeof(renamed), "split name", pt(14));
                    if(sbui::submitted(F_RENAME) && renamed[0])
                    {
                        defformatstring(cmd, "splitrename %d %s", i, escapestring(renamed));
                        sbui::run(cmd);
                    }
                    if(!editing(F_RENAME)) renaming = -1;
                }
                else
                {
                    string desc;
                    describe(defs[i], desc);
                    float dw = sbui::textwidth(desc, pt(12)) + pt(12);
                    sbui::text(defs[i].name, tx, y + pt(9), pt(15), TEXT, 255, right - tx - dw - pt(10));
                    tag(desc, right - dw, y + pt(8));
                }
                float ix = row.x + row.w - 2*pt(30) - pt(6);
                if(sbui::iconbutton(box(ix, y + pt(3), pt(30), pt(30)), "pencil", "", pt(14), CONTROL, SUBTEXT, CONTROLHOVER))
                {
                    renaming = i;
                    copystring(renamed, defs[i].name);
                    fieldstarted = false;
                }
                if(sbui::iconbutton(box(ix + pt(33), y + pt(3), pt(30), pt(30)), "trash", "", pt(14), CONTROL, SUBTEXT, CONTROLHOVER))
                {
                    defformatstring(cmd, "splitremove %d", i);
                    sbui::run(cmd);
                    if(renaming >= i) renaming = -1;
                    break;
                }
            }
            sbui::endclip();
            if(defs.empty()) sbui::text("no splits", view.x + pt(8), view.y + pt(8), pt(15), SUBTEXT);
        }

        static void addsplit(const char *cmd)
        {
            string name;
            nextname(name);
            defformatstring(full, "%s %s", cmd, escapestring(name));
            if(sbui::run(full)) newname[0] = '\0';
        }

        static void drawpanel(float sw, float sh)
        {
            bool on = sbui::panelactive();
            float w = pt(400), x = sw - w - pt(16), y = pt(16), h = sh - pt(32);
            box card(x, y, w, h);
            if(!on) sbui::fade(0.5f);
            sbui::fill(card, CARD, on ? 245 : 190, pt(14));
            sbui::outline(card, max(pt(1.5f), 1.0f), on ? PINK : CONTROLHOVER, 255, pt(14));
            float px = x + pt(16), pw = w - pt(32), cy = y + pt(14);
            sbui::text("splits", px, cy, pt(24), 0xFFFFFF);
            if(sbui::iconbutton(box(px + pw - pt(34), cy, pt(34), pt(34)), "x", "", pt(15), CONTROL, TEXT, CONTROLHOVER))
            {
                sbui::showpanel(NULL);
                hoverdef = -1;
                return;
            }
            const char *key = on ? "Tab: world" : "Tab: panel";
            float kw = sbui::textwidth(key, pt(14)) + pt(18);
            box kb(px + pw - pt(42) - kw, cy + pt(4), kw, pt(26));
            sbui::fill(kb, on ? CHOSEN : CONTROL, 255, pt(7));
            sbui::text(key, kb.x + pt(9), kb.y + pt(5), pt(14), TEXT);
            cy += pt(50);

            if(!splitmap[0])
            {
                sbui::text("no map", px, cy, pt(16), SUBTEXT);
                return;
            }
            static const char * const kindlabels[] = { "campaign", "flagrun", "race" };
            int kind = -1;
            loopi(3) if(!strcmp(splitkind, editkinds[i])) kind = i;
            int k = sbui::pills(px, cy, kindlabels, 3, kind, pt(15));
            if(k >= 0 && k != kind) setvar("spliteditkind", k);
            cy += pt(15)*1.7f + pt(10);
            sbui::text(splitmap, px, cy, pt(14), SUBTEXT, 255, pw);
            cy += pt(24);

            if(!editmode)
            {
                box row(px, cy, pw, pt(40));
                sbui::fill(row, ROWSHADE, 255, pt(8));
                sbui::icon("warning", px + pt(10), cy + pt(11), pt(18), 0xF5B041);
                sbui::text("edit mode off", px + pt(36), cy + pt(11), pt(15), TEXT);
                float bw = sbui::textwidth("edit mode", pt(14)) + pt(24);
                if(sbui::button(box(px + pw - bw - pt(5), cy + pt(5), bw, pt(30)), "edit mode", pt(14), CONTROLHOVER, TEXT, 0x3A4459))
                    sbui::runlater("speditlock = 0; edittoggle; speditlock = 1"); // the button is the confirmation single player modes ask for
                cy += pt(50);
            }

            cy = drawsets(px, cy, pw);

            float addh = pt(36), bottom = y + h - pt(16);
            float savey = bottom - pt(40), addy = savey - pt(12) - 2*addh - pt(6), namey = addy - pt(8) - pt(36);
            if(addingcondition) namey -= pt(36) + pt(8);
            drawlist(box(px, cy, pw, namey - pt(12) - cy));

            sbui::textfield(F_NAME, box(px, namey, pw, pt(36)), newname, sizeof(newname), "split name", pt(15));
            if(addingcondition)
            {
                float cy2 = namey + pt(36) + pt(8), okw = pt(70);
                if(!fieldstarted) { sbui::focusfield(F_CONDITION); fieldstarted = true; }
                sbui::textfield(F_CONDITION, box(px, cy2, pw - okw - pt(6), pt(36)), condition, sizeof(condition), "condition", pt(15), sbui::FIELD_KEEPFOCUS);
                bool add = sbui::submitted(F_CONDITION) || sbui::button(box(px + pw - okw, cy2, okw, pt(36)), "add", pt(15), PINK, 0xFFFFFF, 0xEB7590);
                if(add && condition[0])
                {
                    string name;
                    nextname(name);
                    defformatstring(cmd, "splitaddwhen %s %s", escapestring(name), escapestring(condition));
                    if(sbui::run(cmd)) { newname[0] = condition[0] = '\0'; addingcondition = false; }
                }
            }
            static const char * const addlabels[] = { "selection", "aimed item", "condition", "map script" };
            static const char * const addcmds[] = { "splitaddzone", "splitaddent", NULL, "splitaddscript" };
            float gap = pt(6), bw = (pw - gap)/2;
            loopi(4)
            {
                box ab(px + (i%2)*(bw + gap), addy + (i/2)*(addh + pt(6)), bw, addh);
                bool on = i == 2 && addingcondition;
                if(!sbui::iconbutton(ab, "plus", addlabels[i], pt(14), on ? CHOSEN : CONTROLHOVER, TEXT, on ? 0xA3385A : 0x3A4459)) continue;
                if(addcmds[i]) addsplit(addcmds[i]);
                else { addingcondition = !addingcondition; fieldstarted = false; }
            }

            if(unsaved)
            {
                defformatstring(save, "save set (%d change%s)", unsaved, unsaved == 1 ? "" : "s");
                if(sbui::iconbutton(box(px, savey, pw, pt(40)), "disk", save, pt(16), PINK, 0xFFFFFF, 0xEB7590)) sbui::run("splitsave");
            }
            else
            {
                box saved(px, savey, pw, pt(40));
                sbui::fill(saved, CONTROL, 255, pt(8));
                float tw = sbui::textwidth("saved", pt(15)) + pt(24);
                sbui::icon("check", saved.x + (pw - tw)/2, savey + pt(11), pt(18), 0x4ADE80);
                sbui::text("saved", saved.x + (pw - tw)/2 + pt(24), savey + pt(11), pt(15), SUBTEXT);
            }

            const char *sets[65];
            int nsets = 0;
            loopi(min(setcount(), 64)) sets[nsets++] = game::setname(i)[0] ? game::setname(i) : "default";
            sets[nsets++] = "new set..";
            int chosen = sbui::menu(M_SET, sets, nsets, pt(15));
            if(chosen == nsets - 1) { setedit = SET_NEW; setname[0] = '\0'; fieldstarted = false; }
            else if(chosen > 0) runwith("splitsetchoose %s", sets[chosen]);
            defformatstring(del, "delete set %s", chosenset[0] ? chosenset : "default");
            const char *dels[1] = { del };
            if(sbui::menu(M_DELSET, dels, 1, pt(15)) == 0) sbui::run("splitsetdelete");
        }
    }

    // splitedit: shows or hides the split editor panel; splitedit 1 only shows it
    ICOMMAND(splitedit, "s", (char *show),
    {
        bool up = sbui::shownpanel() == (sbui::drawfn)splitpanel::drawpanel;
        if(up && !show[0]) { sbui::showpanel(NULL); hoverdef = -1; }
        else if(!up) sbui::showpanel(splitpanel::drawpanel);
    });
}
