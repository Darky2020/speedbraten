package hub

import (
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"

	"speedbraten/server/board"
)

type fakeFeed struct {
	mu    sync.Mutex
	posts []string
}

func (f *fakeFeed) Post(text string) { f.mu.Lock(); f.posts = append(f.posts, text); f.mu.Unlock() }
func (f *fakeFeed) take() []string {
	f.mu.Lock()
	defer f.mu.Unlock()
	p := f.posts
	f.posts = nil
	return p
}

func newFeedFixture(t *testing.T) (*fixture, *fakeFeed) {
	f := newFixture(t)
	feed := &fakeFeed{}
	f.h.cfg.Feed = feed
	return f, feed
}

// waitGone waits until the hub has dropped the player with that name
func (f *fixture) waitGone(name string) {
	f.t.Helper()
	for i := 0; i < 200; i++ {
		f.h.mu.Lock()
		online := false
		for _, p := range f.h.players {
			if p.name == name {
				online = true
			}
		}
		f.h.mu.Unlock()
		if !online {
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	f.t.Fatalf("%s is still online", name)
}

func TestFeedJoinLeave(t *testing.T) {
	f, feed := newFeedFixture(t)
	alice := newKey()
	a := f.connect(alice, "1.1.1.1", "alice")
	if posts := feed.take(); len(posts) != 1 || posts[0] != "👋 alice joined the hub" {
		t.Fatalf("join: %q", posts)
	}

	// a reconnect within FeedRejoin is neither a leave nor a join
	a.conn.Close()
	f.waitGone("alice")
	f.clock.add(30 * time.Second)
	f.h.FeedTick()
	a = f.connect(alice, "1.1.1.1", "alice")
	f.clock.add(2 * time.Minute)
	f.h.FeedTick()
	if posts := feed.take(); len(posts) != 0 {
		t.Fatalf("reconnect posted %q", posts)
	}

	// gone for longer is a leave, posted once
	a.conn.Close()
	f.waitGone("alice")
	f.clock.add(30 * time.Second)
	f.h.FeedTick()
	if posts := feed.take(); len(posts) != 0 {
		t.Fatalf("leave posted before FeedRejoin: %q", posts)
	}
	f.clock.add(31 * time.Second)
	f.h.FeedTick()
	f.h.FeedTick()
	if posts := feed.take(); len(posts) != 1 || posts[0] != "🚪 alice left the hub" {
		t.Fatalf("leave: %q", posts)
	}

	// a player who never got a name is never announced
	f.connect(newKey(), "2.2.2.2", "")
	if posts := feed.take(); len(posts) != 0 {
		t.Fatalf("nameless player posted %q", posts)
	}
}

// waitMap waits until the hub has the named player on that map
func (f *fixture) waitMap(name, mapname string) {
	f.t.Helper()
	for i := 0; i < 200; i++ {
		f.h.mu.Lock()
		on := false
		for _, p := range f.h.players {
			if p.name == name && p.mapname == mapname {
				on = true
			}
		}
		f.h.mu.Unlock()
		if on {
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	f.t.Fatalf("%s is not on %s", name, mapname)
}

func TestFeedPlaying(t *testing.T) {
	f, feed := newFeedFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	c := f.connect(newKey(), "3.3.3.3", "carol")
	f.h.FeedTick()
	feed.take()

	// a map is posted once its player has stayed on it FeedPlayAfter; a quick skip never is
	c.status("akroseum", 17)
	f.waitMap("carol", "akroseum")
	f.clock.add(FeedPlayAfter / 2)
	c.status("dust2", 17)
	f.waitMap("carol", "dust2")
	f.clock.add(FeedPlayAfter / 2)
	f.h.FeedTick()
	if posts := feed.take(); len(posts) != 0 {
		t.Fatalf("posted before FeedPlayAfter: %q", posts)
	}
	f.clock.add(FeedPlayAfter / 2)
	f.h.FeedTick()
	if posts := feed.take(); len(posts) != 1 || posts[0] != "🚩 carol is playing dust2 (flagrun, effic ctf)" {
		t.Fatalf("solo: %q", posts)
	}
	f.h.FeedTick()
	if posts := feed.take(); len(posts) != 0 {
		t.Fatalf("posted twice: %q", posts)
	}

	// a map that is no run (no kind: another server's game, or no run rules locally) is not posted
	b.statuskind("complex", 0, "")
	f.waitMap("bob", "complex")
	f.clock.add(FeedPlayAfter)
	f.h.FeedTick()
	if posts := feed.take(); len(posts) != 0 {
		t.Fatalf("posted a map without a kind: %q", posts)
	}

	// lobby members on the same map share one line
	a.mapmsg(MsgLobbyCreate, "forge", 17)
	l := b.expectLobby()
	var w writer
	w.u(l.id)
	b.send(MsgLobbyJoin, w.b)
	b.waitLobby(func(l lobbyinfo) bool { return len(l.members) == 2 })
	a.status("forge", 17)
	b.status("forge", 17)
	f.waitMap("alice", "forge")
	f.waitMap("bob", "forge")
	f.clock.add(FeedPlayAfter)
	f.h.FeedTick()
	if posts := feed.take(); len(posts) != 1 || posts[0] != "🚩 alice and bob are playing forge (flagrun, effic ctf)" {
		t.Fatalf("lobby: %q", posts)
	}

	// a member who arrives later is posted with the others
	l = c.expectLobby()
	w = writer{}
	w.u(l.id)
	c.send(MsgLobbyJoin, w.b)
	c.waitLobby(func(l lobbyinfo) bool { return len(l.members) == 3 })
	c.status("forge", 17)
	f.waitMap("carol", "forge")
	f.clock.add(FeedPlayAfter)
	f.h.FeedTick()
	if posts := feed.take(); len(posts) != 1 || posts[0] != "🚩 carol is playing forge (flagrun, effic ctf) with alice and bob" {
		t.Fatalf("late member: %q", posts)
	}

	// back on a map within FeedReplay: not posted again; after it: posted
	c.status("dust2", 17)
	f.waitMap("carol", "dust2")
	f.clock.add(FeedPlayAfter)
	f.h.FeedTick()
	if posts := feed.take(); len(posts) != 0 {
		t.Fatalf("posted again within FeedReplay: %q", posts)
	}
	c.status("forge", 17)
	f.waitMap("carol", "forge")
	f.clock.add(FeedReplay)
	c.status("dust2", 17)
	f.waitMap("carol", "dust2")
	f.clock.add(FeedPlayAfter)
	f.h.FeedTick()
	if posts := feed.take(); len(posts) != 1 || posts[0] != "🚩 carol is playing dust2 (flagrun, effic ctf)" {
		t.Fatalf("after FeedReplay: %q", posts)
	}
}

// A game on a listed server is posted as a race with the server's name, whether or not its client
// names the kind.
func TestFeedPlayingOnServer(t *testing.T) {
	f, feed := newFeedFixture(t)
	path := filepath.Join(t.TempDir(), "servers.txt")
	os.WriteFile(path, []byte("1.2.3.4 28785 speedyruns race 1\n"), 0o644)
	f.h.cfg.Servers = path
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	f.h.FeedTick()
	feed.take()

	a.server("1.2.3.4", 28785, 3)
	a.statuskind("jungle_race-ie", 1, "")
	b.server("1.2.3.4", 28785, 4)
	b.statuskind("Xtrap-Race-15", 1, "race")
	f.waitMap("alice", "jungle_race-ie")
	f.waitMap("bob", "Xtrap-Race-15")
	f.waitServer("alice")
	f.waitServer("bob")
	f.clock.add(FeedPlayAfter)
	f.h.FeedTick()
	posts := feed.take()
	want := []string{`🏁 alice is playing jungle\_race\-ie (race, coop edit) on speedyruns race 1`, `🏁 bob is playing Xtrap\-Race\-15 (race, coop edit) on speedyruns race 1`}
	if len(posts) != 2 || posts[0] != want[0] || posts[1] != want[1] {
		t.Fatalf("posts %q, want %q", posts, want)
	}

	// players on the same map of the same server share one line, with no lobby
	c := f.connect(newKey(), "3.3.3.3", "carol")
	b.statuskind("jungle_race-ie", 1, "race")
	c.server("1.2.3.4", 28785, 5)
	c.statuskind("jungle_race-ie", 1, "race")
	f.waitMap("bob", "jungle_race-ie")
	f.waitMap("carol", "jungle_race-ie")
	f.waitServer("carol")
	feed.take()
	f.clock.add(FeedPlayAfter)
	f.h.FeedTick()
	posts = feed.take()
	if len(posts) != 1 || posts[0] != `🏁 bob and carol are playing jungle\_race\-ie (race, coop edit) on speedyruns race 1 with alice` {
		t.Fatalf("same server: %q", posts)
	}
}

// waitServer waits until the hub has the named player on a listed server
func (f *fixture) waitServer(name string) {
	f.t.Helper()
	for i := 0; i < 200; i++ {
		f.h.mu.Lock()
		on := false
		for _, p := range f.h.players {
			if p.name == name && p.server != nil {
				on = true
			}
		}
		f.h.mu.Unlock()
		if on {
			return
		}
		time.Sleep(5 * time.Millisecond)
	}
	f.t.Fatalf("%s is on no server", name)
}

func TestFeedRecords(t *testing.T) {
	f, feed := newFeedFixture(t)
	k := board.Key{Map: "dust2", Kind: "flagrun", Mode: 11}
	f.h.feedRecord("alice", k, 6130, "", -1, nil)
	f.h.feedRecord("bob", k, 6100, "alice", 6130, nil)
	f.h.feedRecord("bob", k, 6050, "bob", 6100, &board.Legacy{Player: "Buck", MS: 6070})
	f.h.feedRecord("bob", k, 6000, "bob", 6050, &board.Legacy{Player: "Laggy", MS: 6010, Lagrun: true})
	f.h.feedRecord("m_r*x", board.Key{Map: "mpsp6a", Kind: "campaign", Mode: -3}, 133090, "", -1, nil)
	posts := feed.take()
	want := []string{
		"🏆 alice set a new record on dust2 (flagrun, ctf): **0:06.130**",
		"🏆 bob set a new record on dust2 (flagrun, ctf): **0:06.100**, beating alice's 0:06.130",
		"🏆📜 bob set a new record on dust2 (flagrun, ctf): **0:06.050**, improving their own 0:06.100, and beat the legacy record of Buck (0:06.070)",
		"🏆📜 bob set a new record on dust2 (flagrun, ctf): **0:06.000**, improving their own 0:06.050, and beat the legacy record of Laggy (0:06.010, lagrun)",
		`🏆 m\_r\*x set a new record on An Army Of One (campaign): **2:13.090**`,
	}
	if len(posts) != len(want) {
		t.Fatalf("posts %q", posts)
	}
	for i := range want {
		if posts[i] != want[i] {
			t.Errorf("post %d:\n got %q\nwant %q", i, posts[i], want[i])
		}
	}

	// a PB that isn't a record isn't posted
	f.h.announce("", "carol", "dust2", "flagrun", 11, 7000, false, -1)
	if posts := feed.take(); len(posts) != 0 {
		t.Fatalf("a PB was posted: %q", posts)
	}
	f.h.announce("", "carol", "dust2", "flagrun", 11, 6000, true, 6050)
	if posts := feed.take(); len(posts) != 1 || !strings.HasPrefix(posts[0], "🏆 carol set a new record on dust2") {
		t.Fatalf("record from the witness: %q", posts)
	}
}

// Global and lobby chat are posted to the feed, the lobby's lines with its map; text and names
// can't be read as Discord markdown.
func TestFeedChat(t *testing.T) {
	f, feed := newFeedFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	feed.take()
	a.chat(ChatGlobal, "hi *all* @everyone")
	a.expectChat()
	a.mapmsg(MsgLobbyCreate, "forge", 17)
	a.expectLobby()
	a.chat(ChatLobby, "gl")
	a.expectChat()
	posts := feed.take()
	want := []string{`💬 **alice**: hi \*all\* \@everyone`, `💬 [lobby 🚩 forge] **alice**: gl`}
	if len(posts) != len(want) || posts[0] != want[0] || posts[1] != want[1] {
		t.Fatalf("posts %q, want %q", posts, want)
	}
}

// A message from Discord reaches every named player as discord chat, is logged, and each
// Discord user is held to the chat rate limit.
func TestDiscordSay(t *testing.T) {
	f := newFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	nobody := f.connect(newKey(), "3.3.3.3", "")
	f.h.DiscordSay("42", "  meep\f3 ", " hello\nthere ")
	for _, x := range []*client{a, b} {
		if got := x.expectChat(); got != (chatline{ChatDiscord, 0, "meep3", "hellothere"}) {
			t.Fatalf("%s got %+v", x.name, got)
		}
	}
	if _, ok := nobody.next(MsgChatFrom, 100*time.Millisecond); ok {
		t.Fatal("an unnamed player hears discord chat")
	}
	for i := 0; i < int(TalkBurst)+2; i++ {
		f.h.DiscordSay("42", "meep", "spam")
	}
	f.h.DiscordSay("43", "moop", "me too")
	n := 0
	for {
		got := a.expectChat()
		if got.name == "moop" {
			break
		}
		n++
	}
	if n != int(TalkBurst)-1 {
		t.Fatalf("%d more of meep's lines got through, want %d", n, int(TalkBurst)-1)
	}
	rows, err := f.h.st.db.Query("SELECT key, name, scope, text FROM chat ORDER BY rowid LIMIT 1")
	if err != nil || len(rows) != 1 || rows[0][0] != "discord:42" || rows[0][2] != "2" {
		t.Fatalf("chat log %v %v", rows, err)
	}
}

// !who from Discord answers in the feed with the lobbies and who is outside one, marking players
// who are away, and is not passed on to the game.
func TestDiscordWho(t *testing.T) {
	f, feed := newFeedFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	c := f.connect(newKey(), "3.3.3.3", "carol")
	f.h.DiscordSay("42", "meep", "!who")
	if posts := feed.take(); len(posts) == 0 || !strings.Contains(posts[len(posts)-1], "💤 not in a lobby: alice, bob, carol") {
		t.Fatalf("who with no lobby: %q", posts)
	}

	a.mapmsg(MsgLobbyCreate, "forge", 11)
	l := b.expectLobby()
	var w writer
	w.u(l.id)
	b.send(MsgLobbyJoin, w.b)
	b.waitLobby(func(l lobbyinfo) bool { return len(l.members) == 2 })
	w = writer{}
	w.u(AwayAFK)
	c.send(MsgAway, w.b)
	w = writer{}
	w.u(AwayDND)
	b.send(MsgAway, w.b)
	a.expectPlayer(c.id)
	for {
		m := a.expectPlayer(b.id)
		m.r.str(64)
		m.r.u()
		m.r.str(64)
		m.r.s()
		m.r.u()
		m.r.str(16)
		if m.r.u() == AwayDND {
			break
		}
	}
	feed.take()
	f.h.DiscordSay("42", "meep", " !WHO ")
	posts := feed.take()
	if len(posts) != 1 || !strings.Contains(posts[0], "\n🚩 forge (flagrun, ctf): 👑 alice, bob (dnd)") || !strings.Contains(posts[0], "\n💤 not in a lobby: carol (afk)") {
		t.Fatalf("who: %q", posts)
	}
	if _, ok := a.next(MsgChatFrom, 100*time.Millisecond); ok {
		t.Fatal("!who reached the game as chat")
	}
}
