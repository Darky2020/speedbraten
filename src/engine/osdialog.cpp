// The operating system's own file browser and file dialog: opening a folder of the home dir, showing
// a file in it, and picking a file. The pick runs on a thread so the game keeps drawing; ospickstate is polled for the
// result. Linux needs zenity or kdialog for the pick. Windows libraries are loaded at run time, so
// the client links nothing extra.

#include "engine.h"

#ifndef HEADLESS

#ifdef WIN32
#include <commdlg.h>
#else
#include <unistd.h>
#endif

typedef char cmdline[4096];

enum { PICK_IDLE = 0, PICK_OPEN, PICK_DONE, PICK_CANCELLED, PICK_UNAVAILABLE };

static SDL_atomic_t pickstate;
static string picktitle = "", pickdir = "", pickfilter = "", pickresult = "";

#ifndef WIN32
// a single-quoted shell word
static void shellquote(char *out, int len, const char *s)
{
    vector<char> buf;
    buf.add('\'');
    for(; *s; s++)
    {
        if(*s == '\'') { const char *q = "'\\''"; buf.put(q, 4); }
        else buf.add(*s);
    }
    buf.add('\'');
    buf.add('\0');
    copystring(out, buf.getbuf(), len);
}

#ifdef __APPLE__
// the inside of an AppleScript string literal
static void applescriptescape(char *out, int len, const char *s)
{
    int n = 0;
    for(; *s && n < len - 2; s++)
    {
        if(*s == '"' || *s == '\\') out[n++] = '\\';
        out[n++] = *s;
    }
    out[n] = '\0';
}
#endif

// runs cmd through the shell and keeps the first line it prints; returns the exit status
static int runline(const char *cmd, char *out, int len)
{
    out[0] = '\0';
    FILE *f = popen(cmd, "r");
    if(!f) return -1;
    if(fgets(out, len, f))
    {
        int n = strlen(out);
        while(n > 0 && (out[n-1] == '\n' || out[n-1] == '\r')) out[--n] = '\0';
    }
    while(fgetc(f) != EOF);
    int status = pclose(f);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
#endif

static int pickthread(void *)
{
    int state = PICK_CANCELLED;
#if defined(WIN32)
    typedef BOOL (WINAPI *getopenfilename_t)(LPOPENFILENAMEA);
    HMODULE dll = LoadLibraryA("comdlg32.dll");
    getopenfilename_t getopenfilename = dll ? (getopenfilename_t)GetProcAddress(dll, "GetOpenFileNameA") : NULL;
    if(!getopenfilename) state = PICK_UNAVAILABLE;
    else
    {
        // the filter is pairs of NUL-ended strings: what is shown, then the pattern
        char filter[2*MAXSTRLEN + 32];
        int n = 0;
        if(pickfilter[0])
        {
            n += sprintf(filter + n, "%s", pickfilter) + 1;
            n += sprintf(filter + n, "%s", pickfilter) + 1;
        }
        n += sprintf(filter + n, "All files") + 1;
        n += sprintf(filter + n, "*.*") + 1;
        filter[n] = '\0';
        string file = "", dir;
        copystring(dir, pickdir);
        path(dir);
        OPENFILENAMEA ofn;
        memset(&ofn, 0, sizeof(ofn));
        ofn.lStructSize = sizeof(ofn);
        ofn.lpstrFilter = filter;
        ofn.lpstrFile = file;
        ofn.nMaxFile = sizeof(file);
        ofn.lpstrInitialDir = dir[0] ? dir : NULL;
        ofn.lpstrTitle = picktitle;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
        if(getopenfilename(&ofn)) { copystring(pickresult, file); state = PICK_DONE; }
    }
    if(dll) FreeLibrary(dll);
#else
    cmdline cmd;
#if defined(__APPLE__)
    string ast, asd;
    applescriptescape(ast, sizeof(ast), picktitle);
    applescriptescape(asd, sizeof(asd), pickdir);
    defformatstring(script, "POSIX path of (choose file with prompt \"%s\"%s%s%s)", ast,
        asd[0] ? " default location (POSIX file \"" : "", asd, asd[0] ? "\")" : "");
    string qscript;
    shellquote(qscript, sizeof(qscript), script);
    formatstring(cmd, "osascript -e 'tell me to activate' -e %s 2>/dev/null", qscript);
#else
    string title, dir;
    shellquote(title, sizeof(title), picktitle);
    shellquote(dir, sizeof(dir), pickdir[0] ? pickdir : ".");
    formatstring(cmd,
        "if command -v zenity >/dev/null 2>&1; then zenity --file-selection --title=%s --filename=%s/ 2>/dev/null; "
        "elif command -v kdialog >/dev/null 2>&1; then kdialog --title %s --getopenfilename %s 2>/dev/null; "
        "else exit 127; fi", title, dir, title, dir);
#endif
    string file;
    int status = runline(cmd, file, sizeof(file));
    if(status == 127) state = PICK_UNAVAILABLE;
    else if(status == 0 && file[0]) { copystring(pickresult, file); state = PICK_DONE; }
#endif
    SDL_AtomicSet(&pickstate, state);
    return 0;
}

// title, the folder it starts in (empty: the OS's choice), and on Windows a file pattern such as *.exe
ICOMMAND(ospickfile, "sss", (char *title, char *dir, char *filter),
{
    if(SDL_AtomicGet(&pickstate) == PICK_OPEN) return;
    copystring(picktitle, title);
    copystring(pickdir, dir);
    copystring(pickfilter, filter);
    pickresult[0] = '\0';
    SDL_AtomicSet(&pickstate, PICK_OPEN);
    SDL_Thread *t = SDL_CreateThread(pickthread, "file dialog", NULL);
    if(t) SDL_DetachThread(t);
    else SDL_AtomicSet(&pickstate, PICK_UNAVAILABLE);
});

// 0: nothing, 1: the dialog is open, 2: a file was picked (ospickresult), 3: cancelled, 4: no dialog
// on this system. A finished pick reads as such once, then as 0.
ICOMMAND(ospickstate, "", (),
{
    int state = SDL_AtomicGet(&pickstate);
    if(state >= PICK_DONE) SDL_AtomicSet(&pickstate, PICK_IDLE);
    if(state == PICK_UNAVAILABLE)
    {
#if !defined(WIN32) && !defined(__APPLE__)
        conoutf(CON_ERROR, "no file dialog: install zenity or kdialog");
#else
        conoutf(CON_ERROR, "the file dialog could not be opened");
#endif
    }
    intret(state);
});
ICOMMAND(ospickresult, "", (), result(pickresult));

// hands a path or URL to the OS's default handler (file browser, web browser)
static void osopen(const char *target)
{
#ifdef WIN32
    typedef HINSTANCE (WINAPI *shellexecute_t)(HWND, LPCSTR, LPCSTR, LPCSTR, LPCSTR, INT);
    HMODULE dll = LoadLibraryA("shell32.dll");
    shellexecute_t shellexecute = dll ? (shellexecute_t)GetProcAddress(dll, "ShellExecuteA") : NULL;
    if(!shellexecute || (INT_PTR)shellexecute(NULL, "open", target, NULL, NULL, SW_SHOWNORMAL) <= 32)
        conoutf(CON_ERROR, "could not open %s", target);
#else
    string q;
    shellquote(q, sizeof(q), target);
#ifdef __APPLE__
    defformatstring(cmd, "open %s >/dev/null 2>&1 &", q);
#else
    defformatstring(cmd, "xdg-open %s >/dev/null 2>&1 &", q);
#endif
    if(system(cmd) != 0) conoutf(CON_ERROR, "could not open %s", target);
#endif
}

// opens a folder of the home dir in the OS's file browser, creating it first
ICOMMAND(osopenfolder, "s", (char *dir),
{
    string full;
    formatstring(full, "%s%s", homedir, dir);
    path(full);
    createdir(full);
    osopen(full);
});

// not a command: map and server scripts must not be able to open web pages
void osopenurl(const char *url)
{
    if(strncmp(url, "https://", 8)) return;
    osopen(url);
}

#ifndef WIN32
// file:// URI of an absolute path, bytes outside the unreserved set percent-encoded
static void fileuri(char *out, int len, const char *full)
{
    static const char *hex = "0123456789ABCDEF";
    copystring(out, "file://", len);
    int n = 7;
    for(const uchar *c = (const uchar *)full; *c && n < len - 4; c++)
    {
        if(isalnum(*c) || strchr("/-._~", *c)) out[n++] = *c;
        else { out[n++] = '%'; out[n++] = hex[*c>>4]; out[n++] = hex[*c&15]; }
    }
    out[n] = '\0';
}
#endif

// shows a file of the home dir in the OS's file browser, selected in it
static void osrevealfile(const char *name)
{
    string full;
    copystring(full, findfile(name, "r"));
    path(full);
    if(!fileexists(full, "r")) { conoutf(CON_ERROR, "could not find %s", name); return; }
#ifdef WIN32
    typedef HINSTANCE (WINAPI *shellexecute_t)(HWND, LPCSTR, LPCSTR, LPCSTR, LPCSTR, INT);
    HMODULE dll = LoadLibraryA("shell32.dll");
    shellexecute_t shellexecute = dll ? (shellexecute_t)GetProcAddress(dll, "ShellExecuteA") : NULL;
    defformatstring(args, "/select,\"%s\"", full);
    if(!shellexecute || (INT_PTR)shellexecute(NULL, "open", "explorer.exe", args, NULL, SW_SHOWNORMAL) <= 32)
        conoutf(CON_ERROR, "could not open %s", full);
#else
    if(full[0] != '/')
    {
        char cwd[MAXSTRLEN];
        if(getcwd(cwd, sizeof(cwd))) { string rel; copystring(rel, full); formatstring(full, "%s/%s", cwd, rel); }
    }
    string q;
    shellquote(q, sizeof(q), full);
#ifdef __APPLE__
    defformatstring(cmd, "open -R %s >/dev/null 2>&1 &", q);
#else
    // file managers implementing org.freedesktop.FileManager1 select the file; otherwise its folder opens
    string uri, quri, dir, qdir;
    fileuri(uri, sizeof(uri), full);
    shellquote(quri, sizeof(quri), uri);
    copystring(dir, full);
    char *slash = strrchr(dir, '/');
    if(slash) *slash = '\0';
    shellquote(qdir, sizeof(qdir), dir);
    defformatstring(cmd, "( dbus-send --session --print-reply --dest=org.freedesktop.FileManager1 --type=method_call "
        "/org/freedesktop/FileManager1 org.freedesktop.FileManager1.ShowItems array:string:%s string:'' "
        "|| xdg-open %s ) >/dev/null 2>&1 &", quri, qdir);
#endif
    if(system(cmd) != 0) conoutf(CON_ERROR, "could not open %s", full);
#endif
}
ICOMMAND(osrevealfile, "s", (char *name), osrevealfile(name));

#else

void osopenurl(const char *url) {}

#endif
