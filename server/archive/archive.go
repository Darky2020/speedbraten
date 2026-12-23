// Package archive keeps a git clone holding the best replays of the boards, and pushes it. The top
// runs of each flagrun, race and campaign board whose replays are public are files under
// <kind>/<map>/<mode>/ (race boards, which hold every mode: <kind>/<map>/); a run that drops out of
// the top is deleted, and README.md lists them all.
package archive

import (
	"bytes"
	"fmt"
	"io"
	"io/fs"
	"net/url"
	"os"
	"os/exec"
	pathpkg "path"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"time"

	"speedbraten/server/board"
)

// Source is what the archive reads the boards from; *board.Store is one.
type Source interface {
	Boards() ([]*board.Board, error)
	File(run int64) (string, error)
	ReplayLocks(runs []int64, viewer string) (map[int64]time.Time, error)
}

// the board kinds archived
var kinds = map[string]bool{"flagrun": true, "race": true, "campaign": true}

type Archive struct {
	Dir     string // a clone whose origin the hub may push to
	Top     int    // runs kept per board
	pending bool   // a commit not pushed yet
}

type file struct {
	path  string // relative to Dir, with forward slashes
	src   string
	key   board.Key
	entry board.Entry
}

// Sync brings the clone in line with the boards, commits and pushes. It returns the commit's
// message, "" when nothing changed.
func (a *Archive) Sync(src Source) (string, error) {
	boards, err := src.Boards()
	if err != nil {
		return "", err
	}
	var runs []int64
	kept := boards[:0:0]
	for _, b := range boards {
		if kinds[b.Key.Kind] {
			kept = append(kept, b)
		}
	}
	boards = kept
	for _, b := range boards {
		for _, e := range b.Entries {
			if e.Rank <= a.Top {
				runs = append(runs, e.Run)
			}
		}
	}
	locks, err := src.ReplayLocks(runs, "")
	if err != nil {
		return "", err
	}
	want := map[string]file{}
	for _, b := range boards {
		for _, e := range b.Entries {
			if e.Rank > a.Top {
				continue
			}
			if _, locked := locks[e.Run]; locked {
				continue
			}
			path, err := src.File(e.Run)
			if err != nil {
				continue
			}
			f := file{path: filePath(b.Key, e), src: path, key: b.Key, entry: e}
			want[f.path] = f
		}
	}

	have := map[string]bool{}
	err = filepath.WalkDir(a.Dir, func(p string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if d.IsDir() && d.Name() == ".git" {
			return filepath.SkipDir
		}
		if !d.IsDir() && strings.HasSuffix(p, ".sbr") {
			rel, _ := filepath.Rel(a.Dir, p)
			have[filepath.ToSlash(rel)] = true
		}
		return nil
	})
	if err != nil {
		return "", err
	}
	var added []file
	var removed []string
	for p := range have {
		if _, ok := want[p]; !ok {
			if err := os.Remove(filepath.Join(a.Dir, filepath.FromSlash(p))); err != nil {
				return "", err
			}
			removed = append(removed, p)
		}
	}
	for p, f := range want {
		if have[p] {
			continue
		}
		if err := copyFile(f.src, filepath.Join(a.Dir, filepath.FromSlash(p))); err != nil {
			return "", err
		}
		added = append(added, f)
	}
	removeEmptyDirs(a.Dir)
	if err := os.WriteFile(filepath.Join(a.Dir, "README.md"), readme(want, a.Top), 0644); err != nil {
		return "", err
	}

	if _, err := a.git("add", "-A"); err != nil {
		return "", err
	}
	status, err := a.git("status", "--porcelain")
	if err != nil {
		return "", err
	}
	msg := ""
	if strings.TrimSpace(status) != "" {
		msg = message(want, have, added, removed)
		if _, err := a.git("-c", "user.name=speedbraten hub", "-c", "user.email=hub@speedbraten.invalid", "commit", "-q", "-m", msg); err != nil {
			return "", err
		}
		a.pending = true
	}
	if a.pending {
		if _, err := a.git("push", "-q", "origin", "HEAD"); err != nil {
			return msg, fmt.Errorf("push: %w", err)
		}
		a.pending = false
	}
	return msg, nil
}

func (a *Archive) git(args ...string) (string, error) {
	cmd := exec.Command("git", args...)
	cmd.Dir = a.Dir
	cmd.Env = append(os.Environ(), "GIT_TERMINAL_PROMPT=0")
	var out, errb bytes.Buffer
	cmd.Stdout, cmd.Stderr = &out, &errb
	if err := cmd.Run(); err != nil {
		return "", fmt.Errorf("git %s: %v: %s", args[0], err, strings.TrimSpace(errb.String()))
	}
	return out.String(), nil
}

// a path part from free text: every character a file name may hold on Windows too; the ones it may
// not become '_', and spaces '-'
func part(s string) string {
	s = strings.Map(func(c rune) rune {
		switch {
		case c < 32 || c == 127:
			return -1
		case c == ' ':
			return '-'
		case strings.ContainsRune(`/\:*?"<>|`, c):
			return '_'
		}
		return c
	}, s)
	s = strings.Trim(s, ".")
	if s == "" {
		return "_"
	}
	return s
}

func filePath(k board.Key, e board.Entry) string {
	dir := part(k.Kind) + "/" + part(k.Map)
	if k.Kind != "race" {
		dir += "/" + part(board.ModeName(k.Mode))
	}
	return fmt.Sprintf("%s/%d_%s_%s_run%d.sbr", dir, e.Rank, strings.NewReplacer(":", "-", ".", "-").Replace(board.Time(e.MS)), part(e.Name), e.Run)
}

func copyFile(src, dst string) error {
	in, err := os.Open(src)
	if err != nil {
		return err
	}
	defer in.Close()
	if err := os.MkdirAll(filepath.Dir(dst), 0755); err != nil {
		return err
	}
	out, err := os.Create(dst)
	if err != nil {
		return err
	}
	if _, err := io.Copy(out, in); err != nil {
		out.Close()
		return err
	}
	return out.Close()
}

// deletes the directories left empty, deepest first
func removeEmptyDirs(root string) {
	var dirs []string
	filepath.WalkDir(root, func(p string, d fs.DirEntry, err error) error {
		if err == nil && d.IsDir() {
			if d.Name() == ".git" {
				return filepath.SkipDir
			}
			if p != root {
				dirs = append(dirs, p)
			}
		}
		return nil
	})
	sort.Slice(dirs, func(i, j int) bool { return len(dirs[i]) > len(dirs[j]) })
	for _, d := range dirs {
		os.Remove(d) // fails, as it should, while the directory has files
	}
}

// a race board holds the runs of every mode race rules play the same in
func label(k board.Key) string {
	if k.Kind == "race" {
		return k.MapLabel() + " — race (ffa and coop edit)"
	}
	return k.MapLabel() + " — " + k.KindLabel()
}

// what a file name says about its run
type oldFile struct {
	dir  string
	rank int
	ms   int64
	name string
	run  int64
}

var fileName = regexp.MustCompile(`^(\d+)_(\d+)-(\d\d)-(\d\d\d)_(.*)_run(\d+)\.sbr$`)

func parseFile(path string) (oldFile, bool) {
	dir, base := pathpkg.Split(path)
	m := fileName.FindStringSubmatch(base)
	if m == nil {
		return oldFile{}, false
	}
	n := func(s string) int64 { v, _ := strconv.ParseInt(s, 10, 64); return v }
	return oldFile{dir: strings.TrimSuffix(dir, "/"), rank: int(n(m[1])), ms: n(m[2])*60000 + n(m[3])*1000 + n(m[4]), name: m[5], run: n(m[6])}, true
}

// The commit message: the runs new to the repository (a new #1 is a record, with the time it beat),
// and the runs that left it. Files renamed for a new rank or name are not news.
func message(want map[string]file, have map[string]bool, added []file, removed []string) string {
	wantRun := map[int64]file{}
	labels := map[string]string{}
	for _, f := range want {
		wantRun[f.entry.Run] = f
		labels[pathpkg.Dir(f.path)] = label(f.key)
	}
	haveRun := map[int64]oldFile{}
	oldFirst := map[string]oldFile{}
	for p := range have {
		if o, ok := parseFile(p); ok {
			haveRun[o.run] = o
			if o.rank == 1 {
				oldFirst[o.dir] = o
			}
		}
	}

	sort.Slice(added, func(i, j int) bool { return added[i].path < added[j].path })
	var lines []string
	records := 0
	for _, f := range added {
		if _, known := haveRun[f.entry.Run]; known {
			continue
		}
		line := fmt.Sprintf("%s: #%d %s by %s", label(f.key), f.entry.Rank, board.Time(f.entry.MS), f.entry.Name)
		if f.entry.Rank == 1 {
			records++
			line = fmt.Sprintf("%s: new record %s by %s", label(f.key), board.Time(f.entry.MS), f.entry.Name)
			if o, ok := oldFirst[pathpkg.Dir(f.path)]; ok && o.run != f.entry.Run {
				name := o.name
				if w, ok := wantRun[o.run]; ok {
					name = w.entry.Name
				}
				line += fmt.Sprintf(" (was %s by %s)", board.Time(o.ms), name)
			}
		}
		lines = append(lines, line)
	}
	news := len(lines)
	sort.Strings(removed)
	for _, p := range removed {
		o, ok := parseFile(p)
		if !ok {
			continue
		}
		if _, still := wantRun[o.run]; still {
			continue
		}
		where := labels[o.dir]
		if where == "" {
			where = o.dir
		}
		lines = append(lines, fmt.Sprintf("%s: %s by %s left the top", where, board.Time(o.ms), o.name))
	}

	var subject string
	switch {
	case len(lines) == 1:
		return lines[0]
	case news > 1 && records > 0:
		subject = fmt.Sprintf("%d new runs, %d record%s", news, records, plural(records))
	case news > 1:
		subject = fmt.Sprintf("%d new runs", news)
	case news == 1:
		subject, lines = lines[0], lines[1:]
	case len(lines) > 1:
		subject = fmt.Sprintf("%d runs left the top", len(lines))
	case len(added) > 0 || len(removed) > 0:
		return "rename replay files"
	default:
		return "update the README"
	}
	return subject + "\n\n" + strings.Join(lines, "\n")
}

func plural(n int) string {
	if n == 1 {
		return ""
	}
	return "s"
}

func link(path string) string {
	parts := strings.Split(path, "/")
	for i, p := range parts {
		parts[i] = url.PathEscape(p)
	}
	return strings.Join(parts, "/")
}

func cell(s string) string { return strings.NewReplacer("|", `\|`, "`", "'", "\n", " ").Replace(s) }

func readme(want map[string]file, top int) []byte {
	byBoard := map[board.Key][]file{}
	var keys []board.Key
	for _, f := range want {
		if _, ok := byBoard[f.key]; !ok {
			keys = append(keys, f.key)
		}
		byBoard[f.key] = append(byBoard[f.key], f)
	}
	sort.Slice(keys, func(i, j int) bool {
		a, b := keys[i], keys[j]
		if a.Kind != b.Kind {
			return a.Kind < b.Kind
		}
		if a.Map != b.Map {
			return a.Map < b.Map
		}
		return a.Mode < b.Mode
	})
	var w bytes.Buffer
	fmt.Fprintf(&w, "# speedbraten records\n\nThe best %d replays of every [speedbraten](https://github.com/Darky2020/speedbraten) board, ", top)
	fmt.Fprintf(&w, "verified by its witness server and kept up to date by its hub. A replay appears once it is public.\n")
	kind := ""
	for _, k := range keys {
		if k.Kind != kind {
			kind = k.Kind
			fmt.Fprintf(&w, "\n## %s\n", kind)
		}
		fs := byBoard[k]
		sort.Slice(fs, func(i, j int) bool { return fs[i].entry.Rank < fs[j].entry.Rank })
		fmt.Fprintf(&w, "\n### %s\n\n| # | time | player | date | replay |\n|---|---|---|---|---|\n", cell(label(k)))
		for _, f := range fs {
			fmt.Fprintf(&w, "| %d | %s | %s | %s | [%s](%s) |\n", f.entry.Rank, board.Time(f.entry.MS), cell(f.entry.Name),
				f.entry.When.UTC().Format("2006-01-02"), cell(filepath.Base(f.path)), link(f.path))
		}
	}
	return w.Bytes()
}
