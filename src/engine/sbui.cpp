// Speedbraten's own 2D screens and their widgets (shared/sbui.h).

#include "engine.h"
#ifdef __APPLE__
  #include <SDL2_image/SDL_image.h>
#else
  #include "SDL_image.h"
#endif
#include "sbui_icons.h"

FVARP(sbuiscale, 0.5f, 1, 2);
extern float guisens;
extern int cursorsize;
extern void g3d_setcursor(float x, float y);
extern void addsleep(int *msec, char *cmd);
extern int commandmillis;
extern float conscale;

extern Shader *newshader(int type, const char *name, const char *vs, const char *ps, Shader *variant, int row);

VARP(uisounds, 0, 1, 1);
VARP(classicuisounds, 0, 1, 1);
VARP(uisoundvol, 0, 100, 200);
VARP(uieffects, 0, 1, 1);

namespace sbui
{
    enum { TI_SBUI = 1<<3, KR_SBUI = 1<<3 };

    // function statics: screens register from other files' static initializers
    struct screen { const char *name; drawfn draw; bool (*back)(); };
    static vector<screen> &screenlist() { static vector<screen> v; return v; }
    static int current = -1, openings = 0;

    struct cornerbutton { const char *label, *action; int order; bool (*shown)(); box drawn; };
    static vector<cornerbutton> &cornerlist() { static vector<cornerbutton> v; return v; }

    static drawfn panel = NULL;
    static bool panelon = false;
    // the panel is up while no screen or 3D menu is over the world
    static bool panelup() { return panel && !screenlist().inrange(current) && !menushown(); }
    static bool takesinput() { return screenlist().inrange(current) || (panelup() && panelon); }

    static float scrw = 0, scrh = 0;
    static float cursorx = 0.5f, cursory = 0.5f; // fractions of the window
    static float menucursorx = 0.5f, menucursory = 0.5f; // the 3D GUI's cursor, last frame a menu was shown
    static bool menucursorvalid = false;

    // mouse state: pressed/released/wheel are for the frame being drawn
    static bool down = false, pressed = false, released = false;
    static float pressx = 0, pressy = 0, wheelnotches = 0;

    // the text field with the keyboard, and what was typed or pressed for it
    static int focus = -1;
    static bool focusdrawn = false;
    static vector<char> typed;
    static vector<int> fieldkeys;

    static int menuid = -1, menuframe = 0, frame = 0;
    static int captureid = -1, capturecode = 0; // the key catcher waiting for a key, and what it caught
    static float menux = 0, menuy = 0;

    void addscreen(const char *name, drawfn draw, bool (*back)())
    {
        vector<screen> &screens = screenlist();
        loopv(screens) if(!strcmp(screens[i].name, name)) { screens[i].draw = draw; screens[i].back = back; return; }
        screen &s = screens.add();
        s.name = name;
        s.draw = draw;
        s.back = back;
    }

    static void setfocus(int id)
    {
        focus = id;
        typed.setsize(0);
        fieldkeys.setsize(0);
        ::textinput(id >= 0, TI_SBUI);
        ::keyrepeat(id >= 0, KR_SBUI);
    }

    // the screens left for another, most recent last: Escape goes back through them
    static vector<int> history;

    // the screens open when one closed to run a command, kept for a replay that command starts
    enum { RETURNWINDOWMS = 20000 };
    static vector<int> returnstack, claimedstack;
    static Uint32 returnmillis = 0;

    int uiopenings() { return openings; }

    void openscreen(const char *name)
    {
        returnstack.setsize(0);
        vector<screen> &screens = screenlist();
        loopv(screens) if(!strcmp(screens[i].name, name))
        {
            if(current != i)
            {
                if(current < 0)
                {
                    openings++;
                    cursorx = menucursorvalid ? menucursorx : 0.5f;
                    cursory = menucursorvalid ? menucursory : 0.5f;
                }
                int seen = history.find(i);
                if(seen >= 0) history.setsize(seen);
                else if(current >= 0) history.add(current);
            }
            current = i;
            down = pressed = released = false;
            menuid = -1;
            setfocus(-1);
            return;
        }
        conoutf(CON_ERROR, "no screen named %s", name);
    }

    static vector<char *> deferred;

    void screensize(int &w, int &h) { w = scrw; h = scrh; }

    void closeandrun(const char *cmd)
    {
        returnstack = history;
        if(current >= 0) returnstack.add(current);
        returnmillis = SDL_GetTicks();
        closescreen();
        deferred.add(newstring(cmd));
        int delay = 1;
        string buf;
        copystring(buf, "sbuirundeferred");
        addsleep(&delay, buf);
    }

    void runlater(const char *cmd)
    {
        deferred.add(newstring(cmd));
        int delay = 1;
        string buf;
        copystring(buf, "sbuirundeferred");
        addsleep(&delay, buf);
    }

    static void rundeferred()
    {
        if(deferred.empty()) return;
        char *cmd = deferred.remove(0);
        toastscope t(TOAST_ERRORS);
        execute(cmd);
        delete[] cmd;
    }
    COMMANDN(sbuirundeferred, rundeferred, "");
    // the sleeps above wait while a watched replay holds its simulation; the game runs this every frame
    void flushdeferred() { for(int n = deferred.length(); n > 0 && deferred.length(); n--) rundeferred(); }

    static int curtoastlevel = TOAST_NONE;
    toastscope::toastscope(int level) : old(curtoastlevel) { curtoastlevel = max(curtoastlevel, level); }
    toastscope::~toastscope() { curtoastlevel = old; }
    int toastlevel() { return curtoastlevel; }

    int run(const char *cmd)
    {
        toastscope t(TOAST_ALL);
        return execute(cmd);
    }

    struct toastline { string text; int type, millis; };
    static vector<toastline> toasts;
    enum { TOASTMAX = 4, TOASTTIME = 4000, TOASTERRORTIME = 6000, TOASTFADE = 400 };

    // type: 1 done, 2 error
    void toast(const char *text, int type)
    {
        string plain;
        filtertext(plain, text, true, true);
        if(!plain[0]) return;
        if(toasts.length() >= TOASTMAX) toasts.remove(0);
        toastline &t = toasts.add();
        copystring(t.text, plain);
        t.type = type == 2 ? 2 : 1;
        t.millis = totalmillis;
    }

    static void drawtoasts()
    {
        loopvrev(toasts) if(totalmillis - toasts[i].millis > (toasts[i].type == 2 ? TOASTERRORTIME : TOASTTIME)) toasts.remove(i);
        float size = pt(16), h = pt(42), right = scrw - pt(20), y = pt(108);
        loopvrev(toasts)
        {
            toastline &t = toasts[i];
            int age = totalmillis - t.millis, left = (t.type == 2 ? TOASTERRORTIME : TOASTTIME) - age;
            int alpha = clamp(min(left, age)*255/TOASTFADE, 0, 255);
            float slide = (1 - min(age, int(TOASTFADE))/float(TOASTFADE))*pt(24);
            int colour = t.type == 2 ? 0xFF6B6B : 0x4ADE80;
            float w = min(textwidth(t.text, size) + size + pt(46), float(scrw)*0.4f), x = right - w + slide;
            fill(box(x + pt(2), y + pt(3), w, h), 0x000000, alpha*90/255, pt(8));
            fill(box(x, y, w, h), 0x2A3142, alpha, pt(8));
            fill(box(x + pt(1), y + pt(1), w - pt(2), h - pt(2)), 0x161A23, alpha, pt(7));
            fill(box(x + pt(1), y + pt(10), pt(3), h - pt(20)), colour, alpha, pt(1.5f));
            icon(t.type == 2 ? "warning" : "check", x + pt(16), y + (h - size)/2, size, colour, alpha);
            text(t.text, x + pt(24) + size, y + (h - size)/2, size, 0xF2F4F8, alpha, w - size - pt(36));
            y += h + pt(8);
        }
    }

    void showpanel(drawfn draw)
    {
        panel = draw;
        panelon = false;
    }
    drawfn shownpanel() { return panel; }
    bool panelactive() { return panelup() && panelon; }
    void setpanelactive(bool on)
    {
        if(on == panelon) return;
        panelon = on;
        menuid = captureid = -1;
        setfocus(-1);
        down = false;
        if(on) { cursorx = 0.75f; cursory = 0.5f; }
    }

    void closescreen()
    {
        if(current >= 0) g3d_setcursor(cursorx, cursory);
        current = -1;
        history.setsize(0);
        captureid = -1;
        menuid = -1;
        setfocus(-1);
    }

    bool claimreturn()
    {
        claimedstack.setsize(0);
        if(returnstack.empty() || SDL_GetTicks() - returnmillis > RETURNWINDOWMS) { returnstack.setsize(0); return false; }
        claimedstack = returnstack;
        returnstack.setsize(0);
        return true;
    }

    void returntoscreens()
    {
        if(claimedstack.empty()) return;
        int last = claimedstack.pop();
        if(!screenlist().inrange(last)) { claimedstack.setsize(0); return; }
        closescreen();
        history = claimedstack;
        claimedstack.setsize(0);
        loopv(history) if(!screenlist().inrange(history[i])) history.remove(i--);
        openscreen(screenlist()[last].name);
    }

    const char *openscreenname() { return screenlist().inrange(current) ? screenlist()[current].name : NULL; }

    void addcornerbutton(const char *label, const char *action, int order, bool (*shown)())
    {
        vector<cornerbutton> &corners = cornerlist();
        int at = corners.length();
        loopv(corners)
        {
            if(!strcmp(corners[i].label, label)) { corners.remove(i); at = corners.length(); break; }
        }
        loopv(corners) if(corners[i].order > order) { at = i; break; }
        cornerbutton &c = corners.insert(at, cornerbutton());
        c.label = label;
        c.action = action;
        c.order = order;
        c.shown = shown;
    }

    // screens are drawn at SCREENZOOM unless they set their own, and never laid out narrower than MINWIDTH
    // unzoomed points: on a narrow screen the whole screen shrinks instead of overlapping
    static const float SCREENZOOM = 1.3f, MINWIDTH = 1500;
    static float zoomk = 1;
    static bool fitwidth = false;
    void zoom(float k) { zoomk = k; }
    static float fadek = 1;
    void fade(float k) { fadek = k; }
    float pt(float points) { float k = scrh/800.0f*sbuiscale; return points*zoomk*(fitwidth ? min(k, scrw/MINWIDTH) : k); }

    // the largest sbuiscale that still makes the screens bigger at this window's shape, in 0.1 steps
    float maxscale()
    {
        float fit = scrh > 0 ? (scrw/MINWIDTH)/(scrh/800.0f) : 2;
        return clamp(floorf(fit*10 + 0.001f)/10, 1.0f, 2.0f);
    }

    static float mx() { return cursorx*scrw; }
    static float my() { return cursory*scrh; }

    bool menuopen() { return menuid >= 0; }

    static bool blocked = false;
    void block(bool on) { blocked = on; }
    float mousex() { return mx(); }
    float mousey() { return my(); }
    bool mousedown() { return down; }
    bool mousereleased() { return released; }

    static vector<box> clips;

    // inside the clip region being drawn to: what is scrolled out of a list can't be hovered or clicked
    static bool inclip(float x, float y) { return clips.empty() || clips.last().contains(x, y); }

    bool hovered(const box &b) { return !blocked && b.contains(mx(), my()) && inclip(mx(), my()); }

    // the control under the cursor this frame and the last, so moving onto a new one ticks once
    static box hotbox, lasthot;
    static bool hotset = false, hadhot = false, clicksound = false;
    static int lasthover = 0, lastclick = -1000, lastslide = 0;
    static float lastmx = -1, lastmy = -1;

    static void markhot(const box &b) { if(!hotset) { hotbox = b; hotset = true; } }
    static bool samebox(const box &a, const box &b) { return fabs(a.x - b.x) < 2 && fabs(a.y - b.y) < 2 && fabs(a.w - b.w) < 2 && fabs(a.h - b.h) < 2; }

    // playsoundname takes a volume of 0 as full volume
    static void uiplay(const char *name, int vol) { if(uisoundvol) playsoundname(name, NULL, max(1, vol*uisoundvol/100)); }
    static void uisound(const char *name, int vol) { if(uisounds) uiplay(name, vol); }

    // the same sounds for the classic menus, which report their controls through these hooks
    static int classickey = 0, classiclastkey = 0;
    static bool classicset = false, classichad = false, classicdown = false, classicslid = false;
    static float classiccx = -1, classiccy = -1;

    static void classicsound(const char *name, int vol) { if(classicuisounds) uiplay(name, vol); }

    void classichot(const void *owner, int x, int y)
    {
        if(classicset) return;
        classickey = int(size_t(owner)>>4)*7919 + x*65599 + y;
        classicset = true;
    }

    void classicframe(float cx, float cy)
    {
        bool moved = cx != classiccx || cy != classiccy;
        classiccx = cx;
        classiccy = cy;
        if(classicset && moved && !classicdown && (!classichad || classickey != classiclastkey) && totalmillis - lasthover >= 30 && totalmillis - lastclick >= 150)
        {
            classicsound("speedbraten/ui_hover", 14);
            lasthover = totalmillis;
        }
        classichad = classicset;
        classiclastkey = classickey;
        classicset = false;
    }

    void classicpress(bool on)
    {
        classicdown = on;
        bool slid = classicslid;
        classicslid = false;
        if(on || slid || !classichad) return;
        classicsound("speedbraten/ui_click", 153);
        lastclick = totalmillis;
    }

    void classicslide(float f)
    {
        classicslid = true;
        if(totalmillis - lastslide < 35) return;
        defformatstring(name, "speedbraten/ui_slide%d", clamp(int(f*8), 0, 7));
        classicsound(name, 32);
        lastslide = totalmillis;
    }

    // hover ticks only when the mouse itself moved onto a control, not when a click changed what is under it
    static void framesounds()
    {
        bool moved = mx() != lastmx || my() != lastmy;
        lastmx = mx();
        lastmy = my();
        if(clicksound) lastclick = totalmillis;
        if(hotset && moved && !down && (!hadhot || !samebox(hotbox, lasthot)) && totalmillis - lasthover >= 30 && totalmillis - lastclick >= 150)
        {
            uisound("speedbraten/ui_hover", 14);
            lasthover = totalmillis;
        }
        hadhot = hotset;
        if(hotset) lasthot = hotbox;
        hotset = false;
        if(clicksound) uisound("speedbraten/ui_click", 153);
        clicksound = false;
    }

    // Hover, press and on/off animation of a control, found again each frame by its box. A record
    // not drawn in a frame is dropped, so a control that moves (a scrolled list) starts fresh.
    struct animstate { box b; float hover, press, on; bool growing, releasing, onrising; int seen, stepped; };
    struct ripplestate { box b; float x, y; int start; };
    static vector<animstate> anims;
    static vector<ripplestate> ripplelist;
    static int animmillis = 0;
    static float animdt = 0;
    static const int RIPPLEMILLIS = 450;

    static float approach(float v, float target, float seconds)
    {
        float step = seconds > 0 ? animdt/seconds : 1;
        return v < target ? min(v + step, target) : max(v - step, target);
    }
    static float smooth(float t) { return t*t*(3 - 2*t); }
    // ends past 1 and settles back, for a little bounce
    static float overshoot(float t) { float c = 1.70158f, u = t - 1; return 1 + (c + 1)*u*u*u + c*u*u; }

    static animstate &animfor(const box &b)
    {
        loopv(anims) if(samebox(anims[i].b, b)) { anims[i].b = b; anims[i].seen = frame; return anims[i]; }
        animstate &a = anims.add();
        a.b = b;
        a.hover = a.press = 0;
        a.on = -1;
        a.growing = a.releasing = a.onrising = false;
        a.seen = frame;
        a.stepped = -1;
        return a;
    }

    static animstate &stepanim(const box &b, bool over, bool held)
    {
        animstate &a = animfor(b);
        if(a.stepped == frame) return a;
        a.stepped = frame;
        a.growing = over;
        a.hover = approach(a.hover, over ? 1 : 0, 0.14f);
        a.releasing = !held;
        a.press = approach(a.press, held ? 1 : 0, held ? 0.06f : 0.14f);
        return a;
    }

    static animstate &stepanim(const box &b)
    {
        bool over = !blocked && menuid < 0 && b.contains(mx(), my()) && inclip(mx(), my());
        return stepanim(b, over, over && down && b.contains(pressx, pressy));
    }

    // an on/off state easing between 0 and 1, with a bounce when it arrives
    static float animon(animstate &a, bool on)
    {
        if(a.on < 0) a.on = on ? 1 : 0;
        a.onrising = on;
        a.on = approach(a.on, on ? 1 : 0, 0.14f);
        return a.onrising ? overshoot(a.on) : 1 - overshoot(1 - a.on);
    }

    static float animscale(const animstate &a, float grow)
    {
        float h = a.growing ? overshoot(a.hover) : smooth(a.hover);
        float p = a.releasing ? 1 - overshoot(1 - a.press) : smooth(a.press);
        if(!uieffects) return 1;
        return 1 + grow*h - 0.06f*p;
    }

    static bool animating(const animstate &a) { return a.hover > 0 || a.press > 0 || (a.on > 0 && a.on < 1); }

    static box scaledbox(const box &b, float k) { float w = b.w*k, h = b.h*k; return box(b.x + (b.w - w)/2, b.y + (b.h - h)/2, w, h); }

    int blend(int from, int to, float t)
    {
        t = clamp(t, 0.0f, 1.0f);
        int r = int(((from>>16)&0xFF)*(1 - t) + ((to>>16)&0xFF)*t + 0.5f), g = int(((from>>8)&0xFF)*(1 - t) + ((to>>8)&0xFF)*t + 0.5f), bl = int((from&0xFF)*(1 - t) + (to&0xFF)*t + 0.5f);
        return (r<<16) | (g<<8) | bl;
    }

    static void addripple(const box &b)
    {
        if(!uieffects) return;
        loopv(ripplelist) if(ripplelist[i].start == totalmillis && samebox(ripplelist[i].b, b)) return;
        ripplestate &r = ripplelist.add();
        r.b = b;
        r.x = mx();
        r.y = my();
        r.start = totalmillis;
    }

    static void stepanims()
    {
        animdt = uieffects ? clamp((totalmillis - animmillis)/1000.0f, 0.0f, 0.1f) : 1000;
        animmillis = totalmillis;
    }

    static void pruneanims()
    {
        loopvrev(anims) if(anims[i].seen < frame) anims.removeunordered(i);
        loopvrev(ripplelist) if(totalmillis - ripplelist[i].start >= RIPPLEMILLIS) ripplelist.remove(i);
    }

    bool clicked(const box &b)
    {
        if(!blocked && menuid < 0 && b.contains(mx(), my()) && inclip(mx(), my())) markhot(b);
        bool hit = !blocked && released && menuid < 0 && b.contains(mx(), my()) && b.contains(pressx, pressy) && inclip(mx(), my()) && inclip(pressx, pressy);
        if(hit) { clicksound = true; addripple(b); }
        return hit;
    }

    float wheel(const box &b) { return hovered(b) ? wheelnotches : 0; }

    // SDL does not say whether a wheel or a trackpad scrolled, so neither is told apart: a stream of events
    // moves in proportion to its deltas, and an event after a pause, like a wheel notch, moves at least a
    // whole step and glides there
    VARP(sbuiwheelstep, 10, 50, 400);     // points per lone event
    VARP(sbuitrackpadscroll, 1, 6, 100);  // points per unit of delta in a stream
    enum { WHEELPAUSEMS = 100 };
    static float wheelpoints = 0;
    static bool wheelstepped = false;
    static Uint32 lastwheelmillis = 0;

    void wheelmoved(float dy)
    {
        Uint32 now = SDL_GetTicks();
        bool lone = now - lastwheelmillis > WHEELPAUSEMS;
        lastwheelmillis = now;
        if(!screenlist().inrange(current) || dy == 0) return;
        float dist = fabs(dy)*sbuitrackpadscroll;
        if(lone) { dist = max(dist, float(sbuiwheelstep)); wheelstepped = true; }
        wheelnotches += dy;
        wheelpoints += dy < 0 ? -dist : dist;
    }

    // Rounded boxes and their outlines are drawn by a shader that measures each pixel's distance to
    // the rounded edge, so corners are round and edges anti-aliased at any radius. corners picks
    // the rounded corners: a square corner is a box rounded with radius 0.
    static const char *rectvs =
        "attribute vec4 vvertex, vcolor, vtangent;\n"
        "attribute vec3 vnormal;\n"
        "attribute vec2 vtexcoord0, vtexcoord1;\n"
        "uniform mat4 hudmatrix;\n"
        "varying vec4 color, radii;\n"
        "varying vec2 pos, halfsize, uv;\n"
        "varying float border, circle;\n"
        "void main(void) {\n"
        "    gl_Position = hudmatrix * vec4(vvertex.xy, 0.0, 1.0);\n"
        "    circle = vnormal.z;\n"
        "    color = vcolor;\n"
        "    pos = vtexcoord0;\n"
        "    uv = vtexcoord1;\n"
        "    halfsize = vnormal.xy;\n"
        "    radii = vtangent;\n"
        "    border = vvertex.z;\n"
        "}\n";
    #define RECTPS(texdecl, colour) \
        "varying vec4 color, radii;\n" \
        "varying vec2 pos, halfsize, uv;\n" \
        "varying float border, circle;\n" \
        texdecl \
        "void main(void) {\n" \
        "    float r = pos.x < 0.0 ? (pos.y < 0.0 ? radii.x : radii.w) : (pos.y < 0.0 ? radii.y : radii.z);\n" \
        "    vec2 q = abs(pos) - halfsize + r;\n" \
        "    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;\n" \
        "    float aa = max(fwidth(d), 0.0001);\n" \
        "    float a = clamp(0.5 - d/aa, 0.0, 1.0);\n" \
        "    if(border > 0.0) a *= clamp(0.5 + (d + border)/aa, 0.0, 1.0);\n" \
        "    if(circle > 0.0) a *= clamp(circle - length(pos - uv) + 0.5, 0.0, 1.0);\n" \
        "    vec4 c = " colour ";\n" \
        "    gl_FragColor = vec4(c.rgb, c.a*a);\n" \
        "}\n"

    static Shader *rectshader(bool textured)
    {
        const char *name = textured ? "<init>sbuirectimage" : "<init>sbuirect";
        Shader *s = lookupshaderbyname(name);
        if(!s) s = newshader(0, name, rectvs, textured ? RECTPS("uniform sampler2D tex0;\n", "color * texture2D(tex0, uv)") : RECTPS("", "color"), NULL, 0);
        return s;
    }

    // whole pixels, so 1px lines are 1px on every side; off while a control animates, so it moves smoothly
    static bool snapping = true;
    static box snapped(const box &b)
    {
        if(!snapping) return b;
        float x0 = floorf(b.x + 0.5f), y0 = floorf(b.y + 0.5f), x1 = floorf(b.x + b.w + 0.5f), y1 = floorf(b.y + b.h + 0.5f);
        return box(x0, y0, max(x1 - x0, 0.0f), max(y1 - y0, 0.0f));
    }

    // uv: the texture's rectangle (x, y, w, h) shown in the box, when textured. Untextured, a circle
    // of circler around (circlex, circley) can cut the box to its inside.
    static void drawrect(const box &rb, int colour, int alpha, float radius, int corners, float border, const vec4 *uv = NULL, float circlex = 0, float circley = 0, float circler = 0)
    {
        box b = snapped(rb);
        if(b.w <= 0 || b.h <= 0) return;
        Shader *s = rectshader(uv != NULL);
        if(!s) return;
        s->set();
        radius = clamp(radius, 0.0f, min(b.w, b.h)/2);
        float hw = b.w/2, hh = b.h/2, cx = b.x + hw, cy = b.y + hh, pad = 1;
        gle::colorub((colour>>16)&0xFF, (colour>>8)&0xFF, colour&0xFF, alpha);
        gle::normal(hw, hh, uv ? 0 : circler);
        gle::tangent(corners&TOPLEFT ? radius : 0, corners&TOPRIGHT ? radius : 0, corners&BOTTOMRIGHT ? radius : 0, corners&BOTTOMLEFT ? radius : 0);
        gle::defvertex(3);
        gle::deftexcoord0();
        gle::deftexcoord1();
        gle::begin(GL_TRIANGLE_STRIP);
        float xs[2] = { -hw - pad, hw + pad }, ys[2] = { -hh - pad, hh + pad };
        loopi(4)
        {
            float lx = xs[i&1], ly = ys[i>>1];
            gle::attribf(cx + lx, cy + ly, border);
            gle::attribf(lx, ly);
            if(uv) gle::attribf(uv->x + uv->z*(lx + hw)/b.w, uv->y + uv->w*(ly + hh)/b.h);
            else gle::attribf(circlex - cx, circley - cy);
        }
        gle::end();
        gle::colorf(1, 1, 1);
        hudshader->set();
    }

    void fill(const box &b, int colour, int alpha, float radius, int corners)
    {
        alpha = int(alpha*fadek);
        if(radius <= 0) { box sb = snapped(b); hudfillrect(sb.x, sb.y, sb.x + sb.w, sb.y + sb.h, colour, alpha); return; }
        drawrect(b, colour, alpha, radius, corners, 0);
    }

    void outline(const box &b, float width, int colour, int alpha, float radius, int corners)
    {
        alpha = int(alpha*fadek);
        drawrect(b, colour, alpha, max(radius, 0.0f), corners, max(floorf(width + 0.5f), 1.0f));
    }

    float textwidth(const char *s, float size) { return text_widthf(s)*size/FONTH; }

    float textblock(const char *s, float x, float y, float size, float width, int colour, int alpha, bool draw)
    {
        alpha = int(alpha*fadek);
        float k = size/FONTH, tw = 0, th = 0;
        int maxwidth = int(width/k);
        text_boundsf(s, tw, th, maxwidth);
        if(draw)
        {
            pushhudmatrix();
            hudmatrix.translate(x, y, 0);
            hudmatrix.scale(k, k, 1);
            flushhudmatrix();
            draw_text(s, 0, 0, (colour>>16)&0xFF, (colour>>8)&0xFF, colour&0xFF, alpha, -1, maxwidth);
            pophudmatrix();
        }
        return th*k;
    }

    void text(const char *s, float x, float y, float size, int colour, int alpha, float maxwidth)
    {
        alpha = int(alpha*fadek);
        float k = size/FONTH;
        string cut;
        if(maxwidth > 0 && text_widthf(s)*k > maxwidth)
        {
            copystring(cut, s);
            for(int n = strlen(cut); n > 0; n--)
            {
                cut[n] = '\0';
                defformatstring(tryit, "%s...", cut);
                if(text_widthf(tryit)*k <= maxwidth || n == 1) { copystring(cut, tryit); break; }
            }
            s = cut;
        }
        pushhudmatrix();
        hudmatrix.translate(x, y, 0);
        hudmatrix.scale(k, k, 1);
        flushhudmatrix();
        draw_text(s, 0, 0, (colour>>16)&0xFF, (colour>>8)&0xFF, colour&0xFF, alpha);
        pophudmatrix();
    }

    static vector<char *> missing; // images that failed to load, not tried again

    void imagechanged(const char *path)
    {
        loopv(missing) if(!strcmp(missing[i], path)) delete[] missing.remove(i--);
    }

    // pictures load one per frame: a list scrolling a row of new ones into view would otherwise
    // decode and upload them all in one frame; the rest show their placeholder until their turn
    static vector<char *> loadedimages;
    static int imageloadframe = -1;

    static Texture *loadimage(const char *path)
    {
        loopv(missing) if(!strcmp(missing[i], path)) return NULL;
        bool loaded = false;
        loopv(loadedimages) if(!strcmp(loadedimages[i], path)) { loaded = true; break; }
        if(!loaded)
        {
            if(imageloadframe == frame) return NULL;
            imageloadframe = frame;
        }
        Texture *t = textureload(path, 3, true, false);
        if(!t || t == notexture) { missing.add(newstring(path)); return NULL; }
        if(!loaded) loadedimages.add(newstring(path));
        return t;
    }

    bool image(const char *path, const box &b, int alpha, float radius, int corners)
    {
        alpha = int(alpha*fadek);
        Texture *t = loadimage(path);
        if(!t) return false;
        float tw = 1, th = 1, aspect = b.w/max(b.h, 1.0f), taspect = t->xs/float(max(t->ys, 1));
        if(taspect > aspect) tw = aspect/taspect; else th = taspect/aspect;
        float tx = 0.5f*(1 - tw), ty = 0.5f*(1 - th);
        glBindTexture(GL_TEXTURE_2D, t->id);
        vec4 uv(tx, ty, tw, th);
        drawrect(b, 0xFFFFFF, alpha, radius, corners, 0, &uv);
        return true;
    }

    bool imagecell(const char *path, const box &b, int cols, int rows, int index, int alpha)
    {
        alpha = int(alpha*fadek);
        Texture *t = loadimage(path);
        if(!t) return false;
        glBindTexture(GL_TEXTURE_2D, t->id);
        vec4 uv(float(index%cols)/cols, float(index/cols)/rows, 1.0f/cols, 1.0f/rows);
        drawrect(b, 0xFFFFFF, alpha, 0, ALLCORNERS, 0, &uv);
        return true;
    }

    static GLuint icontex = 0;
    static SDL_GLContext iconcontext = NULL; // a video restart makes a new context and drops the texture
    static bool iconfailed = false;

    static bool loadicons()
    {
        if(icontex && iconcontext == SDL_GL_GetCurrentContext()) return true;
        if(iconfailed) return false;
        icontex = 0;
        SDL_Surface *s = IMG_LoadTyped_RW(SDL_RWFromConstMem(sbiconpng, sizeof(sbiconpng)), 1, "PNG");
        SDL_Surface *rgba = s ? SDL_ConvertSurfaceFormat(s, SDL_PIXELFORMAT_ABGR8888, 0) : NULL;
        if(s) SDL_FreeSurface(s);
        if(!rgba) { iconfailed = true; conoutf(CON_ERROR, "could not load the speedbraten icons"); return false; }
        glGenTextures(1, &icontex);
        createtexture(icontex, rgba->w, rgba->h, rgba->pixels, 3, 1, GL_RGBA, GL_TEXTURE_2D, 0, 0, rgba->pitch);
        SDL_FreeSurface(rgba);
        iconcontext = SDL_GL_GetCurrentContext();
        return true;
    }

    int iconindex(const char *name)
    {
        loopi(SBICON_NUM) if(!strcmp(sbiconnames[i], name)) return i;
        return -1;
    }

    void icon(const char *name, float x, float y, float size, int colour, int alpha)
    {
        alpha = int(alpha*fadek);
        int n = iconindex(name);
        if(n < 0 || !loadicons()) return;
        // the drawing nearest the size asked, unscaled on whole pixels and centred where it was asked
        int want = max(int(size + 0.5f), 1), s = 0;
        loopi(SBICON_NUMSIZES) if(abs(sbiconsizes[i] - want) < abs(sbiconsizes[s] - want)) s = i;
        int px = sbiconsizes[s];
        float drawn = want > sbiconsizes[SBICON_NUMSIZES-1] ? float(want) : float(px);
        x = floorf(x + (size - drawn)/2 + 0.5f);
        y = floorf(y + (size - drawn)/2 + 0.5f);
        size = drawn;
        float u = float(sbiconpos[s][n][0])/SBICON_SHEETW, v = float(sbiconpos[s][n][1])/SBICON_SHEETH,
              du = float(px)/SBICON_SHEETW, dv = float(px)/SBICON_SHEETH;
        hudshader->set();
        gle::colorub((colour>>16)&0xFF, (colour>>8)&0xFF, colour&0xFF, alpha);
        glBindTexture(GL_TEXTURE_2D, icontex);
        gle::defvertex(2);
        gle::deftexcoord0();
        gle::begin(GL_TRIANGLE_STRIP);
        gle::attribf(x, y); gle::attribf(u, v);
        gle::attribf(x + size, y); gle::attribf(u + du, v);
        gle::attribf(x, y + size); gle::attribf(u, v + dv);
        gle::attribf(x + size, y + size); gle::attribf(u + du, v + dv);
        gle::end();
        gle::colorf(1, 1, 1);
    }


    static void applyclip()
    {
        if(clips.empty()) { glDisable(GL_SCISSOR_TEST); return; }
        const box &c = clips.last();
        glEnable(GL_SCISSOR_TEST);
        // rounded like drawrect's snapped boxes, so a control flush with the clip keeps its edge pixels
        int x0 = int(floorf(c.x + 0.5f)), y0 = int(floorf(c.y + 0.5f)), x1 = int(floorf(c.x + c.w + 0.5f)), y1 = int(floorf(c.y + c.h + 0.5f));
        glScissor(x0, scrh - y1, max(x1 - x0, 0), max(y1 - y0, 0));
    }

    void beginclip(const box &b)
    {
        box c = b;
        if(clips.length())
        {
            const box &p = clips.last();
            float x0 = max(c.x, p.x), y0 = max(c.y, p.y), x1 = min(c.x + c.w, p.x + p.w), y1 = min(c.y + c.h, p.y + p.h);
            c = box(x0, y0, max(x1 - x0, 0.0f), max(y1 - y0, 0.0f));
        }
        clips.add(c);
        applyclip();
    }

    void endclip()
    {
        if(clips.length()) clips.pop();
        applyclip();
    }

    // the expanding circles of recent clicks on the control at b, drawn in its current shape d
    static void drawripples(const box &b, const box &d, float radius)
    {
        loopv(ripplelist)
        {
            const ripplestate &rp = ripplelist[i];
            if(!samebox(rp.b, b)) continue;
            float t = clamp((totalmillis - rp.start)/float(RIPPLEMILLIS), 0.0f, 1.0f), e = 1 - (1 - t)*(1 - t)*(1 - t);
            float cx = d.x + (rp.x - b.x)/max(b.w, 1.0f)*d.w, cy = d.y + (rp.y - b.y)/max(b.h, 1.0f)*d.h;
            float reach = max(max(vec2(cx - d.x, cy - d.y).magnitude(), vec2(d.x + d.w - cx, cy - d.y).magnitude()), max(vec2(cx - d.x, d.y + d.h - cy).magnitude(), vec2(d.x + d.w - cx, d.y + d.h - cy).magnitude()));
            drawrect(d, 0xFFFFFF, int(56*(1 - t)*fadek), radius, ALLCORNERS, 0, NULL, cx, cy, max(reach*e, 0.5f));
        }
    }

    enum { PART_BG = 1<<0, PART_FG = 1<<1, PART_ALL = PART_BG|PART_FG };

    static bool drawbutton(const box &b, const char *iconname, const char *label, float size, int bg, int fg, int hoverbg, int parts = PART_ALL, float grow = 0.04f)
    {
        animstate &a = stepanim(b);
        float k = animscale(a, grow);
        box d = scaledbox(b, k);
        snapping = !animating(a);
        if(parts&PART_BG)
        {
            fill(d, blend(bg, hoverbg, smooth(a.hover)), 255, pt(6)*k);
            drawripples(b, d, pt(6)*k);
        }
        if(parts&PART_FG)
        {
            size *= k;
            if(iconname)
            {
                float is = size*1.1f, gap = label[0] ? size*0.4f : 0, tw = textwidth(label, size), cw = is + gap + tw;
                float x = d.x + max((d.w - cw)/2, size*0.6f);
                icon(iconname, x, d.y + (d.h - is)/2, is, fg);
                if(label[0]) text(label, x + is + gap, d.y + (d.h - size)/2, size, fg, 255, d.x + d.w - (x + is + gap) - size*0.3f);
            }
            else
            {
                float tw = textwidth(label, size);
                text(label, d.x + max((d.w - tw)/2, size*0.3f), d.y + (d.h - size)/2, size, fg, 255, d.w - size*0.6f);
            }
        }
        snapping = true;
        return (parts&PART_FG) && clicked(b);
    }

    bool button(const box &b, const char *label, float size, int bg, int fg, int hoverbg)
    {
        return drawbutton(b, NULL, label, size, bg, fg, hoverbg);
    }

    bool iconbutton(const box &b, const char *iconname, const char *label, float size, int bg, int fg, int hoverbg)
    {
        return drawbutton(b, iconname, label, size, bg, fg, hoverbg);
    }

    feedback animate(const box &b, float grow)
    {
        animstate &a = stepanim(b);
        feedback f;
        f.scale = animscale(a, grow);
        f.hover = smooth(a.hover);
        return f;
    }

    void pushscale(const box &b, float scale)
    {
        pushhudmatrix();
        float cx = b.x + b.w/2, cy = b.y + b.h/2;
        hudmatrix.translate(cx, cy, 0);
        hudmatrix.scale(scale, scale, 1);
        hudmatrix.translate(-cx, -cy, 0);
        flushhudmatrix();
        snapping = scale == 1;
    }

    void popscale()
    {
        pophudmatrix();
        snapping = true;
    }

    void ripples(const box &b, float radius) { drawripples(b, b, radius); }

    bool checkbox(const box &b, const char *label, bool &on, float size)
    {
        animstate &a = stepanim(b);
        float t = animon(a, on), k = animscale(a, 0.08f);
        box tick = scaledbox(box(b.x, b.y + (b.h - size)/2, size, size), k);
        fill(tick, 0x1B2130, 255, pt(4));
        drawripples(b, tick, pt(4));
        outline(tick, max(pt(1.5f), 1.0f), blend(0x3A4459, 0xF2F4F8, smooth(a.hover)), 255, pt(4));
        if(t > 0.01f) fill(scaledbox(tick.inset(size*0.25f*k), t), 0x7EE2A8, 255, pt(2)*t);
        text(label, b.x + size*1.4f, b.y + (b.h - size)/2, size, 0xF2F4F8);
        if(!clicked(b)) return false;
        on = !on;
        return true;
    }

    static int textlen(const char *buf) { return int(strlen(buf)); }

    static int submittedid = -1; // the field Enter was pressed in this frame

    bool submitted(int id) { return id >= 0 && submittedid == id; }
    static int cancelledid = -1; // the field Esc left since the last frame
    bool cancelled(int id) { return id >= 0 && cancelledid == id; }

    void focusfield(int id) { setfocus(id); }
    bool hasfocus(int id) { return focus == id; }

    bool textfield(int id, const box &b, char *buf, int maxlen, const char *placeholder, float size, int flags)
    {
        bool focused = focus == id, changed = false;
        if(clicked(b)) { if(!focused) setfocus(id); focused = true; }
        else if(focused && released && menuid < 0 && !b.contains(mx(), my())) { setfocus(-1); focused = false; }
        if(focused)
        {
            focusdrawn = true;
            loopv(fieldkeys) switch(fieldkeys[i])
            {
                case SDLK_BACKSPACE:
                    if(buf[0]) { buf[textlen(buf) - 1] = '\0'; changed = true; }
                    break;
                case SDLK_DELETE:
                    if(buf[0]) { buf[0] = '\0'; changed = true; }
                    break;
                case SDLK_RETURN: case SDLK_KP_ENTER:
                    submittedid = id;
                    if(!(flags & FIELD_KEEPFOCUS)) { setfocus(-1); focused = false; }
                    break;
            }
            if(typed.length())
            {
                int len = textlen(buf), room = maxlen - 1 - len;
                int n = min(typed.length(), max(room, 0));
                if(n > 0) { memcpy(&buf[len], typed.getbuf(), n); buf[len + n] = '\0'; changed = true; }
            }
            typed.setsize(0);
            fieldkeys.setsize(0);
        }
        fill(b, 0x1B2130, 255, pt(6));
        outline(b, max(pt(1), 1.0f), focused ? 0x9CC8FF : (hovered(b) ? 0x5A6680 : 0x3A4459), 255, pt(6));
        float pad = size*0.5f, ty = b.y + (b.h - size)/2;
        beginclip(b.inset(1));
        if(buf[0]) text(buf, b.x + pad, ty, size, 0xF2F4F8);
        else if(!focused && placeholder) text(placeholder, b.x + pad, ty, size, 0x8A93A6);
        if(focused && (totalmillis/500)%2 == 0)
        {
            float cx = b.x + pad + (buf[0] ? textwidth(buf, size) : 0) + pt(1);
            fill(box(cx, ty, max(pt(2), 1.0f), size), 0xF2F4F8);
        }
        endclip();
        return changed;
    }

    // the wheel moves target; offset, what is drawn, glides after it
    // the wheel moves target; offset, what is drawn, follows it: after a wheel notch on a critically
    // damped spring that keeps its speed when notches stack, after trackpad motion on a short glide
    // that hides the steps of its coarse deltas
    struct scrollstate { int id; float offset, target, vel; int millis; bool stepped; };
    enum { SCROLLGLIDEMS = 25 };
    static const float SCROLLSPRING = 25; // rad/s: a notch settles in about 200 ms
    static vector<scrollstate> scrolls;
    static int dragid = -1;    // the slider or scroll bar held by the mouse
    static float draggrab = 0; // where on the scroll bar it was taken
    enum { SCROLLDRAG = 1<<20 };

    float wheeldistance(const box &b)
    {
        float notches = wheel(b);
        return notches ? pt(wheelpoints) : 0;
    }

    float scroll(int id, const box &view, float contentheight)
    {
        scrollstate *s = NULL;
        loopv(scrolls) if(scrolls[i].id == id) { s = &scrolls[i]; break; }
        if(!s) { s = &scrolls.add(); s->id = id; s->offset = s->target = s->vel = 0; s->millis = totalmillis; s->stepped = true; }
        float notches = menuid < 0 ? wheel(view) : 0;
        if(notches)
        {
            s->stepped = wheelstepped;
            s->target -= pt(wheelpoints);
        }
        // content less than a pixel taller than the view (float rounding of a view sized to fit) needs no bar
        float range = contentheight - view.h;
        if(range < 1) range = 0;
        s->target = clamp(s->target, 0.0f, range);
        int dt = totalmillis - s->millis;
        s->millis = totalmillis;
        if(dt < 0 || dt > 500) { s->offset = s->target; s->vel = 0; }
        else if(s->stepped)
        {
            for(float left = dt/1000.0f; left > 0; left -= 0.004f)
            {
                float h = min(left, 0.004f), a = -SCROLLSPRING*SCROLLSPRING*(s->offset - s->target) - 2*SCROLLSPRING*s->vel;
                s->vel += a*h;
                s->offset += s->vel*h;
            }
            if(fabs(s->offset - s->target) < 0.5f && fabs(s->vel) < pt(5)) { s->offset = s->target; s->vel = 0; }
        }
        else
        {
            s->vel = 0;
            if(fabs(s->target - s->offset) < 0.5f) s->offset = s->target;
            else s->offset += (s->target - s->offset)*(1 - expf(-dt/float(SCROLLGLIDEMS)));
        }
        if(s->offset <= 0 || s->offset >= range) s->vel = 0;
        s->offset = clamp(s->offset, 0.0f, range);
        if(range > 0)
        {
            float barh = max(view.h*view.h/contentheight, pt(30)), travel = view.h - barh;
            float bary = view.y + travel*s->offset/range;
            box track(view.x + view.w - pt(14), view.y, pt(14), view.h);
            if(!blocked && menuid < 0 && pressed && track.contains(pressx, pressy))
            {
                dragid = SCROLLDRAG + id;
                // taken off the bar: the bar's middle jumps to the mouse
                draggrab = pressy >= bary && pressy < bary + barh ? pressy - bary : barh/2;
            }
            bool held = dragid == SCROLLDRAG + id;
            if(held)
            {
                bary = clamp(my() - draggrab, view.y, view.y + travel);
                s->offset = s->target = travel > 0 ? (bary - view.y)/travel*range : 0;
                s->vel = 0;
                if(!down) dragid = -1;
            }
            bool over = held || (!blocked && menuid < 0 && track.contains(mx(), my()));
            float bw = over ? pt(7) : pt(4);
            fill(box(view.x + view.w - pt(3) - bw, bary, bw, barh), 0xF2F4F8, over ? 200 : 120, bw/2);
        }
        return s->offset;
    }

    void triangle(float x1, float y1, float x2, float y2, float x3, float y3, int colour, int alpha)
    {
        alpha = int(alpha*fadek);
        hudnotextureshader->set();
        gle::colorub((colour>>16)&0xFF, (colour>>8)&0xFF, colour&0xFF, alpha);
        gle::defvertex(2);
        gle::begin(GL_TRIANGLES);
        gle::attribf(x1, y1);
        gle::attribf(x2, y2);
        gle::attribf(x3, y3);
        gle::end();
        gle::colorf(1, 1, 1);
        hudshader->set();
    }

    void swatch(const box &b, int colour)
    {
        fill(b, colour, 255, pt(5));
        outline(b, max(pt(1), 1.0f), 0x5A6680, 255, pt(5));
    }

    bool toggle(const box &b, bool &on)
    {
        animstate &a = stepanim(b);
        float t = animon(a, on), sc = animscale(a, 0.04f), h = smooth(a.hover), c = clamp(t, 0.0f, 1.0f);
        box d = scaledbox(b, sc);
        snapping = !animating(a);
        fill(d, blend(blend(0x2A3142, 0x3A4459, h), blend(0xE05A7A, 0xEE7A94, h), c), 255, d.h/2);
        drawripples(b, d, d.h/2);
        float k = d.h - pt(6)*sc, x0 = d.x + pt(3)*sc, x1 = d.x + d.w - pt(3)*sc - k;
        fill(box(x0 + (x1 - x0)*t, d.y + pt(3)*sc, k, k), blend(0x8A93A6, 0xFFFFFF, c), 255, k/2);
        snapping = true;
        if(!clicked(b)) return false;
        on = !on;
        return true;
    }

    struct numberstate { int id; string buf; bool wasfocused; };
    static vector<numberstate> numbers;

    bool numberfield(int id, const box &b, float &v, float lo, float hi, const char *fmt, float size)
    {
        numberstate *n = NULL;
        loopv(numbers) if(numbers[i].id == id) { n = &numbers[i]; break; }
        if(!n) { n = &numbers.add(); n->id = id; n->buf[0] = '\0'; n->wasfocused = false; }
        if(focus != id && !n->wasfocused) formatstring(n->buf, fmt, v);
        textfield(id, b, n->buf, sizeof(n->buf), NULL, size);
        bool nowfocused = focus == id;
        // a click into the field starts a fresh number
        if(nowfocused && !n->wasfocused) n->buf[0] = '\0';
        bool commit = submitted(id) || (n->wasfocused && !nowfocused);
        n->wasfocused = nowfocused;
        if(!commit) return false;
        bool typed = n->buf[0] != '\0';
        float nv = typed ? clamp(float(atof(n->buf)), lo, hi) : v;
        formatstring(n->buf, fmt, nv);
        if(!typed || nv == v) return false;
        v = nv;
        return true;
    }

    float stepperwidth(float size) { return 2*size*1.6f + size*3.4f + 2*size*0.25f; }

    bool stepper(int id, const box &b, float &v, float lo, float hi, float step, const char *fmt, float size)
    {
        float bw = size*1.6f, fw = size*3.4f, g = size*0.25f;
        box minus(b.x, b.y, bw, b.h), field(b.x + bw + g, b.y, fw, b.h), plus(field.x + fw + g, b.y, bw, b.h);
        float nv = v;
        if(button(minus, "-", size, 0x1B2130, 0xF2F4F8, 0x2A3142)) nv = v - step;
        if(button(plus, "+", size, 0x1B2130, 0xF2F4F8, 0x2A3142)) nv = v + step;
        if(nv != v)
        {
            nv = clamp(roundf(nv/step)*step, lo, hi);
            if(nv == v) return false;
            v = nv;
            return true;
        }
        return numberfield(id, field, v, lo, hi, fmt, size);
    }

    bool slider(int id, const box &b, float &v, float lo, float hi)
    {
        if(!blocked && menuid < 0 && pressed && b.contains(pressx, pressy)) dragid = id;
        bool changed = false, ticked = false;
        if(dragid == id)
        {
            // callers may round what they store, so a tick follows their value, not the cursor's
            static int tickid = -1;
            static float tickv = 0;
            if(tickid != id) { tickid = id; tickv = v; }
            else if(v != tickv) { tickv = v; ticked = true; }
            if(!down) tickid = -1;
            float nv = lo + clamp((mx() - b.x)/max(b.w, 1.0f), 0.0f, 1.0f)*(hi - lo);
            if(nv != v) { v = nv; changed = true; }
            if(!down) dragid = -1;
        }
        float f = hi > lo ? clamp((v - lo)/(hi - lo), 0.0f, 1.0f) : 0, th = pt(6), k = pt(18);
        if(!blocked && menuid < 0 && hovered(b)) markhot(b);
        if(ticked)
        {
            if(totalmillis - lastslide >= 35)
            {
                defformatstring(name, "speedbraten/ui_slide%d", min(int(f*8), 7));
                uisound(name, 32);
                lastslide = totalmillis;
            }
        }
        bool over = !blocked && menuid < 0 && hovered(b);
        animstate &a = stepanim(b, over || dragid == id, dragid == id);
        float ks = uieffects ? 1 + 0.2f*(a.growing ? overshoot(a.hover) : smooth(a.hover)) + 0.25f*smooth(a.press) : 1;
        box track(b.x, b.y + (b.h - th)/2, b.w, th);
        fill(track, 0x2A3142, 255, th/2);
        if(f > 0) fill(box(track.x, track.y, track.w*f, th), 0xE05A7A, 255, th/2);
        snapping = !animating(a);
        float kx = b.x + b.w*f, ky = b.y + b.h/2;
        if(a.press > 0 && uieffects) { float hr = k*ks/2 + pt(6)*smooth(a.press); fill(box(kx - hr, ky - hr, 2*hr, 2*hr), 0xE05A7A, int(64*smooth(a.press)), hr); }
        float kr = k*ks/2;
        fill(box(kx - kr, ky - kr, 2*kr, 2*kr), blend(0xE6E9F0, 0xFFFFFF, smooth(a.hover)), 255, kr);
        snapping = true;
        return changed;
    }

    // a box gliding to where a group's chosen item is, found again each frame by the group's anchor
    struct glidestate { box anchor, at; bool shown; int seen; };
    static vector<glidestate> glides;

    static glidestate &glidefor(const box &anchor)
    {
        loopv(glides) if(samebox(glides[i].anchor, anchor)) { glides[i].seen = frame; return glides[i]; }
        glidestate &g = glides.add();
        g.anchor = anchor;
        g.shown = false;
        g.seen = frame;
        return g;
    }

    static box glideto(glidestate &g, const box &target)
    {
        if(!g.shown) { g.at = target; g.shown = true; return g.at; }
        float e = 1 - expf(-animdt/0.045f);
        g.at.x += (target.x - g.at.x)*e;
        g.at.y += (target.y - g.at.y)*e;
        g.at.w += (target.w - g.at.w)*e;
        g.at.h += (target.h - g.at.h)*e;
        if(samebox(g.at, target) && fabs(g.at.x - target.x) < 0.5f && fabs(g.at.y - target.y) < 0.5f) g.at = target;
        return g.at;
    }

    box glide(const box &anchor, const box &target) { return glideto(glidefor(anchor), target); }

    static float pillwidth(const char *item, const char *iconname, float size)
    {
        return textwidth(item, size) + size*1.3f + (iconname && iconname[0] ? size*1.5f : 0);
    }

    float pillswidth(const char * const *items, int n, float size, const char * const *icons)
    {
        float w = 0;
        loopi(n) w += pillwidth(items[i], icons ? icons[i] : NULL, size) + (i ? size*0.25f : 0);
        return w;
    }

    int pills(float x, float y, const char * const *items, int n, int chosen, float size, float *w, const char * const *icons)
    {
        float x0 = x, h = size*1.7f;
        static vector<box> boxes;
        boxes.setsize(0);
        loopi(n)
        {
            float bw = pillwidth(items[i], icons ? icons[i] : NULL, size);
            boxes.add(box(x, y, bw, h));
            x += bw + size*0.25f;
        }
        if(w) *w = x - x0 - size*0.25f;
        return tabs(boxes.getbuf(), n, items, icons, chosen, size, max(pt(1.5f), 1.0f));
    }

    int tabs(const box *boxes, int n, const char * const *items, const char * const *icons, int chosen, float size, float outlinew)
    {
        if(n <= 0) return -1;
        int hit = -1;
        // the chosen one's colour slides to a newly chosen one
        glidestate &gs = glidefor(boxes[0]);
        glidestate *g = &gs;
        box at;
        if(chosen >= 0 && chosen < n) at = glideto(gs, boxes[chosen]);
        else gs.shown = false;
        loopi(n) if(i != chosen) drawbutton(boxes[i], icons && icons[i] && icons[i][0] ? icons[i] : NULL, items[i], size, 0x1B2130, 0xF2F4F8, 0x2A3142, PART_BG);
        if(g->shown)
        {
            const box &c = boxes[chosen];
            animstate &a = stepanim(c);
            bool settled = at.x == c.x && at.w == c.w;
            float k = settled ? animscale(a, 0.04f) : 1;
            box d = scaledbox(at, k);
            snapping = settled && !animating(a);
            fill(d, blend(0x8F2E49, 0xA3385A, smooth(a.hover)), 255, pt(6)*k);
            drawripples(c, d, pt(6)*k);
            outline(d, outlinew > 0 ? outlinew : max(pt(1.5f), 1.0f), 0xE05A7A, 255, pt(6)*k);
            snapping = true;
        }
        loopi(n)
        {
            bool on = i == chosen;
            const char *ic = icons && icons[i] && icons[i][0] ? icons[i] : NULL;
            if(drawbutton(boxes[i], ic, items[i], size, 0, on || ic ? 0xFFFFFF : 0xF2F4F8, 0, PART_FG, on && (!g->shown || g->at.x != boxes[i].x) ? 0 : 0.04f)) hit = i;
        }
        return hit;
    }

    void capturekey(int id) { captureid = id; capturecode = 0; }
    bool capturing(int id) { return captureid == id && !capturecode; }

    int capturedkey(int id)
    {
        if(captureid != id || !capturecode) return 0;
        int code = capturecode;
        captureid = -1;
        capturecode = 0;
        return code;
    }

    static box tipbox;
    static string tiptitle, tipfoot;
    static char tipbody[2048];
    static bool tipwanted = false;
    static uint tipkey = 0;
    static int tipsince = 0;

    void tooltip(const box &b, const char *title, const char *body, const char *foot)
    {
        if(!hovered(b) || down || menuid >= 0) return;
        tipwanted = true;
        tipbox = b;
        copystring(tiptitle, title ? title : "");
        copystring(tipbody, body ? body : "");
        copystring(tipfoot, foot ? foot : "");
    }

    static void drawtooltip()
    {
        if(!tipwanted) { tipkey = 0; return; }
        tipwanted = false;
        uint key = hthash(tiptitle) ^ uint(tipbox.x*7 + tipbox.y*13);
        if(key != tipkey) { tipkey = key; tipsince = totalmillis; }
        if(totalmillis - tipsince < 450) return;
        float w = pt(360), pad = pt(14), ts = pt(19), bs = pt(17), fs = pt(15);
        float bh = tipbody[0] ? textblock(tipbody, 0, 0, bs, w - 2*pad, 0xF2F4F8, 255, false) : 0;
        float h = pad + ts + (bh ? pt(8) + bh : 0) + (tipfoot[0] ? pt(10) + fs + pt(6) : 0) + pad;
        float x = clamp(mx() - pt(20), pt(8), scrw - w - pt(8)), y = tipbox.y + tipbox.h + pt(6);
        if(y + h > scrh - pt(8)) y = tipbox.y - h - pt(6);
        box all(x, y, w, h);
        fill(box(x + pt(4), y + pt(5), w, h), 0x000000, 110, pt(10));
        fill(all, 0x232A3A, 250, pt(10));
        outline(all, max(pt(1), 1.0f), 0x5A6680, 255, pt(10));
        float cy = y + pad;
        text(tiptitle, x + pad, cy, ts, 0xFFFFFF);
        cy += ts;
        if(bh) { cy += pt(8); textblock(tipbody, x + pad, cy, bs, w - 2*pad, 0xE6E9F0); cy += bh; }
        if(tipfoot[0])
        {
            cy += pt(10);
            float fx = x + pad;
            vector<char *> chips;
            explodelist(tipfoot, chips);
            loopv(chips)
            {
                float cw = textwidth(chips[i], fs) + pt(14);
                fill(box(fx, cy - pt(3), cw, fs + pt(6)), 0x10131A, 255, pt(5));
                text(chips[i], fx + pt(7), cy, fs, 0xE6E9F0);
                fx += cw + pt(6);
            }
            chips.deletearrays();
        }
    }

    void openmenu(int id, float x, float y)
    {
        menuid = id;
        menux = x;
        menuy = y;
        menuframe = frame;
    }

    int menu(int id, const char * const *items, int n, float size)
    {
        if(menuid != id || n <= 0) return -1;
        float pad = size*0.6f, rowh = size*1.8f, w = 0;
        loopi(n) w = max(w, textwidth(items[i], size));
        w += 2*pad;
        float h = n*rowh, x = min(menux, scrw - w - pt(4)), y = min(menuy, scrh - h - pt(4));
        box all(x, y, w, h);
        fill(box(x + pt(4), y + pt(4), w, h), 0x000000, 120, pt(8));
        fill(all, 0x232A3A, 255, pt(8));
        outline(all, max(pt(1), 1.0f), 0x5A6680, 255, pt(8));
        int chosen = -1;
        loopi(n)
        {
            box row(x, y + i*rowh, w, rowh);
            bool over = row.contains(mx(), my());
            animstate &a = stepanim(row, over, false);
            if(a.hover > 0) fill(row, 0x3A4459, int(255*smooth(a.hover)), pt(5));
            if(over) markhot(row);
            text(items[i], x + pad, row.y + (rowh - size)/2, size, 0xF2F4F8);
            // the click that opened the menu ends in its frame and must not pick the item it lands on
            if(over && released && frame != menuframe && row.contains(pressx, pressy)) chosen = i;
        }
        if(chosen >= 0) clicksound = true;
        if(chosen >= 0 || (released && frame != menuframe && !all.contains(mx(), my()))) menuid = -1;
        return chosen;
    }

    static void drawcursor()
    {
        static Texture *arrow = NULL;
        if(!arrow) arrow = textureload("data/guicursor.png", 3, true);
        float size = cursorsize*scrw/900.0f;
        hudshader->set();
        gle::colorf(1, 1, 1);
        glBindTexture(GL_TEXTURE_2D, arrow->id);
        // some installs ship the cursor without alpha, on black: added on, black vanishes
        if(!(arrow->type&Texture::ALPHA)) glBlendFunc(GL_ONE, GL_ONE);
        hudquad(mx(), my(), size, size);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }

    static int overcorner = -1;

    static void drawcorners()
    {
        vector<cornerbutton> &corners = cornerlist();
        if(corners.empty() || !mainmenuontop())
        {
            overcorner = -1;
            loopv(corners) corners[i].drawn = box(0, 0, 0, 0);
            return;
        }
        int hit = -1;
        float gx, gy;
        g3d_cursorpos(gx, gy);
        float size = pt(22), pad = pt(10), x = scrw - pt(12);
        loopvrev(corners)
        {
            cornerbutton &c = corners[i];
            if(c.shown && !c.shown()) { c.drawn = box(0, 0, 0, 0); continue; }
            float w = textwidth(c.label, size) + 2*pad, h = size + 2*pad*0.6f;
            c.drawn = box(x - w, pt(12), w, h);
            x -= w + pt(8);
            bool over = c.drawn.contains(gx*scrw, gy*scrh);
            if(over) hit = i;
            animstate &a = stepanim(c.drawn, over, false);
            float k = animscale(a, 0.04f);
            box d = scaledbox(c.drawn, k);
            snapping = !animating(a);
            fill(d, blend(0x1B2130, 0xE05A7A, smooth(a.hover)), 230, pt(6)*k);
            outline(d, max(pt(1), 1.0f), 0xE05A7A, 255, pt(6)*k);
            text(c.label, d.x + pad*k, d.y + (d.h - size*k)/2, size*k, 0xF2F4F8);
            snapping = true;
        }
        if(hit >= 0 && hit != overcorner) uisound("speedbraten/ui_hover", 14);
        overcorner = hit;
    }

    // the console's command line, opened over a screen, takes the keyboard while it is open
    static bool consoletyping() { return commandmillis >= 0; }

    static bool opensconsole(const char *bindaction)
    {
        return bindaction && (strstr(bindaction, "saycommand") || strstr(bindaction, "sayteamcommand") || strstr(bindaction, "toggleconsole"));
    }

    static void drawconsoleline(int w, int h)
    {
        if(!consoletyping()) return;
        // the console's lines sit at the top: their band uses last frame's height
        static int linesh = 0;
        int conw = int(w/conscale), conh = int(h/conscale), abovehud = conh - FONTH;
        fill(box(0, h - (FONTH*4)*conscale, w, (FONTH*4)*conscale), 0x0B0D12, 220);
        if(linesh > 0) fill(box(0, 0, w, (linesh + FONTH/2)*conscale), 0x0B0D12, 220);
        pushhudmatrix();
        hudmatrix.scale(conscale, conscale, 1);
        flushhudmatrix();
        int commandheight = rendercommand(FONTH/2, abovehud - FONTH/2, conw - FONTH);
        linesh = renderconsole(conw, conh, abovehud - FONTH/2 - commandheight);
        pophudmatrix();
    }

    void render(int w, int h)
    {
        submittedid = -1;
        vector<screen> &screens = screenlist();
        scrw = w;
        scrh = h;
        frame++;
        stepanims();
        hudmatrix.ortho(0, w, h, 0, -1, 1);
        resethudmatrix();
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        hudshader->set();
        gle::colorf(1, 1, 1);
        if(screens.inrange(current))
        {
            focusdrawn = false;
            blocked = false;
            zoomk = SCREENZOOM;
            fitwidth = true;
            screens[current].draw(w, h);
            fitwidth = false;
            zoomk = fadek = 1;
            blocked = false;
            drawtooltip();
            if(!focusdrawn && focus >= 0) setfocus(-1);
            clips.setsize(0);
            glDisable(GL_SCISSOR_TEST);
            drawconsoleline(w, h);
            drawcursor();
        }
        else
        {
            menucursorvalid = menushown();
            if(menucursorvalid) g3d_cursorpos(menucursorx, menucursory);
            drawcorners();
            if(panelup())
            {
                focusdrawn = false;
                blocked = !panelon;
                panel(w, h);
                zoomk = fadek = 1;
                blocked = false;
                if(panelon) drawtooltip();
                if(!focusdrawn && focus >= 0) setfocus(-1);
                clips.setsize(0);
                glDisable(GL_SCISSOR_TEST);
                if(panelon) drawcursor();
            }
        }
        drawtoasts();
        framesounds();
        pruneanims();
        loopvrev(glides) if(glides[i].seen < frame) glides.removeunordered(i);
        pressed = released = false;
        cancelledid = -1;
        wheelnotches = wheelpoints = 0;
        wheelstepped = false;
        glDisable(GL_BLEND);
    }

    bool key(int code, bool isdown, const char *bindaction)
    {
        vector<screen> &screens = screenlist();
        vector<cornerbutton> &corners = cornerlist();
        if(panelup() && !panelon)
        {
            if(code != SDLK_TAB || consoletyping()) return false;
            if(isdown) setpanelactive(true);
            return true;
        }
        if(!takesinput())
        {
            if(code != -1 || !isdown || !mainmenuontop()) return false;
            float gx, gy;
            g3d_cursorpos(gx, gy);
            loopv(corners) if(corners[i].drawn.contains(gx*scrw, gy*scrh)) { uisound("speedbraten/ui_click", 153); execute(corners[i].action); return true; }
            return false;
        }
        if(code >= 0 && focus < 0 && captureid < 0 && (consoletyping() || opensconsole(bindaction))) return false;
        if(captureid >= 0 && !capturecode && isdown)
        {
            if(code == SDLK_ESCAPE) { captureid = -1; return true; }
            if(code != -1) { capturecode = code; return true; }
            captureid = -1;
        }
        switch(code)
        {
            case -1:
                if(isdown) { down = pressed = true; pressx = mx(); pressy = my(); }
                else if(down) { down = false; released = true; }
                return true;
            case -4: case -5: return true;
            case SDLK_ESCAPE:
                if(!isdown) return true;
                if(menuid >= 0) menuid = -1;
                else if(focus >= 0) { cancelledid = focus; setfocus(-1); }
                else if(!screenlist().inrange(current)) setpanelactive(false);
                else if(screenlist()[current].back && screenlist()[current].back()) {}
                else if(history.length())
                {
                    current = history.pop();
                    captureid = -1;
                    setfocus(-1);
                }
                else closescreen();
                return true;
        }
        if(focus >= 0)
        {
            if(isdown) fieldkeys.add(code);
            return true;
        }
        if(!screens.inrange(current))
        {
            if(code == SDLK_TAB) { if(isdown) setpanelactive(false); return true; }
            // releases reach the game, so a key held when the panel took the keyboard does not stick
            return isdown;
        }
        // a key bound to this screen's own command still runs it, to close the screen again
        if(bindaction && bindaction[0] && strstr(bindaction, screens[current].name)) return false;
        return true;
    }

    bool textinput(const char *str, int len)
    {
        if(!takesinput()) return false;
        if(focus < 0 && consoletyping()) return false;
        if(focus >= 0) typed.put(str, len);
        return true;
    }

    bool movecursor(int dx, int dy)
    {
        if(!takesinput()) return false;
        const float cursorscale = 500.0f;
        cursorx = clamp(cursorx + guisens*dx*(screenh/(screenw*cursorscale)), 0.0f, 1.0f);
        cursory = clamp(cursory + guisens*dy/cursorscale, 0.0f, 1.0f);
        return true;
    }

    ICOMMAND(sbuiclose, "", (), closescreen());
    // Harness: puts the cursor at window pixel x y
    ICOMMAND(harnesscursor, "ii", (int *x, int *y), { game::tellsharness(); cursorx = clamp(*x/max(float(scrw), 1.0f), 0.0f, 1.0f); cursory = clamp(*y/max(float(scrh), 1.0f), 0.0f, 1.0f); });
}

// a movie's progress on a w x h window: label, bar (frac < 0 for none), size and its keys, given
// as "Key: what" pairs three spaces apart
void sbuiprogresscard(int w, int h, const char *label, float frac, double bytes, const char *hint)
{
    using namespace sbui;
    static const int TEXT = 0xF2F4F8, DIM = 0xB4BBC8, PINK = 0xE05A7A, BG = 0x10131A, CAP = 0x2A3142, CAPEDGE = 0x3A4459;
    float u = h/800.0f*1.3f, tsize = 14*u, ksize = 12*u, pad = 14*u;
    hudmatrix.ortho(0, w, h, 0, -1, 1);
    resethudmatrix();
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    hudshader->set();

    struct key { string cap, what; };
    vector<key> keys;
    for(const char *p = hint ? hint : ""; *p;)
    {
        const char *end = strstr(p, "   "), *stop = end ? end : p + strlen(p);
        const char *colon = (const char *)memchr(p, ':', stop - p);
        if(colon)
        {
            key &k = keys.add();
            copystring(k.cap, p, colon - p + 1);
            if(!strcmp(k.cap, "Backspace")) copystring(k.cap, "Bksp");
            const char *w = colon + 1;
            while(*w == ' ') w++;
            copystring(k.what, w, stop - w + 1);
        }
        p = stop;
        while(*p == ' ') p++;
    }
    string info;
    if(frac >= 0) formatstring(info, "%d%%   %.1f MB", int(clamp(frac, 0.0f, 1.0f)*100), bytes/1e6);
    else formatstring(info, "%.1f MB", bytes/1e6);

    float capw[8], keysw = 0;
    int nkeys = min(keys.length(), 8);
    loopi(nkeys)
    {
        capw[i] = max(21*u, textwidth(keys[i].cap, ksize) + 10*u);
        keysw += capw[i] + 6*u + textwidth(keys[i].what, tsize) + (i ? 16*u : 0);
    }
    float cw = max(max(w*0.4f, textwidth(label, tsize) + textwidth(info, tsize) + 40*u), keysw) + 2*pad;
    float rowh = tsize*1.2f, ch = pad*2 + rowh + (frac >= 0 ? 14*u : 0) + (nkeys ? 8*u + 20*u : 0);
    float cx = floorf((w - cw)/2), cy = floorf(h*0.86f - ch/2);
    fill(box(cx, cy, cw, ch), BG, 225, 12*u);
    float y = cy + pad;
    text(label, cx + pad, y, tsize, TEXT);
    text(info, cx + cw - pad - textwidth(info, tsize), y, tsize, DIM);
    y += rowh;
    if(frac >= 0)
    {
        float bw = cw - 2*pad, f = clamp(frac, 0.0f, 1.0f);
        fill(box(cx + pad, y + 4*u, bw, 6*u), CAP, 255, 3*u);
        if(f > 0) fill(box(cx + pad, y + 4*u, max(bw*f, 6*u), 6*u), PINK, 255, 3*u);
        y += 14*u;
    }
    if(nkeys)
    {
        float x = cx + (cw - keysw)/2, mid = y + 8*u + 10*u;
        loopi(nkeys)
        {
            if(i) x += 16*u;
            box b(x, mid - 10*u, capw[i], 20*u);
            fill(b, CAP, 255, 5*u);
            outline(b, max(u, 1.0f), CAPEDGE, 255, 5*u);
            text(keys[i].cap, x + (capw[i] - textwidth(keys[i].cap, ksize))/2, mid - ksize*0.62f, ksize, TEXT);
            x += capw[i] + 6*u;
            text(keys[i].what, x, mid - tsize*0.62f, tsize, DIM);
            x += textwidth(keys[i].what, tsize);
        }
    }
    glDisable(GL_BLEND);
}

void sbuirender(int w, int h) { sbui::render(w, h); }
void sbuiconline(int type, const char *line)
{
    int level = sbui::toastlevel();
    bool error = (type&CON_ERROR) != 0;
    if(level != sbui::TOAST_ALL && (level != sbui::TOAST_ERRORS || !error)) return;
    if(error) { sbui::toast(line, 2); return; }
    size_t len = strlen(line);
    if(len >= 2 && !strcmp(line + len - 2, "..")) return;
    sbui::toast(line, 1);
}
bool sbuikey(int code, bool isdown, const char *bindaction) { return sbui::key(code, isdown, bindaction); }
bool sbuitextinput(const char *str, int len) { return sbui::textinput(str, len); }
bool sbuimovecursor(int dx, int dy) { return sbui::movecursor(dx, dy); }
void sbuiwheel(float dy) { sbui::wheelmoved(dy); }
