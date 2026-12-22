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
    extern void addscreen(const char *name, drawfn draw);
    extern void openscreen(const char *name);
    extern void closescreen();
    extern const char *openscreenname(); // NULL when none is open
    // a small button at the top right of the window while a menu is shown and no screen is open
    extern void addcornerbutton(const char *label, const char *action);

    // one point is 1/800 of the window height, times sbuiscale
    extern float pt(float points);

    // input of this frame
    extern bool hovered(const box &b);
    extern bool clicked(const box &b); // left button released over b after being pressed over b
    extern float wheel(const box &b);  // notches scrolled over b, up positive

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
    extern void beginclip(const box &b);
    extern void endclip();

    // widgets
    extern bool button(const box &b, const char *label, float size, int bg, int fg, int hoverbg);
    extern bool checkbox(const box &b, const char *label, bool &on, float size);
    // a one-line text field; id names it across frames; true when buf changed this frame.
    // Enter submits it (see submitted) and, unless FIELD_KEEPFOCUS, leaves it.
    enum { FIELD_KEEPFOCUS = 1<<0 };
    extern bool textfield(int id, const box &b, char *buf, int maxlen, const char *placeholder, float size, int flags = 0);
    extern bool submitted(int id); // Enter was pressed in field id this frame
    extern void focusfield(int id);
    // the scroll offset of a list of contentheight drawn in view, changed by the wheel over it
    extern float scroll(int id, const box &view, float contentheight);
    // a popup menu of n items, opened at x, y by openmenu; returns the item clicked, else -1.
    // While a menu is open other widgets ignore clicks; a click outside closes it.
    extern void openmenu(int id, float x, float y);
    extern int menu(int id, const char * const *items, int n, float size);
    extern bool menuopen();
}

// engine hooks
extern void sbuirender(int w, int h);
extern bool sbuikey(int code, bool isdown, const char *bindaction);
extern bool sbuitextinput(const char *str, int len);
extern bool sbuimovecursor(int dx, int dy);
// true while a 3D GUI menu is shown (engine/menus.cpp)
extern bool menushown();
