package main

import (
	"regexp"
	"strings"
	"testing"

	"speedbraten/server/board"
)

func TestLegacyBarsAndFilter(t *testing.T) {
	store, _ := fixture(t)
	// forge effic ctf: alice's 9.000 beats 9.200; xenon ctf has no runs; bob's campaign time is slower
	for _, l := range []board.Legacy{
		{Key: board.Key{Map: "forge", Kind: "flagrun", Mode: 17}, Player: "old", MS: 9200, Source: "flagruns.com"},
		{Key: board.Key{Map: "xenon", Kind: "flagrun", Mode: 11}, Player: "old", MS: 5000, Source: "flagruns.com"},
		{Key: board.Key{Map: "mpsp6a", Kind: "campaign", Mode: -3}, Player: "old", MS: 300000, Source: "speedyruns"},
	} {
		if err := store.SetLegacy(l); err != nil {
			t.Fatal(err)
		}
	}
	s := newSite(store)

	_, body := get(t, s, "/flagruns")
	for _, want := range []string{"Legacy records beaten", `aria-valuenow="1"`, `href="/flagruns?legacy=unbeaten&amp;mode=ectf#maps">1 / 1</a>`, `href="/flagruns?legacy=unbeaten&amp;mode=ctf#maps">0 / 1</a>`} {
		if !strings.Contains(body, want) {
			t.Fatalf("flagruns lacks %q", want)
		}
	}
	if strings.Index(body, "> ctf</span>") > strings.Index(body, "> effic ctf</span>") {
		t.Fatal("the bars are not in column order")
	}
	for q, want := range map[string]string{"legacy=beaten": "forge", "legacy=unbeaten": "xenon", "mode=ectf": "forge", "legacy=unbeaten&mode=ctf": "xenon"} {
		if _, body = get(t, s, "/flagruns?"+q); strings.Join(mapRows(body), ",") != want {
			t.Fatalf("flagruns?%s lists %v, want %s", q, mapRows(body), want)
		}
	}
	if _, body = get(t, s, "/flagruns?legacy=beaten&mode=ctf"); !strings.Contains(body, "No flagruns match") {
		t.Fatal("legacy beaten in ctf: want no rows")
	}
	if _, body = get(t, s, "/singleplayer?legacy=unbeaten"); !strings.Contains(body, "An Army Of One") || !strings.Contains(body, ">0 / 1</a>") {
		t.Fatal("singleplayer: the unbeaten campaign and its bar")
	}
	if _, body = get(t, s, "/singleplayer?legacy=beaten"); !strings.Contains(body, "No campaigns match") {
		t.Fatal("singleplayer: a slower campaign time counts as beaten")
	}
	if _, body = get(t, s, "/races"); strings.Contains(body, "Legacy records beaten") {
		t.Fatal("races has no legacy records, so no bars")
	}
}

var mapRow = regexp.MustCompile(`<div class="mapcell">.*?<a href="/map[^"]*">([^<]*)</a></div>`)

// mapRows: the maps listed in a page's table, in order.
func mapRows(body string) []string {
	var out []string
	for _, m := range mapRow.FindAllStringSubmatch(body, -1) {
		out = append(out, m[1])
	}
	return out
}
