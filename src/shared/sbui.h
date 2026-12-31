// Speedbraten's own 2D screens (engine/sbui.cpp): full-screen views drawn over the game and the
// menus, with immediate-mode widgets in screen pixels. A screen registers a draw function and is
// opened and closed by name; while one is open it takes the mouse and the keyboard.

namespace sbui
{
    struct box
    {
        float x, y, w, h;
        box() : x(0), y(0), w(0), h(0) {}
        box(float x, float y, float w, float h) : x(x), y(y), w(w), h(h) {}
        bool contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
        box inset(float d) const { return box(x + d, y + d, w - 2*d, h - 2*d); }
    };

    // screens
    typedef void (*drawfn)(float w, float h);
    // back, when given, runs on Escape first: true when it stepped back within the screen, else the screen closes
    extern void addscreen(const char *name, drawfn draw, bool (*back)() = NULL);
    // a panel drawn beside the world while no screen or menu is open. It starts passive: its widgets
    // ignore input and the game keeps the mouse and keys. Tab makes it active, with the cursor and the
    // keyboard; Tab or Escape gives them back.
    extern void showpanel(drawfn draw); // NULL hides it
    extern drawfn shownpanel();
    extern bool panelactive();
    extern void setpanelactive(bool on);
    // scales pt() for the rest of the screen's draw call
    extern void zoom(float k);
    // scales the alpha of everything drawn for the rest of the draw call
    extern void fade(float k);
    extern void openscreen(const char *name);
    extern void closescreen();
    extern const char *openscreenname(); // NULL when none is open
    extern int uiopenings(); // counts the screens opening while none was open
    // closes the screen and runs cmd once the frame is drawn: a map load started while drawing
    // would show no loading screen
    extern void closeandrun(const char *cmd);
    // runs cmd once the frame is drawn, for commands that change what the frame is rendering
    extern void runlater(const char *cmd);
    extern void flushdeferred(); // runs what closeandrun/runlater left, from a point outside drawing
    // a replay starting soon after closeandrun takes the screens it closed; returntoscreens reopens them
    extern bool claimreturn();
    extern void returntoscreens();

    // console lines printed inside a scope also show as toasts: TOAST_ALL errors and results (lines ending
    // in ".." are progress and skipped), TOAST_ERRORS only errors
    enum { TOAST_NONE = 0, TOAST_ERRORS, TOAST_ALL };
    struct toastscope
    {
        int old;
        toastscope(int level);
        ~toastscope();
    };
    extern int toastlevel();
    extern void toast(const char *text, int type = 0);
    extern int run(const char *cmd); // execute, its console lines shown as toasts
    // a small button at the top right of the window while a menu is shown and no screen is open
    extern void addcornerbutton(const char *label, const char *action, int order, bool (*shown)() = NULL); // drawn left to right by order

    // one point is 1/800 of the window height, times sbuiscale
    extern float pt(float points);
    extern float maxscale();
    extern void screensize(int &w, int &h); // this frame's drawing area, the HUD's coordinates

    // input of this frame
    extern bool hovered(const box &b);
    extern bool clicked(const box &b); // left button released over b after being pressed over b
    extern float wheel(const box &b);  // notches scrolled over b, up positive
    extern void wheelmoved(float dy);
    extern float wheeldistance(const box &b); // the wheel's motion over b in this frame, in pixels, up positive

    // drawing; radius rounds the corners picked by corners
    enum { TOPLEFT = 1<<0, TOPRIGHT = 1<<1, BOTTOMRIGHT = 1<<2, BOTTOMLEFT = 1<<3, LEFT = TOPLEFT|BOTTOMLEFT, RIGHT = TOPRIGHT|BOTTOMRIGHT, ALLCORNERS = LEFT|RIGHT };
    extern void fill(const box &b, int colour, int alpha = 255, float radius = 0, int corners = ALLCORNERS);
    extern void outline(const box &b, float width, int colour, int alpha = 255, float radius = 0, int corners = ALLCORNERS);
    // text of height size px at x, y (top left); cut with "..." to maxwidth when > 0
    extern void text(const char *s, float x, float y, float size, int colour = 0xFFFFFF, int alpha = 255, float maxwidth = 0);
    extern float textwidth(const char *s, float size);
    // text wrapped to width at x, y; returns its height. Measures only when draw is false.
    extern float textblock(const char *s, float x, float y, float size, float width, int colour = 0xFFFFFF, int alpha = 255, bool draw = true);
    // an image scaled to cover b, cropped to keep its aspect; false when it can't be loaded
    extern bool image(const char *path, const box &b, int alpha = 255, float radius = 0, int corners = ALLCORNERS);
    // cell index (left to right, then down) of an image cut into cols x rows equal cells, stretched to b
    extern bool imagecell(const char *path, const box &b, int cols, int rows, int index, int alpha = 255);
    extern void imagechanged(const char *path); // a file image() could not load may exist now
    // a white outline icon from the built-in sheet (tools/iconsheet.py), tinted with colour
    extern void icon(const char *name, float x, float y, float size, int colour, int alpha = 255);
    extern int iconindex(const char *name);
    extern void beginclip(const box &b);
    extern void endclip();

    // widgets
    extern bool button(const box &b, const char *label, float size, int bg, int fg, int hoverbg);
    // an icon before the label, both centred; an empty label leaves the icon alone
    extern bool iconbutton(const box &b, const char *icon, const char *label, float size, int bg, int fg, int hoverbg);
    extern bool checkbox(const box &b, const char *label, bool &on, float size);
    // a one-line text field; id names it across frames; true when buf changed this frame.
    // Enter submits it (see submitted) and, unless FIELD_KEEPFOCUS, leaves it.
    enum { FIELD_KEEPFOCUS = 1<<0 };
    extern bool textfield(int id, const box &b, char *buf, int maxlen, const char *placeholder, float size, int flags = 0);
    extern bool submitted(int id); // Enter was pressed in field id this frame
    extern bool cancelled(int id); // Esc left field id this frame
    extern void focusfield(int id);
    extern bool hasfocus(int id);
    // the scroll offset of a list of contentheight drawn in view, changed by the wheel over it
    extern float scroll(int id, const box &view, float contentheight);
    // a popup menu of n items, opened at x, y by openmenu; returns the item clicked, else -1.
    // While a menu is open other widgets ignore clicks; a click outside closes it.
    extern void openmenu(int id, float x, float y);
    extern int menu(int id, const char * const *items, int n, float size);
    extern bool menuopen();

    // while blocked, hovered, clicked and wheel see nothing: for what is drawn under a popup
    extern void block(bool on);
    extern float mousex();
    extern float mousey();
    extern bool mousedown();
    extern bool mousereleased(); // the left button went up this frame, anywhere

    extern void triangle(float x1, float y1, float x2, float y2, float x3, float y3, int colour, int alpha = 255);
    extern void swatch(const box &b, int colour);
    // an on/off switch; true when flipped this frame
    extern bool toggle(const box &b, bool &on);
    // a number typed into field id: shows v with fmt (printf, one float), commits on Enter or
    // when the field is left; true when v changed
    extern bool numberfield(int id, const box &b, float &v, float lo, float hi, const char *fmt, float size);
    // − v + : buttons step v by step within lo..hi, the middle is a numberfield; width of the
    // whole control is returned by stepperwidth
    extern bool stepper(int id, const box &b, float &v, float lo, float hi, float step, const char *fmt, float size);
    extern float stepperwidth(float size);
    // a draggable bar for v in lo..hi; id keeps the drag across frames
    extern bool slider(int id, const box &b, float &v, float lo, float hi);
    // a row of choices at x, y, each with the icon of the same index when icons is given (an
    // empty name for none); returns the one clicked, else -1; width is stored in w when given
    extern int pills(float x, float y, const char * const *items, int n, int chosen, float size, float *w = NULL, const char * const *icons = NULL);
    extern float pillswidth(const char * const *items, int n, float size, const char * const *icons = NULL);
    // like pills, laid out by the caller in boxes; outlinew is the chosen one's outline, 0 for the default
    extern int tabs(const box *boxes, int n, const char * const *items, const char * const *icons, int chosen, float size, float outlinew = 0);
    // the next key or mouse button pressed is caught for id: Escape or a left click cancels
    extern void capturekey(int id);
    extern bool capturing(int id);
    extern int capturedkey(int id); // its key code once, else 0
    // a hint shown next to b after the mouse rests on it
    extern void tooltip(const box &b, const char *title, const char *body, const char *foot = NULL);

    // hover and press animation for a control drawn by its caller: scale is b's size (grown on
    // hover by grow, squeezed while pressed) and hover (0..1) fades its colours. Draw it between
    // pushscale(b, scale) and popscale(), and call ripples after its background for the circles
    // of its clicks.
    struct feedback { float scale, hover; };
    extern feedback animate(const box &b, float grow = 0.025f);
    extern void pushscale(const box &b, float scale);
    extern void popscale();
    extern void ripples(const box &b, float radius);
    extern int blend(int from, int to, float t);
    // where a highlight for a group's chosen item is this frame: it glides to target when the
    // choice changes; anchor (say, the group's first item) names the group across frames
    extern box glide(const box &anchor, const box &target);

    // hooks for the classic menus' sounds: classichot for the control under the cursor while
    // drawing, classicframe once all menus are drawn, classicpress on mouse down/up
    extern void classichot(const void *owner, int x, int y);
    extern void classicframe(float cx, float cy);
    extern void classicpress(bool on);
    extern void classicslide(float f);
}

// engine hooks
extern void sbuirender(int w, int h);
// a movie's progress over the window, never in the movie (engine/movie.cpp)
extern void sbuiprogresscard(int w, int h, const char *label, float frac, double bytes, const char *hint);
extern bool sbuikey(int code, bool isdown, const char *bindaction);
extern bool sbuitextinput(const char *str, int len);
extern bool sbuimovecursor(int dx, int dy);
// a wheel event's amount in notches, fractional from trackpads; the -4/-5 keys then only get swallowed
extern void sbuiwheel(float dy);
// true while a 3D GUI menu is shown (engine/menus.cpp)
extern bool menushown();
