package archive

import (
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strings"
	"testing"
	"time"

	"speedbraten/server/board"
)

type fakeSource struct {
	boards []*board.Board
	files  map[int64]string
	locks  map[int64]time.Time
}

func (s *fakeSource) Boards() ([]*board.Board, error) { return s.boards, nil }
func (s *fakeSource) File(run int64) (string, error) {
	if p, ok := s.files[run]; ok {
		return p, nil
	}
	return "", os.ErrNotExist
}
func (s *fakeSource) ReplayLocks(runs []int64, viewer string) (map[int64]time.Time, error) {
	out := map[int64]time.Time{}
	for _, r := range runs {
		if t, ok := s.locks[r]; ok {
			out[r] = t
		}
	}
	return out, nil
}

func run(t *testing.T, dir string, args ...string) string {
	t.Helper()
	cmd := exec.Command("git", args...)
	cmd.Dir = dir
	out, err := cmd.CombinedOutput()
	if err != nil {
		t.Fatalf("git %v: %v: %s", args, err, out)
	}
	return string(out)
}

// a clone of an empty bare repo with one commit, and the source's replay files
func setup(t *testing.T) (*Archive, string, *fakeSource) {
	t.Helper()
	root := t.TempDir()
	remote := filepath.Join(root, "remote.git")
	clone := filepath.Join(root, "clone")
	run(t, root, "init", "-q", "--bare", "-b", "main", remote)
	run(t, root, "clone", "-q", remote, clone)
	os.WriteFile(filepath.Join(clone, "README.md"), []byte("the repository's own README\n"), 0644)
	run(t, clone, "add", "README.md")
	run(t, clone, "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "-m", "start")
	run(t, clone, "push", "-q", "origin", "HEAD")
	src := &fakeSource{files: map[int64]string{}, locks: map[int64]time.Time{}}
	for id := int64(1); id <= 9; id++ {
		p := filepath.Join(root, "replay"+string(rune('0'+id))+".sbr")
		os.WriteFile(p, []byte("replay "+string(rune('0'+id))), 0644)
		src.files[id] = p
	}
	return &Archive{Dir: clone, Top: 3}, remote, src
}

func entries(runs ...int64) []board.Entry {
	var out []board.Entry
	for i, r := range runs {
		out = append(out, board.Entry{Rank: i + 1, Run: r, Name: "p" + string(rune('0'+r)), MS: 10000 + int64(i)*1000, When: time.Unix(1766000000, 0)})
	}
	return out
}

func files(t *testing.T, remote string) []string {
	t.Helper()
	out := strings.Fields(run(t, remote, "-c", "core.quotepath=false", "ls-tree", "-r", "--name-only", "main"))
	sort.Strings(out)
	return out
}

func commits(t *testing.T, remote string) int {
	return len(strings.Fields(run(t, remote, "rev-list", "main")))
}

func TestSyncKeepsTopRunsPushedAndInStep(t *testing.T) {
	a, remote, src := setup(t)
	flag := board.Key{Map: "forge", Kind: "flagrun", Mode: 17}
	race := board.Key{Map: "DOKO-RACE-2", Kind: "race"}
	sp := board.Key{Map: "mpsp6a", Kind: "campaign", Mode: -3}
	src.boards = []*board.Board{{Key: flag, Entries: entries(1, 2, 3, 4)}, {Key: race, Entries: entries(5)}, {Key: sp, Entries: entries(9)}, {Key: board.Key{Map: "mpsp6a", Kind: "dmsp", Mode: -2}, Entries: entries(8)}}

	msg, err := a.Sync(src)
	if err != nil {
		t.Fatal(err)
	}
	want := []string{
		"README.md",
		"campaign/mpsp6a/SP/1_0-10-000_p9_run9.sbr",
		"flagrun/forge/effic-ctf/1_0-10-000_p1_run1.sbr",
		"flagrun/forge/effic-ctf/2_0-11-000_p2_run2.sbr",
		"flagrun/forge/effic-ctf/3_0-12-000_p3_run3.sbr",
		"race/DOKO-RACE-2/1_0-10-000_p5_run5.sbr",
	}
	if got := files(t, remote); strings.Join(got, " ") != strings.Join(want, " ") {
		t.Fatalf("first sync pushed %v, want %v", got, want)
	}
	if !strings.HasPrefix(msg, "5 new runs, 3 records\n\n") {
		t.Errorf("message %q", msg)
	}
	data, _ := os.ReadFile(filepath.Join(a.Dir, "flagrun/forge/effic-ctf/1_0-10-000_p1_run1.sbr"))
	if string(data) != "replay 1" {
		t.Errorf("copied %q", data)
	}

	// nothing changed: no commit
	before := commits(t, remote)
	if msg, err := a.Sync(src); err != nil || msg != "" {
		t.Fatalf("unchanged sync: %q, %v", msg, err)
	}
	if commits(t, remote) != before {
		t.Fatal("an unchanged sync committed")
	}

	// a new #1 pushes the others down and the old #3 out
	src.boards[0].Entries = entries(6, 1, 2, 3)
	msg, err = a.Sync(src)
	if err != nil {
		t.Fatal(err)
	}
	if want := "2 new runs, 1 record\n\nforge — flagrun, effic ctf: new record 0:10.000 by p6 (was 0:10.000 by p1)\nforge — flagrun, effic ctf: #2 0:11.000 by p1"; msg == want {
		t.Fatalf("moved runs counted as new: %q", msg)
	}
	if want := "forge — flagrun, effic ctf: new record 0:10.000 by p6 (was 0:10.000 by p1)\n\nforge — flagrun, effic ctf: 0:12.000 by p3 left the top"; msg != want {
		t.Errorf("new record message %q, want %q", msg, want)
	}
	got := strings.Join(files(t, remote), " ")
	for _, p := range []string{"1_0-10-000_p6_run6", "2_0-11-000_p1_run1", "3_0-12-000_p2_run2"} {
		if !strings.Contains(got, p) {
			t.Errorf("after the new record: %s missing from %s", p, got)
		}
	}
	if strings.Contains(got, "run3.sbr") {
		t.Errorf("the run pushed out of the top 3 is still there: %s", got)
	}
	if readme := run(t, remote, "show", "main:README.md"); readme != "the repository's own README\n" {
		t.Errorf("README changed: %q", readme)
	}
}

func TestSyncWaitsForLockedReplays(t *testing.T) {
	a, remote, src := setup(t)
	k := board.Key{Map: "forge", Kind: "flagrun", Mode: 17}
	src.boards = []*board.Board{{Key: k, Entries: entries(7)}}
	src.locks[7] = time.Now().Add(time.Hour)
	if msg, err := a.Sync(src); err != nil {
		t.Fatal(err)
	} else if strings.Contains(strings.Join(files(t, remote), " "), "run7") {
		t.Fatalf("a locked replay was pushed (%q)", msg)
	}
	delete(src.locks, 7)
	if _, err := a.Sync(src); err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(strings.Join(files(t, remote), " "), "run7") {
		t.Fatal("the replay is not pushed once public")
	}
}

func TestSyncRetriesAFailedPush(t *testing.T) {
	a, remote, src := setup(t)
	src.boards = []*board.Board{{Key: board.Key{Map: "forge", Kind: "flagrun", Mode: 17}, Entries: entries(8)}}
	good := run(t, a.Dir, "remote", "get-url", "origin")
	run(t, a.Dir, "remote", "set-url", "--push", "origin", filepath.Join(t.TempDir(), "missing.git"))
	if _, err := a.Sync(src); err == nil {
		t.Fatal("a push to a missing remote did not fail")
	}
	run(t, a.Dir, "remote", "set-url", "--push", "origin", strings.TrimSpace(good))
	if msg, err := a.Sync(src); err != nil || msg != "" {
		t.Fatalf("retry: %q, %v", msg, err)
	}
	if !strings.Contains(strings.Join(files(t, remote), " "), "run8") {
		t.Fatal("the commit left behind by the failed push was not pushed later")
	}
}

func TestNamesInAnyScriptStayInFileNames(t *testing.T) {
	a, remote, src := setup(t)
	e := entries(4)
	e[0].Name = "*Ur|Ňєkø =DK= !s]"
	src.boards = []*board.Board{{Key: board.Key{Map: "mpsp6a", Kind: "campaign", Mode: -3}, Entries: e}}
	if _, err := a.Sync(src); err != nil {
		t.Fatal(err)
	}
	want := "campaign/mpsp6a/SP/1_0-10-000__Ur_Ňєkø-=DK=-!s]_run4.sbr"
	if got := strings.Join(files(t, remote), " "); !strings.Contains(got, want) {
		t.Fatalf("pushed %s, want %s", got, want)
	}
}

func TestMessages(t *testing.T) {
	a, _, src := setup(t)
	k := board.Key{Map: "forge", Kind: "flagrun", Mode: 17}
	src.boards = []*board.Board{{Key: k, Entries: entries(1, 2)}}
	if _, err := a.Sync(src); err != nil {
		t.Fatal(err)
	}
	steps := []struct {
		runs []int64
		name string
		want string
	}{
		{[]int64{1, 2, 3}, "", "forge — flagrun, effic ctf: #3 0:12.000 by p3"},
		{[]int64{1, 2, 3}, "=DK=p2", "rename replay files"},
		{[]int64{1, 3}, "", "forge — flagrun, effic ctf: 0:11.000 by =DK=p2 left the top"},
		{[]int64{1, 3}, "", ""},
	}
	for i, st := range steps {
		src.boards[0].Entries = entries(st.runs...)
		if st.name != "" {
			src.boards[0].Entries[1].Name = st.name
		}
		msg, err := a.Sync(src)
		if err != nil {
			t.Fatal(err)
		}
		if msg != st.want {
			t.Errorf("step %d: %q, want %q", i, msg, st.want)
		}
	}
}

func TestSyncKeepsCommitsMadeByPeople(t *testing.T) {
	a, remote, src := setup(t)
	k := board.Key{Map: "forge", Kind: "flagrun", Mode: 17}
	src.boards = []*board.Board{{Key: k, Entries: entries(1)}}
	if _, err := a.Sync(src); err != nil {
		t.Fatal(err)
	}
	other := filepath.Join(t.TempDir(), "other")
	run(t, "", "clone", "-q", remote, other)
	os.WriteFile(filepath.Join(other, "README.md"), []byte("written on GitHub\n"), 0644)
	run(t, other, "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "-am", "readme")
	run(t, other, "push", "-q", "origin", "HEAD")

	src.boards = []*board.Board{{Key: k, Entries: entries(2, 1)}}
	if _, err := a.Sync(src); err != nil {
		t.Fatalf("sync after someone else pushed: %v", err)
	}
	if got := run(t, remote, "show", "main:README.md"); got != "written on GitHub\n" {
		t.Errorf("README = %q", got)
	}
	if !strings.Contains(strings.Join(files(t, remote), " "), "run2") {
		t.Error("the new run was not pushed")
	}
	if log := run(t, remote, "log", "--format=%s", "main"); !strings.HasPrefix(log, "forge — flagrun") || !strings.Contains(log, "\nreadme\n") {
		t.Errorf("history:\n%s", log)
	}
}
