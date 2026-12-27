#include "game.h"

// Online life: racing on a server while the player's own life is played and recorded offline.
bool lifesession = false, lifelocal = false;
extern ENetPeer *curpeer;

namespace game
{
    // the client state the life's world and the server's world each have their own copy of
    extern vector<uchar> messages;
    extern int messagecn, messagereliable, sessionid, mastermode, gamespeed, lastping;
    extern bool connected, remote, gamepaused, sendcrc, senditemstoserver;
    extern void changemapserv(const char *name, int mode);
    extern int nextmode;

    // the map the server sent (lifesentmap) and the file it was saved to (lifesentfile), kept
    // while the server plays it so that lives can load it under its real name
    string lifesentfile = "", lifesentmap = "";

    // A local life: while the player races on a server, their own life is played on the
    // in-process server as an offline game (fixed ticks, race rules, recorded and judged like
    // any offline life) and the server connection carries everything else. The two worlds
    // share player1 and the loaded map; what differs between them is swapped: the life's
    // world is active inside sim ticks and while the in-process server's packets are parsed,
    // the server's world the rest of the time, so a life's saved state holds nothing of the
    // server's players. Only coop edit, the mode race servers run.
    MOD(VARP, onlinelife, 0, 1, 1);

    struct lifeworld
    {
        vector<fpsent *> clients, players;
        vector<uchar> messages;
        int messagecn, messagereliable, clientnum, lifesequence, privilege, sessionid, mastermode, gamespeed, lastping;
        bool connected, remote, gamepaused, sendcrc, senditemstoserver;
    };
    static lifeworld lifeother; // the world that isn't active

    // the life marked off the record (see onlinelifeoffrecord), -1 none; whether the console has said so this
    // online session
    static int offrecordlife = -1;
    static bool offrecordwarned = false;

    template<class T> static void swapvector(vector<T> &a, vector<T> &b) { vector<T> t; t.move(a); a.move(b); b.move(t); }

    static void swapworlds()
    {
        lifeworld &o = lifeother;
        swapvector(clients, o.clients);
        swapvector(players, o.players);
        swapvector(messages, o.messages);
        swap(messagecn, o.messagecn);
        swap(messagereliable, o.messagereliable);
        swap(player1->clientnum, o.clientnum);
        swap(player1->lifesequence, o.lifesequence);
        swap(player1->privilege, o.privilege);
        swap(sessionid, o.sessionid);
        swap(mastermode, o.mastermode);
        swap(gamespeed, o.gamespeed);
        swap(lastping, o.lastping);
        swap(connected, o.connected);
        swap(remote, o.remote);
        swap(gamepaused, o.gamepaused);
        swap(sendcrc, o.sendcrc);
        swap(senditemstoserver, o.senditemstoserver);
    }

    bool lifepaused() { return lifeother.gamepaused; }
    int lifegamespeed() { return lifeother.gamespeed; }

    // the dynent cache is part of the simulation: the life's is kept while the server's
    // world is active, whose players must never be found in it
    static vector<int> lifedyncache;

    void lifeenter()
    {
        if(!lifesession || lifelocal) return;
        swapworlds();
        lifelocal = true;
        if(lifedyncache.empty() || !loaddynentcache(lifedyncache)) cleardynentcache();
    }

    void lifeleave()
    {
        if(!lifelocal || lifeparked) return;
        lifedyncache.setsize(0);
        if(!savedynentcache(lifedyncache)) lifedyncache.setsize(0);
        swapworlds();
        lifelocal = false;
    }

    // parsing the real server's messages while a life is played: the player's life, items,
    // shots and clock are the life's world's, not the server's
    extern bool lifeparked;
    bool lifebeside() { return (lifesession || lifeparked) && !lifelocal; }
    // remote is false while the life's world is active, though the player is still on the server
    bool ongameserver() { return remote || (lifelocal && lifeother.remote); }
    // parsing the server's messages while parked on it: none of them reach the loaded map
    bool parkedbeside() { return lifeparked && !lifelocal; }

    // the server killed the player (its podium, a forced death): the life ends the same way,
    // as a recorded suicide so that the life's replay plays it back
    // when the real server last reported the player dead, until the player's spawn there is sent; -1 not dead
    static int serverdeadsince = -1, lastspawnretry = 0;

    void lifekilled()
    {
        if(lifeparked) return;
        serverdeadsince = totalmillis;
        if(player1->state == CS_ALIVE) queueinput(INPUT_COMMAND, 0, "suicide");
    }

    // the life's own suicides the server was sent and hasn't reported back yet: by the time it does, the
    // life may have respawned, and that death is not one to repeat. Forgotten after a while in case the
    // server dropped one (a suicide while it still has the player dead).
    static int suicidesechoing = 0, lastsuicidesent = 0;

    // where a message the life's world sends goes: its own in-process server, the real one, or both
    enum { LIFEMSG_HERE = 0, LIFEMSG_OTHER, LIFEMSG_BOTH };
    static int lifemsgdest(int type)
    {
        switch(type)
        {
            case N_SPAWN:
            case N_ADDBOT: case N_DELBOT: case N_BOTLIMIT: case N_BOTBALANCE:
                return LIFEMSG_HERE;
            case N_SUICIDE: case N_TRYSPAWN: case N_GUNSELECT: case N_SOUND: case N_TAUNT:
            case N_SHOOT: case N_EXPLODE: case N_ITEMPICKUP:
                return LIFEMSG_BOTH;
            default:
                return LIFEMSG_OTHER;
        }
    }

    static void queuemsg(vector<uchar> &q, int &qcn, int &qreliable, const uchar *buf, int len, int mcn, bool reliable)
    {
        if(reliable) qreliable = true;
        if(mcn != qcn)
        {
            uchar mbuf[16];
            ucharbuf m(mbuf, sizeof(mbuf));
            putint(m, N_FROMAI);
            putint(m, mcn);
            q.put(mbuf, m.length());
            qcn = mcn;
        }
        q.put(buf, len);
    }

    // A shot or explosion the server is shown, so that its players and spectators see it: the same message
    // with no hits, since the hits name the life's players by the life's client numbers. Returns its length
    // in out; 0 for other messages or one that doesn't parse.
    static int withouthits(int type, const uchar *buf, int len, uchar *out, int size)
    {
        int fields = type == N_SHOOT ? 8 : type == N_EXPLODE ? 3 : -1;
        if(fields < 0) return 0;
        ucharbuf in((uchar *)buf, len);
        getint(in);
        loopi(fields) getint(in);
        if(in.overread() || in.len + 4 > size) return 0;
        memcpy(out, buf, in.len);
        ucharbuf o(out + in.len, size - in.len);
        putint(o, 0);
        return in.len + o.len;
    }

    // addmsg's queueing: outside a life everything goes to the one server; inside, by message type
    void lifequeuemsg(int type, const uchar *buf, int len, int mcn, bool reliable)
    {
        int dest = lifelocal && !lifeparked ? lifemsgdest(type) : LIFEMSG_HERE;
        if(dest != LIFEMSG_OTHER) queuemsg(messages, messagecn, messagereliable, buf, len, mcn, reliable);
        if(!lifelocal && type == N_SPAWN) serverdeadsince = -1;
        if(dest == LIFEMSG_HERE) return;
        if(type == N_SUICIDE) { suicidesechoing++; lastsuicidesent = totalmillis; }
        uchar stripped[MAXTRANS];
        int slen = withouthits(type, buf, len, stripped, sizeof(stripped));
        if(slen) queuemsg(lifeother.messages, lifeother.messagecn, lifeother.messagereliable, stripped, slen, mcn, reliable);
        else if(type != N_SHOOT && type != N_EXPLODE) queuemsg(lifeother.messages, lifeother.messagecn, lifeother.messagereliable, buf, len, mcn, reliable);
    }

    // Messages the life's world sends straight to its own server that the real server must also see, as the
    // player's own (under the player's client number there).
    static void lifetellserver(const uchar *buf, int len)
    {
        queuemsg(lifeother.messages, lifeother.messagecn, lifeother.messagereliable, buf, len, -1, true);
    }

    void onlinelifeteleport(fpsent *d, int tp, int td)
    {
        if(!lifelocal || lifeparked || d != player1) return;
        uchar buf[32];
        ucharbuf p(buf, sizeof(buf));
        putint(p, N_TELEPORT);
        putint(p, lifeother.clientnum);
        putint(p, tp);
        putint(p, td);
        lifetellserver(buf, p.length());
    }

    void onlinelifejumppad(fpsent *d, int jp)
    {
        if(!lifelocal || lifeparked || d != player1) return;
        uchar buf[32];
        ucharbuf p(buf, sizeof(buf));
        putint(p, N_JUMPPAD);
        putint(p, lifeother.clientnum);
        putint(p, jp);
        lifetellserver(buf, p.length());
    }

    // The player's grenade removed without exploding: the real server still counts it as flying until it
    // explodes, and a server may refuse to respawn a player whose grenade is in the air.
    void onlinelifegrenadegone(fpsent *owner, int id)
    {
        if(!lifelocal || lifeparked || owner != player1) return;
        uchar buf[32];
        ucharbuf p(buf, sizeof(buf));
        putint(p, N_EXPLODE);
        putint(p, lastmillis-maptime);
        putint(p, GUN_GL);
        putint(p, id-maptime);
        putint(p, 0);
        lifetellserver(buf, p.length());
    }

    // The real server can drop a spawn request (one in the same packet as the suicide, which it applies later;
    // one while the player's grenade flies), and the life, already alive, would never ask again. The asking goes
    // on after the life ends: a player alive here and dead on the server would have every suicide and death
    // ignored there.
    void onlinelifespawncheck()
    {
        if(serverdeadsince < 0 || lifeparked) return;
        if(!ongameserver()) { serverdeadsince = -1; return; }
        if(player1->state != CS_ALIVE) return;
        if(totalmillis - serverdeadsince < 500 || totalmillis - lastspawnretry < 500) return;
        lastspawnretry = totalmillis;
        if(!lifelocal) { addmsg(N_TRYSPAWN, "rc", player1); return; }
        uchar buf[8];
        ucharbuf p(buf, sizeof(buf));
        putint(p, N_TRYSPAWN);
        lifetellserver(buf, p.length());
    }

    // the server's spawn answers one of those requests outside a life: it is confirmed, and the player stays
    // as they are here
    bool onlinelifespawnpending() { return serverdeadsince >= 0 && !lifesession && !lifeparked && player1->state == CS_ALIVE; }

    // A life loads the map from the player's own file, which must be the world the server
    // plays: none when the file is missing or the world is one the server sent.
    bool lifeworldsent = false;

    void lifedropsent()
    {
        if(!lifesentfile[0]) return;
        defformatstring(fname, "packages/base/%s.ogz", lifesentfile);
        remove(findfile(path(fname), "rb"));
        lifesentfile[0] = lifesentmap[0] = '\0';
    }

    bool lifemapfile(const char *name)
    {
        if(lifesentmap[0] && !strcmp(name, lifesentmap)) return true;
        defformatstring(fname, "packages/base/%s.ogz", name);
        path(fname);
        return fileexists(fname, "e") || findfile(fname, "e");
    }

    // the server this client is connected to, as "label (host:port)" when the hub lists it
    static bool listedserver(string &out)
    {
        if(!curpeer) return false;
        const char *label = hubserverlabel(curpeer->address);
        if(!label) return false;
        string ip;
        if(enet_address_get_host_ip(&curpeer->address, ip, sizeof(ip)) < 0) copystring(ip, "?");
        formatstring(out, "%s (%s:%d)", label, ip, curpeer->address.port);
        return true;
    }

    // a hub-listed server running coop edit, the mode race servers play
    bool onraceserver() { string server; return remote && m_edit && !hubinlobby() && listedserver(server); }
    ICOMMAND(raceserver, "", (), intret(onraceserver() ? 1 : 0));

    // the server the current online life is played on
    static string lifeserver = "";
    const char *onlinelifeserver() { return lifesession ? lifeserver : ""; }

    bool lifewanted(const char *name, int mode)
    {
        if(!onlinelife || !remote || lifesession || !m_check(mode, M_EDIT) || player1->state == CS_SPECTATOR || hubjoiningtospectate() || !name[0]) return false;
        string server;
        if(!listedserver(server)) return false;
        return !lifeworldsent && !hubmapdownloading(name) && lifemapfile(name);
    }

    // The life's map start sets the game clock back. The server's players keep times read on the
    // old clock, which would leave them in the future: animations with a start time ahead of the
    // clock read frames before their first and blend past both poses, a garbled body that lasts
    // until the clock catches up. Their times move back with the clock.
    static void rebaseserverplayers(int delta)
    {
        loopv(players)
        {
            fpsent *d = players[i];
            if(d == player1) continue;
            if(d->lastaction) d->lastaction += delta;
            if(d->lastpain) d->lastpain += delta;
            d->lastrendered += delta;
            loopj(MAXANIMPARTS) if(d->animinterp[j].lastswitch >= 0) d->animinterp[j].lastswitch += delta;
            if(d->ragdoll) cleanragdoll(d);
        }
    }

    // Called in the server's world, on its map change instead of loading the map, or when it
    // spawns the player outside a life: the life's world loads the map the way an offline
    // game does.
    void onlinelifestart(const char *mapname, int mode)
    {
        string name;
        copystring(name, mapname);
        lifeworld &o = lifeother;
        o.clients.setsize(0);
        o.players.setsize(0);
        o.players.add(player1);
        o.messages.setsize(0);
        o.messagecn = o.clientnum = -1;
        o.messagereliable = false;
        o.lifesequence = 0;
        o.privilege = PRIV_NONE;
        o.sessionid = 0;
        o.mastermode = MM_OPEN;
        o.gamespeed = 100;
        o.lastping = 0;
        o.connected = o.remote = o.gamepaused = o.sendcrc = o.senditemstoserver = false;
        if(!listedserver(lifeserver)) lifeserver[0] = '\0';
        // the server's players show again with their next position: one that stopped sending (or a
        // spectated one the camera was on) is not left standing where it was last seen
        loopv(players) if(players[i] != player1 && (players[i]->state == CS_ALIVE || players[i]->state == CS_LAGGED)) players[i]->state = CS_SPAWNING;
        offrecordlife = -1;
        offrecordwarned = false;
        suicidesechoing = 0;
        lifesession = true;
        int clockbefore = lastmillis;
        lifeenter();
        server::forcemap(name, mode);
        lifeconnect();
        lifeleave();
        if(lastmillis != clockbefore) rebaseserverplayers(lastmillis - clockbefore);
        conoutf("local life on %s", name);
    }

    void lifeend(const char *why)
    {
        if(!lifesession) return;
        lifeenter();
        inputdisconnect();
        lifedisconnect();
        lifeleave();
        lifesession = false;
        simticking = false;
        lifeother.players.setsize(0);
        lifeother.clients.setsize(0);
        lifeother.messages.setsize(0);
        conoutf("local life ended: %s", why);
    }

    // Parked: a replay watched on a race server. The server's world is set aside as during a life,
    // the in-process server plays the replay as an offline game, and the server's packets are
    // dropped. Race server players don't interact, so coming back is the server's map loaded again
    // and a respawn.
    bool lifeparked = false;
    static string parkedmap = "";
    static int parkedmode = 0;
    static bool parkedmapchanged = false, parkeditems = false, parkedspectator = false;
    // the server spawned the player while parked: the answer waits for its map (whose load resets
    // the life sequence); gun -1: none
    static int parkedspawnseq = 0, parkedspawngun = -1;

    bool onlinelifepark()
    {
        if(lifeparked) return true;
        if(!onraceserver()) return false;
        copystring(parkedmap, getclientmap());
        parkedmode = gamemode;
        parkedmapchanged = parkeditems = parkedspectator = false;
        parkedspawngun = -1;
        lifeend("watching a replay");
        lifeworld &o = lifeother;
        o.clients.setsize(0);
        o.players.setsize(0);
        o.players.add(player1);
        o.messages.setsize(0);
        o.messagecn = o.clientnum = -1;
        o.messagereliable = false;
        o.lifesequence = 0;
        o.privilege = PRIV_NONE;
        o.sessionid = 0;
        o.mastermode = MM_OPEN;
        o.gamespeed = 100;
        o.lastping = 0;
        o.connected = o.remote = o.gamepaused = o.sendcrc = o.senditemstoserver = false;
        swapworlds();
        lifelocal = lifeparked = true;
        cleardynentcache();
        conoutf("\f2watching locally: the server keeps your place");
        return true;
    }

    // back in the server's world without loading anything: the connection is ending
    void onlinelifeparkend()
    {
        if(!lifeparked) return;
        inputdisconnect();
        lifedisconnect();
        lifeparked = lifelocal = false;
        swapworlds();
        cleardynentcache();
    }

    void onlinelifeparkedspectator(bool on) { parkedspectator = on; }
    void onlinelifeparkedspawn(int lifesequence, int gun) { parkedspawnseq = lifesequence; parkedspawngun = gun; }

    // without a life the replay leaves player1 where and as it played: a spawn of the server's
    // mode instead
    static void parkedrespawn()
    {
        if(player1->state == CS_SPECTATOR) return;
        player1->respawn();
        player1->spawnstate(gamemode);
        player1->state = CS_ALIVE;
        pickgamespawn(player1);
    }

    static void parkedspawnanswer()
    {
        if(parkedspawngun < 0 || player1->state == CS_SPECTATOR) return;
        player1->lifesequence = parkedspawnseq;
        addmsg(N_SPAWN, "rcii", player1, player1->lifesequence, parkedspawngun);
        parkedspawngun = -1;
    }

    // back on the server: its map loads again, or the one it changed to while the player watched
    void onlinelifeunpark()
    {
        if(!lifeparked) return;
        onlinelifeparkend();
        if(!remote) return;
        nextmode = parkedmode;
        if(parkedspectator) player1->state = CS_SPECTATOR;
        if(parkedmapchanged)
        {
            if(!onlinelifemapchange(parkedmap, parkedmode, parkeditems))
            {
                changemapserv(parkedmap, parkedmode);
                if(parkeditems) entities::spawnitems();
                else senditemstoserver = false;
                parkedrespawn();
            }
        }
        else if(!parkedmap[0]) return;
        else if(lifewanted(parkedmap, parkedmode)) onlinelifestart(parkedmap, parkedmode);
        else
        {
            changemapserv(parkedmap, parkedmode);
            parkedrespawn();
        }
        parkedspawnanswer();
    }

    // the server changed the map: a life on it starts instead of loading the map (true), or the map
    // loads as usual (false)
    bool onlinelifemapchange(const char *name, int mode, bool items)
    {
        if(parkedbeside())
        {
            copystring(parkedmap, name);
            parkedmode = mode;
            parkeditems = items;
            parkedmapchanged = true;
            return true;
        }
        if(!remote) return false;
        serverdeadsince = -1;
        lifeend("the map changed");
        lifeworldsent = false;
        lifedropsent();
        if(onlinelife && m_check(mode, M_EDIT))
        {
            string server;
            if(!listedserver(server)) conoutf(CON_WARN, "no local life: this server isn't on the hub's list");
            else if(strcmp(name, lifesentmap) && hubfetchlifemap(name)) return false;
            else if(!lifemapfile(name)) conoutf(CON_WARN, "no local life: %s is not in your packages", name);
        }
        if(!lifewanted(name, mode)) return false;
        sendcrc = true;
        senditemstoserver = items;
        onlinelifestart(name, mode);
        return true;
    }

    // the hub's copy of the server's map arrived: the life the map change went without starts now
    void onlinelifemapready(const char *name)
    {
        if(!remote || lifesession || strcmp(getclientmap(), name) || !lifewanted(name, gamemode)) return;
        onlinelifestart(name, gamemode);
    }

    // the server reports a death during a life: the player's own becomes a recorded suicide, others only
    // keep their frags (true: the message is handled)
    bool onlinelifedied(fpsent *victim, fpsent *actor, int frags)
    {
        if(!lifebeside()) return false;
        if(totalmillis - lastsuicidesent > 3000) suicidesechoing = 0;
        if(victim == player1 && actor == player1 && suicidesechoing > 0) { suicidesechoing--; serverdeadsince = totalmillis; }
        else if(victim == player1) lifekilled();
        if(actor != player1) actor->frags = frags;
        return true;
    }

    // a map the server sent was saved to file and loaded: lives on it load that file (true: keep it)
    bool onlinelifesentmap(const char *file, const char *name)
    {
        if(!remote || !onlinelife || !name[0]) return false;
        copystring(lifesentfile, file);
        copystring(lifesentmap, name);
        lifeworldsent = false;
        if(player1->state == CS_ALIVE && lifewanted(name, gamemode)) onlinelifestart(name, gamemode);
        return true;
    }

    // A life that used an assist, a saved state or a start of the player's choosing is off the record: the
    // server must not see it finish, since it times runs from the positions it is sent and keeps every
    // finish it sees. The mark holds for the life (the life's world's lifesequence) it was made in; the
    // console says so once per online session.
    static int lifesequencenow() { return lifelocal ? player1->lifesequence : lifeother.lifesequence; }

    void onlinelifeoffrecord(const char *why)
    {
        if(!lifesession) return;
        offrecordlife = lifesequencenow();
        if(offrecordwarned) return;
        offrecordwarned = true;
        conoutf(CON_WARN, "%s: the server won't see an assisted life finish", why);
    }

    // a race goal as servers judge it: the eye inside a box around a FLAG or PLAYERSTART with a negative
    // attr2, half-size attr3 (or 24); with a margin, so that no position near one is sent either
    static bool neargoal(const vec &eye)
    {
        const vector<extentity *> &ents = entities::getents();
        loopv(ents)
        {
            const extentity &e = *ents[i];
            if((e.type != FLAG && e.type != PLAYERSTART) || e.attr2 >= 0) continue;
            float r = (e.attr3 > 0 ? e.attr3 : 24) + 1;
            if(fabs(eye.x - e.o.x) < r && fabs(eye.y - e.o.y) < r && fabs(eye.z - e.o.z) < r) return true;
        }
        return false;
    }

    // whether the player's position is kept from the server this time: an off-record life near a goal
    bool onlinelifehidepos()
    {
        return lifesession && offrecordlife >= 0 && offrecordlife == lifesequencenow() && neargoal(player1->o);
    }

    void parsepacketremote(int chan, packetbuf &p)
    {
        // parked: the server's world takes in its messages as beside a life; parsemessages keeps
        // them off the loaded map (the replay's) and off player1
        if(lifeparked)
        {
            swapworlds();
            lifelocal = false;
            parsepacketclient(chan, p);
            swapworlds();
            lifelocal = true;
            return;
        }
        bool live = lifelocal;
        lifeleave();
        parsepacketclient(chan, p);
        if(live) lifeenter();
    }

    void parsepacketlocal(int chan, packetbuf &p)
    {
        bool live = lifelocal;
        lifeenter();
        parsepacketclient(chan, p);
        if(!live) lifeleave();
    }
}
