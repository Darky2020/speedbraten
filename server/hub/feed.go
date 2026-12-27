package hub

import (
	"fmt"
	"sort"
	"strings"
	"time"

	"speedbraten/server/board"
)

// Feed takes what the hub tells the outside world, such as a Discord channel: lines about players,
// the maps they play, their chat and records. Post is called in order, sometimes with the hub's lock
// held, so it must not block.
type Feed interface {
	Post(text string)
}

var (
	// a player who comes back within FeedRejoin of leaving was never gone, as far as the feed says
	FeedRejoin = time.Minute
	// a player's map is posted once they have stayed on it this long
	FeedPlayAfter = 2 * time.Minute
	// a player back on a map they were posted playing within this long isn't posted again
	FeedReplay = 10 * time.Minute
)

type feedState struct {
	gone   map[string]feedGone  // install key -> a named player who left and may be back soon
	played map[string]time.Time // feedPlayKey -> when it was posted
}

type feedGone struct {
	name string
	at   time.Time
}

// feedJoined: p has a name for the first time this connection. Runs with h.mu held.
func (h *Hub) feedJoined(p *player) {
	if h.cfg.Feed == nil || p.name == "" || p.fed {
		return
	}
	p.fed = true
	if _, back := h.feed.gone[p.key]; back {
		delete(h.feed.gone, p.key)
		return
	}
	h.feedPost("👋 " + feedName(p.name) + " joined the hub")
}

// feedLeft: a named player left. Runs with h.mu held.
func (h *Hub) feedLeft(p *player) {
	if h.cfg.Feed == nil || !p.fed {
		return
	}
	if h.feed.gone == nil {
		h.feed.gone = map[string]feedGone{}
	}
	h.feed.gone[p.key] = feedGone{p.name, h.cfg.Now()}
}

// feedMap: p's map, mode or category changed. Runs with h.mu held.
func (h *Hub) feedMap(p *player) {
	p.playSince = h.cfg.Now()
	p.playPosted = p.state == StateMenu || p.mapname == ""
}

// feedable: p's play is posted: a run, a replay, or a game on a listed (race) server. A status
// without a kind elsewhere is some other map, locally or on another server.
func feedable(p *player) bool { return p.kind != "" || p.server != nil }

// playKind is the kind posted: listed servers are race servers, whose clients may name no kind
func playKind(p *player) string {
	if p.kind == "" && p.server != nil {
		return "race"
	}
	return p.kind
}

// playLabel is what follows the map: "(race, coop edit) on <server>"
func playLabel(p *player) string {
	k := board.Key{Map: p.mapname, Kind: playKind(p), Mode: int(p.mode)}
	text := "(" + k.KindLabel() + ")"
	if p.server != nil {
		text += " on " + feedName(p.server.Label)
	}
	return text
}

func feedPlayKey(p *player) string {
	return fmt.Sprintf("%s\x00%s\x00%d\x00%s", p.key, p.mapname, p.mode, p.kind)
}

func samePlay(a, b *player) bool {
	sameServer := (a.server == nil) == (b.server == nil) && (a.server == nil || *a.server == *b.server)
	return a.mapname == b.mapname && a.mode == b.mode && playKind(a) == playKind(b) && sameServer
}

// feedPlaying posts who has stayed on a map for FeedPlayAfter, one line for lobby members on the
// same map and for players on the same map of the same listed server. Runs with h.mu held.
func (h *Hub) feedPlaying(now time.Time) {
	if h.feed.played == nil {
		h.feed.played = map[string]time.Time{}
	}
	for k, at := range h.feed.played {
		if now.Sub(at) >= FeedReplay {
			delete(h.feed.played, k)
		}
	}
	var due []*player
	for _, p := range h.players {
		if p.name != "" && !p.playPosted && p.state != StateMenu && p.mapname != "" && feedable(p) && now.Sub(p.playSince) >= FeedPlayAfter {
			due = append(due, p)
		}
	}
	sort.Slice(due, func(i, j int) bool { return due[i].id < due[j].id })
	for _, p := range due {
		if p.playPosted {
			continue
		}
		var near []*player
		if l := p.lobby; l != nil && !p.watching {
			near = append(near, l.members...)
		}
		if p.server != nil {
			for _, m := range h.players {
				if m.server != nil {
					near = append(near, m)
				}
			}
		}
		sort.Slice(near, func(i, j int) bool { return near[i].id < near[j].id })
		group, with := []*player{p}, []*player{}
		for i, m := range near {
			switch {
			case i > 0 && near[i-1] == m:
			case m == p || m.name == "" || m.state == StateMenu || !feedable(m) || !samePlay(m, p):
			case m.playPosted:
				with = append(with, m)
			default:
				group = append(group, m)
			}
		}
		var names []string
		for _, m := range group {
			m.playPosted = true
			if _, recent := h.feed.played[feedPlayKey(m)]; !recent {
				names = append(names, feedName(m.name))
			}
			h.feed.played[feedPlayKey(m)] = now
		}
		if len(names) == 0 {
			continue
		}
		k := board.Key{Map: p.mapname, Kind: p.kind, Mode: int(p.mode)}
		text := fmt.Sprintf("%s %s %s playing %s %s", kindEmoji(playKind(p)), andList(names), plural(len(names), "is", "are"), feedName(k.MapLabel()), playLabel(p))
		if len(with) > 0 {
			var others []string
			for _, m := range with {
				others = append(others, feedName(m.name))
			}
			text += " with " + andList(others)
		}
		h.feedPost(text)
	}
}

// andList is "a", "a and b", "a, b and c"
func andList(s []string) string {
	if len(s) < 2 {
		return strings.Join(s, "")
	}
	return strings.Join(s[:len(s)-1], ", ") + " and " + s[len(s)-1]
}

// FeedTick posts the leaves that weren't followed by a return and who is playing which map.
// Called every few seconds.
func (h *Hub) FeedTick() {
	if h.cfg.Feed == nil {
		return
	}
	h.mu.Lock()
	now := h.cfg.Now()
	var left []string
	for key, g := range h.feed.gone {
		if now.Sub(g.at) >= FeedRejoin {
			left = append(left, g.name)
			delete(h.feed.gone, key)
		}
	}
	sort.Strings(left)
	for _, name := range left {
		h.cfg.Feed.Post("🚪 " + feedName(name) + " left the hub")
	}
	h.feedPlaying(now)
	h.mu.Unlock()
}

func (h *Hub) feedPost(text string) { h.cfg.Feed.Post(text) }

// feedChat: p said text in a scope. Runs with h.mu held.
func (h *Hub) feedChat(p *player, scope int, text string) {
	if h.cfg.Feed == nil {
		return
	}
	where := ""
	if scope == ChatLobby && p.lobby != nil {
		l := p.lobby
		k := board.Key{Map: l.mapname, Kind: l.kind, Mode: int(l.mode)}
		where = fmt.Sprintf("[lobby %s %s] ", kindEmoji(l.kind), feedName(k.MapLabel()))
	}
	h.feedPost("💬 " + where + "**" + feedName(p.name) + "**: " + feedName(text))
}

// feedWho is a player's name with (dnd) or (afk) when they are away
func feedWho(p *player) string {
	switch {
	case p.away&AwayDND != 0:
		return feedName(p.name) + " (dnd)"
	case p.away&AwayAFK != 0:
		return feedName(p.name) + " (afk)"
	}
	return feedName(p.name)
}

// whoText answers !who from Discord: the lobbies as the status gives them, then the named players
// outside any lobby. Runs with h.mu held.
func (h *Hub) whoText() string {
	var out []*player
	for _, p := range h.players {
		if p.name != "" && p.lobby == nil {
			out = append(out, p)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].id < out[j].id })
	if len(h.lobbies) == 0 && len(out) == 0 {
		return "🎮 nobody is on the hub"
	}
	var b strings.Builder
	if len(h.lobbies) > 0 {
		b.WriteString(h.lobbyStatus())
	}
	if len(out) > 0 {
		var names []string
		for _, p := range out {
			names = append(names, feedWho(p))
		}
		if b.Len() > 0 {
			b.WriteString("\n")
		}
		fmt.Fprintf(&b, "💤 not in a lobby: %s", strings.Join(names, ", "))
	}
	return b.String()
}

// lobbyStatus is one line per lobby: its map and category, its members (the host first, crowned)
// and who watches. Runs with h.mu held.
func (h *Hub) lobbyStatus() string {
	var ls []*lobby
	for _, l := range h.lobbies {
		ls = append(ls, l)
	}
	sort.Slice(ls, func(i, j int) bool { return ls[i].id < ls[j].id })
	var b strings.Builder
	players := 0
	for _, l := range ls {
		players += len(l.members)
	}
	fmt.Fprintf(&b, "🎮 **%d %s in %d %s**", players, plural(players, "player", "players"), len(ls), plural(len(ls), "lobby", "lobbies"))
	for _, l := range ls {
		var names []string
		if l.host != nil {
			names = append(names, "👑 "+feedWho(l.host))
		}
		for _, m := range l.members {
			if m != l.host {
				names = append(names, feedWho(m))
			}
		}
		k := board.Key{Map: l.mapname, Kind: l.kind, Mode: int(l.mode)}
		fmt.Fprintf(&b, "\n%s %s (%s): %s", kindEmoji(l.kind), feedName(k.MapLabel()), k.KindLabel(), strings.Join(names, ", "))
		if len(l.specs) > 0 {
			var specs []string
			for _, s := range l.specs {
				specs = append(specs, feedWho(s))
			}
			fmt.Fprintf(&b, " · 👀 %s", strings.Join(specs, ", "))
		}
	}
	return b.String()
}

// feedRecord: a new record. prev is whose record it took ("" for the board's first time, the
// player's own name when they improved it), legacy the older leaderboard's record it went under.
func (h *Hub) feedRecord(name string, k board.Key, ms uint64, prev string, previous int64, legacy *board.Legacy) {
	if h.cfg.Feed == nil {
		return
	}
	icon := "🏆"
	if legacy != nil {
		icon = "🏆📜"
	}
	text := icon + " " + fmt.Sprintf("%s set a new record on %s (%s): **%s**", feedName(name), feedName(k.MapLabel()), k.KindLabel(), board.Time(int64(ms)))
	switch {
	case previous < 0:
	case prev == name:
		text += fmt.Sprintf(", improving their own %s", board.Time(previous))
	case prev != "":
		text += fmt.Sprintf(", beating %s's %s", feedName(prev), board.Time(previous))
	}
	if legacy != nil {
		lagrun := ""
		if legacy.Lagrun {
			lagrun = ", lagrun"
		}
		text += fmt.Sprintf(", and beat the legacy record of %s (%s%s)", feedName(legacy.Player), board.Time(legacy.MS), lagrun)
	}
	h.feedPost(text)
}

func kindEmoji(kind string) string {
	switch kind {
	case "flagrun":
		return "🚩"
	case "race":
		return "🏁"
	case "campaign":
		return "🗺️"
	}
	return "🎮"
}

func plural(n int, one, many string) string {
	if n == 1 {
		return one
	}
	return many
}

// feedName keeps a player's name from being read as Discord markdown or a mention.
func feedName(s string) string {
	var b strings.Builder
	for _, r := range s {
		if strings.ContainsRune("\\*_~`|>#[]()-@:<", r) {
			b.WriteByte('\\')
		}
		b.WriteRune(r)
	}
	return b.String()
}
