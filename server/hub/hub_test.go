package hub

import (
	"bytes"
	"encoding/hex"
	"net"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/flynn/noise"

	"fmt"
	"net/http"
	"net/http/httptest"
	"speedbraten/server/board"
	"speedbraten/server/noisechan"
	"speedbraten/server/sqlite"
)

type clock struct {
	mu sync.Mutex
	t  time.Time
}

func (c *clock) now() time.Time { c.mu.Lock(); defer c.mu.Unlock(); return c.t }
func (c *clock) add(d time.Duration) {
	c.mu.Lock()
	c.t = c.t.Add(d)
	c.mu.Unlock()
}

type fixture struct {
	t     *testing.T
	h     *Hub
	clock *clock
}

func newFixture(t *testing.T, admins ...noise.DHKey) *fixture {
	key, _ := noisechan.GenerateKey()
	c := &clock{t: time.Unix(1_800_000_000, 0)}
	cfg := Config{Key: key, DB: filepath.Join(t.TempDir(), "hub.db"), Admins: map[string]bool{}, Now: c.now, Logf: t.Logf}
	for _, a := range admins {
		cfg.Admins[hex.EncodeToString(a.Public)] = true
	}
	h, err := New(cfg)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(h.Close)
	return &fixture{t, h, c}
}

type msg struct {
	typ byte
	r   reader
}

type client struct {
	t      *testing.T
	key    noise.DHKey
	ch     *noisechan.Conn
	conn   net.Conn
	in     chan msg
	id     uint64
	name   string
	notice string // the NOTICE before the last SHARESTATE
}

func (f *fixture) connect(key noise.DHKey, addr, name string) *client {
	a, b := net.Pipe()
	go f.h.Serve(b, addr)
	ch, hello, err := noisechan.Client(a, key, f.h.cfg.Key.Public, []byte(Prologue), []byte("test build"))
	if err != nil || len(hello) != 1 || hello[0] != Proto {
		f.t.Fatalf("handshake: %v %v", hello, err)
	}
	c := &client{t: f.t, key: key, ch: ch, conn: a, in: make(chan msg, 1000)}
	go func() {
		defer close(c.in)
		for {
			typ, p, err := ch.Read()
			if err != nil {
				return
			}
			c.in <- msg{typ, reader{b: append([]byte(nil), p...)}}
		}
	}()
	var w writer
	w.str(name)
	c.send(MsgHello, w.b)
	m := c.expect(MsgWelcome)
	c.id = m.r.u()
	c.name = m.r.str(64)
	return c
}

func (c *client) send(typ byte, payload []byte) {
	if err := c.ch.Write(typ, payload); err != nil {
		c.t.Fatalf("send %d: %v", typ, err)
	}
}

// next returns the next message of type typ, skipping others; ok is false on timeout or close.
func (c *client) next(typ byte, wait time.Duration) (msg, bool) {
	deadline := time.After(wait)
	for {
		select {
		case m, ok := <-c.in:
			if !ok {
				return msg{}, false
			}
			if m.typ == typ {
				return m, true
			}
		case <-deadline:
			return msg{}, false
		}
	}
}

func (c *client) expect(typ byte) msg {
	c.t.Helper()
	m, ok := c.next(typ, 2*time.Second)
	if !ok {
		c.t.Fatalf("no message %d", typ)
	}
	return m
}

func (c *client) expectNotice(sub string) {
	c.t.Helper()
	for {
		m := c.expect(MsgNotice)
		if text := m.r.str(1000); strings.Contains(text, sub) {
			return
		} else {
			c.t.Logf("notice %q", text)
		}
	}
}

// expectPlayer returns the next PLAYER record of player id, read past the id.
func (c *client) expectPlayer(id uint64) msg {
	c.t.Helper()
	for {
		m := c.expect(MsgPlayer)
		if m.r.u() == id {
			return m
		}
	}
}

func (c *client) expectClosed() {
	c.t.Helper()
	deadline := time.After(2 * time.Second)
	for {
		select {
		case _, open := <-c.in:
			if !open {
				return
			}
		case <-deadline:
			c.t.Fatal("still open")
		}
	}
}

func (c *client) chat(scope int, text string) {
	var w writer
	w.u(uint64(scope))
	w.str(text)
	c.send(MsgChat, w.b)
}

func (c *client) mapmsg(typ byte, mapname string, mode int64) {
	var w writer
	w.str(mapname)
	w.s(mode)
	w.str("flagrun")
	c.send(typ, w.b)
}

type chatline struct {
	scope int
	from  uint64
	name  string
	text  string
}

func (c *client) expectChat() chatline {
	c.t.Helper()
	m := c.expect(MsgChatFrom)
	return chatline{int(m.r.u()), m.r.u(), m.r.str(64), m.r.str(1000)}
}

type lobbyinfo struct {
	id, host uint64
	mapname  string
	mode     int64
	members  []uint64
	kind     string
	specs    []uint64
	watched  []uint64
}

func (c *client) expectLobby() lobbyinfo {
	c.t.Helper()
	m := c.expect(MsgLobby)
	l := lobbyinfo{id: m.r.u(), host: m.r.u(), mapname: m.r.str(64), mode: m.r.s()}
	for n := m.r.u(); n > 0; n-- {
		l.members = append(l.members, m.r.u())
	}
	l.kind = m.r.str(16)
	for n := m.r.u(); n > 0; n-- {
		l.specs = append(l.specs, m.r.u())
		l.watched = append(l.watched, m.r.u())
	}
	if err := m.r.done(); err != nil {
		c.t.Fatal(err)
	}
	return l
}

func newKey() noise.DHKey { k, _ := noisechan.GenerateKey(); return k }

// A player's away flags go to everyone at the end of their PLAYER record, once per change.
func TestAway(t *testing.T) {
	f := newFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	away := func(flags uint64) {
		var w writer
		w.u(flags)
		b.send(MsgAway, w.b)
	}
	flagsOf := func(m msg) uint64 {
		m.r.str(64)
		m.r.u()
		m.r.str(64)
		m.r.s()
		m.r.u()
		m.r.str(16)
		flags := m.r.u()
		m.r.str(100)
		m.r.str(255)
		m.r.u()
		m.r.s()
		if err := m.r.done(); err != nil {
			t.Fatal(err)
		}
		return flags
	}
	// bob's records from joining come first, without flags
	next := func() uint64 {
		for {
			if got := flagsOf(a.expectPlayer(b.id)); got != 0 {
				return got
			}
		}
	}
	away(AwayDND)
	if got := next(); got != AwayDND {
		t.Fatalf("flags %d, want do not disturb", got)
	}
	away(AwayDND)
	away(AwayDND | AwayAFK | 8)
	if got := flagsOf(a.expectPlayer(b.id)); got != AwayDND|AwayAFK {
		t.Fatalf("flags %d after an unchanged and an unknown bit, want dnd|afk", got)
	}
}

func TestNamesAndPresence(t *testing.T) {
	f := newFixture(t)
	ka, kb := newKey(), newKey()
	a := f.connect(ka, "1.1.1.1", "alice")
	if a.name != "alice" {
		t.Fatalf("a got name %q", a.name)
	}
	b := f.connect(kb, "2.2.2.2", "ALICE")
	if b.name != "" {
		t.Fatalf("b took a's name: %q", b.name)
	}
	var w writer
	w.str("bob")
	b.send(MsgSetName, w.b)
	m := b.expect(MsgWelcome)
	if id, name, why := m.r.u(), m.r.str(64), m.r.str(200); id != b.id || name != "bob" || why != "" {
		t.Fatalf("rename: %d %q %q", id, name, why)
	}
	m = a.expectPlayer(b.id)
	if name := m.r.str(64); name != "bob" {
		t.Fatalf("a saw %q", name)
	}

	w = writer{}
	w.u(StatePlaying)
	w.str("forge")
	w.s(17)
	w.str("flagrun")
	b.send(MsgStatus, w.b)
	m = a.expectPlayer(b.id)
	if name, state, mapname, mode, lobby, kind := m.r.str(64), m.r.u(), m.r.str(64), m.r.s(), m.r.u(), m.r.str(16); name != "bob" || state != StatePlaying || mapname != "forge" || mode != 17 || lobby != 0 || kind != "flagrun" {
		t.Fatalf("status: %q %d %q %d %d %q", name, state, mapname, mode, lobby, kind)
	}

	b.conn.Close()
	m = a.expect(MsgGone)
	if id := m.r.u(); id != b.id {
		t.Fatalf("gone %d", id)
	}

	// names stay with the install while it is away
	c := f.connect(newKey(), "3.3.3.3", "bob")
	if c.name != "" {
		t.Fatalf("c took bob while b was away")
	}
	b = f.connect(kb, "2.2.2.2", "")
	if b.name != "bob" {
		t.Fatalf("b came back as %q", b.name)
	}

	// a second connection of the same install replaces the first
	a2 := f.connect(ka, "1.1.1.1", "alice")
	a.expectNotice("somewhere else")
	if a2.name != "alice" {
		t.Fatalf("a2 is %q", a2.name)
	}
	m = b.expect(MsgGone)
	if id := m.r.u(); id != a.id {
		t.Fatalf("gone %d, want %d", id, a.id)
	}
}

func TestFlagrunMapsOnJoin(t *testing.T) {
	f := newFixture(t)
	c := f.connect(newKey(), "1.1.1.1", "alice")
	m := c.expect(MsgFlagrunMaps)
	n := int(m.r.u())
	var got []string
	for i := 0; i < n; i++ {
		got = append(got, m.r.str(64))
	}
	if m.r.err != nil || !slices.Equal(got, board.FlagrunMaps) {
		t.Fatalf("got %d maps %v, err %v", len(got), got, m.r.err)
	}
}

func TestBadNames(t *testing.T) {
	f := newFixture(t)
	for _, n := range []string{"has space", "sixteen_letters_", "\fcolour", "bad\xc5utf8", ""} {
		c := f.connect(newKey(), "1.1.1.1", n)
		if c.name != "" {
			t.Errorf("%q accepted", n)
		}
		c.conn.Close()
	}
}

func TestUnicodeNames(t *testing.T) {
	f := newFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "*Ur|Ňєkø")
	if a.name != "*Ur|Ňєkø" {
		t.Fatalf("got %q", a.name)
	}
	b := f.connect(newKey(), "2.2.2.2", "*UR|ŇЄKØ")
	if b.name != "" {
		t.Fatalf("a name differing only in case was taken: %q", b.name)
	}
	c := f.connect(newKey(), "3.3.3.3", "ПятнадцатьБукв!")
	if c.name != "ПятнадцатьБукв!" {
		t.Fatalf("15 Cyrillic characters refused: %q", c.name)
	}
	a.chat(ChatGlobal, "привіт \x01")
	if got := a.expectChat(); got.text != "привіт" {
		t.Fatalf("chat %q", got.text)
	}
}

func TestLobbies(t *testing.T) {
	f := newFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	nobody := f.connect(newKey(), "3.3.3.3", "")

	nobody.mapmsg(MsgLobbyCreate, "forge", 17)
	nobody.expectNotice("pick a name")

	a.mapmsg(MsgLobbyCreate, "forge", 17)
	l := b.expectLobby()
	if l.host != a.id || l.mapname != "forge" || l.mode != 17 || len(l.members) != 1 || l.kind != "flagrun" {
		t.Fatalf("created %+v", l)
	}
	var w writer
	w.u(l.id)
	b.send(MsgLobbyJoin, w.b)
	l = a.expectLobby()
	l = a.expectLobby()
	if len(l.members) != 2 || l.members[1] != b.id {
		t.Fatalf("joined %+v", l)
	}

	b.mapmsg(MsgLobbyMap, "nadefly", 4)
	b.expectNotice("only the lobby's host")
	a.mapmsg(MsgLobbyMap, "nadefly", 4)
	for {
		l = b.expectLobby()
		if l.mapname == "nadefly" {
			break
		}
	}
	if l.mode != 4 || l.host != a.id {
		t.Fatalf("map change %+v", l)
	}

	// a late joiner sees the lobby
	c := f.connect(newKey(), "4.4.4.4", "carol")
	if l2 := c.expectLobby(); l2.id != l.id || l2.mapname != "nadefly" || len(l2.members) != 2 {
		t.Fatalf("late joiner saw %+v", l2)
	}

	a.send(MsgLobbyLeave, nil)
	for {
		l = c.expectLobby()
		if len(l.members) == 1 {
			break
		}
	}
	if l.host != b.id {
		t.Fatalf("host after leave %d, want %d", l.host, b.id)
	}
	b.conn.Close()
	m := c.expect(MsgLobbyGone)
	if id := m.r.u(); id != l.id {
		t.Fatalf("lobby gone %d", id)
	}
}

func TestChat(t *testing.T) {
	f := newFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	c := f.connect(newKey(), "3.3.3.3", "carol")
	nobody := f.connect(newKey(), "4.4.4.4", "")

	a.chat(ChatGlobal, "  hello \f3there  ")
	for _, x := range []*client{a, b, c} {
		if got := x.expectChat(); got != (chatline{ChatGlobal, a.id, "alice", "hello 3there"}) {
			t.Fatalf("%s got %+v", x.name, got)
		}
	}

	a.chat(ChatLobby, "nobody hears this")
	a.expectNotice("aren't in a lobby")
	a.mapmsg(MsgLobbyCreate, "forge", 17)
	l := b.expectLobby()
	var w writer
	w.u(l.id)
	b.send(MsgLobbyJoin, w.b)
	b.expectLobby()
	b.chat(ChatLobby, "just us")
	if got := a.expectChat(); got.scope != ChatLobby || got.text != "just us" {
		t.Fatalf("a got %+v", got)
	}
	b.expectChat()
	a.chat(ChatGlobal, "everyone")
	if got := c.expectChat(); got.text != "everyone" {
		t.Fatalf("carol heard %+v before the global line", got)
	}

	nobody.chat(ChatGlobal, "hi")
	nobody.expectNotice("pick a name")
	if _, ok := nobody.next(MsgChatFrom, 100*time.Millisecond); ok {
		t.Fatal("an unnamed player hears no chat")
	}

	rows, err := f.h.st.db.Query("SELECT name, scope, lobby, text FROM chat ORDER BY rowid")
	if err != nil || len(rows) != 3 || rows[1][0] != "bob" || rows[1][1] != "1" || rows[1][3] != "just us" {
		t.Fatalf("chat log %v %v", rows, err)
	}

	f.clock.add(31 * 24 * time.Hour)
	a.chat(ChatGlobal, "a month later")
	if n, err := f.h.Prune(); err != nil || n != 3 {
		t.Fatalf("pruned %d, %v", n, err)
	}
}

func TestFinish(t *testing.T) {
	f := newFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	c := f.connect(newKey(), "3.3.3.3", "carol")
	a.mapmsg(MsgLobbyCreate, "forge", 17)
	l := b.expectLobby()
	var w writer
	w.u(l.id)
	b.send(MsgLobbyJoin, w.b)
	a.expectLobby()
	a.expectLobby()
	w = writer{}
	w.str("forge")
	w.s(17)
	w.str("flagrun")
	w.u(12345)
	a.send(MsgFinish, w.b)
	m := b.expect(MsgFinished)
	if id, name, mapname, mode, kind, ms := m.r.u(), m.r.str(64), m.r.str(64), m.r.s(), m.r.str(16), m.r.u(); id != a.id || name != "alice" || mapname != "forge" || mode != 17 || kind != "flagrun" || ms != 12345 {
		t.Fatalf("finished: %d %q %q %d %q %d", id, name, mapname, mode, kind, ms)
	}
	if _, ok := a.next(MsgFinished, 200*time.Millisecond); ok {
		t.Fatal("the finisher heard their own finish")
	}
	if _, ok := c.next(MsgFinished, 200*time.Millisecond); ok {
		t.Fatal("a player outside the lobby heard the finish")
	}
}

func (c *client) status(mapname string, mode int64) { c.statuskind(mapname, mode, "flagrun") }

func (c *client) statuskind(mapname string, mode int64, kind string) {
	var w writer
	w.u(StatePlaying)
	w.str(mapname)
	w.s(mode)
	w.str(kind)
	c.send(MsgStatus, w.b)
}

func TestPos(t *testing.T) {
	f := newFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	c := f.connect(newKey(), "3.3.3.3", "carol")
	a.status("forge", 17)
	b.status("forge", 17)
	c.status("akroseum", 17)
	a.mapmsg(MsgLobbyCreate, "forge", 17)
	l := b.expectLobby()
	for _, x := range []*client{b, c} {
		var w writer
		w.u(l.id)
		x.send(MsgLobbyJoin, w.b)
	}
	for {
		if got := a.expectLobby(); len(got.members) == 3 {
			break
		}
	}
	var w writer
	for _, v := range []uint64{100, 200, 300, 4000, 5000, 9} {
		w.u(v)
	}
	sample := w.b
	a.send(MsgPos, sample)
	m := b.expect(MsgPosFrom)
	if id := m.r.u(); id != a.id || string(m.r.b) != string(sample) {
		t.Fatalf("posfrom %d %x", id, m.r.b)
	}
	if _, ok := c.next(MsgPosFrom, 200*time.Millisecond); ok {
		t.Fatal("a member on another map got the sample")
	}
	if _, ok := a.next(MsgPosFrom, 100*time.Millisecond); ok {
		t.Fatal("the sender got its own sample")
	}

	// a flood is cut to the rate, and the sender stays connected
	for i := 0; i < 200; i++ {
		a.send(MsgPos, sample)
	}
	a.chat(ChatGlobal, "still here")
	if got := a.expectChat(); got.text != "still here" {
		t.Fatalf("after the flood: %+v", got)
	}
	n := 0
	for {
		if _, ok := b.next(MsgPosFrom, 200*time.Millisecond); !ok {
			break
		}
		n++
	}
	if n < 40 || n > int(PosBurst)+5 {
		t.Fatalf("%d of 200 flooded samples passed", n)
	}
}

func TestTalkRate(t *testing.T) {
	f := newFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	for i := 0; i < int(TalkBurst); i++ {
		a.chat(ChatGlobal, "spam")
		a.expectChat()
	}
	a.chat(ChatGlobal, "spam")
	a.expectNotice("slow down")
	f.clock.add(2 * time.Second)
	a.chat(ChatGlobal, "later")
	if got := a.expectChat(); got.text != "later" {
		t.Fatalf("got %+v", got)
	}
}

func TestAdmin(t *testing.T) {
	admin := newKey()
	f := newFixture(t, admin)
	a := f.connect(admin, "1.1.1.1", "boss")
	b := f.connect(newKey(), "2.2.2.2", "bob")

	b.chat(ChatGlobal, "#mute boss")
	if got := a.expectChat(); got.text != "#mute boss" {
		t.Fatalf("a player's # line is plain chat: %+v", got)
	}
	a.chat(ChatGlobal, "#mute bob 5")
	b.expectNotice("you are muted")
	a.expectNotice("muted bob")
	b.chat(ChatGlobal, "hello?")
	b.expectNotice("you are muted")

	// the mute is kept with the install
	b.conn.Close()
	b = f.connect(b.key, "2.2.2.2", "")
	b.chat(ChatGlobal, "hello?")
	b.expectNotice("you are muted")
	f.clock.add(6 * time.Minute)
	b.chat(ChatGlobal, "free")
	if got := a.expectChat(); got.text != "free" {
		t.Fatalf("after the mute: %+v", got)
	}

	var w writer
	w.u(a.id)
	w.str("bossy")
	b.send(MsgReport, w.b)
	b.expectNotice("reported boss")
	rows, _ := f.h.st.db.Query("SELECT name, reason FROM reports")
	if len(rows) != 1 || rows[0][0] != "boss" || rows[0][1] != "bossy" {
		t.Fatalf("reports %v", rows)
	}

	a.chat(ChatGlobal, "#kick bob")
	b.expectNotice("kicked")
	b.expectClosed()
	m := a.expect(MsgGone)
	if id := m.r.u(); id != b.id {
		t.Fatalf("gone %d", id)
	}
}

func TestLimits(t *testing.T) {
	f := newFixture(t)
	old := MaxNewInstallsPerDay
	MaxNewInstallsPerDay = 2
	defer func() { MaxNewInstallsPerDay = old }()
	f.connect(newKey(), "9.9.9.9", "")
	f.connect(newKey(), "9.9.9.9", "")
	a, b := net.Pipe()
	go f.h.Serve(b, "9.9.9.9")
	var w writer
	w.str("test")
	ch, _, err := noisechan.Client(a, newKey(), f.h.cfg.Key.Public, []byte(Prologue), w.b)
	if err != nil {
		t.Fatal(err)
	}
	w = writer{}
	w.str("third")
	ch.Write(MsgHello, w.b)
	typ, p, err := ch.Read()
	r := reader{b: p}
	if err != nil || typ != MsgNotice || !strings.Contains(r.str(200), "too many new installs") {
		t.Fatalf("third install: %d %v", typ, err)
	}
	f.clock.add(25 * time.Hour)
	f.connect(newKey(), "9.9.9.9", "")

	// key request
	a, b = net.Pipe()
	go f.h.Serve(b, "8.8.8.8")
	reply, err := noisechan.RequestKeys(a)
	if err != nil || string(reply[:5]) != "SBRH\x01" || string(reply[5:]) != string(f.h.cfg.Key.Public) {
		t.Fatalf("key reply %x %v", reply, err)
	}

	// a malformed message ends the connection
	c := f.connect(newKey(), "7.7.7.7", "eve")
	c.send(99, []byte("from a newer client"))
	c.chat(ChatGlobal, "still here")
	if got := c.expectChat(); got.text != "still here" {
		t.Fatalf("after an unknown message: %+v", got)
	}
	c.send(MsgStatus, []byte{9})
	c.expectClosed()
}

func TestWitness(t *testing.T) {
	f := newFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	ch, sign := make([]byte, 32), make([]byte, 32)
	ch[0], sign[0] = 1, 2
	f.h.SetWitness("w.example", 28790, ch, sign)
	check := func(c *client) {
		t.Helper()
		m := c.expect(MsgWitness)
		host, port := m.r.str(256), m.r.u()
		if host != "w.example" || port != 28790 || len(m.r.b) != 64 || m.r.b[0] != 1 || m.r.b[32] != 2 {
			t.Fatalf("witness %q %d %x", host, port, m.r.b)
		}
	}
	check(a)
	check(f.connect(newKey(), "2.2.2.2", "bob"))
}

func TestResults(t *testing.T) {
	f := newFixture(t)
	wdb := filepath.Join(t.TempDir(), "witness.db")
	w, err := sqlite.Create(wdb)
	if err != nil {
		t.Fatal(err)
	}
	defer w.Close()
	if _, err := w.Exec("CREATE TABLE events(id INTEGER PRIMARY KEY, run INTEGER UNIQUE, installpub TEXT, player TEXT, map TEXT, runkind TEXT, mode INTEGER, runtimems INTEGER, record INTEGER, previous INTEGER, created INTEGER)"); err != nil {
		t.Fatal(err)
	}
	add := func(run int, pub, player string, ms int, record int, previous int) {
		if _, err := w.Exec("INSERT INTO events(run, installpub, player, map, runkind, mode, runtimems, record, previous, created) VALUES(?, ?, ?, 'forge', 'flagrun', 17, ?, ?, ?, 0)", run, pub, player, ms, record, previous); err != nil {
			t.Fatal(err)
		}
	}
	add(1, "old", "before", 20000, 1, -1)

	ka := newKey()
	a := f.connect(ka, "1.1.1.1", "alice")
	res, err := f.h.OpenResults(wdb)
	if err != nil {
		t.Fatal(err)
	}
	defer res.Close()
	if n, err := res.Poll(); n != 0 || err != nil {
		t.Fatalf("first poll announced history: %d %v", n, err)
	}
	add(2, hex.EncodeToString(ka.Public), "replayname", 12345, 1, 20000)
	add(3, "unknown", "bob", 13001, 0, -1)
	if n, err := res.Poll(); n != 2 || err != nil {
		t.Fatalf("poll: %d %v", n, err)
	}
	read := func() (string, string, int64, string, uint64, uint64, uint64) {
		m := a.expect(MsgResult)
		return m.r.str(64), m.r.str(64), m.r.s(), m.r.str(16), m.r.u(), m.r.u(), m.r.u()
	}
	if name, mapname, mode, kind, ms, record, prev := read(); name != "alice" || mapname != "forge" || mode != 17 || kind != "flagrun" || ms != 12345 || record != 1 || prev != 20001 {
		t.Fatalf("record: %q %q %d %q %d %d %d", name, mapname, mode, kind, ms, record, prev)
	}
	if name, _, _, _, ms, record, prev := read(); name != "bob" || ms != 13001 || record != 0 || prev != 0 {
		t.Fatalf("pb: %q %d %d %d", name, ms, record, prev)
	}

	// a restarted hub goes on after the last event it announced
	res2, err := f.h.OpenResults(wdb)
	if err != nil {
		t.Fatal(err)
	}
	defer res2.Close()
	add(4, "unknown", "bob", 12000, 1, 12345)
	if n, err := res2.Poll(); n != 1 || err != nil {
		t.Fatalf("after a restart: %d %v", n, err)
	}
}

func (c *client) view(id uint64, mapname string) {
	var w writer
	w.u(id)
	w.str(mapname)
	w.s(17)
	w.str("flagrun")
	c.send(MsgView, w.b)
}

func (c *client) viewData(id uint64, off int, b []byte) {
	var w writer
	w.u(id)
	w.u(uint64(off))
	w.bytes(b)
	c.send(MsgViewData, w.b)
}

func TestSpectate(t *testing.T) {
	f := newFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	part1, part2 := bytes.Repeat([]byte{1}, 40000), []byte("next segment")
	a.view(1, "forge")
	a.viewData(1, 0, part1)
	a.chat(ChatGlobal, "sync")
	a.expectChat()

	// a spectator arriving mid-view gets the view so far, then the rest as it comes
	var w writer
	w.u(a.id)
	b.send(MsgSpectate, w.b)
	m := b.expect(MsgSpecRun)
	if id, view, mapname, mode, kind, chained := m.r.u(), m.r.u(), m.r.str(64), m.r.s(), m.r.str(16), m.r.u(); id != a.id || view != 1 || mapname != "forge" || mode != 17 || kind != "flagrun" || chained != 0 {
		t.Fatalf("specrun %d %d %q %d %q %d", id, view, mapname, mode, kind, chained)
	}
	var got []byte
	collect := func(view uint64, upto int) {
		t.Helper()
		for len(got) < upto {
			m := b.expect(MsgSpecData)
			v, off := m.r.u(), m.r.u()
			if v != view || int(off) != len(got) {
				t.Fatalf("specdata view %d offset %d, have %d", v, off, len(got))
			}
			got = append(got, m.r.b...)
		}
	}
	collect(1, len(part1))
	a.viewData(1, len(part1), part2)
	collect(1, len(part1)+len(part2))
	if !bytes.Equal(got, append(append([]byte(nil), part1...), part2...)) {
		t.Fatal("view bytes differ")
	}
	// a piece at the wrong offset is dropped
	a.viewData(1, 5, []byte("stray"))
	if _, ok := b.next(MsgSpecData, 200*time.Millisecond); ok {
		t.Fatal("a piece at the wrong offset was passed on")
	}

	// a new view (a load, a new map) starts over
	a.view(2, "forge")
	m = b.expect(MsgSpecRun)
	if _, view := m.r.u(), m.r.u(); view != 2 {
		t.Fatalf("new view %d", view)
	}
	got = nil
	a.viewData(2, 0, []byte("from a state"))
	collect(2, len("from a state"))

	a.conn.Close()
	m = b.expect(MsgSpecEnd)
	if id, why := m.r.u(), m.r.str(100); id != a.id || why != "alice left" {
		t.Fatalf("specend %d %q", id, why)
	}
}

func TestViewLimit(t *testing.T) {
	f := newFixture(t)
	f.h.maxView = 64
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	var w writer
	w.u(a.id)
	b.send(MsgSpectate, w.b)
	a.view(1, "forge")
	b.expect(MsgSpecRun)
	a.viewData(1, 0, bytes.Repeat([]byte{2}, 50))
	b.expect(MsgSpecData)
	a.viewData(1, 50, bytes.Repeat([]byte{2}, 50))
	if _, ok := b.next(MsgSpecData, 200*time.Millisecond); ok {
		t.Fatal("a view over the limit was passed on")
	}
}

// waitLobby reads LOBBY messages until one matches.
func (c *client) waitLobby(ok func(lobbyinfo) bool) lobbyinfo {
	c.t.Helper()
	for {
		if l := c.expectLobby(); ok(l) {
			return l
		}
	}
}

func TestLobbySpectators(t *testing.T) {
	f := newFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	a.mapmsg(MsgLobbyCreate, "forge", 17)
	la := b.expectLobby()
	b.mapmsg(MsgLobbyCreate, "nadefly", 4)
	lb := a.waitLobby(func(l lobbyinfo) bool { return l.id != la.id })

	// spectating alice takes bob out of his lobby and into hers as a spectator
	var w writer
	w.u(a.id)
	b.send(MsgSpectate, w.b)
	if m := a.expect(MsgLobbyGone); m.r.u() != lb.id {
		t.Fatal("bob's own lobby wasn't closed")
	}
	l := a.waitLobby(func(l lobbyinfo) bool { return l.id == la.id })
	if len(l.members) != 1 || len(l.specs) != 1 || l.specs[0] != b.id || l.watched[0] != a.id {
		t.Fatalf("watched lobby %+v", l)
	}

	// spectators hear and talk in the lobby's chat, and see its finishes
	b.chat(ChatLobby, "nice run")
	if got := a.expectChat(); got.scope != ChatLobby || got.text != "nice run" {
		t.Fatalf("alice got %+v", got)
	}
	b.expectChat()
	w = writer{}
	w.str("forge")
	w.s(17)
	w.str("flagrun")
	w.u(12345)
	a.send(MsgFinish, w.b)
	b.expect(MsgFinished)

	// the spectators move along when alice opens another lobby
	a.mapmsg(MsgLobbyCreate, "ot", 17)
	l = b.waitLobby(func(l lobbyinfo) bool { return l.mapname == "ot" && len(l.specs) == 1 })
	if l.specs[0] != b.id || l.host != a.id {
		t.Fatalf("moved lobby %+v", l)
	}

	// leaving the lobby while spectating stops spectating too
	b.send(MsgLobbyLeave, nil)
	if m := b.expect(MsgSpecEnd); m.r.u() != a.id {
		t.Fatal("specend for another player")
	}
	a.waitLobby(func(l lobbyinfo) bool { return len(l.specs) == 0 })
	f.h.mu.Lock()
	still := f.h.players[b.id].spec != nil
	f.h.mu.Unlock()
	if still {
		t.Fatal("still spectating after leaving the lobby")
	}

	// stopping leaves the lobby
	w = writer{}
	w.u(a.id)
	b.send(MsgSpectate, w.b)
	a.waitLobby(func(l lobbyinfo) bool { return len(l.specs) == 1 })
	w = writer{}
	w.u(0)
	b.send(MsgSpectate, w.b)
	l = a.waitLobby(func(l lobbyinfo) bool { return len(l.specs) == 0 })
	if len(l.members) != 1 {
		t.Fatalf("after stopping %+v", l)
	}
	b.chat(ChatLobby, "anyone?")
	b.expectNotice("aren't in a lobby")

	// opening or joining a lobby while spectating ends the spectating, and the spectator hears of it
	w = writer{}
	w.u(a.id)
	b.send(MsgSpectate, w.b)
	a.waitLobby(func(l lobbyinfo) bool { return len(l.specs) == 1 })
	b.mapmsg(MsgLobbyCreate, "nadefly", 4)
	if m := b.expect(MsgSpecEnd); m.r.u() != a.id {
		t.Fatal("no specend on opening a lobby")
	}
	w = writer{}
	w.u(a.id)
	b.send(MsgSpectate, w.b)
	l = a.waitLobby(func(l lobbyinfo) bool { return len(l.specs) == 1 })
	w = writer{}
	w.u(l.id)
	b.send(MsgLobbyJoin, w.b)
	if m := b.expect(MsgSpecEnd); m.r.u() != a.id {
		t.Fatal("no specend on joining a lobby")
	}
	l = a.waitLobby(func(l lobbyinfo) bool { return len(l.members) == 2 && len(l.specs) == 0 })
}

type statinfo struct {
	id, running, ms, best, pb uint64
}

// expectStat reads LOBBYSTAT messages until one for that player.
func (c *client) expectStat(id uint64) statinfo {
	c.t.Helper()
	for {
		m := c.expect(MsgLobbyStat)
		s := statinfo{m.r.u(), m.r.u(), m.r.u(), m.r.u(), m.r.u()}
		if err := m.r.done(); err != nil {
			c.t.Fatal(err)
		}
		if s.id == id {
			return s
		}
	}
}

func TestLobbyStats(t *testing.T) {
	f := newFixture(t)
	wdb := filepath.Join(t.TempDir(), "witness.db")
	w, err := sqlite.Create(wdb)
	if err != nil {
		t.Fatal(err)
	}
	defer w.Close()
	for _, q := range []string{
		"CREATE TABLE events(id INTEGER PRIMARY KEY, run INTEGER UNIQUE, installpub TEXT, player TEXT, map TEXT, runkind TEXT, mode INTEGER, runtimems INTEGER, record INTEGER, previous INTEGER, created INTEGER)",
		"CREATE TABLE sessions(id INTEGER PRIMARY KEY, installkey TEXT, installpub TEXT)",
		"CREATE TABLE bests(map TEXT, runkind TEXT, mode INTEGER, installkey TEXT, runtimems INTEGER, run INTEGER, achieved INTEGER)",
	} {
		if _, err := w.Exec(q); err != nil {
			t.Fatal(err)
		}
	}
	ka := newKey()
	pub := hex.EncodeToString(ka.Public)
	if _, err := w.Exec("INSERT INTO sessions(installkey, installpub) VALUES('ik', ?)", pub); err != nil {
		t.Fatal(err)
	}
	if _, err := w.Exec("INSERT INTO bests VALUES('forge', 'flagrun', 17, 'ik', 15000, 1, 0)"); err != nil {
		t.Fatal(err)
	}
	res, err := f.h.OpenResults(wdb)
	if err != nil {
		t.Fatal(err)
	}
	defer res.Close()
	res.Poll()

	a := f.connect(ka, "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	a.mapmsg(MsgLobbyCreate, "forge", 17)
	if s := a.expectStat(a.id); s.pb != 15001 || s.best != 0 {
		t.Fatalf("on create %+v", s)
	}
	var rt writer
	rt.u(1)
	rt.u(4200)
	a.send(MsgRunTime, rt.b)
	if s := a.expectStat(a.id); s.running != 1 || s.ms != 4200 {
		t.Fatalf("run time %+v", s)
	}

	// players outside the lobby see the numbers too, and so does one connecting later
	l := b.expectLobby()
	if s := b.expectStat(a.id); s.pb != 15001 || s.running != 0 {
		t.Fatalf("outside the lobby, on create %+v", s)
	}
	if s := b.expectStat(a.id); s.running != 1 || s.ms != 4200 {
		t.Fatalf("outside the lobby, run time %+v", s)
	}
	late := f.connect(newKey(), "3.3.3.3", "carol")
	if s := late.expectStat(a.id); s.running != 1 || s.ms != 4200 || s.pb != 15001 {
		t.Fatalf("connecting later saw %+v", s)
	}

	// a joiner gets everyone's numbers
	var jw writer
	jw.u(l.id)
	b.send(MsgLobbyJoin, jw.b)
	if s := b.expectStat(a.id); s.running != 1 || s.ms != 4200 || s.pb != 15001 {
		t.Fatalf("joiner saw %+v", s)
	}
	if s := a.expectStat(b.id); s.pb != 0 {
		t.Fatalf("bob's %+v", s)
	}

	finish := func(ms uint64) {
		var fw writer
		fw.str("forge")
		fw.s(17)
		fw.str("flagrun")
		fw.u(ms)
		a.send(MsgFinish, fw.b)
	}
	finish(14000)
	if s := b.expectStat(a.id); s.best != 14001 {
		t.Fatalf("lobby best %+v", s)
	}
	finish(14500)
	finish(13000)
	if s := b.expectStat(a.id); s.best != 13001 {
		t.Fatalf("a slower finish changed the best, or a faster one didn't: %+v", s)
	}

	// a witnessed PB on the lobby's map
	if _, err := w.Exec("INSERT INTO events(run, installpub, player, map, runkind, mode, runtimems, record, previous, created) VALUES(9, ?, 'alice', 'forge', 'flagrun', 17, 13000, 0, 15000, 0)", pub); err != nil {
		t.Fatal(err)
	}
	if n, err := res.Poll(); n != 1 || err != nil {
		t.Fatalf("poll %d %v", n, err)
	}
	if s := b.expectStat(a.id); s.pb != 13001 {
		t.Fatalf("pb after the result %+v", s)
	}

	// a new map starts the lobby bests over
	a.mapmsg(MsgLobbyMap, "nadefly", 17)
	if s := b.expectStat(a.id); s.best != 0 || s.pb != 0 {
		t.Fatalf("after the map change %+v", s)
	}
}

// The board summary lists every board with its record, the asker's rank and its legacy record,
// boards with only a legacy record too.
func TestBoardSummary(t *testing.T) {
	f := newFixture(t)
	dir := t.TempDir()
	wpath := filepath.Join(dir, "witness.db")
	w, err := sqlite.Create(wpath)
	if err != nil {
		t.Fatal(err)
	}
	defer w.Close()
	ka := newKey()
	for _, q := range []string{
		"CREATE TABLE sessions(id INTEGER PRIMARY KEY, installkey TEXT, installpub TEXT)",
		"CREATE TABLE runs(id INTEGER PRIMARY KEY, installkey TEXT, map TEXT, player TEXT, runkind TEXT, mode INTEGER, runtimems INTEGER, verdict TEXT, judged INTEGER)",
	} {
		if _, err := w.Exec(q); err != nil {
			t.Fatal(err)
		}
	}
	w.Exec("INSERT INTO sessions(installkey, installpub) VALUES('wa', ?)", hex.EncodeToString(ka.Public))
	w.Exec("INSERT INTO runs(installkey, map, player, runkind, mode, runtimems, verdict, judged) VALUES('kb', 'forge', 'bob', 'flagrun', 17, 9000, 'valid', 1)")
	w.Exec("INSERT INTO runs(installkey, map, player, runkind, mode, runtimems, verdict, judged) VALUES('wa', 'forge', 'alice', 'flagrun', 17, 9500, 'valid', 1)")
	w.Exec("INSERT INTO runs(installkey, map, player, runkind, mode, runtimems, verdict, judged) VALUES('wa', 'bklyn', 'alice', 'flagrun', 11, 7000, 'valid', 1)")
	store, err := board.Open(wpath, "", filepath.Join(dir, "site.db"), time.Minute)
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()
	store.SetLegacy(board.Legacy{Key: board.Key{Map: "bklyn", Kind: "flagrun", Mode: 11}, Player: "Buck", MS: 7220, Source: "Flagrun-Demos"})
	store.SetLegacy(board.Legacy{Key: board.Key{Map: "tempest", Kind: "flagrun", Mode: 11}, Player: "Buck", MS: 9000, Source: "Flagrun-Demos"})
	f.h.SetBoards(store)

	a := f.connect(ka, "1.1.1.1", "alice")
	a.send(MsgBoardSummary, nil)
	m := a.expect(MsgBoardSummaryData)
	got := map[string][3]uint64{}
	for n := m.r.u(); n > 0; n-- {
		k := fmt.Sprintf("%s %s %d", m.r.str(64), m.r.str(16), m.r.s())
		got[k] = [3]uint64{m.r.u(), m.r.u(), m.r.u()}
	}
	if err := m.r.done(); err != nil {
		t.Fatal(err)
	}
	want := map[string][3]uint64{
		"forge flagrun 17":   {9000, 2, 0},
		"bklyn flagrun 11":   {7000, 1, 7220},
		"tempest flagrun 11": {0, 0, 9000},
	}
	if len(got) != len(want) {
		t.Fatalf("got %v, want %v", got, want)
	}
	for k, v := range want {
		if got[k] != v {
			t.Fatalf("%s: got %v, want %v (record, rank, legacy)", k, got[k], v)
		}
	}
}

func TestBoardRequest(t *testing.T) {
	f := newFixture(t)
	dir := t.TempDir()
	wpath := filepath.Join(dir, "witness.db")
	w, err := sqlite.Create(wpath)
	if err != nil {
		t.Fatal(err)
	}
	defer w.Close()
	ka := newKey()
	for _, q := range []string{
		"CREATE TABLE sessions(id INTEGER PRIMARY KEY, installkey TEXT, installpub TEXT)",
		"CREATE TABLE runs(id INTEGER PRIMARY KEY, installkey TEXT, map TEXT, player TEXT, runkind TEXT, mode INTEGER, runtimems INTEGER, verdict TEXT, judged INTEGER)",
	} {
		if _, err := w.Exec(q); err != nil {
			t.Fatal(err)
		}
	}
	w.Exec("INSERT INTO sessions(installkey, installpub) VALUES('wa', ?)", hex.EncodeToString(ka.Public))
	for i := 0; i < 12; i++ {
		w.Exec("INSERT INTO runs(installkey, map, player, runkind, mode, runtimems, verdict, judged) VALUES(?, 'forge', ?, 'flagrun', 17, ?, 'valid', 1)", fmt.Sprintf("k%d", i), fmt.Sprintf("p%d", i), 9000+i*100)
	}
	w.Exec("INSERT INTO runs(installkey, map, player, runkind, mode, runtimems, verdict, judged) VALUES('wa', 'forge', 'alice', 'flagrun', 17, 9950, 'valid', 1)")
	store, err := board.Open(wpath, "", filepath.Join(dir, "site.db"), time.Minute)
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()

	a := f.connect(ka, "1.1.1.1", "alice")
	ask := func(mapname string) msg {
		var q writer
		q.str(mapname)
		q.s(17)
		q.str("flagrun")
		a.send(MsgBoard, q.b)
		return a.expect(MsgBoardRows)
	}
	// a hub without the boards answers with an empty board
	if m := ask("forge"); m.r.str(64) != "forge" || m.r.s() != 17 || m.r.str(16) != "flagrun" || m.r.u() != 0 {
		t.Fatal("no boards: not an empty reply")
	}
	f.h.SetBoards(store)
	m := ask("forge")
	m.r.str(64)
	m.r.s()
	m.r.str(16)
	n := m.r.u()
	var first string
	var firstms uint64
	for i := uint64(0); i < n; i++ {
		rank, name, ms := m.r.u(), m.r.str(64), m.r.u()
		if i == 0 {
			first, firstms = name, ms
		}
		if rank != i+1 {
			t.Fatalf("row %d has rank %d", i, rank)
		}
	}
	rank, ms := m.r.u(), m.r.u()
	for i := uint64(0); i < n; i++ {
		if run := m.r.u(); run != i+1 {
			t.Fatalf("row %d has run %d", i, run)
		}
	}
	if m.r.u() != 0 {
		t.Fatal("a legacy record on a board without one")
	}
	if err := m.r.done(); err != nil {
		t.Fatal(err)
	}
	if n != BoardRows || first != "p0" || firstms != 9000 || rank != 11 || ms != 9950 {
		t.Fatalf("board: %d rows, #1 %s %d, mine %d %d", n, first, firstms, rank, ms)
	}
}

// A board's legacy record comes after its rows, also on a board without witnessed runs, with
// the legacy files the hub has for it.
// Board requests sent while another is being answered are answered after it: the map browser's
// summary right after connecting must not swallow a map page's board.
func TestBoardRequestsQueue(t *testing.T) {
	f := newFixture(t)
	dir := t.TempDir()
	wpath := filepath.Join(dir, "witness.db")
	w, err := sqlite.Create(wpath)
	if err != nil {
		t.Fatal(err)
	}
	defer w.Close()
	for _, q := range []string{
		"CREATE TABLE sessions(id INTEGER PRIMARY KEY, installkey TEXT, installpub TEXT)",
		"CREATE TABLE runs(id INTEGER PRIMARY KEY, installkey TEXT, map TEXT, player TEXT, runkind TEXT, mode INTEGER, runtimems INTEGER, verdict TEXT, judged INTEGER)",
	} {
		if _, err := w.Exec(q); err != nil {
			t.Fatal(err)
		}
	}
	for _, m := range []string{"forge", "bklyn", "tempest"} {
		w.Exec("INSERT INTO runs(installkey, map, player, runkind, mode, runtimems, verdict, judged) VALUES('kb', ?, 'bob', 'flagrun', 17, 9000, 'valid', 1)", m)
	}
	store, err := board.Open(wpath, "", filepath.Join(dir, "site.db"), time.Minute)
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()
	f.h.SetBoards(store)

	a := f.connect(newKey(), "1.1.1.1", "alice")
	a.send(MsgBoardSummary, nil)
	for _, m := range []string{"forge", "bklyn", "tempest"} {
		var q writer
		q.str(m)
		q.s(17)
		q.str("flagrun")
		a.send(MsgBoard, q.b)
	}
	a.expect(MsgBoardSummaryData)
	// the newest board asked for while busy is the one answered
	got := []string{}
	for {
		m, ok := a.next(MsgBoardRows, 500*time.Millisecond)
		if !ok {
			break
		}
		got = append(got, m.r.str(64))
	}
	if len(got) == 0 || got[len(got)-1] != "tempest" {
		t.Fatalf("boards answered %v, want the last to be tempest", got)
	}
}

func TestBoardLegacy(t *testing.T) {
	f := newFixture(t)
	dir := t.TempDir()
	f.h.cfg.Legacy = dir
	if err := os.WriteFile(filepath.Join(dir, "forge-17.sbg"), []byte("ghost"), 0o644); err != nil {
		t.Fatal(err)
	}
	wpath := filepath.Join(dir, "witness.db")
	w, err := sqlite.Create(wpath)
	if err != nil {
		t.Fatal(err)
	}
	defer w.Close()
	for _, q := range []string{
		"CREATE TABLE sessions(id INTEGER PRIMARY KEY, installkey TEXT, installpub TEXT)",
		"CREATE TABLE runs(id INTEGER PRIMARY KEY, installkey TEXT, map TEXT, player TEXT, runkind TEXT, mode INTEGER, runtimems INTEGER, verdict TEXT, judged INTEGER)",
	} {
		if _, err := w.Exec(q); err != nil {
			t.Fatal(err)
		}
	}
	store, err := board.Open(wpath, "", filepath.Join(dir, "site.db"), time.Minute)
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()
	if err := store.SetLegacy(board.Legacy{Key: board.Key{Map: "forge", Kind: "flagrun", Mode: 17}, Player: "Dino", MS: 5912, Source: "flagruns.com"}); err != nil {
		t.Fatal(err)
	}
	f.h.SetBoards(store)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	var q writer
	q.str("forge")
	q.s(17)
	q.str("flagrun")
	a.send(MsgBoard, q.b)
	m := a.expect(MsgBoardRows)
	m.r.str(64)
	m.r.s()
	m.r.str(16)
	if n, rank, ms := m.r.u(), m.r.u(), m.r.u(); n != 0 || rank != 0 || ms != 0 {
		t.Fatalf("rows %d, mine %d %d", n, rank, ms)
	}
	if has, name, ms, src := m.r.u(), m.r.str(64), m.r.u(), m.r.str(64); has != 1 || name != "Dino" || ms != 5912 || src != "flagruns.com" {
		t.Fatalf("legacy %d %q %d %q", has, name, ms, src)
	}
	if files := m.r.u(); files != 1<<LegacyGhost {
		t.Fatalf("legacy files %b, want the ghost only", files)
	}
	if lagrun := m.r.u(); lagrun != 0 {
		t.Fatalf("lagrun %d on an unmarked record", lagrun)
	}
	if err := m.r.done(); err != nil {
		t.Fatal(err)
	}
	if err := store.SetLegacyLagrun(board.Key{Map: "forge", Kind: "flagrun", Mode: 17}, true); err != nil {
		t.Fatal(err)
	}
	a.send(MsgBoard, q.b)
	m = a.expect(MsgBoardRows)
	m.r.str(64)
	m.r.s()
	m.r.str(16)
	m.r.u()
	m.r.u()
	m.r.u()
	m.r.u()
	m.r.str(64)
	m.r.u()
	m.r.str(64)
	m.r.u()
	if lagrun := m.r.u(); lagrun != 1 {
		t.Fatalf("lagrun %d on a marked record", lagrun)
	}
}

// A legacy file arrives in pieces; one the hub doesn't have, or a name that isn't a map's, gets
// an empty piece.
func TestLegacyRequest(t *testing.T) {
	f := newFixture(t)
	dir := t.TempDir()
	f.h.cfg.Legacy = dir
	want := bytes.Repeat([]byte("ghost!"), 10000) // more than one piece
	if err := os.WriteFile(filepath.Join(dir, "forge-17.sbg"), want, 0o644); err != nil {
		t.Fatal(err)
	}
	a := f.connect(newKey(), "1.1.1.1", "alice")
	ask := func(mapname, kind string, what uint64) {
		var q writer
		q.str(mapname)
		q.s(17)
		q.str(kind)
		q.u(what)
		a.send(MsgLegacy, q.b)
	}
	piece := func() (string, uint64, uint64, uint64, []byte) {
		m := a.expect(MsgLegacyData)
		mapname, _, _ := m.r.str(64), m.r.s(), m.r.str(16)
		what, size, off := m.r.u(), m.r.u(), m.r.u()
		return mapname, what, size, off, m.r.b
	}
	ask("forge", "flagrun", LegacyGhost)
	var got []byte
	for len(got) < len(want) {
		mapname, what, size, off, b := piece()
		if mapname != "forge" || what != LegacyGhost || size != uint64(len(want)) || off != uint64(len(got)) {
			t.Fatalf("piece: %s %d size %d offset %d after %d bytes", mapname, what, size, off, len(got))
		}
		got = append(got, b...)
	}
	if !bytes.Equal(got, want) {
		t.Fatal("the ghost arrived changed")
	}
	for _, q := range []struct {
		mapname, kind string
		what          uint64
	}{{"forge", "flagrun", LegacyDemo}, {"forge", "race", LegacyGhost}, {"../" + filepath.Base(dir), "flagrun", LegacyGhost}, {"forge", "flagrun", 7}} {
		ask(q.mapname, q.kind, q.what)
		a.expectNotice("no legacy files")
		if _, _, size, _, _ := piece(); size != 0 {
			t.Fatalf("%+v: %d bytes", q, size)
		}
	}
}

// A run on a board can be downloaded in pieces; one that isn't on a board is refused.
func TestReplayRequest(t *testing.T) {
	f := newFixture(t)
	dir := t.TempDir()
	wpath := filepath.Join(dir, "witness.db")
	w, err := sqlite.Create(wpath)
	if err != nil {
		t.Fatal(err)
	}
	defer w.Close()
	for _, q := range []string{
		"CREATE TABLE sessions(id INTEGER PRIMARY KEY, installkey TEXT, installpub TEXT)",
		"CREATE TABLE runs(id INTEGER PRIMARY KEY, installkey TEXT, map TEXT, player TEXT, runkind TEXT, mode INTEGER, runtimems INTEGER, verdict TEXT, judged INTEGER, file TEXT)",
	} {
		if _, err := w.Exec(q); err != nil {
			t.Fatal(err)
		}
	}
	file := filepath.Join(dir, "1.sbr")
	want := bytes.Repeat([]byte("replay!"), 10000) // more than two chunks
	if err := os.WriteFile(file, want, 0o644); err != nil {
		t.Fatal(err)
	}
	w.Exec("INSERT INTO runs(installkey, map, player, runkind, mode, runtimems, verdict, judged, file) VALUES('k0', 'forge', 'bob', 'flagrun', 17, 9000, 'valid', 1, ?)", file)
	w.Exec("INSERT INTO runs(installkey, map, player, runkind, mode, runtimems, verdict, judged, file) VALUES('k1', 'forge', 'eve', 'flagrun', 17, 8000, 'invalid', 1, ?)", file)
	store, err := board.Open(wpath, "", filepath.Join(dir, "site.db"), time.Minute)
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()
	f.h.SetBoards(store)

	a := f.connect(newKey(), "1.1.1.1", "alice")
	ask := func(run uint64) {
		var q writer
		q.u(run)
		a.send(MsgReplay, q.b)
	}
	ask(1)
	var got []byte
	for len(got) < len(want) {
		m := a.expect(MsgReplayData)
		run, size, off := m.r.u(), m.r.u(), m.r.u()
		if run != 1 || size != uint64(len(want)) || off != uint64(len(got)) {
			t.Fatalf("piece: run %d size %d offset %d after %d bytes", run, size, off, len(got))
		}
		got = append(got, m.r.b...)
	}
	if !bytes.Equal(got, want) {
		t.Fatal("the replay arrived changed")
	}
	ask(2)
	a.expectNotice("not on a board")
	if m := a.expect(MsgReplayData); m.r.u() != 2 || m.r.u() != 0 {
		t.Fatal("a refusal is not an empty piece")
	}

	// within its kind's publish delay a replay is refused with the time it becomes public
	w.Exec("INSERT INTO runs(installkey, map, player, runkind, mode, runtimems, verdict, judged, file) VALUES('k2', 'forge', 'carl', 'flagrun', 17, 9500, 'valid', ?, ?)", time.Now().UnixMilli(), file)
	if err := store.SetReplayDelay("flagrun", 48); err != nil {
		t.Fatal(err)
	}
	store.Refresh()
	ask(3)
	a.expectNotice("public in 1d 23h")
	if m := a.expect(MsgReplayData); m.r.u() != 3 || m.r.u() != 0 {
		t.Fatal("a locked replay's refusal is not an empty piece")
	}
}

// A result makes the boards rebuild, so the board a client asks for after hearing of it
// already has the new run, however recently the boards were built.
func TestResultRefreshesBoard(t *testing.T) {
	f := newFixture(t)
	dir := t.TempDir()
	wpath := filepath.Join(dir, "witness.db")
	w, err := sqlite.Create(wpath)
	if err != nil {
		t.Fatal(err)
	}
	defer w.Close()
	for _, q := range []string{
		"CREATE TABLE sessions(id INTEGER PRIMARY KEY, installkey TEXT, installpub TEXT)",
		"CREATE TABLE runs(id INTEGER PRIMARY KEY, installkey TEXT, map TEXT, player TEXT, runkind TEXT, mode INTEGER, runtimems INTEGER, verdict TEXT, judged INTEGER)",
		"CREATE TABLE events(id INTEGER PRIMARY KEY, run INTEGER UNIQUE, installpub TEXT, player TEXT, map TEXT, runkind TEXT, mode INTEGER, runtimems INTEGER, record INTEGER, previous INTEGER, created INTEGER)",
	} {
		if _, err := w.Exec(q); err != nil {
			t.Fatal(err)
		}
	}
	w.Exec("INSERT INTO runs(installkey, map, player, runkind, mode, runtimems, verdict, judged) VALUES('k0', 'forge', 'bob', 'flagrun', 17, 9000, 'valid', 1)")
	store, err := board.Open(wpath, "", filepath.Join(dir, "site.db"), time.Hour)
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()
	f.h.SetBoards(store)
	res, err := f.h.OpenResults(wpath)
	if err != nil {
		t.Fatal(err)
	}
	defer res.Close()
	res.Poll()

	a := f.connect(newKey(), "1.1.1.1", "alice")
	first := func() (string, uint64) {
		var q writer
		q.str("forge")
		q.s(17)
		q.str("flagrun")
		a.send(MsgBoard, q.b)
		m := a.expect(MsgBoardRows)
		m.r.str(64)
		m.r.s()
		m.r.str(16)
		if m.r.u() == 0 {
			return "", 0
		}
		m.r.u()
		return m.r.str(64), m.r.u()
	}
	if name, ms := first(); name != "bob" || ms != 9000 {
		t.Fatalf("before: #1 %q %d", name, ms)
	}
	w.Exec("INSERT INTO runs(installkey, map, player, runkind, mode, runtimems, verdict, judged) VALUES('k1', 'forge', 'carol', 'flagrun', 17, 8000, 'valid', 1)")
	w.Exec("INSERT INTO events(run, installpub, player, map, runkind, mode, runtimems, record, previous, created) VALUES(2, 'k1pub', 'carol', 'forge', 'flagrun', 17, 8000, 1, 9000, 0)")
	if n, err := res.Poll(); n != 1 || err != nil {
		t.Fatalf("poll: %d %v", n, err)
	}
	a.expect(MsgResult)
	if name, ms := first(); name != "carol" || ms != 8000 {
		t.Fatalf("after the record: #1 %q %d", name, ms)
	}
}

// A result says whose record it took, the player's place, and the legacy record the first
// time a witnessed time goes under it.
func TestResultExtras(t *testing.T) {
	f := newFixture(t)
	dir := t.TempDir()
	wpath := filepath.Join(dir, "witness.db")
	w, err := sqlite.Create(wpath)
	if err != nil {
		t.Fatal(err)
	}
	defer w.Close()
	for _, q := range []string{
		"CREATE TABLE sessions(id INTEGER PRIMARY KEY, installkey TEXT, installpub TEXT)",
		"CREATE TABLE runs(id INTEGER PRIMARY KEY, installkey TEXT, map TEXT, player TEXT, runkind TEXT, mode INTEGER, runtimems INTEGER, verdict TEXT, judged INTEGER)",
		"CREATE TABLE events(id INTEGER PRIMARY KEY, run INTEGER UNIQUE, installpub TEXT, player TEXT, map TEXT, runkind TEXT, mode INTEGER, runtimems INTEGER, record INTEGER, previous INTEGER, created INTEGER)",
		"INSERT INTO sessions(installkey, installpub) VALUES('k0', 'k0pub'), ('k1', 'k1pub')",
		"INSERT INTO runs(installkey, map, player, runkind, mode, runtimems, verdict, judged) VALUES('k0', 'forge', 'bob', 'flagrun', 17, 9000, 'valid', 1)",
	} {
		if _, err := w.Exec(q); err != nil {
			t.Fatal(err)
		}
	}
	store, err := board.Open(wpath, "", filepath.Join(dir, "site.db"), time.Hour)
	if err != nil {
		t.Fatal(err)
	}
	defer store.Close()
	if err := store.SetLegacy(board.Legacy{Key: board.Key{Map: "forge", Kind: "flagrun", Mode: 17}, Player: "Dino", MS: 8500, Source: "flagruns.com", Lagrun: true}); err != nil {
		t.Fatal(err)
	}
	f.h.SetBoards(store)
	res, err := f.h.OpenResults(wpath)
	if err != nil {
		t.Fatal(err)
	}
	defer res.Close()
	res.Poll()
	a := f.connect(newKey(), "1.1.1.1", "alice")
	var lagrun uint64
	result := func(run, ms, previous int) (string, uint64, bool, string, uint64, string) {
		t.Helper()
		w.Exec("INSERT INTO runs(installkey, map, player, runkind, mode, runtimems, verdict, judged) VALUES('k1', 'forge', 'carol', 'flagrun', 17, ?, 'valid', 1)", ms)
		w.Exec("INSERT INTO events(run, installpub, player, map, runkind, mode, runtimems, record, previous, created) VALUES(?, 'k1pub', 'carol', 'forge', 'flagrun', 17, ?, 1, ?, 0)", run, ms, previous)
		if n, err := res.Poll(); n != 1 || err != nil {
			t.Fatalf("poll: %d %v", n, err)
		}
		m := a.expect(MsgResult)
		m.r.str(64)
		m.r.str(64)
		m.r.s()
		m.r.str(16)
		m.r.u()
		m.r.u()
		m.r.u()
		prev, rank, legacy := m.r.str(64), m.r.u(), m.r.u() == 1
		var lname, lsrc string
		var lms uint64
		if legacy {
			lname, lms, lsrc, lagrun = m.r.str(64), m.r.u(), m.r.str(64), m.r.u()
		}
		if err := m.r.done(); err != nil {
			t.Fatal(err)
		}
		return prev, rank, legacy, lname, lms, lsrc
	}
	if prev, rank, legacy, lname, lms, lsrc := result(2, 8000, 9000); prev != "bob" || rank != 1 || !legacy || lname != "Dino" || lms != 8500 || lsrc != "flagruns.com" || lagrun != 1 {
		t.Fatalf("first under the legacy record: prev %q rank %d legacy %v %q %d %q lagrun %d", prev, rank, legacy, lname, lms, lsrc, lagrun)
	}
	if prev, rank, legacy, _, _, _ := result(3, 7900, 8000); prev != "carol" || rank != 1 || legacy {
		t.Fatalf("improving it: prev %q rank %d legacy %v", prev, rank, legacy)
	}
}

// The newest client release reaches players online when it changes, and later ones as they join.
func TestRelease(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(rw http.ResponseWriter, r *http.Request) {
		fmt.Fprint(rw, `{"tag_name": "v0.3.11", "html_url": "https://example.com/v0.3.11", "name": "speedbraten v0.3.11"}`)
	}))
	defer srv.Close()
	tag, page, err := LatestRelease(srv.Client(), srv.URL)
	if err != nil || tag != "v0.3.11" || page != "https://example.com/v0.3.11" {
		t.Fatalf("latest release %q %q %v", tag, page, err)
	}

	f := newFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	f.h.SetRelease(tag, page)
	if m := a.expect(MsgRelease); m.r.str(64) != "v0.3.11" || m.r.str(256) != page || m.r.done() != nil {
		t.Fatal("alice didn't hear of the release")
	}
	f.h.SetRelease(tag, page)
	if _, ok := a.next(MsgRelease, 100*time.Millisecond); ok {
		t.Fatal("the same release was sent again")
	}
	b := f.connect(newKey(), "2.2.2.2", "bob")
	if m := b.expect(MsgRelease); m.r.str(64) != "v0.3.11" {
		t.Fatal("bob didn't hear of the release on joining")
	}
}

// The hub writes the named players on it to hub.db's presence for the site, as they change.
func TestPresence(t *testing.T) {
	f := newFixture(t)
	read := func() (string, string) {
		rows, err := f.h.st.db.Query("SELECT players, names FROM presence WHERE id = 1")
		if err != nil || len(rows) != 1 {
			t.Fatalf("presence %v %v", rows, err)
		}
		return rows[0][0], rows[0][1]
	}
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	f.connect(newKey(), "3.3.3.3", "")
	f.h.PresenceTick()
	if n, names := read(); n != "2" || names != "alice, bob" {
		t.Fatalf("presence %s %q", n, names)
	}
	b.conn.Close()
	a.expect(MsgGone)
	f.h.PresenceTick()
	if n, names := read(); n != "1" || names != "alice" {
		t.Fatalf("presence after bob left: %s %q", n, names)
	}

	// what each one is doing, for the site's API
	a.status("forge", 17)
	a.mapmsg(MsgLobbyCreate, "forge", 17)
	a.expectLobby()
	var w writer
	w.u(AwayDND)
	a.send(MsgAway, w.b)
	for deadline := time.Now().Add(2 * time.Second); ; {
		f.h.mu.Lock()
		away := f.h.players[a.id].away
		f.h.mu.Unlock()
		if away == AwayDND {
			break
		}
		if time.Now().After(deadline) {
			t.Fatal("away never arrived")
		}
		time.Sleep(10 * time.Millisecond)
	}
	f.h.PresenceTick()
	rows, err := f.h.st.db.Query("SELECT detail FROM presence WHERE id = 1")
	if err != nil || len(rows) != 1 {
		t.Fatalf("detail %v %v", rows, err)
	}
	if want := `[{"name":"alice","state":"playing","map":"forge","mode":17,"kind":"flagrun","lobby":1,"host":"alice","spectating":"","away":"dnd"}]`; rows[0][0] != want {
		t.Fatalf("detail %s", rows[0][0])
	}
}

func (c *client) spectate(id uint64) {
	var w writer
	w.u(id)
	c.send(MsgSpectate, w.b)
}

// A spectator plays nothing for the lobby it watches: no position samples, no finishes.
func TestSpectatorQuiet(t *testing.T) {
	f := newFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	a.status("forge", 17)
	b.status("forge", 17)
	a.mapmsg(MsgLobbyCreate, "forge", 17)
	b.expectLobby()
	b.spectate(a.id)
	a.waitLobby(func(l lobbyinfo) bool { return len(l.specs) == 1 })
	var w writer
	for _, v := range []uint64{100, 200, 300, 4000, 5000, 9} {
		w.u(v)
	}
	b.send(MsgPos, w.b)
	if _, ok := a.next(MsgPosFrom, 200*time.Millisecond); ok {
		t.Fatal("a spectator's position reached the lobby")
	}
	w = writer{}
	w.str("forge")
	w.s(17)
	w.str("flagrun")
	w.u(12345)
	b.send(MsgFinish, w.b)
	if _, ok := a.next(MsgFinished, 200*time.Millisecond); ok {
		t.Fatal("a spectator's finish reached the lobby")
	}
}

// A player who stops playing ends its view: its spectators wait for the next one, and a new
// spectator isn't handed the old one.
func TestViewEnd(t *testing.T) {
	f := newFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	c := f.connect(newKey(), "3.3.3.3", "carol")
	a.view(1, "forge")
	a.viewData(1, 0, []byte("run"))
	b.spectate(a.id)
	b.expect(MsgSpecRun)
	b.expect(MsgSpecData)
	a.send(MsgViewEnd, nil)
	if m := b.expect(MsgSpecWait); m.r.u() != a.id {
		t.Fatal("specwait for another player")
	}
	c.spectate(a.id)
	if _, ok := c.next(MsgSpecRun, 200*time.Millisecond); ok {
		t.Fatal("a new spectator got the ended view")
	}
	a.view(2, "forge")
	for _, x := range []*client{b, c} {
		if m := x.expect(MsgSpecRun); m.r.u() != a.id || m.r.u() != 2 {
			t.Fatal("no new view after the wait")
		}
	}
}

// Spectating someone hands one's own spectators on as one's leaving would: no chains, no cycles.
func TestSpectateChain(t *testing.T) {
	f := newFixture(t)
	a := f.connect(newKey(), "1.1.1.1", "alice")
	b := f.connect(newKey(), "2.2.2.2", "bob")
	c := f.connect(newKey(), "3.3.3.3", "carol")
	b.spectate(a.id)
	a.spectate(c.id)
	if m := b.expect(MsgSpecEnd); m.r.u() != a.id || m.r.str(100) != "alice is spectating carol" {
		t.Fatal("bob wasn't told alice went on to spectate")
	}
	f.h.mu.Lock()
	bspec := f.h.players[b.id].spec
	f.h.mu.Unlock()
	if bspec != nil {
		t.Fatal("bob still spectates alice")
	}

	// carol, watched by alice, spectating alice: alice is let go first, so the two never watch each other
	c.spectate(a.id)
	if m := a.expect(MsgSpecEnd); m.r.u() != c.id {
		t.Fatal("alice wasn't let go")
	}
	f.h.mu.Lock()
	aspec, cspec := f.h.players[a.id].spec, f.h.players[c.id].spec
	f.h.mu.Unlock()
	if aspec != nil || cspec == nil || cspec.target.id != a.id {
		t.Fatal("a spectating cycle")
	}
}

// A coop edit race lobby counts the member's ffa race PB and ffa race finishes: both modes share
// one race board.
func TestLobbyStatsRaceModes(t *testing.T) {
	f := newFixture(t)
	wdb := filepath.Join(t.TempDir(), "witness.db")
	w, err := sqlite.Create(wdb)
	if err != nil {
		t.Fatal(err)
	}
	defer w.Close()
	for _, q := range []string{
		"CREATE TABLE events(id INTEGER PRIMARY KEY, run INTEGER UNIQUE, installpub TEXT, player TEXT, map TEXT, runkind TEXT, mode INTEGER, runtimems INTEGER, record INTEGER, previous INTEGER, created INTEGER)",
		"CREATE TABLE sessions(id INTEGER PRIMARY KEY, installkey TEXT, installpub TEXT)",
		"CREATE TABLE bests(map TEXT, runkind TEXT, mode INTEGER, installkey TEXT, runtimems INTEGER, run INTEGER, achieved INTEGER)",
		"INSERT INTO bests VALUES('doko-race-2', 'race', 0, 'ik', 30000, 1, 0)",
	} {
		if _, err := w.Exec(q); err != nil {
			t.Fatal(err)
		}
	}
	ka := newKey()
	pub := hex.EncodeToString(ka.Public)
	if _, err := w.Exec("INSERT INTO sessions(installkey, installpub) VALUES('ik', ?)", pub); err != nil {
		t.Fatal(err)
	}
	res, err := f.h.OpenResults(wdb)
	if err != nil {
		t.Fatal(err)
	}
	defer res.Close()
	res.Poll()

	a := f.connect(ka, "1.1.1.1", "alice")
	var cw writer
	cw.str("doko-race-2")
	cw.s(1)
	cw.str("race")
	a.send(MsgLobbyCreate, cw.b)
	if s := a.expectStat(a.id); s.pb != 30001 {
		t.Fatalf("coop lobby didn't see the ffa PB: %+v", s)
	}
	var fw writer
	fw.str("doko-race-2")
	fw.s(0)
	fw.str("race")
	fw.u(29000)
	a.send(MsgFinish, fw.b)
	if s := a.expectStat(a.id); s.best != 29001 {
		t.Fatalf("an ffa finish didn't count in the coop lobby: %+v", s)
	}
	if _, err := w.Exec("INSERT INTO events(run, installpub, player, map, runkind, mode, runtimems, record, previous, created) VALUES(9, ?, 'alice', 'doko-race-2', 'race', 0, 29000, 0, 30000, 0)", pub); err != nil {
		t.Fatal(err)
	}
	if n, err := res.Poll(); n != 1 || err != nil {
		t.Fatalf("poll %d %v", n, err)
	}
	if s := a.expectStat(a.id); s.pb != 29001 {
		t.Fatalf("an ffa PB didn't count in the coop lobby: %+v", s)
	}
}
