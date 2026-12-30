// Settings profiles: named layers of settings and binds over the default ones. config.cfg, which other
// clients share, only ever holds the default values: a profile's values are applied after it loads and
// taken back off before it is written. While a profile is active, everything changed belongs to it: its
// changes are what differs from the default values remembered when it was switched on.
// A profile is profiles/<name>.cfg, plain script: "fov 115", "bind G [loadstate]".

#include "game.h"
#include "sbcompat.h"

extern hashnameset<ident> idents;
extern void writebinds(stream *f);

namespace game
{
    extern const char *settingsrowlabel(const char *var, bool &toggle);
    extern const char *settingsbindlabel(const char *action);

    MOD(SVARP, settingsprofile, "");

    static const char * const bindcmds[3] = { "bind", "specbind", "editbind" };
    enum { K_VAR = 0, K_BIND, K_SPECBIND, K_EDITBIND };

    struct profileentry
    {
        int kind;
        char *key, *value;
        profileentry() : kind(K_VAR), key(NULL), value(NULL) {}
    };

    static void clearentries(vector<profileentry> &v)
    {
        loopv(v) { DELETEA(v[i].key); DELETEA(v[i].value); }
        v.setsize(0);
    }

    static void addentry(vector<profileentry> &v, int kind, const char *key, const char *value)
    {
        profileentry &e = v.add();
        e.kind = kind;
        e.key = newstring(key);
        e.value = newstring(value);
    }

    static int findentry(const vector<profileentry> &v, int kind, const char *key)
    {
        loopv(v) if(v[i].kind == kind && (kind == K_VAR ? !strcmp(v[i].key, key) : !strcasecmp(v[i].key, key))) return i;
        return -1;
    }

    // persistent variables that keep state rather than settings: the active profile, list filters and sorts,
    // map grids, loadout picks, a map's race playerstart, the last server, the last version run and the
    // hub and witness keys learned on first contact; names a client doesn't have are skipped
    static const char * const statevars[] =
    {
        "settingsprofile", "flagrunmapgrid", "racemapgrid", "loadoutcustom", "loadoutpreset", "racestart",
        "replaycleanuprules", "replayfilter", "replayfilterassisted", "replayfilterflagmode", "replayfilterkept",
        "replayfilterkind", "replayfilterpb", "replayfilterresult", "replayfilterseg", "replaysort",
        "replaysortdesc", "replaysortkey", "spliteditkind", "statsflagmode", "statskind", "statspbonly", "statssort",
        "p1xbratenversion", "connectname", "connectport",
        "hubkey", "hubkeyfor", "hubwitnesshost", "hubwitnessport", "hubwitnesskey", "hubwitnesssignkeys",
        "witnesskey", "witnesskeyfor", "witnesssignkey",
        "filterservercountry", "filterserverdesc", "filterserverhost", "filterservermastermode", "filterservermod",
        "filterservermode", "filterservermodestring"
    };

    static bool profilevar(const ident &id)
    {
        if(!(id.flags&IDF_PERSIST) || id.flags&IDF_READONLY) return false;
        if(id.type != ID_VAR && id.type != ID_FVAR && id.type != ID_SVAR) return false;
        loopi(sizeof(statevars)/sizeof(statevars[0])) if(!strcmp(id.name, statevars[i])) return false;
        return true;
    }

    static const char *varvalue(const ident &id)
    {
        switch(id.type)
        {
            case ID_VAR: return intstr(*id.storage.i);
            case ID_FVAR: return floatstr(*id.storage.f);
            case ID_SVAR: return *id.storage.s;
        }
        return "";
    }

    static void parsebindlines(char *text, vector<profileentry> &out)
    {
        for(char *line = text; line && *line;)
        {
            char *next = strchr(line, '\n');
            if(next) *next++ = '\0';
            vector<char *> w;
            explodelist(line, w, 3);
            if(w.length() == 3) loopi(3) if(!strcmp(w[0], bindcmds[i])) { addentry(out, K_BIND + i, w[1], w[2]); break; }
            w.deletearrays();
            line = next;
        }
    }

    struct memorystream : stream
    {
        vector<char> buf;
        void close() {}
        bool end() { return true; }
        size_t write(const void *data, size_t len) { buf.put((const char *)data, int(len)); return len; }
    };

    // every setting and bind a profile can change, as they are now
    static void capture(vector<profileentry> &out)
    {
        clearentries(out);
        enumerate(idents, ident, id, { if(profilevar(id)) addentry(out, K_VAR, id.name, varvalue(id)); });
        memorystream m;
        writebinds(&m);
        m.buf.add('\0');
        parsebindlines(m.buf.getbuf(), out);
    }

    static void entrycommand(const profileentry &e, const char *value, char *buf, int len)
    {
        if(e.kind == K_VAR) nformatstring(buf, len, "%s %s", e.key, escapestring(value));
        else
        {
            string key;
            copystring(key, escapestring(e.key));
            nformatstring(buf, len, "%s %s %s", bindcmds[e.kind - K_BIND], key, escapestring(value));
        }
    }

    static void applyentry(const profileentry &e, const char *value)
    {
        int len = int(strlen(e.key) + strlen(value))*2 + 64;
        char *cmd = new char[len];
        entrycommand(e, value, cmd, len);
        execute(cmd);
        delete[] cmd;
    }

    static vector<profileentry> base; // the default values of the active profile's settings and binds
    static bool applied = false; // base holds the default values: settingsprofile alone may come from the config before

    // what the active profile changes: the settings and binds that differ from the default values
    static void activechanges(vector<profileentry> &out)
    {
        clearentries(out);
        vector<profileentry> now;
        capture(now);
        loopv(now)
        {
            int b = findentry(base, now[i].kind, now[i].key);
            if(b < 0 || strcmp(base[b].value, now[i].value)) addentry(out, now[i].kind, now[i].key, now[i].value);
        }
        loopv(base) if(base[i].kind != K_VAR && findentry(now, base[i].kind, base[i].key) < 0) addentry(out, base[i].kind, base[i].key, "");
        clearentries(now);
    }

    static bool validprofilename(const char *name)
    {
        int n = int(strlen(name));
        if(n < 1 || n > 32 || name[0] == '.' || name[0] == ' ' || name[n-1] == ' ') return false;
        for(const char *c = name; *c; c++) if(!isalnum(uchar(*c)) && !strchr(" _-.", *c)) return false;
        return strcasecmp(name, "default") != 0;
    }

    static const char *profilefile(const char *name)
    {
        static string buf;
        formatstring(buf, "profiles/%s.cfg", name);
        return path(buf, true);
    }

    // the file's place on disk, in the home directory, for remove and rename
    static const char *realprofilefile(const char *name)
    {
        static string buf;
        copystring(buf, findfile(profilefile(name), "w"));
        return buf;
    }

    static bool profileexists(const char *name)
    {
        stream *f = openfile(profilefile(name), "r");
        if(!f) return false;
        delete f;
        return true;
    }

    static bool writeprofile(const char *name, const vector<profileentry> &changes)
    {
        stream *f = openutf8file(profilefile(name), "w");
        if(!f) { conoutf(CON_ERROR, "could not write %s", profilefile(name)); return false; }
        f->printf("// speedbraten settings profile \"%s\": the settings and binds it changes\n", name);
        loopv(changes)
        {
            int len = int(strlen(changes[i].key) + strlen(changes[i].value))*2 + 64;
            char *cmd = new char[len];
            entrycommand(changes[i], changes[i].value, cmd, len);
            f->printf("%s\n", cmd);
            delete[] cmd;
        }
        delete f;
        return true;
    }

    // a profile file's changes, as it was written
    static void readprofile(const char *name, vector<profileentry> &out)
    {
        clearentries(out);
        char *text = loadfile(profilefile(name), NULL);
        if(!text) return;
        for(char *line = text; line && *line;)
        {
            char *next = strchr(line, '\n');
            if(next) *next++ = '\0';
            if(line[0] != '/' && line[0])
            {
                vector<char *> w;
                explodelist(line, w, 3);
                bool bind = false;
                if(w.length() == 3) loopi(3) if(!strcmp(w[0], bindcmds[i])) { addentry(out, K_BIND + i, w[1], w[2]); bind = true; break; }
                if(!bind && w.length() >= 2) addentry(out, K_VAR, w[0], w[1]);
                w.deletearrays();
            }
            line = next;
        }
        delete[] text;
    }

    // the active profile's changes go to its file and the default values come back
    static void profileoff(bool save)
    {
        if(!applied) { setsvar("settingsprofile", ""); return; }
        vector<profileentry> changes;
        activechanges(changes);
        if(save) writeprofile(settingsprofile, changes);
        loopv(changes)
        {
            int b = findentry(base, changes[i].kind, changes[i].key);
            applyentry(changes[i], b >= 0 ? base[b].value : "");
        }
        clearentries(changes);
        clearentries(base);
        applied = false;
        setsvar("settingsprofile", "");
    }

    static void profileon(const char *name)
    {
        capture(base);
        applied = true;
        setsvar("settingsprofile", name);
        execfile(profilefile(name), false);
    }

    static void switchprofile(const char *name)
    {
        if(!strcasecmp(name, "default")) name = "";
        if(!strcmp(name, settingsprofile)) return;
        if(name[0] && !profileexists(name)) { conoutf(CON_ERROR, "no profile named %s", name); return; }
        profileoff(true);
        if(name[0]) profileon(name);
        conoutf("profile: %s", name[0] ? name : "default");
    }
    ICOMMAND(profile, "s", (char *name), switchprofile(name));

    static void newprofile(const char *name, bool copy)
    {
        if(!validprofilename(name)) { conoutf(CON_ERROR, "a profile name is 1-32 letters, digits, spaces, _ - or . (not \"default\")"); return; }
        if(profileexists(name)) { conoutf(CON_ERROR, "a profile named %s already exists", name); return; }
        vector<profileentry> changes;
        if(copy && settingsprofile[0]) activechanges(changes);
        bool ok = writeprofile(name, changes);
        clearentries(changes);
        if(!ok) return;
        switchprofile(name);
    }
    ICOMMAND(profilenew, "si", (char *name, int *copy), newprofile(name, *copy != 0));

    // a new profile with the changes of another one; "default" or "" copies nothing
    static bool copyprofile(const char *from, const char *to)
    {
        if(!validprofilename(to)) { conoutf(CON_ERROR, "a profile name is 1-32 letters, digits, spaces, _ - or . (not \"default\")"); return false; }
        if(profileexists(to)) { conoutf(CON_ERROR, "a profile named %s already exists", to); return false; }
        bool fromdefault = !from[0] || !strcasecmp(from, "default");
        if(!fromdefault && !profileexists(from)) { conoutf(CON_ERROR, "no profile named %s", from); return false; }
        vector<profileentry> changes;
        if(!fromdefault)
        {
            if(!strcmp(from, settingsprofile)) activechanges(changes);
            else readprofile(from, changes);
        }
        bool ok = writeprofile(to, changes);
        clearentries(changes);
        return ok;
    }
    ICOMMAND(profilecopy, "ss", (char *from, char *to), copyprofile(from, to));

    // "<base>", else "<base> 2", "<base> 3"..: the first that is free
    static const char *freeprofilename(const char *base)
    {
        static string name;
        string trimmed;
        copystring(trimmed, base, 27);
        copystring(name, trimmed);
        for(int n = 2; profileexists(name) && n < 1000; n++) formatstring(name, "%s %d", trimmed, n);
        return name;
    }

    static void deleteprofile(const char *name)
    {
        if(!profileexists(name)) { conoutf(CON_ERROR, "no profile named %s", name); return; }
        if(!strcmp(name, settingsprofile)) { profileoff(false); conoutf("profile: default"); }
        if(remove(realprofilefile(name)) != 0) { conoutf(CON_ERROR, "could not delete the profile %s", name); return; }
        conoutf("deleted the profile %s", name);
    }
    ICOMMAND(profiledelete, "s", (char *name), deleteprofile(name));

    static void renameprofile(const char *from, const char *to)
    {
        if(!profileexists(from)) { conoutf(CON_ERROR, "no profile named %s", from); return; }
        if(!validprofilename(to)) { conoutf(CON_ERROR, "a profile name is 1-32 letters, digits, spaces, _ - or . (not \"default\")"); return; }
        if(profileexists(to)) { conoutf(CON_ERROR, "a profile named %s already exists", to); return; }
        string src;
        copystring(src, realprofilefile(from));
        if(rename(src, realprofilefile(to)) != 0) { conoutf(CON_ERROR, "could not rename %s", from); return; }
        if(!strcmp(from, settingsprofile)) setsvar("settingsprofile", to);
        conoutf("renamed the profile %s to %s", from, to);
    }
    ICOMMAND(profilerename, "ss", (char *from, char *to), renameprofile(from, to));

    // one change of a profile back to the default value: a setting's name, or a key for a bind
    static void resetprofileentry(const char *name, const char *key, int kind)
    {
        vector<profileentry> changes;
        bool active = !strcmp(name, settingsprofile);
        if(active) activechanges(changes);
        else readprofile(name, changes);
        int i = findentry(changes, kind, key);
        if(i < 0) { conoutf(CON_ERROR, "the profile %s does not change %s", name, key); clearentries(changes); return; }
        if(active)
        {
            int b = findentry(base, kind, key);
            applyentry(changes[i], b >= 0 ? base[b].value : "");
        }
        else
        {
            DELETEA(changes[i].key);
            DELETEA(changes[i].value);
            changes.remove(i);
            writeprofile(name, changes);
        }
        clearentries(changes);
    }
    ICOMMAND(profilereset, "ssi", (char *name, char *key, int *kind), resetprofileentry(name, key, clamp(*kind, 0, 3)));

    static void listprofilenames(vector<char *> &names)
    {
        vector<char *> files;
        listfiles("profiles", "cfg", files);
        loopv(files) if(files[i][0] != '.') names.add(newstring(files[i]));
        files.deletearrays();
        names.sort();
    }

    static void listprofiles()
    {
        vector<char *> names;
        listprofilenames(names);
        conoutf("%sdefault", settingsprofile[0] ? "  " : "> ");
        loopv(names)
        {
            vector<profileentry> changes;
            bool active = !strcmp(names[i], settingsprofile);
            if(active) activechanges(changes);
            else readprofile(names[i], changes);
            conoutf("%s%s: %d changes", active ? "> " : "  ", names[i], changes.length());
            loopvj(changes) conoutf("      %s%s%s = %s", changes[j].kind == K_VAR ? "" : bindcmds[changes[j].kind - K_BIND], changes[j].kind == K_VAR ? "" : " ", changes[j].key, changes[j].value);
            clearentries(changes);
        }
        names.deletearrays();
    }
    ICOMMAND(profilelist, "", (), listprofiles());

    // the settings screen's parts: the picker in its top bar, the Profiles page and the tag on rows the
    // active profile changes
    namespace profilesui
    {
        using sbui::box;
        using sbui::pt;

        static const int TEXT = 0xF2F4F8, SUBTEXT = 0xD5DAE3, PINK = 0xE05A7A, PINKHOVER = 0xEB7590, CARD = 0x161A23,
                         CONTROL = 0x1B2130, CONTROLHOVER = 0x2A3142, CHOSEN = 0x8F2E49, TAG = 0x5B9BE6;
        enum { MENU_PICK = 9200, MENU_DELETE = 9201, MENU_CLEAR = 9202, F_RENAME = 9211, S_PROFILES = 9220, S_CHANGES = 9221 };

        struct shownprofile { string name; vector<profileentry> changes; };
        static vector<shownprofile *> shown;
        static vector<profileentry> activecache, current;
        static int refreshedat = -1000000, selected = -1;
        static string renaming = "", renamebuf = "", deleting = "";
        static bool focuspending = false; // sbui drops focus from a field not drawn that frame: focus it once drawn

        static bool entryorder(const profileentry &a, const profileentry &b)
        {
            if(a.kind != b.kind) return a.kind < b.kind;
            return strcasecmp(a.key, b.key) < 0;
        }

        static void refresh(bool now = false)
        {
            if(!now && totalmillis - refreshedat < 300) return;
            refreshedat = totalmillis;
            loopv(shown) clearentries(shown[i]->changes);
            shown.deletecontents();
            vector<char *> names;
            listprofilenames(names);
            shownprofile *d = shown.add(new shownprofile);
            copystring(d->name, "default");
            loopv(names)
            {
                shownprofile *p = shown.add(new shownprofile);
                copystring(p->name, names[i]);
                if(!strcmp(names[i], settingsprofile)) activechanges(p->changes);
                else readprofile(names[i], p->changes);
                p->changes.sort(entryorder);
            }
            names.deletearrays();
            clearentries(activecache);
            if(settingsprofile[0]) activechanges(activecache);
            capture(current);
        }

        static int activeindex()
        {
            loopv(shown) if(i && !strcmp(shown[i]->name, settingsprofile)) return i;
            return 0;
        }

        static void changed() { refresh(true); }

        static void use(int i)
        {
            switchprofile(i ? shown[i]->name : "");
            selected = i;
            changed();
        }

        // a dot after a row's label when the active profile changes its var, or a key bound to action
        float tag(const char *var, const char *var2, const char *action, float x, float cy, bool draw)
        {
            if(!settingsprofile[0]) return 0;
            refresh();
            bool hit = false;
            loopv(activecache)
            {
                const profileentry &e = activecache[i];
                if(e.kind == K_VAR) { if((var && !strcmp(e.key, var)) || (var2 && !strcmp(e.key, var2))) hit = true; }
                else if(action && e.kind == K_BIND)
                {
                    int b = findentry(base, e.kind, e.key);
                    if(!strcmp(e.value, action) || (b >= 0 && !strcmp(base[b].value, action))) hit = true;
                }
                if(hit) break;
            }
            if(!hit) return 0;
            if(draw)
            {
                sbui::fill(box(x, cy - pt(3.5f), pt(7), pt(7)), TAG, 255, pt(3.5f));
                defformatstring(tip, "changed in %s", settingsprofile);
                sbui::tooltip(box(x - pt(4), cy - pt(10), pt(15), pt(20)), tip, NULL);
            }
            return pt(13);
        }

        float pickerwidth(float size)
        {
            const char *name = settingsprofile[0] ? settingsprofile : "default";
            return sbui::textwidth("profile", size) + pt(12) + max(sbui::textwidth(name, size), pt(70)) + pt(52);
        }

        static float pickersize = 0;

        void picker(const box &b, float size)
        {
            refresh();
            float lw = sbui::textwidth("profile", size);
            sbui::text("profile", b.x, b.y + (b.h - size)/2, size);
            box chip(b.x + lw + pt(12), b.y, b.w - lw - pt(12), b.h);
            bool def = !settingsprofile[0];
            sbui::feedback f = sbui::animate(chip, 0);
            sbui::fill(chip, def ? sbui::blend(CONTROL, CONTROLHOVER, f.hover) : sbui::blend(PINK, PINKHOVER, f.hover), 255, pt(8));
            sbui::text(def ? "default" : settingsprofile, chip.x + pt(14), chip.y + (chip.h - size)/2, size, 0xFFFFFF, 255, chip.w - pt(44));
            float ax = chip.x + chip.w - pt(20), ay = chip.y + chip.h/2;
            sbui::triangle(ax - pt(5), ay - pt(3), ax + pt(5), ay - pt(3), ax, ay + pt(4), 0xFFFFFF);
            if(sbui::clicked(chip)) { refresh(true); sbui::openmenu(MENU_PICK, chip.x, chip.y + chip.h + pt(4)); }
            pickersize = size;
        }

        // the picker's menu, drawn after everything it opens over; true when "manage profiles" was picked
        bool pickermenu()
        {
            vector<const char *> names;
            loopv(shown) names.add(shown[i]->name);
            names.add("manage profiles..");
            int hit = sbui::menu(MENU_PICK, names.getbuf(), names.length(), pickersize);
            if(hit >= 0 && hit < shown.length()) use(hit);
            return hit == shown.length();
        }

        static const char *shownvalue(const profileentry &e, const char *value)
        {
            if(!value || !value[0]) return "-";
            if(e.kind == K_VAR)
            {
                bool toggle = false;
                if(settingsrowlabel(e.key, toggle) && toggle) return strcmp(value, "0") ? "on" : "off";
                ident *id = idents.access(e.key);
                if(id && id->type == ID_VAR && id->flags&IDF_HEX)
                {
                    static string hex;
                    formatstring(hex, "0x%.6X", parseint(value));
                    return hex;
                }
            }
            return value;
        }

        // what the setting or bind is without the active profile
        static const char *defaultvalue(const profileentry &e)
        {
            if(settingsprofile[0])
            {
                int b = findentry(base, e.kind, e.key);
                return b >= 0 ? base[b].value : "";
            }
            int c = findentry(current, e.kind, e.key);
            return c >= 0 ? current[c].value : "";
        }

        static void removechange(int p, const profileentry &e)
        {
            string name, key;
            copystring(name, shown[p]->name);
            copystring(key, e.key);
            resetprofileentry(name, key, e.kind);
            changed();
        }

        static void clearchanges(int p)
        {
            string name;
            copystring(name, shown[p]->name);
            if(!strcmp(name, settingsprofile))
            {
                vector<profileentry> changes;
                activechanges(changes);
                loopv(changes)
                {
                    int b = findentry(base, changes[i].kind, changes[i].key);
                    applyentry(changes[i], b >= 0 ? base[b].value : "");
                }
                clearentries(changes);
            }
            else
            {
                vector<profileentry> none;
                writeprofile(name, none);
            }
            changed();
        }

        static void startrename(const char *name)
        {
            copystring(renaming, name);
            copystring(renamebuf, name);
            focuspending = true;
        }

        static void finishrename()
        {
            if(!renaming[0]) return;
            string from, to;
            copystring(from, renaming);
            copystring(to, renamebuf);
            renaming[0] = '\0';
            if(strcmp(from, to))
            {
                sbui::toastscope ts(sbui::TOAST_ERRORS);
                renameprofile(from, to);
            }
            changed();
            loopv(shown) if(!strcmp(shown[i]->name, strcmp(from, to) && profileexists(to) ? to : from)) selected = i;
        }

        static void addprofile(const char *from)
        {
            string base;
            if(from[0] && strcasecmp(from, "default")) formatstring(base, "%s copy", from);
            else copystring(base, "new profile");
            string name;
            copystring(name, freeprofilename(base));
            sbui::toastscope ts(sbui::TOAST_ERRORS);
            if(!copyprofile(from, name)) return;
            changed();
            loopv(shown) if(!strcmp(shown[i]->name, name)) selected = i;
            startrename(name);
        }

        static void drawlist(const box &card)
        {
            sbui::fill(card, CARD, 255, pt(14));
            float x = card.x + pt(18), w = card.w - pt(36), y = card.y + pt(14);
            sbui::text("Profiles", x, y, pt(21), 0xFFFFFF);
            y += pt(44);
            float rowh = pt(50), footh = pt(74);
            box view(x - pt(6), y, w + pt(12), card.y + card.h - footh - y);
            float off = sbui::scroll(S_PROFILES, view, shown.length()*rowh);
            int active = activeindex();
            if(renaming[0] && sbui::cancelled(F_RENAME)) renaming[0] = '\0';
            else if(renaming[0] && !focuspending && !sbui::hasfocus(F_RENAME)) finishrename();
            sbui::beginclip(view);
            loopv(shown)
            {
                box row(view.x, view.y + i*rowh - off, view.w, rowh - pt(4));
                if(row.y > view.y + view.h) break;
                bool on = i == active, sel = i == selected, editing = i && !strcmp(renaming, shown[i]->name);
                if(on) sbui::fill(row, CHOSEN, 255, pt(8));
                else if(sel) sbui::fill(row, CONTROLHOVER, 255, pt(8));
                else if(sbui::hovered(row)) sbui::fill(row, CONTROL, 255, pt(8));
                float bx = row.x + row.w - pt(8), bs = row.h - pt(12), ty = row.y + (row.h - pt(19))/2;
                bool onbutton = false;
                if(i)
                {
                    box del(bx - bs, row.y + pt(6), bs, bs); bx -= bs + pt(6);
                    onbutton = sbui::hovered(del);
                    if(sbui::iconbutton(del, "trash", "", pt(16), CONTROL, TEXT, CONTROLHOVER))
                    {
                        copystring(deleting, shown[i]->name);
                        sbui::openmenu(MENU_DELETE, del.x - pt(120), del.y + del.h);
                    }
                    sbui::tooltip(del, "delete", NULL);
                }
                box dup(bx - bs, row.y + pt(6), bs, bs); bx -= bs + pt(6);
                onbutton = onbutton || sbui::hovered(dup);
                if(sbui::iconbutton(dup, "copy", "", pt(16), CONTROL, TEXT, CONTROLHOVER)) { addprofile(shown[i]->name); sbui::endclip(); return; }
                sbui::tooltip(dup, "duplicate", NULL);
                if(!on)
                {
                    float uw = sbui::textwidth("use", pt(16)) + pt(28);
                    box ub(bx - uw, row.y + pt(6), uw, bs); bx -= uw + pt(6);
                    onbutton = onbutton || sbui::hovered(ub);
                    if(sbui::button(ub, "use", pt(16), CONTROL, TEXT, CONTROLHOVER)) { use(i); sbui::endclip(); return; }
                }
                float namew = bx - row.x - pt(14) - pt(8);
                if(i)
                {
                    defformatstring(n, "%d", shown[i]->changes.length());
                    float nw = sbui::textwidth(n, pt(16));
                    sbui::text(n, bx - nw - pt(4), ty + pt(1), pt(16), on ? 0xFFFFFF : SUBTEXT);
                    namew -= nw + pt(12);
                }
                if(editing)
                {
                    if(focuspending) { sbui::focusfield(F_RENAME); focuspending = false; }
                    sbui::textfield(F_RENAME, box(row.x + pt(8), row.y + pt(5), namew + pt(6), row.h - pt(10)), renamebuf, 33, NULL, pt(18));
                    if(sbui::submitted(F_RENAME)) finishrename();
                    continue;
                }
                box namebox(row.x + pt(14), row.y, min(sbui::textwidth(shown[i]->name, pt(19)), namew), row.h);
                sbui::text(shown[i]->name, namebox.x, ty, pt(19), 0xFFFFFF, 255, namew);
                if(i && sbui::clicked(namebox)) { selected = i; startrename(shown[i]->name); }
                else if(!onbutton && sbui::clicked(row)) selected = i;
            }
            sbui::endclip();
            float fy = card.y + card.h - footh;
            sbui::fill(box(x, fy, w, max(pt(1), 1.0f)), CONTROLHOVER);
            const char *label = "new profile";
            float nw = sbui::textwidth(label, pt(16)) + pt(56);
            if(sbui::iconbutton(box(x, fy + pt(16), nw, pt(42)), "plus", label, pt(16), PINK, 0xFFFFFF, PINKHOVER)) addprofile("");
        }

        // text cut to maxw; hovering a cut cell shows all of it
        static void cell(const char *s, float x, const box &row, float size, int colour, float maxw, const char *title)
        {
            if(maxw <= 0) return;
            sbui::text(s, x, row.y + (row.h - size)/2, size, colour, 255, maxw);
            if(sbui::textwidth(s, size) > maxw) sbui::tooltip(box(x, row.y, maxw, row.h), title, s);
        }

        static void drawchanges(const box &card)
        {
            sbui::fill(card, CARD, 255, pt(14));
            float x = card.x + pt(18), w = card.w - pt(36), y = card.y + pt(14);
            if(selected < 0 || selected >= shown.length()) selected = activeindex();
            const shownprofile &p = *shown[selected];
            if(!selected)
            {
                sbui::text("default", x, y, pt(21), 0xFFFFFF);
                y += pt(48);
                static const char * const about[] =
                {
                    "These are your normal settings and binds. They're saved in config.cfg, the same file Sauerbraten and other clients read, so whatever you set here is what you get when you play in those clients too.",
                    "Every other profile starts from default and only remembers the things you change while it's on. Anything a profile doesn't change still comes from default, so if you change something here, every profile that hasn't changed it picks it up as well. Switching back to default puts all your normal settings back, untouched.",
                    "Aliases, crosshair images, loadouts and list filters aren't part of profiles: they stay the same whichever one you use.",
                };
                loopi(sizeof(about)/sizeof(about[0])) y += sbui::textblock(about[i], x, y, pt(17), min(w, pt(640)), TEXT) + pt(18);
                return;
            }
            defformatstring(title, "%s: %d change%s", p.name, p.changes.length(), p.changes.length() == 1 ? "" : "s");
            sbui::text(title, x, y, pt(21), 0xFFFFFF, 255, w);
            y += pt(44);
            if(p.changes.empty())
            {
                sbui::text("no changes", x, y, pt(17), TEXT);
                return;
            }
            int nsettings = 0;
            loopv(p.changes) if(p.changes[i].kind == K_VAR) nsettings++;
            int nbinds = p.changes.length() - nsettings;
            // rows: -1 heads the settings, -2 the binds, others index p.changes (sorted, settings first)
            vector<int> rows;
            if(nsettings) rows.add(-1);
            loopv(p.changes)
            {
                if(i == nsettings && nbinds) rows.add(-2);
                rows.add(i);
            }
            float rowh = pt(42), headh = pt(44), footh = pt(64), total = 0;
            loopv(rows) total += rows[i] < 0 ? headh : rowh;
            box view(x - pt(6), y, w + pt(12), card.y + card.h - footh - y);
            float off = sbui::scroll(S_CHANGES, view, total);
            float c1 = x + pt(12), end = x + w - pt(44);
            sbui::beginclip(view);
            float ry = view.y - off;
            loopv(rows)
            {
                bool head = rows[i] < 0, settings = head ? rows[i] == -1 : p.changes[rows[i]].kind == K_VAR;
                float c2 = x + w*(settings ? 0.56f : 0.44f), c3 = x + w*(settings ? 0.76f : 0.72f);
                box row(view.x, ry, view.w, (head ? headh : rowh) - pt(2));
                ry += head ? headh : rowh;
                if(row.y + row.h < view.y) continue;
                if(row.y > view.y + view.h) break;
                if(head)
                {
                    const char *name = settings ? "Settings" : "Binds";
                    float by = row.y + row.h - pt(26);
                    sbui::text(name, c1 - pt(6), by - pt(2), pt(18), 0xFFFFFF);
                    defformatstring(n, "%d", settings ? nsettings : nbinds);
                    sbui::text(n, c1 - pt(6) + sbui::textwidth(name, pt(18)) + pt(10), by - pt(1), pt(17), PINK);
                    sbui::text("default", c2, by + pt(2), pt(14), SUBTEXT);
                    sbui::text(p.name, c3, by + pt(2), pt(14), SUBTEXT, 255, end - c3 - pt(10));
                    continue;
                }
                const profileentry &e = p.changes[rows[i]];
                sbui::fill(row, CONTROL, sbui::hovered(row) ? 255 : 150, pt(8));
                const char *def = defaultvalue(e);
                if(!settings)
                {
                    float kw = max(sbui::textwidth(e.key, pt(15)) + pt(16), pt(40));
                    sbui::fill(box(c1, row.y + pt(7), kw, row.h - pt(14)), CONTROLHOVER, 255, pt(6));
                    sbui::text(e.key, c1 + (kw - sbui::textwidth(e.key, pt(15)))/2, row.y + (row.h - pt(15))/2 + pt(1), pt(15), 0xFFFFFF);
                    const char *action = e.value[0] ? e.value : def;
                    const char *label = settingsbindlabel(action);
                    defformatstring(what, "%s%s", e.kind == K_SPECBIND ? "spectating: " : e.kind == K_EDITBIND ? "editing: " : "", label ? label : action);
                    cell(what, c1 + kw + pt(12), row, pt(17), TEXT, c2 - c1 - kw - pt(24), "bind");
                }
                else
                {
                    bool toggle = false;
                    const char *label = settingsrowlabel(e.key, toggle);
                    cell(label ? label : e.key, c1, row, pt(17), TEXT, c2 - c1 - pt(12), e.key);
                }
                cell(shownvalue(e, def), c2, row, pt(16), SUBTEXT, c3 - c2 - pt(12), "default");
                cell(shownvalue(e, e.value), c3, row, pt(16), PINK, end - c3 - pt(10), p.name);
                box rm(row.x + row.w - pt(40), row.y + pt(5), pt(32), row.h - pt(10));
                if(sbui::iconbutton(rm, "x", "", pt(14), CONTROL, TEXT, CONTROLHOVER)) { removechange(selected, e); sbui::endclip(); return; }
                sbui::tooltip(rm, "back to default", NULL);
            }
            sbui::endclip();
            float fy = card.y + card.h - footh;
            sbui::fill(box(x, fy, w, max(pt(1), 1.0f)), CONTROLHOVER);
            const char *all = "remove all";
            float aw = sbui::textwidth(all, pt(16)) + pt(56);
            box ab(x, fy + pt(12), aw, pt(40));
            if(sbui::iconbutton(ab, "trash", all, pt(16), CONTROL, TEXT, CONTROLHOVER)) sbui::openmenu(MENU_CLEAR, ab.x, ab.y - pt(50));
        }

        static void drawmenus()
        {
            defformatstring(del, "delete %s", deleting);
            const char *delitems[1] = { del };
            if(sbui::menu(MENU_DELETE, delitems, 1, pt(16)) == 0)
            {
                sbui::toastscope ts(sbui::TOAST_ERRORS);
                deleteprofile(deleting);
                selected = -1;
                changed();
            }
            if(selected > 0 && selected < shown.length())
            {
                defformatstring(clear, "remove %d changes", shown[selected]->changes.length());
                const char *clearitems[1] = { clear };
                if(sbui::menu(MENU_CLEAR, clearitems, 1, pt(16)) == 0) clearchanges(selected);
            }
        }

        // the Profiles page, below the settings screen's page title
        void page(float x, float y, float w, float h)
        {
            refresh();
            float lw = min(w*0.3f, pt(380));
            drawlist(box(x, y, lw, h));
            drawchanges(box(x + lw + pt(16), y, w - lw - pt(16), h));
            drawmenus();
        }

        // Esc while renaming cancels the rename
        bool back()
        {
            if(!renaming[0]) return false;
            renaming[0] = '\0';
            return true;
        }

        void opened() { selected = -1; renaming[0] = '\0'; refresh(true); }
    }

    // after the configs are read at startup: the profile active at the last quit comes back
    void profilesstart()
    {
        if(!settingsprofile[0]) return;
        string name;
        copystring(name, settingsprofile);
        if(!profileexists(name)) { setsvar("settingsprofile", ""); return; }
        profileon(name);
    }

    // config.cfg, which other clients read, gets the default values: the active profile is saved and taken
    // off while the configs are written, then put back, still named in speedbraten.cfg
    static int writedepth = 0;
    static string writeresume;

    profilesoffscope::profilesoffscope()
    {
        if(writedepth++ || !applied) return;
        copystring(writeresume, settingsprofile);
        profileoff(true);
        setsvar("settingsprofile", writeresume);
    }

    profilesoffscope::~profilesoffscope()
    {
        if(--writedepth || !writeresume[0]) return;
        string name;
        copystring(name, writeresume);
        writeresume[0] = '\0';
        profileon(name);
    }

}
