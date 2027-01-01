package main

import (
	"net/http"
	"net/url"
	"sort"
	"strings"

	"speedbraten/server/board"
)

type option struct{ Value, Label string }

// listFilter is a list page's search box, mode filter and sort order, from the query string.
type listFilter struct {
	Q, Mode, Sort, Legacy  string
	Modes, Sorts, Legacies []option
}

var legacyFilters = []option{{"", "legacy: all"}, {"beaten", "legacy beaten"}, {"unbeaten", "legacy not beaten"}}

// withLegacy turns on the legacy filter for a page.
func (f listFilter) withLegacy(r *http.Request) listFilter {
	f.Legacies, f.Legacy = legacyFilters, r.URL.Query().Get("legacy")
	if !hasOption(legacyFilters, f.Legacy) {
		f.Legacy = ""
	}
	return f
}

// legacyTimes: each legacy record's time, by board.
func legacyTimes(records []board.Legacy) map[board.Key]int64 {
	out := map[board.Key]int64{}
	for _, l := range records {
		out[l.Key] = l.MS
	}
	return out
}

// legacyState is "beaten" or "unbeaten" for a board with a legacy record, "" without one.
func legacyState(k board.Key, best *board.Entry, legacy map[board.Key]int64) string {
	ms, ok := legacy[k]
	switch {
	case !ok:
		return ""
	case best != nil && best.MS < ms:
		return "beaten"
	}
	return "unbeaten"
}

func (f listFilter) matchesLegacy(k board.Key, best *board.Entry, legacy map[board.Key]int64) bool {
	return f.Legacy == "" || legacyState(k, best, legacy) == f.Legacy
}

func newFilter(r *http.Request, sorts []option, modes []option) listFilter {
	q := r.URL.Query()
	f := listFilter{Q: strings.TrimSpace(q.Get("q")), Mode: q.Get("mode"), Sort: q.Get("sort"), Sorts: sorts, Modes: modes}
	if !hasOption(sorts, f.Sort) {
		f.Sort = sorts[0].Value
	}
	if !hasOption(modes, f.Mode) {
		f.Mode = ""
	}
	return f
}

func hasOption(opts []option, v string) bool {
	for _, o := range opts {
		if o.Value == v {
			return true
		}
	}
	return false
}

// matches: the search text is in the map's name, its campaign's name or one of the names.
func (f listFilter) matches(k board.Key, names ...string) bool {
	if f.Q == "" {
		return true
	}
	q := strings.ToLower(f.Q)
	if strings.Contains(strings.ToLower(k.Map), q) || strings.Contains(strings.ToLower(k.MapLabel()), q) {
		return true
	}
	for _, n := range names {
		if strings.Contains(strings.ToLower(n), q) {
			return true
		}
	}
	return false
}

// modeOf is the mode filter's value for a board: its badge.
func modeOf(k board.Key) string { return strings.ToLower(badgeOf(k).Text) }

var boardSorts = []option{{"map", "map A–Z"}, {"runs", "most runs"}, {"players", "most players"}, {"newest", "newest record"}, {"oldest", "oldest record"}, {"time", "fastest record"}}

// sortBoards orders boards by the filter's sort.
func sortBoards(boards []*board.Board, by string) {
	sort.SliceStable(boards, func(i, j int) bool {
		a, b := boards[i], boards[j]
		// boards with only a legacy record go last, by name
		if len(a.Entries) == 0 || len(b.Entries) == 0 {
			if len(a.Entries) != len(b.Entries) {
				return len(a.Entries) > 0
			}
			return a.Key.MapLabel() < b.Key.MapLabel()
		}
		ea, eb := a.Entries[0], b.Entries[0]
		switch by {
		case "newest":
			return ea.When.After(eb.When)
		case "oldest":
			return ea.When.Before(eb.When)
		case "players":
			return len(a.Entries) > len(b.Entries)
		case "runs":
			return a.Runs > b.Runs
		case "time":
			return ea.MS < eb.MS
		}
		return a.Key.MapLabel() < b.Key.MapLabel()
	})
}

func filterBoards(boards []*board.Board, f listFilter, legacy map[board.Key]int64) []*board.Board {
	var out []*board.Board
	for _, b := range boards {
		names := make([]string, 0, len(b.Entries))
		var best *board.Entry
		for _, e := range b.Entries {
			names = append(names, e.Name)
		}
		if len(b.Entries) > 0 {
			best = &b.Entries[0]
		}
		if f.matches(b.Key, names...) && (f.Mode == "" || modeOf(b.Key) == f.Mode) && f.matchesLegacy(b.Key, best, legacy) {
			out = append(out, b)
		}
	}
	sortBoards(out, f.Sort)
	return out
}

// legacyBar: how many of a mode's legacy records the witnessed #1 has beaten.
type legacyBar struct {
	Key           board.Key
	Beaten, Total int
	Link          string // the page's list, filtered to this mode's unbeaten legacy records
}

func (b legacyBar) Percent() int { return b.Beaten * 100 / b.Total }

// legacyBars: one bar per mode with legacy records of the kind, flagrun modes in column order.
func legacyBars(boards []*board.Board, records []board.Legacy, kind, path string) []legacyBar {
	best := map[board.Key]*board.Entry{}
	for _, b := range boards {
		if len(b.Entries) > 0 {
			best[b.Key] = &b.Entries[0]
		}
	}
	legacy := legacyTimes(records)
	var bars []legacyBar
	at := map[int]int{}
	for _, l := range records {
		if l.Key.Kind != kind {
			continue
		}
		i, ok := at[l.Key.Mode]
		if !ok {
			i = len(bars)
			at[l.Key.Mode] = i
			link := path + "?legacy=unbeaten"
			if kind == "flagrun" {
				link += "&mode=" + url.QueryEscape(modeOf(l.Key))
			}
			bars = append(bars, legacyBar{Key: board.Key{Kind: kind, Mode: l.Key.Mode}, Link: link + "#maps"})
		}
		bars[i].Total++
		if legacyState(l.Key, best[l.Key], legacy) == "beaten" {
			bars[i].Beaten++
		}
	}
	order := func(m int) int {
		for i, f := range flagrunModes {
			if f == m {
				return i
			}
		}
		return len(flagrunModes) + m
	}
	sort.SliceStable(bars, func(i, j int) bool { return order(bars[i].Key.Mode) < order(bars[j].Key.Mode) })
	return bars
}
