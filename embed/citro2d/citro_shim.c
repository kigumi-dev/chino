#include <3ds.h>
#include <citro2d.h>

#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int kigumi_main(int argc, char** argv);
int32_t kg_chino_tk_activate(void* ud);
int32_t kg_chino_tk_render(void* ud);
void kg_chino_tk_event(void* ud, int64_t node, int32_t kind, int64_t iparam, const char* text);
int32_t kg_chino_tk_can_close(void* ud);
void kg_chino_tk_teardown(void* ud);

enum { EVENT_CLICK = 0, EVENT_TEXT = 1, EVENT_TOGGLE = 2, EVENT_SUBMIT = 3 };

enum { TOP_W = 400, BOTTOM_W = 320, SCREEN_H = 240, HEADER_H = 30, FOOTER_H = 24, ROW_H = 30 };

#define TEXT_SCALE 0.5f
#define TITLE_SCALE 0.68f
#define STATUS_SCALE 0.62f
#define MAX_TEXT_BUF_CAP ((size_t)256 * 1024)
#define MAX_WRAP_TOKEN ((size_t)4096)

typedef enum
{
    W_WINDOW,
    W_BOX,
    W_SCROLL,
    W_SPLIT,
    W_LABEL,
    W_BUTTON,
    W_ENTRY,
    W_TEXTAREA,
    W_CHECK,
    W_STATUS,
    W_PROGRESS,
    W_SEPARATOR,
} Kind;

typedef struct Widget Widget;

struct Widget
{
    Kind kind;
    Widget* parent;
    Widget** kids;
    int nkids;
    int cap;

    bool vertical;
    int spacing;
    int padding;
    int align;
    float fraction;
    bool grow;

    char* text;
    char* text2;
    int style;
    bool enabled;
    bool checked;
    bool editable;

    int64_t node;
    bool bound;

    int screen;
    float x, y, w, h;
    float scroll;
    float content_h;

    char** lines;
    int nlines;
    float line_h;
};

static u32 C_BG, C_TEXT, C_MUTED, C_ACCENT, C_FOCUS, C_SEPARATOR, C_CARD, C_SHADOW, C_DANGER, C_TRACK, C_HEADER_LINE;

static _Atomic(void*) g_ud;
static atomic_bool g_dirty;
static bool g_layout_dirty = true;
static bool g_quit;
static bool g_tearing_down;
static int g_sync;
static Widget* g_shown;
static Widget* g_focus;
static Widget* g_pending_input;
static Widget* g_touch_target;
static Widget* g_touch_scroll;
static bool g_touch_moved;
static int g_touch_start_x, g_touch_start_y, g_touch_last_y;
static C3D_RenderTarget* g_top;
static C3D_RenderTarget* g_bottom;
static C2D_TextBuf g_frame_buf;
static size_t g_frame_cap = 16384;
static bool g_frame_overflow;
static C2D_TextBuf g_measure_buf;
static size_t g_measure_cap = 1024;

static Widget* W(void* p) { return (Widget*)p; }

static char* dupText(const char* s)
{
    if (!s)
        s = "";
    size_t n = strlen(s);
    char* out = malloc(n + 1);
    if (out)
        memcpy(out, s, n + 1);
    return out;
}

static void setText(char** slot, const char* s)
{
    if (*slot && s && strcmp(*slot, s) == 0)
        return;
    free(*slot);
    *slot = dupText(s);
    g_layout_dirty = true;
}

static Widget* newWidget(Kind kind)
{
    Widget* w = calloc(1, sizeof(Widget));
    if (!w)
        return NULL;
    w->kind     = kind;
    w->enabled  = true;
    w->editable = true;
    w->vertical = true;
    w->align    = 3;
    w->node     = -1;
    w->text     = dupText("");
    w->text2    = dupText("");
    return w;
}

static void freeLines(Widget* w)
{
    for (int i = 0; i < w->nlines; i++)
        free(w->lines[i]);
    free(w->lines);
    w->lines  = NULL;
    w->nlines = 0;
}

static bool contains(Widget* root, Widget* w)
{
    for (; w; w = w->parent)
        if (w == root)
            return true;
    return false;
}

static void detachChild(Widget* box, Widget* child)
{
    for (int i = 0; i < box->nkids; i++)
    {
        if (box->kids[i] == child)
        {
            memmove(&box->kids[i], &box->kids[i + 1], (size_t)(box->nkids - i - 1) * sizeof(Widget*));
            box->nkids--;
            child->parent = NULL;
            g_layout_dirty = true;
            return;
        }
    }
}

static void insertChild(Widget* box, Widget* child, int pos)
{
    if (child->parent)
        detachChild(child->parent, child);
    if (box->nkids == box->cap)
    {
        int cap        = box->cap ? box->cap * 2 : 4;
        Widget** grown = realloc(box->kids, (size_t)cap * sizeof(Widget*));
        if (!grown)
            return;
        box->kids = grown;
        box->cap  = cap;
    }
    if (pos < 0)
        pos = 0;
    if (pos > box->nkids)
        pos = box->nkids;
    memmove(&box->kids[pos + 1], &box->kids[pos], (size_t)(box->nkids - pos) * sizeof(Widget*));
    box->kids[pos] = child;
    box->nkids++;
    child->parent  = box;
    g_layout_dirty = true;
}

static int indexOf(Widget* box, Widget* child)
{
    for (int i = 0; i < box->nkids; i++)
        if (box->kids[i] == child)
            return i;
    return -1;
}

static void freeWidget(Widget* w)
{
    if (!w)
        return;
    if (g_focus && contains(w, g_focus))
        g_focus = NULL;
    if (g_pending_input && contains(w, g_pending_input))
        g_pending_input = NULL;
    if (g_touch_target && contains(w, g_touch_target))
        g_touch_target = NULL;
    if (g_touch_scroll && contains(w, g_touch_scroll))
        g_touch_scroll = NULL;
    for (int i = 0; i < w->nkids; i++)
    {
        w->kids[i]->parent = NULL;
        freeWidget(w->kids[i]);
    }
    free(w->kids);
    freeLines(w);
    free(w->text);
    free(w->text2);
    free(w);
    g_layout_dirty = true;
}

static bool syncing(void) { return g_sync > 0; }

static void emit(Widget* w, int32_t kind, int64_t iparam, const char* text)
{
    void* ud = atomic_load_explicit(&g_ud, memory_order_acquire);
    if (!w->bound || syncing() || g_tearing_down || !ud)
        return;
    kg_chino_tk_event(ud, w->node, kind, iparam, text);
}

static bool focusable(Widget* w)
{
    if (!w->enabled)
        return false;
    switch (w->kind)
    {
        case W_BUTTON:
        case W_ENTRY:
        case W_CHECK:
            return true;
        case W_TEXTAREA:
            return w->editable;
        default:
            return false;
    }
}

/* ------------------------------------------------------------------------- */
/* Text                                                                       */
/* ------------------------------------------------------------------------- */

static bool parseMeasureText(C2D_Text* text, const char* s)
{
    C2D_TextBufClear(g_measure_buf);
    if (C2D_TextParse(text, g_measure_buf, s))
        return true;
    size_t need = strlen(s) + 1;
    if (need > MAX_TEXT_BUF_CAP)
        need = MAX_TEXT_BUF_CAP;
    if (need <= g_measure_cap) {
        if (g_measure_cap >= MAX_TEXT_BUF_CAP)
            return false;
        need = g_measure_cap * 2;
        if (need > MAX_TEXT_BUF_CAP)
            need = MAX_TEXT_BUF_CAP;
    }
    if (need <= g_measure_cap)
        return false;
    C2D_TextBuf grown = C2D_TextBufNew(need);
    if (!grown)
        return false;
    C2D_TextBufDelete(g_measure_buf);
    g_measure_buf = grown;
    g_measure_cap = need;
    C2D_TextBufClear(g_measure_buf);
    return C2D_TextParse(text, g_measure_buf, s);
}

static void measureText(const char* s, float scale, float* outW, float* outH)
{
    C2D_Text t;
    const char* input = s && *s ? s : " ";
    if (!parseMeasureText(&t, input))
    {
        if (outW)
            *outW = (s && *s) ? (float)strlen(s) * scale * 8.0f : 0;
        if (outH)
            *outH = scale * 32.0f;
        return;
    }
    float w = 0, h = 0;
    C2D_TextGetDimensions(&t, scale, scale, &w, &h);
    if (outW)
        *outW = (s && *s) ? w : 0;
    if (outH)
        *outH = h;
}

static void pushLine(Widget* w, const char* start, size_t len)
{
    char** grown = realloc(w->lines, (size_t)(w->nlines + 1) * sizeof(char*));
    if (!grown)
        return;
    w->lines = grown;
    char* line = malloc(len + 1);
    if (!line)
        return;
    memcpy(line, start, len);
    line[len]              = '\0';
    w->lines[w->nlines++] = line;
}

static void wrapText(Widget* w, const char* s, float scale, float maxW)
{
    freeLines(w);
    measureText("Ag", scale, NULL, &w->line_h);
    const char* p = s ? s : "";
    while (*p)
    {
        const char* nl = strchr(p, '\n');
        size_t para    = nl ? (size_t)(nl - p) : strlen(p);
        size_t used    = 0;
        size_t token_cap = para + 1;
        if (token_cap > MAX_WRAP_TOKEN)
            token_cap = MAX_WRAP_TOKEN;
        char* token    = malloc(token_cap);
        while (used < para)
        {
            if (!token)
            {
                size_t chunk = para - used;
                if (chunk > MAX_WRAP_TOKEN - 1)
                    chunk = MAX_WRAP_TOKEN - 1;
                pushLine(w, p + used, chunk);
                used += chunk;
                while (used < para && p[used] == ' ')
                    used++;
                continue;
            }
            size_t best = 0;
            size_t scan = 0;
            while (used + scan < para)
            {
                size_t next = scan;
                while (used + next < para && p[used + next] == ' ')
                    next++;
                while (used + next < para && p[used + next] != ' ')
                    next++;
                size_t copy = next;
                if (copy >= token_cap) {
                    copy = token_cap - 1;
                    while (copy > 1 && (((unsigned char)p[used + copy]) & 0xC0) == 0x80)
                        copy--;
                }
                memcpy(token, p + used, copy);
                token[copy] = '\0';
                float tw;
                measureText(token, scale, &tw, NULL);
                if (tw > maxW && best > 0)
                    break;
                if (next > copy) {
                    best = copy;
                    break;
                }
                best = next;
                scan = next;
                if (tw > maxW)
                    break;
            }
            if (best == 0)
                best = para - used;
            pushLine(w, p + used, best);
            used += best;
            while (used < para && p[used] == ' ')
                used++;
        }
        free(token);
        if (para == 0)
            pushLine(w, "", 0);
        p += para;
        if (*p == '\n')
            p++;
    }
    if (w->nlines == 0)
        pushLine(w, "", 0);
}

static void drawText(const char* s, float x, float y, float scale, u32 color, int align)
{
    if (!s || !*s)
        return;
    C2D_Text t;
    if (!C2D_TextParse(&t, g_frame_buf, s))
    {
        g_frame_overflow = true;
        C2D_DrawRectSolid(x, y, 0.5f, 12.0f, 4.0f, color);
        return;
    }
    C2D_TextOptimize(&t);
    u32 flags = C2D_WithColor;
    if (align == 1)
        flags |= C2D_AlignCenter;
    else if (align == 2)
        flags |= C2D_AlignRight;
    C2D_DrawText(&t, flags, x, y, 0.5f, scale, scale, color);
}

static void ensureFrameCapacity(void)
{
    if (!g_frame_overflow)
        return;
    if (g_frame_cap < MAX_TEXT_BUF_CAP)
    {
        size_t need = g_frame_cap * 2;
        if (need > MAX_TEXT_BUF_CAP)
            need = MAX_TEXT_BUF_CAP;
        C2D_TextBuf grown = C2D_TextBufNew(need);
        if (grown)
        {
            C2D_TextBufDelete(g_frame_buf);
            g_frame_buf = grown;
            g_frame_cap = need;
        }
    }
    g_frame_overflow = false;
}

/* ------------------------------------------------------------------------- */
/* Shapes                                                                     */
/* ------------------------------------------------------------------------- */

static void roundRect(float x, float y, float w, float h, float r, u32 color)
{
    if (w <= 0 || h <= 0)
        return;
    if (r * 2 > w)
        r = w / 2;
    if (r * 2 > h)
        r = h / 2;
    C2D_DrawRectSolid(x + r, y, 0.5f, w - 2 * r, h, color);
    C2D_DrawRectSolid(x, y + r, 0.5f, r, h - 2 * r, color);
    C2D_DrawRectSolid(x + w - r, y + r, 0.5f, r, h - 2 * r, color);
    C2D_DrawCircleSolid(x + r, y + r, 0.5f, r, color);
    C2D_DrawCircleSolid(x + w - r, y + r, 0.5f, r, color);
    C2D_DrawCircleSolid(x + r, y + h - r, 0.5f, r, color);
    C2D_DrawCircleSolid(x + w - r, y + h - r, 0.5f, r, color);
}

static u32 withAlpha(u32 color, float alpha)
{
    u32 a = (u32)((float)((color >> 24) & 0xFF) * alpha);
    return (color & 0x00FFFFFF) | (a << 24);
}

static void clipTo(int screen, float x, float y, float w, float h)
{
    C2D_Flush();
    int sw     = screen == 0 ? TOP_W : BOTTOM_W;
    int left   = SCREEN_H - (int)(y + h);
    int top    = sw - (int)(x + w);
    int right  = SCREEN_H - (int)y;
    int bottom = sw - (int)x;
    if (left < 0)
        left = 0;
    if (top < 0)
        top = 0;
    C3D_SetScissor(GPU_SCISSOR_NORMAL, (u32)left, (u32)top, (u32)right, (u32)bottom);
}

static void clipNone(void)
{
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
}

/* ------------------------------------------------------------------------- */
/* Layout                                                                     */
/* ------------------------------------------------------------------------- */

static bool grows(Widget* w) { return w->grow || w->kind == W_SCROLL || w->kind == W_STATUS || w->kind == W_SPLIT; }

static void measure(Widget* w, float availW, float* outW, float* outH);

static void measureBox(Widget* w, float availW, float* outW, float* outH)
{
    float inner = availW - 2 * w->padding;
    float tw = 0, th = 0;
    for (int i = 0; i < w->nkids; i++)
    {
        float cw, ch;
        measure(w->kids[i], w->vertical ? inner : inner, &cw, &ch);
        if (w->vertical)
        {
            th += ch;
            if (cw > tw)
                tw = cw;
        }
        else
        {
            tw += cw;
            if (ch > th)
                th = ch;
        }
    }
    if (w->nkids > 1)
    {
        if (w->vertical)
            th += (float)(w->spacing * (w->nkids - 1));
        else
            tw += (float)(w->spacing * (w->nkids - 1));
    }
    *outW = tw + 2 * w->padding;
    *outH = th + 2 * w->padding;
}

static void measure(Widget* w, float availW, float* outW, float* outH)
{
    float tw = 0, th = 0;
    switch (w->kind)
    {
        case W_WINDOW:
        case W_BOX:
        case W_SPLIT:
            measureBox(w, availW, outW, outH);
            return;
        case W_SCROLL:
            *outW = availW;
            *outH = 60;
            return;
        case W_LABEL:
            wrapText(w, w->text, TEXT_SCALE, availW);
            *outW = 0;
            for (int i = 0; i < w->nlines; i++)
            {
                float lw;
                measureText(w->lines[i], TEXT_SCALE, &lw, NULL);
                if (lw > *outW)
                    *outW = lw;
            }
            *outH = w->line_h * (float)w->nlines;
            return;
        case W_BUTTON:
            measureText(w->text, TEXT_SCALE, &tw, &th);
            *outW = tw + 28;
            *outH = ROW_H;
            return;
        case W_ENTRY:
        case W_CHECK:
            *outW = availW;
            *outH = ROW_H;
            return;
        case W_TEXTAREA:
            wrapText(w, w->text, TEXT_SCALE, availW - 16);
            *outW = availW;
            *outH = w->line_h * (float)w->nlines + 14;
            return;
        case W_STATUS:
            measureText(w->text, STATUS_SCALE, &tw, &th);
            wrapText(w, w->text2, TEXT_SCALE, availW - 16);
            *outW = availW;
            *outH = th + 6 + w->line_h * (float)w->nlines + 16;
            return;
        case W_PROGRESS:
            *outW = availW;
            *outH = 14;
            return;
        case W_SEPARATOR:
            *outW = availW;
            *outH = 9;
            return;
    }
    *outW = 0;
    *outH = 0;
}

static void arrange(Widget* w, int screen, float x, float y, float width, float height);

static void arrangeBox(Widget* w, int screen, float x, float y, float width, float height)
{
    float pad = (float)w->padding;
    float ix = x + pad, iy = y + pad, iw = width - 2 * pad, ih = height - 2 * pad;
    int n = w->nkids;
    if (n == 0)
        return;
    float* sizeMain  = calloc((size_t)n, sizeof(float));
    float* sizeCross = calloc((size_t)n, sizeof(float));
    if (!sizeMain || !sizeCross)
    {
        free(sizeMain);
        free(sizeCross);
        return;
    }
    float used   = (float)(w->spacing * (n - 1));
    int growers  = 0;
    bool isSplit = w->kind == W_SPLIT;
    for (int i = 0; i < n; i++)
    {
        float cw, ch;
        measure(w->kids[i], w->vertical ? iw : iw, &cw, &ch);
        sizeMain[i]  = w->vertical ? ch : cw;
        sizeCross[i] = w->vertical ? cw : ch;
        if (isSplit)
        {
            float firstShare = (w->vertical ? ih : iw) * w->fraction;
            sizeMain[i]      = i == 0 ? firstShare : 0;
            if (i > 0)
                growers++;
        }
        else if (grows(w->kids[i]))
        {
            growers++;
        }
        used += sizeMain[i];
    }
    float extra = (w->vertical ? ih : iw) - used;
    float cursor = w->vertical ? iy : ix;
    for (int i = 0; i < n; i++)
    {
        Widget* kid = w->kids[i];
        float main  = sizeMain[i];
        bool grower = isSplit ? i > 0 : grows(kid);
        if (grower && extra > 0 && growers > 0)
            main += extra / (float)growers;
        if (w->vertical)
        {
            float cw = w->align == 3 || kid->kind == W_ENTRY || kid->kind == W_CHECK || kid->kind == W_PROGRESS || kid->kind == W_SEPARATOR || kid->kind == W_TEXTAREA || kid->kind == W_STATUS || kid->kind == W_SCROLL || kid->kind == W_LABEL
                           ? iw
                           : fminf(sizeCross[i], iw);
            float cx = ix;
            if (cw < iw && w->align == 1)
                cx = ix + (iw - cw) / 2;
            else if (cw < iw && w->align == 2)
                cx = ix + iw - cw;
            arrange(kid, screen, cx, cursor, cw, main);
        }
        else
        {
            float ch = w->align == 3 ? ih : fminf(sizeCross[i], ih);
            float cy = iy;
            if (ch < ih && w->align == 1)
                cy = iy + (ih - ch) / 2;
            else if (ch < ih && w->align == 2)
                cy = iy + ih - ch;
            if (kid->kind == W_BUTTON && w->align == 3)
            {
                ch = ROW_H;
                cy = iy;
            }
            arrange(kid, screen, cursor, cy, main, ch);
        }
        cursor += main + (float)w->spacing;
    }
    free(sizeMain);
    free(sizeCross);
}

static void arrange(Widget* w, int screen, float x, float y, float width, float height)
{
    w->screen = screen;
    w->x      = x;
    w->y      = y;
    w->w      = width;
    w->h      = height;
    switch (w->kind)
    {
        case W_WINDOW:
        case W_BOX:
        case W_SPLIT:
            arrangeBox(w, screen, x, y, width, height);
            break;
        case W_SCROLL:
            if (w->nkids > 0)
            {
                Widget* content = w->kids[0];
                float cw, ch;
                measure(content, width - 14, &cw, &ch);
                w->content_h = ch + 8;
                float maxScroll = w->content_h - height;
                if (maxScroll < 0)
                    maxScroll = 0;
                if (w->scroll > maxScroll)
                    w->scroll = maxScroll;
                if (w->scroll < 0)
                    w->scroll = 0;
                arrange(content, screen, x + 4, y + 4 - w->scroll, width - 14, ch);
            }
            break;
        case W_LABEL:
            wrapText(w, w->text, TEXT_SCALE, width);
            break;
        case W_TEXTAREA:
            wrapText(w, w->text, TEXT_SCALE, width - 16);
            break;
        case W_STATUS:
            wrapText(w, w->text2, TEXT_SCALE, width - 16);
            break;
        default:
            break;
    }
}

static Widget* rootSplit(void)
{
    if (!g_shown || g_shown->nkids != 1)
        return NULL;
    Widget* content = g_shown->kids[0];
    if (content->kind == W_SPLIT && content->nkids == 2)
        return content;
    if (content->nkids == 1 && content->kids[0]->kind == W_SPLIT && content->kids[0]->nkids == 2)
        return content->kids[0];
    return NULL;
}

static void layout(void)
{
    g_layout_dirty = false;
    if (!g_shown || g_shown->nkids == 0)
        return;
    Widget* split = rootSplit();
    float contentTop = HEADER_H + 4;
    if (split)
    {
        arrange(split->kids[0], 0, 8, contentTop, TOP_W - 16, SCREEN_H - contentTop - FOOTER_H - 2);
        arrange(split->kids[1], 1, 6, 6, BOTTOM_W - 12, SCREEN_H - 12);
    }
    else
    {
        arrange(g_shown->kids[0], 1, 6, 6, BOTTOM_W - 12, SCREEN_H - 12);
    }
}

/* ------------------------------------------------------------------------- */
/* Focus                                                                      */
/* ------------------------------------------------------------------------- */

static bool onScreen(Widget* w)
{
    for (Widget* p = w->parent; p; p = p->parent)
    {
        if (p->kind == W_SCROLL)
        {
            if (w->y + w->h <= p->y || w->y >= p->y + p->h)
                return false;
        }
    }
    return true;
}

static void globalRect(Widget* w, float* x0, float* y0, float* x1, float* y1)
{
    float ox = w->screen == 0 ? 0 : (TOP_W - BOTTOM_W) / 2.0f;
    float oy = w->screen == 0 ? 0 : SCREEN_H;
    *x0      = ox + w->x;
    *y0      = oy + w->y;
    *x1      = *x0 + w->w;
    *y1      = *y0 + w->h;
}

typedef struct
{
    Widget** items;
    int n;
    int cap;
} List;

static void collect(Widget* w, List* out)
{
    if (!w)
        return;
    if (focusable(w))
    {
        if (out->n == out->cap)
        {
            int cap        = out->cap ? out->cap * 2 : 16;
            Widget** grown = realloc(out->items, (size_t)cap * sizeof(Widget*));
            if (!grown)
                return;
            out->items = grown;
            out->cap   = cap;
        }
        out->items[out->n++] = w;
    }
    for (int i = 0; i < w->nkids; i++)
        collect(w->kids[i], out);
}

static Widget* scrollAncestor(Widget* w)
{
    for (Widget* p = w->parent; p; p = p->parent)
        if (p->kind == W_SCROLL)
            return p;
    return NULL;
}

static void revealFocus(void)
{
    if (!g_focus)
        return;
    Widget* s = scrollAncestor(g_focus);
    if (!s)
        return;
    float top    = g_focus->y;
    float bottom = g_focus->y + g_focus->h;
    if (top < s->y)
        s->scroll -= s->y - top + 4;
    else if (bottom > s->y + s->h)
        s->scroll += bottom - (s->y + s->h) + 4;
    layout();
}

static void ensureFocus(void)
{
    if (g_focus && focusable(g_focus))
        return;
    List all = { 0 };
    collect(g_shown, &all);
    g_focus = all.n > 0 ? all.items[0] : NULL;
    free(all.items);
}

static void moveFocus(int dx, int dy)
{
    List all = { 0 };
    collect(g_shown, &all);
    if (!g_focus)
    {
        g_focus = all.n > 0 ? all.items[0] : NULL;
        free(all.items);
        return;
    }
    float fx0, fy0, fx1, fy1;
    globalRect(g_focus, &fx0, &fy0, &fx1, &fy1);
    Widget* best    = NULL;
    bool bestInBeam = false;
    float bestScore = 1e9f;
    for (int i = 0; i < all.n; i++)
    {
        Widget* c = all.items[i];
        if (c == g_focus)
            continue;
        float cx0, cy0, cx1, cy1;
        globalRect(c, &cx0, &cy0, &cx1, &cy1);
        float along;
        float gap;
        bool inBeam;
        if (dx != 0)
        {
            along  = dx > 0 ? cx0 - fx1 : fx0 - cx1;
            inBeam = cy0 < fy1 && cy1 > fy0;
            gap    = inBeam ? 0 : fminf(fabsf(cy0 - fy1), fabsf(fy0 - cy1));
        }
        else
        {
            along  = dy > 0 ? cy0 - fy1 : fy0 - cy1;
            inBeam = cx0 < fx1 && cx1 > fx0;
            gap    = inBeam ? 0 : fminf(fabsf(cx0 - fx1), fabsf(fx0 - cx1));
        }
        if (along < -1.0f)
            continue;
        float score = along + gap * 3.0f;
        if ((inBeam && !bestInBeam) || (inBeam == bestInBeam && score < bestScore))
        {
            best       = c;
            bestInBeam = inBeam;
            bestScore  = score;
        }
    }
    if (best)
        g_focus = best;
    free(all.items);
    revealFocus();
}

/* ------------------------------------------------------------------------- */
/* Activation                                                                 */
/* ------------------------------------------------------------------------- */

static void runKeyboard(Widget* w)
{
    SwkbdState kb;
    char buf[1024];
    bool multiline = w->kind == W_TEXTAREA;
    swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, (int)sizeof(buf) - 1);
    swkbdSetInitialText(&kb, w->text);
    swkbdSetHintText(&kb, w->kind == W_ENTRY ? w->text2 : "");
    if (multiline)
        swkbdSetFeatures(&kb, SWKBD_MULTILINE);
    SwkbdButton pressed = swkbdInputText(&kb, buf, sizeof(buf));
    if (pressed == SWKBD_BUTTON_CONFIRM)
    {
        setText(&w->text, buf);
        emit(w, EVENT_TEXT, 0, buf);
        if (w->kind == W_ENTRY)
            emit(w, EVENT_SUBMIT, 0, buf);
    }
}

static void activate(Widget* w)
{
    if (!w || !w->enabled)
        return;
    switch (w->kind)
    {
        case W_BUTTON:
            emit(w, EVENT_CLICK, 0, NULL);
            break;
        case W_CHECK:
            w->checked = !w->checked;
            emit(w, EVENT_TOGGLE, w->checked ? 1 : 0, NULL);
            break;
        case W_ENTRY:
        case W_TEXTAREA:
            g_pending_input = w;
            break;
        default:
            break;
    }
}

static Widget* hitTest(Widget* w, float x, float y)
{
    if (!w)
        return NULL;
    for (int i = w->nkids - 1; i >= 0; i--)
    {
        Widget* found = hitTest(w->kids[i], x, y);
        if (found)
            return found;
    }
    if (w->screen == 1 && (focusable(w) || w->kind == W_SCROLL) && x >= w->x && x < w->x + w->w && y >= w->y && y < w->y + w->h && onScreen(w))
        return w;
    return NULL;
}

static void handleTouch(u32 down, u32 held, u32 up)
{
    touchPosition t;
    hidTouchRead(&t);
    if (down & KEY_TOUCH)
    {
        g_touch_start_x = t.px;
        g_touch_start_y = t.py;
        g_touch_last_y  = t.py;
        g_touch_moved   = false;
        Widget* hit     = hitTest(g_shown, t.px, t.py);
        g_touch_target  = hit && hit->kind != W_SCROLL ? hit : NULL;
        g_touch_scroll  = hit ? (hit->kind == W_SCROLL ? hit : scrollAncestor(hit)) : NULL;
        if (g_touch_target)
            g_focus = g_touch_target;
    }
    else if ((held & KEY_TOUCH) && g_touch_scroll)
    {
        int dy = t.py - g_touch_last_y;
        if (abs(t.py - g_touch_start_y) > 6 || abs(t.px - g_touch_start_x) > 6)
            g_touch_moved = true;
        if (g_touch_moved && dy != 0)
        {
            g_touch_scroll->scroll -= (float)dy;
            g_layout_dirty = true;
        }
        g_touch_last_y = t.py;
    }
    if (up & KEY_TOUCH)
    {
        if (g_touch_target && !g_touch_moved)
            activate(g_touch_target);
        g_touch_target = NULL;
        g_touch_scroll = NULL;
    }
}

/* ------------------------------------------------------------------------- */
/* Drawing                                                                    */
/* ------------------------------------------------------------------------- */

static void drawFocusRing(Widget* w)
{
    if (w != g_focus)
        return;
    roundRect(w->x - 3, w->y - 3, w->w + 6, w->h + 6, 8, C_FOCUS);
}

static void drawWidget(Widget* w, int screen);

static void drawKids(Widget* w, int screen)
{
    for (int i = 0; i < w->nkids; i++)
        drawWidget(w->kids[i], screen);
}

static void drawSwitch(float x, float y, bool on, float alpha)
{
    roundRect(x, y, 34, 18, 9, withAlpha(on ? C_ACCENT : C_TRACK, alpha));
    C2D_DrawCircleSolid(on ? x + 25 : x + 9, y + 9, 0.5f, 7, withAlpha(C_CARD, alpha));
}

static void drawWidget(Widget* w, int screen)
{
    if (w->screen != screen && w->kind != W_WINDOW)
        return;
    float alpha = w->enabled ? 1.0f : 0.45f;
    switch (w->kind)
    {
        case W_WINDOW:
        case W_BOX:
        case W_SPLIT:
            drawKids(w, screen);
            break;
        case W_SCROLL:
            clipTo(screen, w->x, w->y, w->w, w->h);
            drawKids(w, screen);
            clipNone();
            if (w->content_h > w->h)
            {
                float barH = w->h * w->h / w->content_h;
                float barY = w->y + (w->h - barH) * (w->scroll / (w->content_h - w->h));
                roundRect(w->x + w->w - 4, barY, 3, barH, 1.5f, C_TRACK);
            }
            break;
        case W_LABEL:
            for (int i = 0; i < w->nlines; i++)
                drawText(w->lines[i], w->x, w->y + w->line_h * (float)i, TEXT_SCALE, C_TEXT, 0);
            break;
        case W_BUTTON:
        {
            drawFocusRing(w);
            u32 bg = C_CARD, fg = C_TEXT;
            if (w->style == 1)
            {
                bg = C_ACCENT;
                fg = C_CARD;
            }
            else if (w->style == 2)
            {
                fg = C_DANGER;
            }
            if (w->style != 3)
            {
                roundRect(w->x, w->y + 1.5f, w->w, w->h, 6, withAlpha(C_SHADOW, alpha));
                roundRect(w->x, w->y, w->w, w->h, 6, withAlpha(bg, alpha));
            }
            else if (w == g_focus)
            {
                roundRect(w->x, w->y, w->w, w->h, 6, C_CARD);
            }
            float th;
            measureText(w->text, TEXT_SCALE, NULL, &th);
            drawText(w->text, w->x + w->w / 2, w->y + (w->h - th) / 2, TEXT_SCALE, withAlpha(fg, alpha), 1);
            break;
        }
        case W_ENTRY:
        case W_CHECK:
        {
            if (w == g_focus)
            {
                drawFocusRing(w);
                roundRect(w->x, w->y, w->w, w->h, 6, C_CARD);
            }
            else
            {
                C2D_DrawRectSolid(w->x, w->y + w->h - 1, 0.5f, w->w, 1, C_SEPARATOR);
            }
            const char* title = w->kind == W_ENTRY ? w->text2 : w->text;
            float th;
            measureText(title, TEXT_SCALE, NULL, &th);
            float ty = w->y + (w->h - th) / 2;
            drawText(title, w->x + 10, ty, TEXT_SCALE, withAlpha(C_TEXT, alpha), 0);
            if (w->kind == W_ENTRY)
            {
                bool empty = !w->text || !*w->text;
                drawText(empty ? "Not set" : w->text, w->x + w->w - 10, ty, TEXT_SCALE, withAlpha(empty ? C_MUTED : C_ACCENT, alpha), 2);
            }
            else
            {
                drawSwitch(w->x + w->w - 44, w->y + (w->h - 18) / 2, w->checked, alpha);
            }
            break;
        }
        case W_TEXTAREA:
            drawFocusRing(w);
            roundRect(w->x, w->y, w->w, w->h, 6, C_CARD);
            for (int i = 0; i < w->nlines; i++)
                drawText(w->lines[i], w->x + 8, w->y + 7 + w->line_h * (float)i, TEXT_SCALE, withAlpha(C_TEXT, alpha), 0);
            break;
        case W_STATUS:
        {
            float th;
            measureText(w->text, STATUS_SCALE, NULL, &th);
            float total = th + 6 + w->line_h * (float)w->nlines;
            float y     = w->y + (w->h - total) / 2;
            drawText(w->text, w->x + w->w / 2, y, STATUS_SCALE, C_TEXT, 1);
            for (int i = 0; i < w->nlines; i++)
                drawText(w->lines[i], w->x + w->w / 2, y + th + 6 + w->line_h * (float)i, TEXT_SCALE, C_MUTED, 1);
            break;
        }
        case W_PROGRESS:
        {
            float f = w->fraction < 0 ? 0 : (w->fraction > 1 ? 1 : w->fraction);
            roundRect(w->x, w->y + 4, w->w, 6, 3, C_TRACK);
            if (f > 0)
                roundRect(w->x, w->y + 4, fmaxf(6, w->w * f), 6, 3, C_ACCENT);
            break;
        }
        case W_SEPARATOR:
            C2D_DrawRectSolid(w->x, w->y + 4, 0.5f, w->w, 1, C_SEPARATOR);
            break;
    }
}

static void drawHeader(const char* title, bool hints)
{
    drawText(title, 14, 6, TITLE_SCALE, C_TEXT, 0);
    C2D_DrawRectSolid(10, HEADER_H, 0.5f, TOP_W - 20, 1, C_HEADER_LINE);
    if (hints)
    {
        C2D_DrawRectSolid(10, SCREEN_H - FOOTER_H, 0.5f, TOP_W - 20, 1, C_HEADER_LINE);
        drawText(" Back    OK   START Exit", TOP_W - 14, SCREEN_H - FOOTER_H + 4, 0.45f, C_TEXT, 2);
    }
}

static void drawFrame(void)
{
    ensureFrameCapacity();
    C2D_TextBufClear(g_frame_buf);
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);

    C2D_TargetClear(g_top, C_BG);
    C2D_SceneBegin(g_top);
    drawHeader(g_shown ? g_shown->text : "", true);
    if (g_shown && rootSplit())
        drawWidget(rootSplit()->kids[0], 0);
    else if (g_focus)
        drawText(g_focus->kind == W_ENTRY ? g_focus->text2 : g_focus->text, TOP_W / 2, 100, TITLE_SCALE, C_MUTED, 1);

    C2D_TargetClear(g_bottom, C_BG);
    C2D_SceneBegin(g_bottom);
    if (g_shown && g_shown->nkids > 0)
    {
        Widget* split = rootSplit();
        drawWidget(split ? split->kids[1] : g_shown->kids[0], 1);
    }

    C3D_FrameEnd(0);
}

static void initColors(void)
{
    C_BG          = C2D_Color32(0xEB, 0xEB, 0xEB, 0xFF);
    C_TEXT        = C2D_Color32(0x2D, 0x2D, 0x2D, 0xFF);
    C_MUTED       = C2D_Color32(0x8C, 0x8C, 0x8C, 0xFF);
    C_ACCENT      = C2D_Color32(0x32, 0x50, 0xF0, 0xFF);
    C_FOCUS       = C2D_Color32(0x2C, 0xD7, 0xD9, 0xFF);
    C_SEPARATOR   = C2D_Color32(0xD0, 0xD0, 0xD0, 0xFF);
    C_CARD        = C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF);
    C_SHADOW      = C2D_Color32(0x00, 0x00, 0x00, 0x30);
    C_DANGER      = C2D_Color32(0xE8, 0x48, 0x48, 0xFF);
    C_TRACK       = C2D_Color32(0xC8, 0xC8, 0xC8, 0xFF);
    C_HEADER_LINE = C2D_Color32(0x2D, 0x2D, 0x2D, 0xFF);
}

/* ------------------------------------------------------------------------- */
/* C ABI                                                                      */
/* ------------------------------------------------------------------------- */

int32_t kg_tk_run(void* ud, const char* title)
{
    (void)title;
    if (atomic_load_explicit(&g_ud, memory_order_acquire))
        return 2;
    gfxInitDefault();
    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE))
    {
        gfxExit();
        return 1;
    }
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
    C2D_Prepare();
    g_top          = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    g_bottom       = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    g_frame_cap    = 16384;
    g_frame_overflow = false;
    g_frame_buf    = C2D_TextBufNew(g_frame_cap);
    g_measure_cap  = 1024;
    g_measure_buf  = C2D_TextBufNew(g_measure_cap);
    initColors();

    atomic_store_explicit(&g_ud, ud, memory_order_release);
    g_quit         = false;
    g_tearing_down = false;
    kg_chino_tk_activate(ud);
    layout();
    ensureFocus();

    while (!g_quit && aptMainLoop())
    {
        hidScanInput();
        u32 down = hidKeysDown();
        u32 held = hidKeysHeld();
        u32 up   = hidKeysUp();

        if ((down & KEY_START) && kg_chino_tk_can_close(ud))
            break;
        if (down & KEY_DUP)
            moveFocus(0, -1);
        if (down & KEY_DDOWN)
            moveFocus(0, 1);
        if (down & KEY_DLEFT)
            moveFocus(-1, 0);
        if (down & KEY_DRIGHT)
            moveFocus(1, 0);
        if (down & KEY_A)
            activate(g_focus);
        handleTouch(down, held, up);

        if (g_pending_input)
        {
            Widget* w       = g_pending_input;
            g_pending_input = NULL;
            runKeyboard(w);
        }
        if (atomic_exchange_explicit(&g_dirty, false, memory_order_acq_rel))
        {
            kg_chino_tk_render(ud);
        }
        if (g_layout_dirty)
            layout();
        ensureFocus();
        drawFrame();
    }

    g_tearing_down = true;
    g_sync++;
    kg_chino_tk_teardown(ud);
    g_sync--;
    atomic_store_explicit(&g_ud, NULL, memory_order_release);
    g_shown = NULL;
    g_focus = NULL;

    C2D_TextBufDelete(g_measure_buf);
    C2D_TextBufDelete(g_frame_buf);
    C2D_Fini();
    C3D_Fini();
    gfxExit();
    return 0;
}

int32_t kg_tk_space_px(int32_t level)
{
    static const int32_t px[] = { 0, 3, 8, 12 };
    return level >= 0 && level < 4 ? px[level] : 0;
}

void kg_tk_schedule(void* ud)
{
    if (ud && ud == atomic_load_explicit(&g_ud, memory_order_acquire))
        atomic_store_explicit(&g_dirty, true, memory_order_release);
}

void kg_tk_quit(void) { g_quit = true; }

void kg_tk_sync_begin(void) { g_sync++; }

void kg_tk_sync_end(void)
{
    if (g_sync > 0)
        g_sync--;
}

void* kg_tk_window_new(void) { return newWidget(W_WINDOW); }

void kg_tk_window_set_title(void* win, const char* utf8)
{
    if (win)
        setText(&W(win)->text, utf8);
}

void kg_tk_window_set_content(void* win, void* child)
{
    Widget* w = W(win);
    if (!w)
        return;
    while (w->nkids > 0)
        detachChild(w, w->kids[0]);
    if (child)
        insertChild(w, W(child), 0);
}

void kg_tk_window_present(void* win)
{
    g_shown        = W(win);
    g_layout_dirty = true;
}

void kg_tk_window_free(void* win)
{
    if (W(win) == g_shown)
        g_shown = NULL;
    freeWidget(W(win));
}

void* kg_tk_box_new(int32_t vertical, int32_t spacing)
{
    Widget* w = newWidget(W_BOX);
    if (w)
    {
        w->vertical = vertical != 0;
        w->spacing  = spacing;
    }
    return w;
}

void kg_tk_box_insert(void* box, void* child, int32_t pos)
{
    if (box && child)
        insertChild(W(box), W(child), pos);
}

void kg_tk_box_remove(void* box, void* child)
{
    if (box && child)
        detachChild(W(box), W(child));
}

void kg_tk_box_reorder(void* box, void* child, int32_t pos)
{
    if (!box || !child)
        return;
    int current = indexOf(W(box), W(child));
    if (current < 0 || current == pos)
        return;
    detachChild(W(box), W(child));
    insertChild(W(box), W(child), pos);
}

void kg_tk_box_set_spacing(void* box, int32_t spacing)
{
    if (box && W(box)->spacing != spacing)
    {
        W(box)->spacing = spacing;
        g_layout_dirty  = true;
    }
}

void kg_tk_box_set_vertical(void* box, int32_t vertical)
{
    if (box && W(box)->vertical != (vertical != 0))
    {
        W(box)->vertical = vertical != 0;
        g_layout_dirty   = true;
    }
}

void kg_tk_box_set_align(void* box, int32_t align)
{
    if (box && W(box)->align != align)
    {
        W(box)->align  = align;
        g_layout_dirty = true;
    }
}

void kg_tk_box_set_margin(void* box, int32_t margin)
{
    if (box && W(box)->padding != margin)
    {
        W(box)->padding = margin;
        g_layout_dirty  = true;
    }
}

void* kg_tk_scrolled_new(int32_t vertical)
{
    (void)vertical;
    return newWidget(W_SCROLL);
}

void kg_tk_scrolled_set_child(void* scroll, void* child) { kg_tk_window_set_content(scroll, child); }

void* kg_tk_split_new(int32_t vertical, double fraction)
{
    Widget* w = newWidget(W_SPLIT);
    if (w)
    {
        w->vertical = vertical != 0;
        w->fraction = (float)fraction;
        w->spacing  = 8;
    }
    return w;
}

void kg_tk_split_set(void* pane, int32_t vertical, double fraction, int32_t update_position)
{
    Widget* w = W(pane);
    if (!w)
        return;
    w->vertical = vertical != 0;
    if (update_position)
        w->fraction = (float)fraction;
    g_layout_dirty = true;
}

void* kg_tk_label_new(void) { return newWidget(W_LABEL); }

void kg_tk_label_set_text(void* label, const char* utf8)
{
    if (label)
        setText(&W(label)->text, utf8);
}

void* kg_tk_button_new(void) { return newWidget(W_BUTTON); }

void kg_tk_button_set_label(void* btn, const char* utf8)
{
    if (btn)
        setText(&W(btn)->text, utf8);
}

void kg_tk_button_set_style(void* btn, int32_t style)
{
    if (btn)
        W(btn)->style = style;
}

void kg_tk_button_on_click(void* btn, void* ud, int64_t node)
{
    (void)ud;
    if (btn)
    {
        W(btn)->node  = node;
        W(btn)->bound = true;
    }
}

void kg_tk_widget_set_enabled(void* w, int32_t enabled)
{
    if (w)
        W(w)->enabled = enabled != 0;
}

void kg_tk_widget_set_grow(void* w, int32_t grow)
{
    if (w)
    {
        W(w)->grow     = grow != 0;
        g_layout_dirty = true;
    }
}

void kg_tk_widget_free(void* w)
{
    Widget* widget = W(w);
    if (!widget || widget->parent)
        return;
    freeWidget(widget);
}

void* kg_tk_entry_new(void) { return newWidget(W_ENTRY); }

void kg_tk_entry_set_text(void* entry, const char* utf8)
{
    if (entry)
        setText(&W(entry)->text, utf8);
}

const char* kg_tk_entry_text(void* entry) { return entry ? W(entry)->text : NULL; }

void kg_tk_entry_set_placeholder(void* entry, const char* utf8)
{
    if (entry)
        setText(&W(entry)->text2, utf8);
}

void kg_tk_entry_on_change(void* entry, void* ud, int64_t node) { kg_tk_button_on_click(entry, ud, node); }
void kg_tk_entry_on_submit(void* entry, void* ud, int64_t node) { kg_tk_button_on_click(entry, ud, node); }

void* kg_tk_text_area_new(void) { return newWidget(W_TEXTAREA); }

void kg_tk_text_area_set(void* area, const char* utf8, int32_t editable, int32_t monospace)
{
    (void)monospace;
    Widget* w = W(area);
    if (!w)
        return;
    setText(&w->text, utf8);
    w->editable = editable != 0;
}

const char* kg_tk_text_area_text(void* area) { return area ? W(area)->text : NULL; }

void kg_tk_text_area_on_change(void* area, void* ud, int64_t node) { kg_tk_button_on_click(area, ud, node); }

void* kg_tk_check_new(int32_t active)
{
    Widget* w = newWidget(W_CHECK);
    if (w)
        w->checked = active != 0;
    return w;
}

void kg_tk_check_set_label(void* check, const char* utf8)
{
    if (check)
        setText(&W(check)->text, utf8);
}

int32_t kg_tk_check_active(void* check) { return check && W(check)->checked ? 1 : 0; }

void kg_tk_check_set_active(void* check, int32_t active)
{
    if (check)
        W(check)->checked = active != 0;
}

void kg_tk_check_on_toggle(void* check, void* ud, int64_t node) { kg_tk_button_on_click(check, ud, node); }

void* kg_tk_status_new(void) { return newWidget(W_STATUS); }

void kg_tk_status_set_title(void* page, const char* utf8)
{
    if (page)
        setText(&W(page)->text, utf8);
}

void kg_tk_status_set_description(void* page, const char* utf8)
{
    if (page)
        setText(&W(page)->text2, utf8);
}

void* kg_tk_progress_new(void) { return newWidget(W_PROGRESS); }

void kg_tk_progress_set_fraction(void* bar, double fraction)
{
    if (bar)
        W(bar)->fraction = (float)fraction;
}

void* kg_tk_separator_new(void) { return newWidget(W_SEPARATOR); }

int32_t kg_tk_supports(int32_t feature)
{
    return feature == 0 || feature == 1 ? 1 : 0;
}

void* kg_tk_dialog_new(int32_t kind)
{
    (void)kind;
    return NULL;
}

void kg_tk_dialog_set(void* dialog, const char* title, const char* message, const char* confirm_label, const char* cancel_label)
{
    (void)dialog;
    (void)title;
    (void)message;
    (void)confirm_label;
    (void)cancel_label;
}

void kg_tk_dialog_on_result(void* dialog, void* ud, int64_t node)
{
    (void)dialog;
    (void)ud;
    (void)node;
}

void kg_tk_dialog_set_open(void* dialog, int32_t open)
{
    (void)dialog;
    (void)open;
}

void kg_tk_dialog_free(void* dialog) { (void)dialog; }

int main(int argc, char** argv) { return kigumi_main(argc, argv); }
