package board

import (
	"testing"

	"speedbraten/server/sqlite"
)

func TestParseTime(t *testing.T) {
	for in, want := range map[string]int64{"0:05.912": 5912, "5.9": 5900, "12": 12000, "6:01.845": 361845, "1:00:00.5": 3600500} {
		if got, err := ParseTime(in); err != nil || got != want {
			t.Errorf("%q: %d %v, want %d", in, got, err, want)
		}
	}
	for _, in := range []string{"", "abc", "1:x", "5.1234", "5."} {
		if _, err := ParseTime(in); err == nil {
			t.Errorf("%q accepted", in)
		}
	}
}

func TestLegacyRecords(t *testing.T) {
	s := newFixture(t).open()
	k := Key{Map: "akimiski", Kind: "flagrun", Mode: 17}
	if l, err := s.LegacyRecord(k); l != nil || err != nil {
		t.Fatalf("before: %v %v", l, err)
	}
	list, err := ParseLegacyCSV("# map,kind,mode,player,time,source,date,link\nakimiski, flagrun, effic ctf, Dino, 0:05.912, flagruns.com, 2019-03-02, https://flagruns.com/x\n\nmpsp6a,campaign,-3,frosty,7:01.2,speedrun.com\n")
	if err != nil || len(list) != 2 {
		t.Fatalf("csv: %d %v", len(list), err)
	}
	for _, l := range list {
		if err := s.SetLegacy(l); err != nil {
			t.Fatal(err)
		}
	}
	l, err := s.LegacyRecord(k)
	if err != nil || l == nil || l.Player != "Dino" || l.MS != 5912 || l.Source != "flagruns.com" || l.Date != "2019-03-02" || l.Link != "https://flagruns.com/x" {
		t.Fatalf("after: %+v %v", l, err)
	}
	// one per board: a second one replaces it
	if err := s.SetLegacy(Legacy{Key: k, Player: "Rex", MS: 5800, Source: "speedyruns"}); err != nil {
		t.Fatal(err)
	}
	if all, _ := s.LegacyRecords(); len(all) != 2 || all[0].Player != "Rex" || all[0].Date != "" || all[1].Key.Mode != -3 || all[1].MS != 421200 {
		t.Fatalf("list: %+v", all)
	}
	if err := s.DeleteLegacy(k); err != nil {
		t.Fatal(err)
	}
	if l, _ := s.LegacyRecord(k); l != nil {
		t.Fatal("not deleted")
	}
	for _, bad := range []string{"akimiski,flagrun,17,Dino,0:05.9", "akimiski,ctf,17,Dino,5.9,x", "akimiski,flagrun,warp,Dino,5.9,x", "akimiski,flagrun,17,Dino,5.9,x,,javascript:alert(1)"} {
		if _, err := ParseLegacyCSV(bad); err == nil {
			t.Errorf("%q accepted", bad)
		}
	}
}

func TestLegacyLagrun(t *testing.T) {
	s := newFixture(t).open()
	k := Key{Map: "forge", Kind: "flagrun", Mode: 17}
	if err := s.SetLegacyLagrun(k, true); err == nil {
		t.Fatal("marked a board without a legacy record")
	}
	set := func(csv string) {
		t.Helper()
		list, err := ParseLegacyCSV(csv)
		if err != nil {
			t.Fatal(err)
		}
		for _, l := range list {
			if err := s.SetLegacy(l); err != nil {
				t.Fatal(err)
			}
		}
	}
	lagrun := func() bool {
		t.Helper()
		l, err := s.LegacyRecord(k)
		if err != nil || l == nil {
			t.Fatalf("%v %v", l, err)
		}
		return l.Lagrun
	}
	set("forge,flagrun,17,Dino,5.9,flagruns.com,,,lagrun")
	if !lagrun() {
		t.Fatal("csv lagrun column not stored")
	}
	set("forge,flagrun,17,Dino,5.8,flagruns.com")
	if !lagrun() {
		t.Fatal("a re-import without the column cleared the mark")
	}
	set("forge,flagrun,17,Dino,5.8,flagruns.com,,,no")
	if lagrun() {
		t.Fatal("a re-import with no didn't clear the mark")
	}
	if err := s.SetLegacyLagrun(k, true); err != nil || !lagrun() {
		t.Fatalf("mark: %v", err)
	}
	if err := s.SetLegacy(Legacy{Key: k, Player: "Rex", MS: 5800, Source: "speedyruns"}); err != nil || lagrun() {
		t.Fatalf("an added record kept the old one's mark: %v", err)
	}
	if _, err := ParseLegacyCSV("forge,flagrun,17,Dino,5.9,x,,,maybe"); err == nil {
		t.Fatal("bad lagrun value accepted")
	}
}

// A site db made before the lagrun column opens, its records unmarked.
func TestLegacyLagrunMigration(t *testing.T) {
	f := newFixture(t)
	db, err := sqlite.Create(f.site)
	if err != nil {
		t.Fatal(err)
	}
	for _, q := range []string{
		"CREATE TABLE legacy(map TEXT NOT NULL, kind TEXT NOT NULL, mode INTEGER NOT NULL, player TEXT NOT NULL, ms INTEGER NOT NULL, source TEXT NOT NULL, date TEXT, link TEXT, PRIMARY KEY(map, kind, mode))",
		"INSERT INTO legacy VALUES('forge', 'flagrun', 17, 'Dino', 5912, 'flagruns.com', NULL, NULL)",
	} {
		if _, err := db.Exec(q); err != nil {
			t.Fatal(err)
		}
	}
	db.Close()
	s := f.open()
	l, err := s.LegacyRecord(Key{Map: "forge", Kind: "flagrun", Mode: 17})
	if err != nil || l == nil || l.Lagrun || l.Player != "Dino" {
		t.Fatalf("%+v %v", l, err)
	}
}

// A race board is one board for ffa and coop edit, so its legacy record is the map's fastest race
// legacy record in any mode; flagrun boards stay one per mode.
func TestRaceLegacyAnyMode(t *testing.T) {
	s := newFixture(t).open()
	for _, l := range []Legacy{
		{Key: Key{Map: "doko-race-2", Kind: "race", Mode: 1}, Player: "Coop", MS: 30000, Source: "x"},
		{Key: Key{Map: "doko-race-2", Kind: "race", Mode: 0}, Player: "Ffa", MS: 31000, Source: "x"},
		{Key: Key{Map: "forge", Kind: "flagrun", Mode: 17}, Player: "Dino", MS: 5912, Source: "x"},
	} {
		if err := s.SetLegacy(l); err != nil {
			t.Fatal(err)
		}
	}
	for _, mode := range []int{0, 1} {
		if l, err := s.LegacyRecord(Key{Map: "doko-race-2", Kind: "race", Mode: mode}); err != nil || l == nil || l.Player != "Coop" {
			t.Errorf("race mode %d: %+v %v", mode, l, err)
		}
	}
	if l, err := s.LegacyRecord(Key{Map: "forge", Kind: "flagrun", Mode: 12}); l != nil || err != nil {
		t.Errorf("flagrun in another mode: %+v %v", l, err)
	}
}
