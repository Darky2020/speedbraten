// Speedbraten's own 2D screens and their widgets (shared/sbui.h).

#include "engine.h"

FVARP(sbuiscale, 0.5f, 1, 2);
extern float guisens;
extern int cursorsize;
extern void g3d_setcursor(float x, float y);

namespace sbui
{
    enum { TI_SBUI = 1<<3, KR_SBUI = 1<<3 };

    // function statics: screens register from other files' static initializers
    struct screen { const char *name; drawfn draw; };
    static vector<screen> &screenlist() { static vector<screen> v; return v; }
    static int current = -1;

    struct cornerbutton { const char *label, *action; box drawn; };
    static vector<cornerbutton> &cornerlist() { static vector<cornerbutton> v; return v; }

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
    static float menux = 0, menuy = 0;

    void addscreen(const char *name, drawfn draw)
    {
        vector<screen> &screens = screenlist();
        loopv(screens) if(!strcmp(screens[i].name, name)) { screens[i].draw = draw; return; }
        screen &s = screens.add();
        s.name = name;
        s.draw = draw;
    }

    static void setfocus(int id)
    {
        focus = id;
        typed.setsize(0);
        fieldkeys.setsize(0);
        ::textinput(id >= 0, TI_SBUI);
        ::keyrepeat(id >= 0, KR_SBUI);
    }

    void openscreen(const char *name)
    {
        vector<screen> &screens = screenlist();
        loopv(screens) if(!strcmp(screens[i].name, name))
        {
            if(current != i)
            {
                cursorx = menucursorvalid ? menucursorx : 0.5f;
                cursory = menucursorvalid ? menucursory : 0.5f;
            }
            current = i;
            down = pressed = released = false;
            menuid = -1;
            setfocus(-1);
            return;
        }
        conoutf(CON_ERROR, "no screen named %s", name);
    }

    void closescreen()
    {
        if(current >= 0) g3d_setcursor(cursorx, cursory);
        current = -1;
        menuid = -1;
        setfocus(-1);
    }

    const char *openscreenname() { return screenlist().inrange(current) ? screenlist()[current].name : NULL; }

    void addcornerbutton(const char *label, const char *action)
    {
        vector<cornerbutton> &corners = cornerlist();
        loopv(corners) if(!strcmp(corners[i].label, label)) { corners[i].action = action; return; }
        cornerbutton &c = corners.add();
        c.label = label;
        c.action = action;
    }

    float pt(float points) { return points*scrh/800.0f*sbuiscale; }

    static float mx() { return cursorx*scrw; }
    static float my() { return cursory*scrh; }

    bool menuopen() { return menuid >= 0; }

    bool hovered(const box &b) { return b.contains(mx(), my()); }

    bool clicked(const box &b)
    {
        return released && menuid < 0 && b.contains(mx(), my()) && b.contains(pressx, pressy);
    }

    float wheel(const box &b) { return hovered(b) ? wheelnotches : 0; }

    // the outline of b with its picked corners rounded, clockwise from the top left
    static void roundpath(const box &b, float radius, int corners, vector<vec2> &out)
    {
        radius = min(radius, min(b.w, b.h)/2);
        const int steps = 6;
        static const float cx[4] = { 0, 1, 1, 0 }, cy[4] = { 0, 0, 1, 1 };
        loopi(4)
        {
            float px = b.x + cx[i]*b.w, py = b.y + cy[i]*b.h;
            if(radius <= 0 || !(corners & (1<<i))) { out.add(vec2(px, py)); continue; }
            float ox = px + (cx[i] ? -radius : radius), oy = py + (cy[i] ? -radius : radius);
            float start = M_PI + i*M_PI/2;
            loopj(steps + 1)
            {
                float a = start + j*(M_PI/2)/steps;
                out.add(vec2(ox + radius*cosf(a), oy + radius*sinf(a)));
            }
        }
    }

    void fill(const box &b, int colour, int alpha, float radius, int corners)
    {
        if(radius <= 0) { hudfillrect(b.x, b.y, b.x + b.w, b.y + b.h, colour, alpha); return; }
        vector<vec2> path;
        roundpath(b, radius, corners, path);
        hudnotextureshader->set();
        gle::colorub((colour>>16)&0xFF, (colour>>8)&0xFF, colour&0xFF, alpha);
        gle::defvertex(2);
        gle::begin(GL_TRIANGLE_FAN);
        gle::attribf(b.x + b.w/2, b.y + b.h/2);
        loopv(path) gle::attribf(path[i].x, path[i].y);
        gle::attribf(path[0].x, path[0].y);
        gle::end();
        gle::colorf(1, 1, 1);
        hudshader->set();
    }

    void outline(const box &b, float width, int colour, int alpha, float radius, int corners)
    {
        if(radius <= 0) { hudoutlinerect(b.x, b.y, b.x + b.w, b.y + b.h, width, colour, alpha); return; }
        vector<vec2> outer, inner;
        roundpath(b, radius, corners, outer);
        roundpath(b.inset(width), max(radius - width, 0.0f), corners, inner);
        if(outer.length() != inner.length()) return;
        hudnotextureshader->set();
        gle::colorub((colour>>16)&0xFF, (colour>>8)&0xFF, colour&0xFF, alpha);
        gle::defvertex(2);
        gle::begin(GL_TRIANGLE_STRIP);
        loopi(outer.length() + 1)
        {
            int k = i%outer.length();
            gle::attribf(outer[k].x, outer[k].y);
            gle::attribf(inner[k].x, inner[k].y);
        }
        gle::end();
        gle::colorf(1, 1, 1);
        hudshader->set();
    }

    float textwidth(const char *s, float size) { return text_widthf(s)*size/FONTH; }

    float textblock(const char *s, float x, float y, float size, float width, int colour, int alpha, bool draw)
    {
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

    bool image(const char *path, const box &b, int alpha, float radius, int corners)
    {
        loopv(missing) if(!strcmp(missing[i], path)) return false;
        Texture *t = textureload(path, 3, true, false);
        if(!t || t == notexture) { missing.add(newstring(path)); return false; }
        float tw = 1, th = 1, aspect = b.w/max(b.h, 1.0f), taspect = t->xs/float(max(t->ys, 1));
        if(taspect > aspect) tw = aspect/taspect; else th = taspect/aspect;
        float tx = 0.5f*(1 - tw), ty = 0.5f*(1 - th);
        hudshader->set();
        gle::colorub(255, 255, 255, alpha);
        glBindTexture(GL_TEXTURE_2D, t->id);
        vector<vec2> shape;
        roundpath(b, radius, corners, shape);
        gle::defvertex(2);
        gle::deftexcoord0();
        gle::begin(GL_TRIANGLE_FAN);
        gle::attribf(b.x + b.w/2, b.y + b.h/2); gle::attribf(tx + tw/2, ty + th/2);
        loopi(shape.length() + 1)
        {
            const vec2 &p = shape[i%shape.length()];
            gle::attribf(p.x, p.y);
            gle::attribf(tx + tw*(p.x - b.x)/b.w, ty + th*(p.y - b.y)/b.h);
        }
        gle::end();
        gle::colorf(1, 1, 1);
        return true;
    }

    static vector<box> clips;

    static void applyclip()
    {
        if(clips.empty()) { glDisable(GL_SCISSOR_TEST); return; }
        const box &c = clips.last();
        glEnable(GL_SCISSOR_TEST);
        glScissor(int(c.x), int(scrh - c.y - c.h), max(int(c.w), 0), max(int(c.h), 0));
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

    bool button(const box &b, const char *label, float size, int bg, int fg, int hoverbg)
    {
        fill(b, hovered(b) && menuid < 0 ? hoverbg : bg, 255, pt(6));
        float tw = textwidth(label, size);
        text(label, b.x + max((b.w - tw)/2, size*0.3f), b.y + (b.h - size)/2, size, fg, 255, b.w - size*0.6f);
        return clicked(b);
    }

    bool checkbox(const box &b, const char *label, bool &on, float size)
    {
        box tick(b.x, b.y + (b.h - size)/2, size, size);
        fill(tick, 0x1B2130, 255, pt(4));
        outline(tick, max(pt(1.5f), 1.0f), hovered(b) ? 0xF2F4F8 : 0x3A4459, 255, pt(4));
        if(on) fill(tick.inset(size*0.25f), 0x7EE2A8, 255, pt(2));
        text(label, b.x + size*1.4f, b.y + (b.h - size)/2, size, 0xF2F4F8);
        if(!clicked(b)) return false;
        on = !on;
        return true;
    }

    static int textlen(const char *buf) { return int(strlen(buf)); }

    static int submittedid = -1; // the field Enter was pressed in this frame

    bool submitted(int id) { return id >= 0 && submittedid == id; }

    void focusfield(int id) { setfocus(id); }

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

    struct scrollstate { int id; float offset; };
    static vector<scrollstate> scrolls;

    float scroll(int id, const box &view, float contentheight)
    {
        scrollstate *s = NULL;
        loopv(scrolls) if(scrolls[i].id == id) { s = &scrolls[i]; break; }
        if(!s) { s = &scrolls.add(); s->id = id; s->offset = 0; }
        if(menuid < 0) s->offset -= wheel(view)*pt(60);
        s->offset = clamp(s->offset, 0.0f, max(contentheight - view.h, 0.0f));
        if(contentheight > view.h)
        {
            float barh = max(view.h*view.h/contentheight, pt(30)), bary = view.y + (view.h - barh)*s->offset/(contentheight - view.h);
            fill(box(view.x + view.w - pt(6), bary, pt(4), barh), 0xF2F4F8, 120, pt(2));
        }
        return s->offset;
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
            if(over) fill(row, 0x3A4459, 255, pt(5));
            text(items[i], x + pad, row.y + (rowh - size)/2, size, 0xF2F4F8);
            if(over && released && row.contains(pressx, pressy)) chosen = i;
        }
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
        hudquad(mx(), my(), size, size);
    }

    static void drawcorners()
    {
        vector<cornerbutton> &corners = cornerlist();
        if(corners.empty() || !menushown()) return;
        float gx, gy;
        g3d_cursorpos(gx, gy);
        float size = pt(22), pad = pt(10), x = scrw - pt(12);
        loopvrev(corners)
        {
            cornerbutton &c = corners[i];
            float w = textwidth(c.label, size) + 2*pad, h = size + 2*pad*0.6f;
            c.drawn = box(x - w, pt(12), w, h);
            x -= w + pt(8);
            bool over = c.drawn.contains(gx*scrw, gy*scrh);
            fill(c.drawn, over ? 0xE05A7A : 0x1B2130, 230, pt(6));
            outline(c.drawn, max(pt(1), 1.0f), 0xE05A7A, 255, pt(6));
            text(c.label, c.drawn.x + pad, c.drawn.y + (h - size)/2, size, 0xF2F4F8);
        }
    }

    void render(int w, int h)
    {
        submittedid = -1;
        vector<screen> &screens = screenlist();
        scrw = w;
        scrh = h;
        frame++;
        hudmatrix.ortho(0, w, h, 0, -1, 1);
        resethudmatrix();
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        hudshader->set();
        gle::colorf(1, 1, 1);
        if(screens.inrange(current))
        {
            focusdrawn = false;
            screens[current].draw(w, h);
            if(!focusdrawn && focus >= 0) setfocus(-1);
            clips.setsize(0);
            glDisable(GL_SCISSOR_TEST);
            drawcursor();
        }
        else
        {
            menucursorvalid = menushown();
            if(menucursorvalid) g3d_cursorpos(menucursorx, menucursory);
            drawcorners();
        }
        pressed = released = false;
        wheelnotches = 0;
        glDisable(GL_BLEND);
    }

    bool key(int code, bool isdown, const char *bindaction)
    {
        vector<screen> &screens = screenlist();
        vector<cornerbutton> &corners = cornerlist();
        if(!screens.inrange(current))
        {
            if(code != -1 || !isdown || !menushown()) return false;
            float gx, gy;
            g3d_cursorpos(gx, gy);
            loopv(corners) if(corners[i].drawn.contains(gx*scrw, gy*scrh)) { execute(corners[i].action); return true; }
            return false;
        }
        switch(code)
        {
            case -1:
                if(isdown) { down = pressed = true; pressx = mx(); pressy = my(); }
                else if(down) { down = false; released = true; }
                return true;
            case -4: if(isdown) wheelnotches += 1; return true;
            case -5: if(isdown) wheelnotches -= 1; return true;
            case SDLK_ESCAPE:
                if(!isdown) return true;
                if(menuid >= 0) menuid = -1;
                else if(focus >= 0) setfocus(-1);
                else closescreen();
                return true;
        }
        if(focus >= 0)
        {
            if(isdown) fieldkeys.add(code);
            return true;
        }
        // a key bound to this screen's own command still runs it, to close the screen again
        if(bindaction && bindaction[0] && strstr(bindaction, screens[current].name)) return false;
        return true;
    }

    bool textinput(const char *str, int len)
    {
        if(!screenlist().inrange(current)) return false;
        if(focus >= 0) typed.put(str, len);
        return true;
    }

    bool movecursor(int dx, int dy)
    {
        if(!screenlist().inrange(current)) return false;
        const float cursorscale = 500.0f;
        cursorx = clamp(cursorx + guisens*dx*(screenh/(screenw*cursorscale)), 0.0f, 1.0f);
        cursory = clamp(cursory + guisens*dy/cursorscale, 0.0f, 1.0f);
        return true;
    }

    ICOMMAND(sbuiclose, "", (), closescreen());
}

void sbuirender(int w, int h) { sbui::render(w, h); }
bool sbuikey(int code, bool isdown, const char *bindaction) { return sbui::key(code, isdown, bindaction); }
bool sbuitextinput(const char *str, int len) { return sbui::textinput(str, len); }
bool sbuimovecursor(int dx, int dy) { return sbui::movecursor(dx, dy); }
