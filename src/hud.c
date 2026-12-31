#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>
#include <stdarg.h>
#include "hud.h"
#include "config.h"
#include "debug.h"
#include "dd.h"
#include "hook.h"
#include "wndproc.h"
#include "IDirectDrawSurface.h"
#include "IDirectDrawPalette.h"

enum
{
    ANCHOR_TL, ANCHOR_TC, ANCHOR_TR,
    ANCHOR_CL, ANCHOR_C,  ANCHOR_CR,
    ANCHOR_BL, ANCHOR_BC, ANCHOR_BR
};

typedef struct HUDRECTCFG
{
    int anchor;
    int l, t, r, b;
    int fit_r;              /* right edge "fit": grow until the enlarged copy meets the next region */
    int dx, dy;
    int dx_scaled, dy_scaled; /* offsets given as "Nx": N * (scale - 1) */
} HUDRECTCFG;

typedef struct HUDOVERLAYCFG
{
    HUDRECTCFG rect;
    int hover_only;
    int stack;
    int blit;
    int text;
    int color_count;
    unsigned int colors[HUD_MAX_OVERLAY_COLORS];
} HUDOVERLAYCFG;

typedef struct HUDDIALOGCFG
{
    int border;             /* "border" frame, otherwise "corner" */
    unsigned int color;     /* 0x00RRGGBB */
    unsigned int color2;
    int radius;
} HUDDIALOGCFG;

static struct
{
    float cfg_scale;  /* 0 = auto (from the resolution) */
    int size_pct;     /* user preference on top of cfg_scale, percent */
    int filter;       /* -1 auto, 0 nearest, 1 smooth */
    float scale;      /* effective scale for the current layout */
    int min_width;
    int region_cfg_count;
    HUDRECTCFG region_cfg[HUD_MAX_REGIONS];
    int overlay_cfg_count;
    HUDOVERLAYCFG overlay_cfg[HUD_MAX_OVERLAYS];
    HUDCURSOR cursor;
    int dialog_cfg_count;
    HUDDIALOGCFG dialog_cfg[HUD_MAX_DIALOGS];
    unsigned int page_color; /* 0x00RRGGBB */
    int page_footer;        /* 0 = no page configured */
    BOOL form;
    unsigned int form_color, form_color2;
    int box_w, box_h;       /* 0 = no box configured */

    /* computed for the current resolution */
    volatile LONG width;
    volatile LONG height;
    volatile LONG active;
    int region_count;
    HUDREGION regions[HUD_MAX_REGIONS];
    int overlay_count;
    HUDOVERLAY overlays[HUD_MAX_OVERLAYS];
} g_hud;

static void hud_cap_resize();
static void hud_dialog_set(const RECT* rc, int radius);
static int hud_dialog_contains(const RECT* rc);
static void hud_page_close();
static int hud_page_configured();
static void hud_label_add(const unsigned char* bits, int pitch, const RECT* rc);
static int hud_page_is_open();
static int hud_page_on_surface(const unsigned char* bits, int pitch);
static volatile LONG g_mouse_display_x;
static volatile LONG g_mouse_display_y;

static int hud_parse_anchor(const char* s)
{
    static const struct { const char* name; int anchor; } names[] =
    {
        { "tl", ANCHOR_TL }, { "tc", ANCHOR_TC }, { "tr", ANCHOR_TR },
        { "cl", ANCHOR_CL }, { "c",  ANCHOR_C  }, { "cr", ANCHOR_CR },
        { "bl", ANCHOR_BL }, { "bc", ANCHOR_BC }, { "br", ANCHOR_BR },
    };

    for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++)
    {
        if (_stricmp(s, names[i].name) == 0)
            return names[i].anchor;
    }

    return -1;
}

/* Split a comma separated value into trimmed tokens (in place). Returns the token count. */
static int hud_tokenize(char* s, char** tok, int max_tok)
{
    int n = 0;

    for (char* p = s; p && n < max_tok; )
    {
        char* comma = strchr(p, ',');

        if (comma)
            *comma = 0;

        while (*p == ' ' || *p == '\t')
            p++;

        char* end = p + strlen(p);

        while (end > p && (end[-1] == ' ' || end[-1] == '\t'))
            *--end = 0;

        tok[n++] = p;
        p = comma ? comma + 1 : NULL;
    }

    return n;
}

/* Integer, optionally suffixed with "x" (meaning: times (scale - 1)). */
static BOOL hud_parse_int(const char* s, int* value, int* scaled)
{
    char* end = NULL;
    long v = strtol(s, &end, 10);

    if (end == s)
        return FALSE;

    if (scaled)
        *scaled = (*end == 'x' || *end == 'X');

    if (*end == 'x' || *end == 'X')
        end++;

    if (*end)
        return FALSE;

    *value = (int)v;
    return TRUE;
}

/* "anchor,left,top,right,bottom" -> c; right may be "fit". */
static BOOL hud_parse_rect(char** tok, HUDRECTCFG* c)
{
    if ((c->anchor = hud_parse_anchor(tok[0])) < 0)
        return FALSE;

    if (!hud_parse_int(tok[1], &c->l, NULL) || !hud_parse_int(tok[2], &c->t, NULL) || !hud_parse_int(tok[4], &c->b, NULL))
        return FALSE;

    if (_stricmp(tok[3], "fit") == 0)
    {
        c->fit_r = TRUE;
        c->r = 0;
        return TRUE;
    }

    return hud_parse_int(tok[3], &c->r, NULL);
}

static void hud_parse_region(const char* key, const char* s)
{
    char buf[128] = { 0 };
    char* tok[8];
    HUDRECTCFG c = { 0 };

    strncpy(buf, s, sizeof(buf) - 1);

    if (hud_tokenize(buf, tok, 8) != 5 || !hud_parse_rect(tok, &c))
    {
        TRACE("hud: ignoring invalid %s=%s\n", key, s);
        return;
    }

    if (g_hud.region_cfg_count < HUD_MAX_REGIONS)
        g_hud.region_cfg[g_hud.region_cfg_count++] = c;
}

static void hud_parse_overlay(const char* key, const char* s)
{
    char buf[192] = { 0 };
    char* tok[12];
    HUDOVERLAYCFG c = { 0 };

    strncpy(buf, s, sizeof(buf) - 1);

    if (hud_tokenize(buf, tok, 12) != 9 ||
        !hud_parse_rect(tok, &c.rect) ||
        c.rect.fit_r ||
        !hud_parse_int(tok[5], &c.rect.dx, &c.rect.dx_scaled) ||
        !hud_parse_int(tok[6], &c.rect.dy, &c.rect.dy_scaled))
    {
        TRACE("hud: ignoring invalid %s=%s\n", key, s);
        return;
    }

    const char* mode = tok[7];

    c.hover_only = _stricmp(mode, "hover") == 0;
    c.stack = _stricmp(mode, "stack") == 0;
    c.blit = _stricmp(mode, "blit") == 0;
    c.text = _stricmp(mode, "text") == 0;

    if (!c.hover_only && !c.stack && !c.blit && !c.text && _stricmp(mode, "always") != 0)
    {
        TRACE("hud: ignoring %s with unknown mode %s\n", key, mode);
        return;
    }

    for (char* t = strtok(tok[8], "|"); t && c.color_count < HUD_MAX_OVERLAY_COLORS; t = strtok(NULL, "|"))
    {
        if (strcmp(t, "*") == 0)
            continue;

        c.colors[c.color_count++] = (unsigned int)strtoul(t, NULL, 16) & 0x00FFFFFF;
    }

    if (!c.color_count && !c.blit && !c.text)
    {
        TRACE("hud: ignoring %s without colors\n", key);
        return;
    }

    if (g_hud.overlay_cfg_count < HUD_MAX_OVERLAYS)
        g_hud.overlay_cfg[g_hud.overlay_cfg_count++] = c;
}

static void hud_parse_dialog(const char* key, const char* s)
{
    char kind[16] = { 0 };
    HUDDIALOGCFG c = { 0 };

    if (sscanf(s, " %15[a-zA-Z] , %x , %x , %d", kind, &c.color, &c.color2, &c.radius) < 3 || c.radius < 0 ||
        ((c.border = _stricmp(kind, "border") == 0) == FALSE && _stricmp(kind, "corner") != 0))
    {
        TRACE("hud: ignoring invalid %s=%s\n", key, s);
        return;
    }

    if (g_hud.dialog_cfg_count < HUD_MAX_DIALOGS)
        g_hud.dialog_cfg[g_hud.dialog_cfg_count++] = c;
}

void hud_load_config()
{
    memset(&g_hud, 0, sizeof(g_hud));

    g_hud.cfg_scale = _stricmp(g_config.hud_scale, "auto") == 0 ? 0.0f : (float)atof(g_config.hud_scale);
    g_hud.size_pct = g_config.hud_size > 0 ? g_config.hud_size : 100;
    g_hud.filter = g_config.hud_filter;
    g_hud.min_width = g_config.hud_min_width;

    for (int i = 0; i < HUD_MAX_REGIONS; i++)
    {
        if (g_config.hud_region[i][0])
        {
            char key[32] = { 0 };
            _snprintf(key, sizeof(key) - 1, "hud_region%d", i + 1);
            hud_parse_region(key, g_config.hud_region[i]);
        }
    }

    for (int i = 0; i < HUD_MAX_OVERLAYS; i++)
    {
        if (g_config.hud_overlay[i][0])
        {
            char key[32] = { 0 };
            _snprintf(key, sizeof(key) - 1, "hud_overlay%d", i + 1);
            hud_parse_overlay(key, g_config.hud_overlay[i]);
        }
    }

    for (int i = 0; i < HUD_MAX_DIALOGS; i++)
    {
        if (g_config.hud_dialog[i][0])
        {
            char key[32] = { 0 };
            _snprintf(key, sizeof(key) - 1, "hud_dialog%d", i + 1);
            hud_parse_dialog(key, g_config.hud_dialog[i]);
        }
    }

    if (g_config.hud_page[0] &&
        (sscanf(g_config.hud_page, " %x , %d", &g_hud.page_color, &g_hud.page_footer) != 2 || g_hud.page_footer <= 0))
    {
        TRACE("hud: ignoring invalid hud_page=%s\n", g_config.hud_page);
        g_hud.page_footer = 0;
    }

    if (g_config.hud_form[0])
    {
        g_hud.form = sscanf(g_config.hud_form, " %x , %x", &g_hud.form_color, &g_hud.form_color2) == 2;

        if (!g_hud.form)
            TRACE("hud: ignoring invalid hud_form=%s\n", g_config.hud_form);
    }

    if (g_config.hud_box[0] &&
        (sscanf(g_config.hud_box, " %d , %d", &g_hud.box_w, &g_hud.box_h) != 2 || g_hud.box_w <= 0 || g_hud.box_h <= 0))
    {
        TRACE("hud: ignoring invalid hud_box=%s\n", g_config.hud_box);
        g_hud.box_w = 0;
    }

    if (g_config.hud_cursor[0])
    {
        char colors[128] = { 0 };
        HUDCURSOR* c = &g_hud.cursor;

        if (sscanf(g_config.hud_cursor, " %d , %d , %d , %d , %127[0-9a-fA-F|]", &c->l, &c->t, &c->r, &c->b, colors) == 5 &&
            c->r > c->l && c->b > c->t && c->r - c->l <= 256 && c->b - c->t <= 256)
        {
            for (char* tok = strtok(colors, "|"); tok && c->color_count < HUD_MAX_OVERLAY_COLORS; tok = strtok(NULL, "|"))
                c->colors[c->color_count++] = (unsigned int)strtoul(tok, NULL, 16) & 0x00FFFFFF;

            c->enabled = c->color_count > 0;
        }

        if (!c->enabled)
            TRACE("hud: ignoring invalid hud_cursor=%s\n", g_config.hud_cursor);
    }

    TRACE(
        "hud: scale=%f, min_width=%d, regions=%d, overlays=%d\n",
        g_hud.scale, g_hud.min_width, g_hud.region_cfg_count, g_hud.overlay_cfg_count);
}

static int hud_resolve_start(int v, int dim)
{
    return v < 0 ? dim + v : v;
}

static int hud_resolve_end(int v, int dim)
{
    return v <= 0 ? dim + v : v;
}

/* Resolve a configured rectangle for the given resolution. Returns FALSE if empty. */
static BOOL hud_resolve_rect(const HUDRECTCFG* c, int width, int height, HUDREGION* r)
{
    r->src_l = max(0, min(width, hud_resolve_start(c->l, width)));
    r->src_t = max(0, min(height, hud_resolve_start(c->t, height)));
    /* "fit" right edges are resolved later, once every region's enlarged copy is known */
    r->src_r = c->fit_r ? width : max(0, min(width, hud_resolve_end(c->r, width)));
    r->src_b = max(0, min(height, hud_resolve_end(c->b, height)));

    if (r->src_r <= r->src_l || r->src_b <= r->src_t)
        return FALSE;

    int col = c->anchor % 3;
    int row = c->anchor / 3;

    r->ax = col == 0 ? (float)r->src_l : col == 1 ? (r->src_l + r->src_r) / 2.0f : (float)r->src_r;
    r->ay = row == 0 ? (float)r->src_t : row == 1 ? (r->src_t + r->src_b) / 2.0f : (float)r->src_b;

    float dx = c->dx_scaled ? c->dx * (g_hud.scale - 1.0f) : (float)c->dx;
    float dy = c->dy_scaled ? c->dy * (g_hud.scale - 1.0f) : (float)c->dy;

    r->dst_l = r->ax + (r->src_l - r->ax) * g_hud.scale + dx;
    r->dst_t = r->ay + (r->src_t - r->ay) * g_hud.scale + dy;
    r->dst_r = r->ax + (r->src_r - r->ax) * g_hud.scale + dx;
    r->dst_b = r->ay + (r->src_b - r->ay) * g_hud.scale + dy;

    return TRUE;
}

int hud_update(int width, int height)
{
    if (InterlockedExchangeAdd(&g_hud.width, 0) == width &&
        InterlockedExchangeAdd(&g_hud.height, 0) == height)
    {
        return FALSE;
    }

    /* auto: 1080p native, 1440p 1.25, 4K 2.0 ... (height / 1080 in 0.25 steps), times the user size */
    float base = g_hud.cfg_scale > 0.0f ? g_hud.cfg_scale : floorf(height / 1080.0f * 4.0f + 0.5f) / 4.0f;

    g_hud.scale = base * g_hud.size_pct / 100.0f;

    BOOL enabled =
        g_hud.scale > 1.01f &&
        hud_configured() &&
        width >= g_hud.min_width &&
        height > 0;

    /* Disable mapping while the layout is being rewritten */
    InterlockedExchange(&g_hud.active, FALSE);
    hud_dialog_set(NULL, 0);
    hud_page_close();

    int region_count = 0;
    int overlay_count = 0;
    int region_cfg_index[HUD_MAX_REGIONS];

    for (int i = 0; enabled && i < g_hud.region_cfg_count; i++)
    {
        HUDREGION* r = &g_hud.regions[region_count];

        if (!hud_resolve_rect(&g_hud.region_cfg[i], width, height, r))
            continue;

        region_cfg_index[region_count] = i;

        TRACE(
            "hud: region %d src=(%d,%d)-(%d,%d) dst=(%.1f,%.1f)-(%.1f,%.1f)\n",
            region_count, r->src_l, r->src_t, r->src_r, r->src_b, r->dst_l, r->dst_t, r->dst_r, r->dst_b);

        region_count++;
    }

    /*
     * "fit" right edges: grow a (left anchored) region until its enlarged copy meets
     * the enlarged copy of the next region to its right on the same rows, or the
     * screen edge. Keeps eg. the two halves of a bottom bar seamless at any scale.
     */
    for (int i = 0; i < region_count; i++)
    {
        const HUDRECTCFG* c = &g_hud.region_cfg[region_cfg_index[i]];
        HUDREGION* r = &g_hud.regions[i];

        if (!c->fit_r || c->anchor % 3 != 0)
            continue;

        float target = (float)width;

        for (int k = 0; k < region_count; k++)
        {
            const HUDREGION* o = &g_hud.regions[k];

            if (k != i && o->dst_l > r->dst_l && o->dst_t < r->dst_b && o->dst_b > r->dst_t && o->dst_l < target)
                target = o->dst_l;
        }

        float dx = c->dx_scaled ? c->dx * (g_hud.scale - 1.0f) : (float)c->dx;

        /* round up: a slight overlap is hidden by the later region, a gap would show */
        r->src_r = max(r->src_l + 1, min(width, (int)ceilf(r->ax + (target - dx - r->ax) / g_hud.scale)));
        r->dst_r = r->ax + (r->src_r - r->ax) * g_hud.scale + dx;

        TRACE("hud: region %d fit to src_r=%d dst_r=%.1f\n", i, r->src_r, r->dst_r);
    }

    for (int i = 0; enabled && i < g_hud.overlay_cfg_count; i++)
    {
        const HUDOVERLAYCFG* c = &g_hud.overlay_cfg[i];
        HUDOVERLAY* o = &g_hud.overlays[overlay_count];

        if (!hud_resolve_rect(&c->rect, width, height, &o->rect))
            continue;

        o->hover_only = c->hover_only;
        o->stack = c->stack;
        o->blit = c->blit;
        o->text = c->text;
        o->color_count = c->color_count;
        memcpy(o->colors, c->colors, sizeof(o->colors));

        TRACE(
            "hud: overlay %d src=(%d,%d)-(%d,%d) dst=(%.1f,%.1f)-(%.1f,%.1f) %s colors=%d\n",
            overlay_count, o->rect.src_l, o->rect.src_t, o->rect.src_r, o->rect.src_b,
            o->rect.dst_l, o->rect.dst_t, o->rect.dst_r, o->rect.dst_b,
            o->hover_only ? "hover" : o->stack ? "stack" : o->blit ? "blit" : o->text ? "text" : "always", o->color_count);

        overlay_count++;
    }

    g_hud.region_count = region_count;
    g_hud.overlay_count = overlay_count;

    hud_cap_resize();

    InterlockedExchange(&g_hud.width, width);
    InterlockedExchange(&g_hud.height, height);
    InterlockedExchange(&g_hud.active, enabled && (region_count > 0 || overlay_count > 0 || g_hud.dialog_cfg_count > 0 || hud_page_configured()));

    hud_log(
        "layout %dx%d scale=%.2f enabled=%d regions=%d overlays=%d",
        width, height, g_hud.scale, enabled, region_count, overlay_count);

    if (g_config.hud_debug)
    {
        /* debug: is the game's GetCursorPos import going through our hook? */
        DWORD* slot = hook_find_main_iat_slot("user32.dll", "GetCursorPos");
        HMODULE owner = NULL;
        char owner_name[MAX_PATH] = { 0 };

        if (slot)
        {
            GetModuleHandleExA(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                (LPCSTR)*slot,
                &owner);

            GetModuleFileNameA(owner, owner_name, sizeof(owner_name) - 1);
        }

        hud_log(
            "iat GetCursorPos slot=%08lx real=%08lx owner=%s",
            slot ? (unsigned long)*slot : 0UL,
            (unsigned long)GetProcAddress(GetModuleHandleA("user32.dll"), "GetCursorPos"),
            owner_name);

        /* test only (env HUD_TEST_UNHOOK): simulate the mouse import hooks going missing in game */
        if (getenv("HUD_TEST_UNHOOK") && width >= g_hud.min_width)
        {
            static const char* names[] = { "GetCursorPos", "PeekMessageA" };

            for (int i = 0; i < 2; i++)
            {
                DWORD* s = hook_find_main_iat_slot("user32.dll", names[i]);
                DWORD op;

                if (s && VirtualProtect(s, sizeof(DWORD), PAGE_READWRITE, &op))
                {
                    *s = (DWORD)GetProcAddress(GetModuleHandleA("user32.dll"), names[i]);
                    VirtualProtect(s, sizeof(DWORD), op, &op);
                }
            }

            hud_log("test: unhooked GetCursorPos and PeekMessageA imports");
        }
    }

    return TRUE;
}

int hud_active()
{
    /* Ignore a stale layout until the renderer has seen the new resolution */
    return
        InterlockedExchangeAdd(&g_hud.active, 0) &&
        InterlockedExchangeAdd(&g_hud.width, 0) == (LONG)g_ddraw.width &&
        InterlockedExchangeAdd(&g_hud.height, 0) == (LONG)g_ddraw.height;
}

float hud_scale()
{
    return g_hud.scale;
}

int hud_region_count()
{
    return hud_active() ? g_hud.region_count : 0;
}

const HUDREGION* hud_region(int i)
{
    return &g_hud.regions[i];
}

int hud_overlay_count()
{
    return hud_active() ? g_hud.overlay_count : 0;
}

const HUDOVERLAY* hud_overlay(int i)
{
    return &g_hud.overlays[i];
}

int hud_cursor_over_regions(int x, int y)
{
    if (!hud_active())
        return FALSE;

    /* Mapped cursor positions over an enlarged region always land in its source rect */
    for (int i = 0; i < g_hud.region_count; i++)
    {
        const HUDREGION* r = &g_hud.regions[i];

        if (x >= r->src_l && x < r->src_r && y >= r->src_t && y < r->src_b)
            return TRUE;
    }

    return FALSE;
}

static int hud_in_dst(const HUDREGION* r, float px, float py)
{
    return px >= r->dst_l && px < r->dst_r && py >= r->dst_t && py < r->dst_b;
}

static int hud_in_src(const HUDREGION* r, int x, int y)
{
    return x >= r->src_l && x < r->src_r && y >= r->src_t && y < r->src_b;
}

void hud_display_to_game(int* x, int* y)
{
    if (!hud_active())
        return;

    float px = *x + 0.5f;
    float py = *y + 0.5f;
    HUDDIALOG dlg;
    HUDPAGE page;
    BOOL moved = InterlockedExchange(&g_mouse_display_x, *x) != *x;

    moved |= InterlockedExchange(&g_mouse_display_y, *y) != *y;

    BOOL have_page = hud_page(&page);

    if (have_page && moved)
        ReleaseSemaphore(g_ddraw.render.sem, 1, NULL); /* the game may be paused: redraw for the new view */

    /* An open dialog covers everything else */
    if (hud_dialog(&dlg) && hud_in_dst(&dlg.rect, px, py))
    {
        const HUDREGION* r = &dlg.rect;

        *x = max(r->src_l, min(r->src_r - 1, r->src_l + (int)floorf((px - r->dst_l) / dlg.scale)));
        *y = max(r->src_t, min(r->src_b - 1, r->src_t + (int)floorf((py - r->dst_t) / dlg.scale)));
        return;
    }

    for (int i = page.count - 1; have_page && i >= 0; i--)
    {
        const HUDREGION* r = &page.parts[i];

        if (hud_in_dst(r, px, py))
        {
            *x = max(r->src_l, min(r->src_r - 1, r->src_l + (int)floorf((px - r->dst_l) / page.scale)));
            *y = max(r->src_t, min(r->src_b - 1, r->src_t + (int)floorf((py - r->dst_t) / page.scale)));
            return;
        }
    }

    if (have_page)
        return;

    /* Later regions are drawn on top, so test them first */
    for (int i = g_hud.region_count - 1; i >= 0; i--)
    {
        const HUDREGION* r = &g_hud.regions[i];

        if (px >= r->dst_l && px < r->dst_r && py >= r->dst_t && py < r->dst_b)
        {
            int gx = (int)floorf(r->ax + (px - r->ax) / g_hud.scale);
            int gy = (int)floorf(r->ay + (py - r->ay) / g_hud.scale);

            *x = max(r->src_l, min(r->src_r - 1, gx));
            *y = max(r->src_t, min(r->src_b - 1, gy));
            return;
        }
    }
}

static int hud_in_any_dst(const HUDDIALOG* dlg, float px, float py)
{
    if (dlg && hud_in_dst(&dlg->rect, px, py))
        return TRUE;

    for (int i = 0; i < g_hud.region_count; i++)
    {
        const HUDREGION* r = &g_hud.regions[i];

        if (px >= r->dst_l && px < r->dst_r && py >= r->dst_t && py < r->dst_b)
            return TRUE;
    }

    return FALSE;
}

void hud_game_to_display(int* x, int* y)
{
    if (!hud_active())
        return;

    int w = InterlockedExchangeAdd(&g_hud.width, 0);
    int h = InterlockedExchangeAdd(&g_hud.height, 0);

    HUDPAGE page;
    BOOL have_page = hud_page(&page);

    for (int i = page.count - 1; have_page && i >= 0; i--)
    {
        const HUDREGION* r = &page.parts[i];

        if (hud_in_src(r, *x, *y))
        {
            *x = max(0, min(w - 1, (int)floorf(r->dst_l + (*x + 0.5f - r->src_l) * page.scale)));
            *y = max(0, min(h - 1, (int)floorf(r->dst_t + (*y + 0.5f - r->src_t) * page.scale)));
            return;
        }
    }

    HUDDIALOG dlg;
    int have_dlg = hud_dialog(&dlg);

    if (have_dlg && hud_in_src(&dlg.rect, *x, *y))
    {
        *x = max(0, min(w - 1, (int)floorf(dlg.rect.dst_l + (*x + 0.5f - dlg.rect.src_l) * dlg.scale)));
        *y = max(0, min(h - 1, (int)floorf(dlg.rect.dst_t + (*y + 0.5f - dlg.rect.src_t) * dlg.scale)));
        return;
    }

    if (have_page)
        return;

    /* A point inside a region's source shows up inside its enlarged copy */
    for (int i = g_hud.region_count - 1; i >= 0; i--)
    {
        const HUDREGION* r = &g_hud.regions[i];

        if (*x >= r->src_l && *x < r->src_r && *y >= r->src_t && *y < r->src_b)
        {
            float dx = r->ax + (*x + 0.5f - r->ax) * g_hud.scale;
            float dy = r->ay + (*y + 0.5f - r->ay) * g_hud.scale;

            *x = max(0, min(w - 1, (int)floorf(dx)));
            *y = max(0, min(h - 1, (int)floorf(dy)));
            return;
        }
    }

    /*
     * A point of the game world that is hidden under an enlarged region (eg. the
     * game clamping a drag to the bottom of its world view) has no visible
     * position: move it to the nearest point just outside the enlarged region,
     * otherwise reading it back would land inside the HUD and the cursor jumps.
     */
    if (!hud_in_any_dst(have_dlg ? &dlg : NULL, *x + 0.5f, *y + 0.5f))
        return;

    int best_x = *x, best_y = *y;
    int best_d = INT_MAX;

    for (int i = have_dlg ? -1 : 0; i < g_hud.region_count; i++)
    {
        const HUDREGION* r = i < 0 ? &dlg.rect : &g_hud.regions[i];

        if (!(*x + 0.5f >= r->dst_l && *x + 0.5f < r->dst_r && *y + 0.5f >= r->dst_t && *y + 0.5f < r->dst_b))
            continue;

        int cand[4][2] =
        {
            { *x, (int)ceilf(r->dst_t) - 1 },
            { *x, (int)ceilf(r->dst_b) },
            { (int)ceilf(r->dst_l) - 1, *y },
            { (int)ceilf(r->dst_r), *y },
        };

        for (int c = 0; c < 4; c++)
        {
            int cx = cand[c][0], cy = cand[c][1];

            if (cx < 0 || cy < 0 || cx >= w || cy >= h || hud_in_any_dst(have_dlg ? &dlg : NULL, cx + 0.5f, cy + 0.5f))
                continue;

            int d = abs(cx - *x) + abs(cy - *y);

            if (d < best_d)
            {
                best_d = d;
                best_x = cx;
                best_y = cy;
            }
        }
    }

    *x = best_x;
    *y = best_y;
}

static CRITICAL_SECTION g_hud_log_cs;
static volatile LONG g_hud_log_init;
static FILE* g_hud_log_file;

void hud_log(const char* fmt, ...)
{
    if (!g_config.hud_debug)
        return;

    if (InterlockedCompareExchange(&g_hud_log_init, 1, 0) == 0)
    {
        InitializeCriticalSection(&g_hud_log_cs);
        InterlockedExchange(&g_hud_log_init, 2);
    }

    while (InterlockedExchangeAdd(&g_hud_log_init, 0) != 2)
        Sleep(0);

    EnterCriticalSection(&g_hud_log_cs);

    if (!g_hud_log_file)
        g_hud_log_file = fopen("hud_debug.log", "w");

    if (g_hud_log_file)
    {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(g_hud_log_file, "%02d:%02d:%02d.%03d ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

        va_list args;
        va_start(args, fmt);
        vfprintf(g_hud_log_file, fmt, args);
        va_end(args);

        fputc('\n', g_hud_log_file);
        fflush(g_hud_log_file);
    }

    LeaveCriticalSection(&g_hud_log_cs);
}

/*
 * With hook_peekmessage=true, mouse messages are converted to game coordinates
 * when the game pulls them from the queue (GetMessage/PeekMessage) and would be
 * converted again when it dispatches them to the window procedure. Remember the
 * last few converted messages so WndProc can tell them apart.
 */
#define HUD_CONVERTED_RING 16

static struct
{
    UINT message;
    LPARAM lparam;
    LONG time;
} g_converted[HUD_CONVERTED_RING];

static volatile LONG g_converted_pos;

void hud_note_converted(UINT message, LPARAM lparam, LONG time)
{
    LONG i = InterlockedIncrement(&g_converted_pos) % HUD_CONVERTED_RING;

    g_converted[i].message = message;
    g_converted[i].lparam = lparam;
    g_converted[i].time = time;
}

int hud_was_converted(UINT message, LPARAM lparam, LONG time)
{
    for (int i = 0; i < HUD_CONVERTED_RING; i++)
    {
        if (g_converted[i].message == message && g_converted[i].lparam == lparam && g_converted[i].time == time)
            return TRUE;
    }

    return FALSE;
}

const HUDCURSOR* hud_cursor()
{
    return &g_hud.cursor;
}

int hud_point_hidden(int x, int y)
{
    if (!hud_active())
        return FALSE;

    HUDDIALOG dlg;

    if (hud_dialog(&dlg))
    {
        if (hud_in_src(&dlg.rect, x, y))
            return FALSE;

        if (hud_in_dst(&dlg.rect, x + 0.5f, y + 0.5f))
            return TRUE;
    }

    for (int i = 0; i < g_hud.region_count; i++)
    {
        const HUDREGION* r = &g_hud.regions[i];

        if (x >= r->src_l && x < r->src_r && y >= r->src_t && y < r->src_b)
            return FALSE;
    }

    return hud_in_any_dst(NULL, x + 0.5f, y + 0.5f);
}

/* ---- blit capture ("blit" overlays) ---- */

static CRITICAL_SECTION g_cap_cs; /* also guards g_dialog */
static int g_cap_writes;

/* how long captured text stays visible when frames stop redrawing it */
#define HUD_CAPTURE_HOLD_MS 600
static DWORD g_cap_layout_tick;
static volatile LONG g_cap_cs_init;

static struct
{
    int w, h;
    unsigned short* back;   /* being filled by the game thread */
    unsigned short* front;  /* last complete frame */
    int front_valid;
    int back_dirty;         /* something was captured into back since the last present */
    DWORD front_tick;       /* when front last received content */
    unsigned int front_hash; /* fingerprint of the game image around the text when it was captured */
} g_cap[HUD_MAX_OVERLAYS];

static void hud_cap_lock()
{
    if (InterlockedCompareExchange(&g_cap_cs_init, 1, 0) == 0)
    {
        InitializeCriticalSection(&g_cap_cs);
        InterlockedExchange(&g_cap_cs_init, 2);
    }

    while (InterlockedExchangeAdd(&g_cap_cs_init, 0) != 2)
        Sleep(0);

    EnterCriticalSection(&g_cap_cs);
}

static void hud_cap_unlock()
{
    LeaveCriticalSection(&g_cap_cs);
}

/* (Re)allocate capture buffers for the current layout; called from hud_update. */
static void hud_cap_resize()
{
    hud_cap_lock();

    g_cap_layout_tick = timeGetTime();

    for (int i = 0; i < HUD_MAX_OVERLAYS; i++)
    {
        int w = 0, h = 0;

        if (i < g_hud.overlay_count && (g_hud.overlays[i].blit || g_hud.overlays[i].text))
        {
            w = g_hud.overlays[i].rect.src_r - g_hud.overlays[i].rect.src_l;
            h = g_hud.overlays[i].rect.src_b - g_hud.overlays[i].rect.src_t;
        }

        if (g_cap[i].w == w && g_cap[i].h == h)
            continue;

        free(g_cap[i].back);
        free(g_cap[i].front);

        g_cap[i].back = w ? calloc((size_t)w * h, sizeof(unsigned short)) : NULL;
        g_cap[i].front = w ? calloc((size_t)w * h, sizeof(unsigned short)) : NULL;
        g_cap[i].w = g_cap[i].back && g_cap[i].front ? w : 0;
        g_cap[i].h = g_cap[i].back && g_cap[i].front ? h : 0;
        g_cap[i].back_dirty = FALSE;
        g_cap[i].front_valid = FALSE;
    }

    hud_cap_unlock();
}

int hud_capture_blt(
    const RECT* dst, const unsigned char* src, int src_pitch, const RECT* src_rc, DWORD key_low, DWORD key_high)
{
    int consumed = FALSE;

    /* sprites of a page or dialog that sit inside an overlay belong to the page or dialog */
    if (!hud_active() || hud_page_is_open() || hud_dialog_contains(dst))
        return FALSE;

    hud_cap_lock();

    for (int i = 0; i < g_hud.overlay_count; i++)
    {
        const HUDOVERLAY* o = &g_hud.overlays[i];

        if (!o->blit || !g_cap[i].w)
            continue;

        /* clip the destination to the overlay source rect */
        int l = max(dst->left, o->rect.src_l);
        int t = max(dst->top, o->rect.src_t);
        int r = min(dst->right, o->rect.src_r);
        int b = min(dst->bottom, o->rect.src_b);

        if (r <= l || b <= t)
            continue;

        for (int y = t; y < b; y++)
        {
            const unsigned char* s = src + (size_t)(src_rc->top + (y - dst->top)) * src_pitch + src_rc->left + (l - dst->left);
            unsigned short* d = g_cap[i].back + (size_t)(y - o->rect.src_t) * g_cap[i].w + (l - o->rect.src_l);

            for (int x = 0; x < r - l; x++)
            {
                if (s[x] >= key_low && s[x] <= key_high)
                    continue;

                d[x] = (unsigned short)(s[x] + 1);
            }
        }

        g_cap[i].back_dirty = TRUE;

        g_cap_writes++;

        if (dst->left >= o->rect.src_l && dst->top >= o->rect.src_t && dst->right <= o->rect.src_r && dst->bottom <= o->rect.src_b)
            consumed = TRUE;
    }

    hud_cap_unlock();

    return consumed;
}

/* Sparse fingerprint of the game image inside an overlay rect, ignoring the cursor. */
static unsigned int hud_image_hash(const HUDOVERLAY* o, const unsigned char* bits, int pitch)
{
    if (!bits)
        return 0;

    int cx = InterlockedExchangeAdd((LONG*)&g_ddraw.cursor.x, 0);
    int cy = InterlockedExchangeAdd((LONG*)&g_ddraw.cursor.y, 0);
    unsigned int h = 2166136261u;

    for (int y = o->rect.src_t; y < o->rect.src_b; y += 4)
    {
        const unsigned char* row = bits + (size_t)y * pitch;

        for (int x = o->rect.src_l; x < o->rect.src_r; x += 4)
        {
            if (x >= cx - 64 && x < cx + 96 && y >= cy - 64 && y < cy + 96)
                continue;

            h = (h ^ row[x]) * 16777619u;
        }
    }

    return h;
}

void hud_capture_present(const unsigned char* bits, int pitch)
{
    if (!hud_active())
        return;

    hud_cap_lock();

    g_cap_writes = 0;

    DWORD now = timeGetTime();

    for (int i = 0; i < g_hud.overlay_count; i++)
    {
        if (!g_cap[i].w)
            continue;

        unsigned int hash = hud_image_hash(&g_hud.overlays[i], bits, pitch);

        /*
         * Frames without the text: like the original game, where text stays in the
         * image until something is drawn over it, keep the last text while the image
         * around it is unchanged (eg. paused behind a dialog, so it then also fades
         * with the palette). If the image changed, keep it only briefly (some frames
         * skip the text, eg. with the chat input open) so it does not blink.
         */
        if (!g_cap[i].back_dirty && g_cap[i].front_valid &&
            (hash == g_cap[i].front_hash || now - g_cap[i].front_tick < HUD_CAPTURE_HOLD_MS))
        {
            continue;
        }

        if (g_cap[i].back_dirty)
        {
            g_cap[i].front_tick = now;
            g_cap[i].front_hash = hash;
        }
        else if (g_config.hud_debug && g_cap[i].front_valid)
        {
            static LONG drops;

            if (InterlockedIncrement(&drops) <= 20)
                hud_log("overlay %d: text dropped, image hash %08x -> %08x", i, g_cap[i].front_hash, hash);
        }

        g_cap[i].back_dirty = FALSE;

        unsigned short* t = g_cap[i].front;
        g_cap[i].front = g_cap[i].back;
        g_cap[i].back = t;
        g_cap[i].front_valid = TRUE;

        memset(g_cap[i].back, 0, (size_t)g_cap[i].w * g_cap[i].h * sizeof(unsigned short));
    }

    hud_cap_unlock();
}

int hud_capture_read(int i, unsigned short* out, int w, int h)
{
    int ok = FALSE;

    hud_cap_lock();

    if (i >= 0 && i < HUD_MAX_OVERLAYS && g_cap[i].front_valid && g_cap[i].w == w && g_cap[i].h == h)
    {
        memcpy(out, g_cap[i].front, (size_t)w * h * sizeof(unsigned short));
        ok = TRUE;
    }

    hud_cap_unlock();

    return ok;
}

void hud_capture_text(HDC hdc, const RECT* rc)
{
    if (g_config.hud_debug && hdc && rc)
    {
        static LONG n;

        if (rc->top < 700 && InterlockedIncrement(&n) <= 40)
        {
            DIBSECTION dbg;
            HGDIOBJ b = GetCurrentObject(hdc, OBJ_BITMAP);
            int got = b ? GetObjectA(b, sizeof(dbg), &dbg) : 0;

            hud_log(
                "text rc=(%ld,%ld)-(%ld,%ld) dc_bitmap: got=%d %ldx%ld bpp=%d bits=%p active=%d",
                rc->left, rc->top, rc->right, rc->bottom, got,
                got ? dbg.dsBm.bmWidth : 0L, got ? dbg.dsBm.bmHeight : 0L, got ? dbg.dsBm.bmBitsPixel : 0,
                got ? dbg.dsBm.bmBits : NULL, hud_active());
        }
    }

    if (!hdc || !rc || !hud_active() || hud_dialog_contains(rc))
        return;

    GdiFlush();

    /* only text drawn onto the full-size 8-bit game surface (a DIB section) */
    DIBSECTION ds;
    HGDIOBJ bmp = GetCurrentObject(hdc, OBJ_BITMAP);

    if (!bmp || GetObjectA(bmp, sizeof(ds), &ds) != sizeof(ds) || !ds.dsBm.bmBits)
        return;

    int w = ds.dsBm.bmWidth;
    int h = ds.dsBm.bmHeight;
    /* cnc-ddraw surfaces are top-down DIBs (Wine reports biHeight as positive here) */
    BOOL bottom_up = FALSE;

    /* cnc-ddraw allocates surfaces with extra guard lines below the visible area */
    if (ds.dsBm.bmBitsPixel != 8 || w != (int)g_ddraw.width || h < (int)g_ddraw.height)
        return;

    if (g_hud.form)
        hud_label_add(ds.dsBm.bmBits, ds.dsBm.bmWidthBytes, rc);

    if (hud_page_on_surface(ds.dsBm.bmBits, ds.dsBm.bmWidthBytes))
        return;

    hud_cap_lock();

    for (int i = 0; i < g_hud.overlay_count; i++)
    {
        const HUDOVERLAY* o = &g_hud.overlays[i];

        if (!o->text || !g_cap[i].w)
            continue;

        int l = max(max(rc->left, 0), o->rect.src_l);
        int t = max(max(rc->top, 0), o->rect.src_t);
        int r = min(min(rc->right, w), o->rect.src_r);
        int b = min(min(rc->bottom, (int)g_ddraw.height), o->rect.src_b);

        for (int y = t; y < b; y++)
        {
            int row = bottom_up ? h - 1 - y : y;
            const unsigned char* s = (const unsigned char*)ds.dsBm.bmBits + (size_t)row * ds.dsBm.bmWidthBytes;
            unsigned short* d = g_cap[i].back + (size_t)(y - o->rect.src_t) * g_cap[i].w - o->rect.src_l;

            for (int x = l; x < r; x++)
                d[x] = (unsigned short)(s[x] + 1);
        }

        if (r > l && b > t)
            g_cap[i].back_dirty = TRUE;

        if (g_config.hud_debug)
        {
            static LONG m;

            if (InterlockedIncrement(&m) <= 10)
            {
                int white = 0, total = 0;
                const RGBQUAD* pal = g_ddraw.primary && g_ddraw.primary->palette ? g_ddraw.primary->palette->data_rgb : NULL;

                for (int y = t; y < b; y++)
                {
                    const unsigned char* s = (const unsigned char*)ds.dsBm.bmBits + (size_t)(bottom_up ? h - 1 - y : y) * ds.dsBm.bmWidthBytes;

                    for (int x = l; x < r; x++, total++)
                        white += pal && pal[s[x]].rgbRed == 255 && pal[s[x]].rgbGreen == 255 && pal[s[x]].rgbBlue == 255;
                }

                hud_log("text capture overlay %d: copied %d px, %d white, rect (%d,%d)-(%d,%d) bottom_up=%d", i, total, white, l, t, r, b, bottom_up);
            }
        }
    }

    hud_cap_unlock();
}

int hud_smooth(float scale)
{
    if (g_hud.filter >= 0)
        return g_hud.filter > 0;

    /* sharp pixels for whole factors (2x, 3x), smooth for in between sizes */
    return fabsf(scale - floorf(scale + 0.5f)) > 0.01f;
}

/* Pixels of the game surface under a piece of GDI text, put back after capturing it. */
typedef struct HUDTEXTSAVE
{
    unsigned char* bits;
    int pitch;
    RECT rc;
    unsigned char data[1];
} HUDTEXTSAVE;

/* The full-size 8-bit game surface behind a DC, or NULL. */
static unsigned char* hud_game_dc_bits(HDC hdc, int* pitch)
{
    DIBSECTION ds;
    HGDIOBJ bmp = hdc ? GetCurrentObject(hdc, OBJ_BITMAP) : NULL;

    if (!bmp || GetObjectA(bmp, sizeof(ds), &ds) != sizeof(ds) || !ds.dsBm.bmBits)
        return NULL;

    /* cnc-ddraw surfaces: top-down 8-bit DIBs with guard lines below the visible area */
    if (ds.dsBm.bmBitsPixel != 8 || ds.dsBm.bmWidth != (int)g_ddraw.width || ds.dsBm.bmHeight < (int)g_ddraw.height)
        return NULL;

    *pitch = ds.dsBm.bmWidthBytes;
    return (unsigned char*)ds.dsBm.bmBits;
}

void* hud_text_save(HDC hdc, const RECT* rc)
{
    if (!rc || !hud_active() || hud_dialog_contains(rc))
        return NULL;

    /* only text that a "text" overlay fully contains is taken out of the game image */
    BOOL inside = FALSE;

    for (int i = 0; i < g_hud.overlay_count && !inside; i++)
    {
        const HUDOVERLAY* o = &g_hud.overlays[i];

        inside =
            o->text &&
            rc->left >= o->rect.src_l && rc->top >= o->rect.src_t &&
            rc->right <= o->rect.src_r && rc->bottom <= o->rect.src_b;
    }

    int pitch = 0;
    unsigned char* bits = inside ? hud_game_dc_bits(hdc, &pitch) : NULL;

    if (!bits || rc->right <= rc->left || rc->bottom <= rc->top || hud_page_on_surface(bits, pitch))
        return NULL;

    int w = rc->right - rc->left;
    int h = rc->bottom - rc->top;
    HUDTEXTSAVE* s = malloc(sizeof(HUDTEXTSAVE) + (size_t)w * h);

    if (!s)
        return NULL;

    s->bits = bits;
    s->pitch = pitch;
    s->rc = *rc;

    for (int y = 0; y < h; y++)
        memcpy(s->data + (size_t)y * w, bits + (size_t)(rc->top + y) * pitch + rc->left, w);

    return s;
}

void hud_text_restore(void* save)
{
    HUDTEXTSAVE* s = save;

    if (!s)
        return;

    int w = s->rc.right - s->rc.left;
    int h = s->rc.bottom - s->rc.top;

    GdiFlush();

    for (int y = 0; y < h; y++)
        memcpy(s->bits + (size_t)(s->rc.top + y) * s->pitch + s->rc.left, s->data + (size_t)y * w, w);

    free(s);
}

/* ---- open dialogs ---- */

#define HUD_DLG_MIN_W 200       /* smaller frames are buttons and lists */
#define HUD_DLG_MIN_H 60
#define HUD_DLG_PATCH 8         /* corner patches contain a square of at least this size */
#define HUD_DLG_PATCH_MAX 32
#define HUD_DLG_FRAME_MAX 40    /* max distance from a patch to the outside of the frame */
#define HUD_DLG_GAP 40          /* the game's cursor may cover this much of a border */
#define HUD_DLG_MAX_CORNERS 32

/* The image being searched, and which palette indices have the colours of the frame */
typedef struct HUDSCAN
{
    const unsigned char* bits;
    int pitch, w, h;
    unsigned char c1[256], c2[256];
} HUDSCAN;

typedef struct HUDCORNERS
{
    int count;
    POINT pt[HUD_DLG_MAX_CORNERS];
} HUDCORNERS;

static HUDDIALOG g_dialog;
static int g_dialog_open;

/* Mark the palette indices that have the given colour. */
static void hud_scan_colors(unsigned char* lut, const RGBQUAD* pal, unsigned int color)
{
    for (int i = 0; i < 256; i++)
        lut[i] = (((unsigned int)pal[i].rgbRed << 16) | ((unsigned int)pal[i].rgbGreen << 8) | pal[i].rgbBlue) == color;
}

static int hud_scan_is(const HUDSCAN* s, const unsigned char* lut, int x, int y)
{
    return x >= 0 && y >= 0 && x < s->w && y < s->h && lut[s->bits[(size_t)y * s->pitch + x]];
}

/*
 * TRUE if (x, y) is the pixel of a corner patch nearest to the middle of the dialog;
 * (dx, dy) points from there to the outside, eg. (-1, -1) for the top left patch.
 */
static int hud_scan_is_corner(const HUDSCAN* s, int x, int y, int dx, int dy)
{
    if (hud_scan_is(s, s->c1, x - dx, y) || hud_scan_is(s, s->c1, x, y - dy))
        return FALSE;

    for (int i = 0; i < HUD_DLG_PATCH; i++)
    {
        for (int k = 0; k < HUD_DLG_PATCH; k++)
        {
            if (!hud_scan_is(s, s->c1, x + dx * i, y + dy * k))
                return FALSE;
        }
    }

    return TRUE;
}

/* Follow the patch at (x, y) to its inner corner and remember it. */
static void hud_scan_add_corner(const HUDSCAN* s, HUDCORNERS* c, int x, int y, int dx, int dy)
{
    for (int i = 0; i < HUD_DLG_PATCH_MAX && hud_scan_is(s, s->c1, x - dx, y); i++)
        x -= dx;

    for (int i = 0; i < HUD_DLG_PATCH_MAX && hud_scan_is(s, s->c1, x, y - dy); i++)
        y -= dy;

    for (int i = 0; i < c->count; i++)
    {
        if (c->pt[i].x == x && c->pt[i].y == y)
            return;
    }

    if (c->count < HUD_DLG_MAX_CORNERS && hud_scan_is_corner(s, x, y, dx, dy))
    {
        c->pt[c->count].x = x;
        c->pt[c->count].y = y;
        c->count++;
    }
}

/* Distance from a patch at (x, y) to the outside of the frame in direction (dx, dy), 0 if there is no frame line. */
static int hud_scan_frame(const HUDSCAN* s, int x, int y, int dx, int dy)
{
    int last = 0;

    for (int d = 1; d <= HUD_DLG_FRAME_MAX; d++)
    {
        if (hud_scan_is(s, s->c2, x + dx * d, y + dy * d))
            last = d;
        else if (last)
            break;
    }

    return last ? last + 2 : 0;
}

/* Keep the larger of two rectangles, ignoring ones that are too small or off screen. */
static void hud_scan_keep(const HUDSCAN* s, RECT* best, int l, int t, int r, int b)
{
    if (r - l < HUD_DLG_MIN_W || b - t < HUD_DLG_MIN_H || l < 0 || t < 0 || r > s->w || b > s->h)
        return;

    if ((r - l) * (b - t) > (best->right - best->left) * (best->bottom - best->top))
        SetRect(best, l, t, r, b);
}

/* Patches at the inner corners l, t, r, b (one may be covered by the cursor): add the frame around them. */
static void hud_scan_corner_rect(const HUDSCAN* s, RECT* best, int l, int t, int r, int b)
{
    if (r - l < HUD_DLG_PATCH_MAX || b - t < HUD_DLG_MIN_H / 2)
        return;

    int out_l = 0, out_t = 0, out_r = 0, out_b = 0;

    /* the cursor can cover one spot of an edge, not all of them */
    for (int i = 1; i <= 3; i++)
    {
        int x = l + (r - l) * i / 4;
        int y = t + (b - t) * i / 4;

        out_l = max(out_l, hud_scan_frame(s, l, y, -1, 0));
        out_t = max(out_t, hud_scan_frame(s, x, t, 0, -1));
        out_r = max(out_r, hud_scan_frame(s, r, y, 1, 0));
        out_b = max(out_b, hud_scan_frame(s, x, b, 0, 1));
    }

    if (out_l && out_t && out_r && out_b)
        hud_scan_keep(s, best, l - out_l, t - out_t, r + out_r + 1, b + out_b + 1);
}

/* "corner" dialogs: patches in at least three corners of a rectangle. */
static void hud_scan_corners(const HUDSCAN* s, RECT* best)
{
    HUDCORNERS tl = { 0 }, tr = { 0 }, bl = { 0 }, br = { 0 };

    /* a patch is larger than the grid, so none can be missed */
    for (int y = 0; y < s->h; y += HUD_DLG_PATCH)
    {
        const unsigned char* row = s->bits + (size_t)y * s->pitch;

        for (int x = 0; x < s->w; x += HUD_DLG_PATCH)
        {
            if (!s->c1[row[x]])
                continue;

            hud_scan_add_corner(s, &tl, x, y, -1, -1);
            hud_scan_add_corner(s, &tr, x, y, 1, -1);
            hud_scan_add_corner(s, &bl, x, y, -1, 1);
            hud_scan_add_corner(s, &br, x, y, 1, 1);
        }
    }

    for (int i = 0; i < tl.count; i++)
    {
        for (int k = 0; k < br.count; k++)
        {
            POINT a = tl.pt[i], b = br.pt[k];

            if (hud_scan_is_corner(s, b.x, a.y, 1, -1) || hud_scan_is_corner(s, a.x, b.y, -1, 1))
                hud_scan_corner_rect(s, best, a.x, a.y, b.x, b.y);
        }
    }

    for (int i = 0; i < tr.count; i++)
    {
        for (int k = 0; k < bl.count; k++)
        {
            POINT a = tr.pt[i], b = bl.pt[k];

            if (hud_scan_is_corner(s, b.x, a.y, -1, -1) || hud_scan_is_corner(s, a.x, b.y, 1, 1))
                hud_scan_corner_rect(s, best, b.x, a.y, a.x, b.y);
        }
    }
}

/* Follow a border line from (x, y) to its end, across gaps the size of the cursor. Returns the steps taken. */
static int hud_scan_line(const HUDSCAN* s, int x, int y, int dx, int dy, int gap)
{
    int last = 0;

    for (int d = 1; d - last <= gap + 1; d++)
    {
        if (hud_scan_is(s, s->c1, x + dx * d, y + dy * d))
            last = d;
    }

    return last;
}

/* TRUE if most of the `n` pixels from (x, y) have the border colour. */
static int hud_scan_covered(const HUDSCAN* s, int x, int y, int dx, int dy, int n)
{
    int hits = 0;

    for (int d = 0; d < n; d++)
        hits += hud_scan_is(s, s->c1, x + dx * d, y + dy * d);

    return hits >= n - HUD_DLG_GAP && hits * 2 > n;
}

/* "border" dialogs: search for left edges and follow the lines around the rectangle. */
static void hud_scan_borders(const HUDSCAN* s, RECT* best)
{
    for (int y = HUD_DLG_MIN_H / 4; y < s->h; y += HUD_DLG_MIN_H / 2)
    {
        const unsigned char* row = s->bits + (size_t)y * s->pitch;

        for (int x = 0; x + HUD_DLG_MIN_W <= s->w; x++)
        {
            if (!s->c1[row[x]] || !s->c2[row[x + 2]] || s->c1[row[x + 1]])
                continue;

            /* first allow for the cursor, then without (in case a line continues by chance) */
            for (int gap = HUD_DLG_GAP; gap >= 0; gap -= HUD_DLG_GAP)
            {
                int t = y - hud_scan_line(s, x, y, 0, -1, gap);
                int b = y + hud_scan_line(s, x, y, 0, 1, gap);
                int r = x + max(hud_scan_line(s, x, t, 1, 0, gap), hud_scan_line(s, x, b, 1, 0, gap));

                if (r - x < HUD_DLG_MIN_W || b - t < HUD_DLG_MIN_H)
                    continue;

                if (hud_scan_covered(s, x, t, 0, 1, b - t + 1) &&
                    hud_scan_covered(s, r, t, 0, 1, b - t + 1) &&
                    hud_scan_covered(s, x, t, 1, 0, r - x + 1) &&
                    hud_scan_covered(s, x, b, 1, 0, r - x + 1))
                {
                    hud_scan_keep(s, best, x, t, r + 1, b + 1);
                    break;
                }
            }
        }
    }
}

/* ---- full-screen pages and forms ---- */

#define HUD_FORM_LINE_H 60      /* lists are taller than this */
#define HUD_FORM_SCROLL_W 60    /* max width of the scroll bar of a list */
#define HUD_FORM_TEXT_W 60      /* the rows of a list have text within this distance from the left */
#define HUD_FORM_FOOTER(h) ((h) / 8) /* the buttons are in this part of the screen */
#define HUD_MAX_LABELS 160      /* more than the rows of a list */
#define HUD_BOX_STEP 15         /* odd, as pictures may have black scan lines */

static struct
{
    int open;
    HUDPAGE page;                       /* without panning */
    POINT hidden[HUD_MAX_PAGE_PARTS];   /* size of what is out of view */
    int control_count;                  /* form only */
    RECT controls[HUD_MAX_PAGE_PARTS];
} g_page;

/*
 * Where the game has drawn white text last, any of it may be a label of a form: those are
 * drawn before the rest of the form, so it is too early to tell then.
 */
static struct
{
    RECT rc;
    int white;                          /* number of white pixels, 0 = unused */
} g_labels[HUD_MAX_LABELS];

static int g_label_next;

static int hud_page_configured()
{
    return g_hud.page_footer > 0 || g_hud.form || g_hud.box_w > 0;
}

/* Mouse position on screen (game pixels), the view of the page follows it */
static volatile LONG g_mouse_display_x;
static volatile LONG g_mouse_display_y;

/* TRUE if n pixels from (x, y) on are one solid line, except where the cursor covers it. */
static int hud_scan_solid(const HUDSCAN* s, const unsigned char* lut, int x, int y, int dx, int dy, int n)
{
    int misses = 0;

    for (int i = 0; i < n && misses <= HUD_DLG_GAP; i++)
        misses += !hud_scan_is(s, lut, x + dx * i, y + dy * i);

    return misses <= HUD_DLG_GAP;
}

/* Find the first and last row of the strip. Returns FALSE if there is none. */
static int hud_scan_strip(const HUDSCAN* s, int* first, int* last)
{
    int t = 0, b = s->h - 1;

    while (t < s->h && !hud_scan_solid(s, s->c1, 0, t, 1, 0, s->w))
        t++;

    while (b > t && !hud_scan_solid(s, s->c1, 0, b, 1, 0, s->w))
        b--;

    *first = t;
    *last = b;

    return b + 1 - t >= s->h / 4 && b < s->h - g_hud.page_footer;
}

/* Buttons have a second line inside of the outline */
static int hud_scan_is_button(const HUDSCAN* s, const RECT* rc)
{
    return
        rc->bottom - rc->top > 8 &&
        hud_scan_solid(s, s->c2, rc->left + 2, rc->top + 2, 1, 0, rc->right - rc->left - 4);
}

/* Find the outlined controls from row `top` on, returns how many. Buttons anywhere but at the bottom are dialogs. */
static int hud_scan_controls(const HUDSCAN* s, int top, RECT* out, int max)
{
    int min_w = s->w / 8;
    int step = min_w / 2;
    int count = 0;

    for (int y = top; y < s->h; y++)
    {
        for (int x = step; x < s->w && count < max; x += step)
        {
            if (!hud_scan_is(s, s->c1, x, y))
                continue;

            BOOL inside = FALSE;

            for (int i = 0; i < count; i++)
                inside |= PtInRect(&out[i], (POINT){ x, y });

            if (inside)
                continue;

            RECT rc = { x, y, x + 1, y + 1 };

            while (hud_scan_is(s, s->c1, rc.left - 1, y))
                rc.left--;

            while (hud_scan_is(s, s->c1, rc.right, y))
                rc.right++;

            while (hud_scan_is(s, s->c1, rc.left, rc.bottom))
                rc.bottom++;

            int w = rc.right - rc.left;
            int h = rc.bottom - rc.top;

            if (w >= min_w && h >= 8 &&
                hud_scan_solid(s, s->c1, rc.left, rc.bottom - 1, 1, 0, w) &&
                hud_scan_is(s, s->c1, rc.right - 1, rc.top + h / 4) &&
                hud_scan_is(s, s->c1, rc.right - 1, rc.top + h / 2) &&
                (y >= s->h - HUD_FORM_FOOTER(s->h) || !hud_scan_is_button(s, &rc)))
            {
                out[count++] = rc;
            }
        }
    }

    return count;
}

/* A form has at least one wide button at the bottom of the screen */
static int hud_scan_form(const HUDSCAN* s)
{
    RECT rc[HUD_MAX_PAGE_PARTS];
    int count = hud_scan_controls(s, s->h - HUD_FORM_FOOTER(s->h), rc, HUD_MAX_PAGE_PARTS);

    for (int i = 0; i < count; i++)
    {
        if (hud_scan_is_button(s, &rc[i]))
            return TRUE;
    }

    return FALSE;
}

/* TRUE if there is only a picture of the size of the box in the centre of a black screen */
static int hud_scan_box(const HUDSCAN* s)
{
    RECT rc = { (s->w - g_hud.box_w) / 2, (s->h - g_hud.box_h) / 2 };
    int inside = 0, inside_lit = 0, outside_lit = 0;

    rc.right = rc.left + g_hud.box_w;
    rc.bottom = rc.top + g_hud.box_h;

    if (rc.left < 0 || rc.top < 0)
        return FALSE;

    /* from the bottom, where the game has its bar if this is not a page */
    for (int y = s->h - 1; y >= 0; y -= HUD_BOX_STEP)
    {
        for (int x = 0; x < s->w; x += HUD_BOX_STEP)
        {
            BOOL lit = !hud_scan_is(s, s->c1, x, y);

            if (PtInRect(&rc, (POINT){ x, y }))
            {
                inside++;
                inside_lit += lit;
            }
            else if (lit && ++outside_lit > 16) /* the cursor may be there */
            {
                return FALSE;
            }
        }
    }

    return inside_lit > inside / 4;
}

/*
 * TRUE if a page is open or being drawn: the game draws the labels of a new page before
 * the renderer gets to see it, they must not be mistaken for text of an overlay.
 */
static int hud_page_on_surface(const unsigned char* bits, int pitch)
{
    const IDirectDrawSurfaceImpl* primary = g_ddraw.primary;

    if (!hud_page_configured())
        return FALSE;

    if (hud_page_is_open())
        return TRUE;

    if (!primary || !primary->palette)
        return FALSE;

    const RGBQUAD* pal = primary->palette->data_rgb;
    HUDSCAN s = { bits, pitch, (int)g_ddraw.width, (int)g_ddraw.height };

    if (g_hud.page_footer)
    {
        int t, b;

        hud_scan_colors(s.c1, pal, g_hud.page_color);

        if (hud_scan_strip(&s, &t, &b))
            return TRUE;
    }

    if (g_hud.box_w)
    {
        hud_scan_colors(s.c1, pal, 0x000000);

        if (hud_scan_box(&s))
            return TRUE;
    }

    if (g_hud.form)
    {
        hud_scan_colors(s.c1, pal, g_hud.form_color);
        hud_scan_colors(s.c2, pal, g_hud.form_color2);

        return hud_scan_form(&s);
    }

    return FALSE;
}

static void hud_page_set(const HUDPAGE* page, const POINT* hidden)
{
    hud_cap_lock();

    int changed = !g_page.open || g_page.page.count != page->count || g_page.page.scale != page->scale;

    g_page.open = TRUE;
    g_page.page = *page;
    memcpy(g_page.hidden, hidden, sizeof(g_page.hidden));

    hud_cap_unlock();

    if (!changed)
        return;

    hud_log("page parts=%d scale=%.2f", page->count, page->scale);

    for (int i = 0; i < page->count; i++)
    {
        const HUDREGION* r = &page->parts[i];

        hud_log(
            "page part src=(%d,%d)-(%d,%d) dst=(%.0f,%.0f)-(%.0f,%.0f) hidden=%ld,%ld",
            r->src_l, r->src_t, r->src_r, r->src_b, r->dst_l, r->dst_t, r->dst_r, r->dst_b, hidden[i].x, hidden[i].y);
    }
}

/* Find the strip of the page and lay out the enlarged page. Returns FALSE if it is not open. */
static int hud_page_scan(const HUDSCAN* s)
{
    int t, b;
    int footer = g_hud.page_footer;

    if (!hud_scan_strip(s, &t, &b))
        return FALSE;

    float w = (float)s->w;
    float h = (float)s->h;
    float scale = min(g_hud.scale, h / (b + 1 - t + footer));

    /* rows around the strip that fill the screen above the footer */
    int rows = min(s->h - footer, (int)ceilf((h - footer * scale) / scale));
    int top = max(0, min(s->h - footer - rows, (t + b + 1 - rows) / 2));
    int cols = (int)ceilf(w / scale);

    HUDPAGE page = { scale, 2 };
    POINT hidden[HUD_MAX_PAGE_PARTS] = { { s->w - cols, 0 } };

    page.parts[0] = (HUDREGION){ 0, top, cols, top + rows, 0.0f, 0.0f, cols * scale, rows * scale };
    page.parts[1] = (HUDREGION){ s->w - cols, s->h - footer, s->w, s->h, w - cols * scale, h - footer * scale, w, h };

    hud_page_set(&page, hidden);

    return TRUE;
}

/* Enlarge the box around the centre of the screen. Returns FALSE if it is not open. */
static int hud_box_scan(const HUDSCAN* s)
{
    if (!hud_scan_box(s))
        return FALSE;

    int bw = g_hud.box_w;
    int bh = g_hud.box_h;
    int l = (s->w - bw) / 2;
    int t = (s->h - bh) / 2;
    HUDPAGE page = { min(g_hud.scale, min((float)s->w / bw, (float)s->h / bh)), 1 };
    POINT hidden[HUD_MAX_PAGE_PARTS] = { 0 };
    float x = floorf((s->w - bw * page.scale) / 2);
    float y = floorf((s->h - bh * page.scale) / 2);

    page.parts[0] = (HUDREGION){ l, t, l + bw, t + bh, x, y, x + bw * page.scale, y + bh * page.scale };

    hud_page_set(&page, hidden);

    return TRUE;
}

/* White pixels in rc, to tell whether a label is still there */
static int hud_scan_white(const HUDSCAN* s, const RECT* rc)
{
    int count = 0;

    for (int y = rc->top; y < rc->bottom; y++)
    {
        for (int x = rc->left; x < rc->right; x++)
            count += hud_scan_is(s, s->c1, x, y);
    }

    return count;
}

static void hud_label_add(const unsigned char* bits, int pitch, const RECT* rc)
{
    const IDirectDrawSurfaceImpl* primary = g_ddraw.primary;
    RECT tmp;

    if (!primary || !primary->palette)
        return;

    HUDSCAN s = { bits, pitch, (int)g_ddraw.width, (int)g_ddraw.height };

    hud_scan_colors(s.c1, primary->palette->data_rgb, 0xFFFFFF);

    int white = hud_scan_white(&s, rc);

    if (!white)
        return;

    hud_cap_lock();

    /* it replaces what was there before */
    for (int i = 0; i < HUD_MAX_LABELS; i++)
    {
        if (IntersectRect(&tmp, &g_labels[i].rc, rc))
            g_labels[i].white = 0;
    }

    g_labels[g_label_next].rc = *rc;
    g_labels[g_label_next].white = white;
    g_label_next = (g_label_next + 1) % HUD_MAX_LABELS;

    hud_cap_unlock();
}

/* Enlarge the text outside of the controls of a form: centred around its centre, other to the right. */
static void hud_form_add_labels(const HUDSCAN* s, const RGBQUAD* pal, const RECT* controls, int count, HUDPAGE* page)
{
    HUDSCAN text = *s;

    hud_scan_colors(text.c1, pal, 0xFFFFFF);
    hud_cap_lock();

    for (int i = 0; i < HUD_MAX_LABELS && page->count < HUD_MAX_PAGE_PARTS; i++)
    {
        const RECT* rc = &g_labels[i].rc;
        BOOL label = g_labels[i].white > 0;
        RECT tmp;

        for (int k = 0; label && k < count; k++)
            label = !IntersectRect(&tmp, &controls[k], rc);

        /* not there anymore, eg. text of the match before */
        if (!label || hud_scan_white(&text, rc) != g_labels[i].white)
            continue;

        float w = (rc->right - rc->left) * page->scale;
        float h = (rc->bottom - rc->top) * page->scale;
        float x = abs(rc->left + rc->right - s->w) <= 8 ? floorf((s->w - w) / 2) : (float)rc->left;
        float y = max(0.0f, floorf((rc->top + rc->bottom - h) / 2));

        if (x < 0 || x + w > s->w)
            continue;

        page->parts[page->count++] = (HUDREGION){ rc->left, rc->top, rc->right, rc->bottom, x, y, x + w, y + h };
    }

    hud_cap_unlock();
}

/* Height of the rows with text in the list at rc */
static int hud_scan_list_text(const HUDSCAN* s, const RGBQUAD* pal, const RECT* rc)
{
    unsigned char bright[256];

    for (int i = 0; i < 256; i++)
        bright[i] = pal[i].rgbGreen >= 0x90;

    for (int y = rc->bottom - 1; y >= rc->top; y--)
    {
        for (int x = rc->left; x < rc->left + HUD_FORM_TEXT_W; x++)
        {
            if (hud_scan_is(s, bright, x, y))
                return y + 1 - rc->top;
        }
    }

    return 0;
}

/* Find the controls of a form and enlarge their contents. Returns FALSE if none is open. */
static int hud_form_scan(const HUDSCAN* s, const RGBQUAD* pal)
{
    RECT rc[HUD_MAX_PAGE_PARTS];
    int count = 0;

    if (hud_scan_form(s))
        count = hud_scan_controls(s, 0, rc, HUD_MAX_PAGE_PARTS);

    /* the cursor may hide the outline of a control that was there before */
    if (g_page.open && count < g_page.control_count)
    {
        BOOL still_open = FALSE;

        for (int i = 0; i < g_page.control_count; i++)
            still_open |= hud_scan_is_button(s, &g_page.controls[i]);

        if (still_open)
        {
            count = g_page.control_count;
            memcpy(rc, g_page.controls, sizeof(rc));
        }
    }

    if (!count)
        return FALSE;

    HUDPAGE page = { g_hud.scale };
    POINT hidden[HUD_MAX_PAGE_PARTS] = { 0 };

    for (int i = 0; i < count; i++)
    {
        HUDREGION* r = &page.parts[page.count];
        RECT in = rc[i];
        BOOL button = hud_scan_is_button(s, &in);

        InflateRect(&in, button ? -4 : -1, button ? -4 : -1);

        BOOL list = !button && in.bottom - in.top > HUD_FORM_LINE_H;

        /* keep the scroll bar as it is */
        for (int x = in.right - 4; list && x > in.right - HUD_FORM_SCROLL_W; x--)
        {
            if (hud_scan_solid(s, s->c1, x, in.top + 2, 0, 1, in.bottom - in.top - 4))
            {
                in.right = x;
                break;
            }
        }

        int w = (int)((in.right - in.left) / page.scale);
        int h = in.bottom - in.top;

        /* a text input is only as high as its text, so it has to grow */
        if (button || list)
            h = (int)(h / page.scale);

        r->src_l = button ? (in.left + in.right - w) / 2 : in.left;
        r->src_t = button ? (in.top + in.bottom - h) / 2 : in.top;
        r->src_r = r->src_l + w;
        r->src_b = r->src_t + h;
        r->dst_l = (float)in.left;
        r->dst_t = button || list ? (float)in.top : floorf((in.top + in.bottom - h * page.scale) / 2);
        r->dst_r = r->dst_l + w * page.scale;
        r->dst_b = r->dst_t + h * page.scale;

        if (list)
            hidden[page.count].y = max(0, hud_scan_list_text(s, pal, &in) + 4 - h);

        page.count++;
    }

    hud_form_add_labels(s, pal, rc, count, &page);
    hud_page_set(&page, hidden);
    g_page.control_count = count;
    memcpy(g_page.controls, rc, sizeof(rc));

    return TRUE;
}

static void hud_page_close()
{
    hud_cap_lock();
    int was_open = g_page.open;
    g_page.open = FALSE;
    g_page.control_count = 0;
    hud_cap_unlock();

    if (was_open)
        hud_log("page closed");
}

int hud_page(HUDPAGE* out)
{
    out->count = 0;

    if (!hud_page_configured() || !hud_active())
        return FALSE;

    hud_cap_lock();

    int open = g_page.open;
    *out = g_page.page;
    out->count = 0;

    for (int i = 0; open && i < g_page.page.count; i++)
    {
        /* all of it is within reach: the left end with the mouse at the left edge, the right end at the right */
        HUDREGION* r = &out->parts[out->count];

        *r = g_page.page.parts[i];

        float x = (InterlockedExchangeAdd(&g_mouse_display_x, 0) - r->dst_l) / max(1.0f, r->dst_r - r->dst_l - 1);
        float y = (InterlockedExchangeAdd(&g_mouse_display_y, 0) - r->dst_t) / max(1.0f, r->dst_b - r->dst_t - 1);
        int pan_x = (int)(max(0.0f, min(1.0f, x)) * g_page.hidden[i].x + 0.5f);
        int pan_y = (int)(max(0.0f, min(1.0f, y * 2 - 1)) * g_page.hidden[i].y + 0.5f);

        r->src_l += pan_x;
        r->src_r += pan_x;
        r->src_t += pan_y;
        r->src_b += pan_y;

        /* leave out what is behind a dialog, else that would show up twice */
        const HUDREGION* d = &g_dialog.rect;

        if (!g_dialog_open ||
            r->src_l >= d->src_r || r->src_r <= d->src_l || r->src_t >= d->src_b || r->src_b <= d->src_t)
        {
            out->count++;
        }
    }

    hud_cap_unlock();

    return open;
}

static int hud_page_is_open()
{
    HUDPAGE page;

    return hud_page(&page);
}

/* Lay out the enlarged copy of the dialog at rc, or forget the dialog if NULL. */
static void hud_dialog_set(const RECT* rc, int radius)
{
    HUDDIALOG d = { 0 };

    if (rc)
    {
        float w = (float)(rc->right - rc->left);
        float h = (float)(rc->bottom - rc->top);
        float screen_w = (float)InterlockedExchangeAdd(&g_hud.width, 0);
        float screen_h = (float)InterlockedExchangeAdd(&g_hud.height, 0);

        d.scale = min(g_hud.scale, min(screen_w / w, screen_h / h));

        d.radius = min(radius, min(rc->right - rc->left, rc->bottom - rc->top) / 2);

        d.rect.src_l = rc->left;
        d.rect.src_t = rc->top;
        d.rect.src_r = rc->right;
        d.rect.src_b = rc->bottom;
        d.rect.ax = (rc->left + rc->right) / 2.0f;
        d.rect.ay = (rc->top + rc->bottom) / 2.0f;

        w *= d.scale;
        h *= d.scale;

        /* whole pixels keep the text sharp */
        d.rect.dst_l = floorf(max(0.0f, min(screen_w - w, d.rect.ax - w / 2.0f)));
        d.rect.dst_t = floorf(max(0.0f, min(screen_h - h, d.rect.ay - h / 2.0f)));
        d.rect.dst_r = d.rect.dst_l + w;
        d.rect.dst_b = d.rect.dst_t + h;
    }

    hud_cap_lock();

    int changed = g_dialog_open != (rc != NULL) || memcmp(&g_dialog, &d, sizeof(d)) != 0;

    g_dialog = d;
    g_dialog_open = rc != NULL;

    hud_cap_unlock();

    if (changed && rc)
    {
        hud_log(
            "dialog src=(%ld,%ld)-(%ld,%ld) dst=(%.0f,%.0f)-(%.0f,%.0f) scale=%.2f",
            rc->left, rc->top, rc->right, rc->bottom,
            d.rect.dst_l, d.rect.dst_t, d.rect.dst_r, d.rect.dst_b, d.scale);
    }
    else if (changed)
    {
        hud_log("dialog closed");
    }
}

void hud_dialog_update(const unsigned char* bits, int pitch, const RGBQUAD* pal)
{
    if (!g_hud.dialog_cfg_count && !hud_page_configured())
        return;

    RECT best = { 0 };
    int radius = 0;

    if (hud_active() && bits && pal)
    {
        HUDSCAN s = { bits, pitch, (int)g_ddraw.width, (int)g_ddraw.height };
        BOOL page = FALSE;

        if (g_hud.page_footer)
        {
            hud_scan_colors(s.c1, pal, g_hud.page_color);
            page = hud_page_scan(&s);
        }

        if (!page && g_hud.box_w)
        {
            hud_scan_colors(s.c1, pal, 0x000000);
            page = hud_box_scan(&s);
        }

        /* unlike the page, a form can have a dialog on top of it */
        BOOL form = FALSE;

        if (!page && g_hud.form)
        {
            hud_scan_colors(s.c1, pal, g_hud.form_color);
            hud_scan_colors(s.c2, pal, g_hud.form_color2);
            form = hud_form_scan(&s, pal);

            /* the frame of its dialogs looks like that of the buttons below */
            if (form)
            {
                HUDSCAN above = s;

                above.h -= HUD_FORM_FOOTER(s.h);
                hud_scan_borders(&above, &best);
            }
        }

        if (!page && !form)
            hud_page_close();

        for (int i = 0; !page && !form && i < g_hud.dialog_cfg_count; i++)
        {
            const HUDDIALOGCFG* c = &g_hud.dialog_cfg[i];
            RECT prev = best;

            hud_scan_colors(s.c1, pal, c->color);
            hud_scan_colors(s.c2, pal, c->color2);

            if (c->border)
                hud_scan_borders(&s, &best);
            else
                hud_scan_corners(&s, &best);

            if (!EqualRect(&prev, &best))
                radius = c->radius;
        }
    }

    hud_dialog_set(IsRectEmpty(&best) ? NULL : &best, radius);
}

int hud_dialog(HUDDIALOG* out)
{
    if ((!g_hud.dialog_cfg_count && !g_hud.form) || !hud_active())
        return FALSE;

    hud_cap_lock();

    int open = g_dialog_open;
    *out = g_dialog;

    hud_cap_unlock();

    return open;
}

/* ---- text inputs ---- */

#define HUD_MAX_EDITS 4

/* Hidden edit controls are this far left of where they belong */
#define HUD_EDIT_OFFSET 16384

static struct
{
    HWND hwnd;
    RECT rc;                /* in the game image */
    unsigned char* field;   /* what the game has drawn there, tightly packed */
    unsigned char* image;   /* the same with the text input added */
} g_edits[HUD_MAX_EDITS];

static int g_edit_count;
static BOOL g_edits_drawn;

int hud_edit_x(HWND parent, int x)
{
    BOOL hide = g_hud.dialog_cfg_count && parent == g_ddraw.hwnd && hud_active() && g_ddraw.bpp == 8;

    return hide && x >= 0 ? x - HUD_EDIT_OFFSET : x;
}

/* Position in the game image. Returns FALSE if the control is not shown at all. */
static BOOL hud_edit_rect(HWND hwnd, RECT* rc)
{
    if (!IsWindowVisible(hwnd) || !real_GetWindowRect(hwnd, rc))
        return FALSE;

    real_MapWindowPoints(HWND_DESKTOP, g_ddraw.hwnd, (LPPOINT)rc, 2);

    if (rc->left < -HUD_EDIT_OFFSET / 2)
        OffsetRect(rc, HUD_EDIT_OFFSET, 0);

    return
        rc->left >= 0 && rc->top >= 0 && rc->right > rc->left && rc->bottom > rc->top &&
        rc->right <= (LONG)g_ddraw.width && rc->bottom <= (LONG)g_ddraw.height;
}

/* Let the control paint itself and combine the result with the field drawn by the game. */
static void hud_edit_paint(int index, const RGBQUAD* pal)
{
    HWND hwnd = g_edits[index].hwnd;
    const unsigned char* field = g_edits[index].field;
    unsigned char* image = g_edits[index].image;
    int w = g_edits[index].rc.right - g_edits[index].rc.left;
    int h = g_edits[index].rc.bottom - g_edits[index].rc.top;
    struct { BITMAPINFOHEADER hdr; RGBQUAD pal[256]; } bmi = { { sizeof(BITMAPINFOHEADER), w, -h, 1, 8, BI_RGB } };
    unsigned char* src = NULL;

    memcpy(bmi.pal, pal, sizeof(bmi.pal));
    memcpy(image, field, (size_t)w * h);

    HDC hdc = CreateCompatibleDC(NULL);
    HBITMAP bmp = hdc ? CreateDIBSection(hdc, (BITMAPINFO*)&bmi, DIB_RGB_COLORS, (void**)&src, NULL, 0) : NULL;

    if (bmp)
    {
        HGDIOBJ old = SelectObject(hdc, bmp);
        int pitch = (w + 3) & ~3;
        int used[256] = { 0 };
        int back = 0;

        SendMessageA(hwnd, WM_PRINT, (WPARAM)hdc, PRF_CLIENT | PRF_ERASEBKGND);

        /* the caret is not part of what the control paints */
        if (GetFocus() == hwnd && (GetTickCount() / max(1, min(GetCaretBlinkTime(), 60000))) % 2 == 0)
        {
            POINT pt;
            TEXTMETRICA tm;
            HGDIOBJ old_font = SelectObject(hdc, (HGDIOBJ)SendMessageA(hwnd, WM_GETFONT, 0, 0));

            if (GetCaretPos(&pt) && GetTextMetricsA(hdc, &tm))
                PatBlt(hdc, pt.x, pt.y, 1, tm.tmHeight, DSTINVERT);

            if (old_font)
                SelectObject(hdc, old_font);
        }

        GdiFlush();

        /* only replace the empty field, the game's cursor may be on top of it */
        for (int i = 0; i < w * h; i++)
            used[field[i]]++;

        for (int i = 1; i < 256; i++)
        {
            if (used[i] > used[back])
                back = i;
        }

        for (int i = 0; i < w * h; i++)
        {
            if (field[i] == back)
                image[i] = src[i / w * pitch + i % w];
        }

        SelectObject(hdc, old);
        DeleteObject(bmp);
    }

    if (hdc)
        DeleteDC(hdc);
}

/* Copy a packed image to rc, returns TRUE if that changed something */
static BOOL hud_edit_copy(unsigned char* bits, int pitch, const RECT* rc, const unsigned char* src)
{
    int w = rc->right - rc->left;
    BOOL changed = FALSE;

    for (int y = rc->top; y < rc->bottom; y++, src += w)
    {
        unsigned char* row = bits + (size_t)y * pitch + rc->left;

        if (memcmp(row, src, w) != 0)
        {
            memcpy(row, src, w);
            changed = TRUE;
        }
    }

    return changed;
}

/* The game does not present anything while a dialog is idle: show typed text and the caret anyway. */
static void CALLBACK hud_edit_timer(HWND hwnd, UINT msg, UINT_PTR id, DWORD time)
{
    IDirectDrawSurfaceImpl* primary = g_ddraw.primary;
    BOOL alive = FALSE;

    if (g_edits_drawn)
        return;

    for (int i = 0; i < g_edit_count; i++)
    {
        RECT rc;

        if (!hud_active() || !primary || !primary->palette || primary->bpp != 8 ||
            !IsWindow(g_edits[i].hwnd) || !hud_edit_rect(g_edits[i].hwnd, &rc) || !EqualRect(&rc, &g_edits[i].rc))
        {
            continue;
        }

        alive = TRUE;
        hud_edit_paint(i, primary->palette->data_rgb);

        EnterCriticalSection(&g_ddraw.cs);
        BOOL changed = hud_edit_copy((unsigned char*)primary->surface, (int)primary->pitch, &rc, g_edits[i].image);
        LeaveCriticalSection(&g_ddraw.cs);

        if (changed)
        {
            InterlockedExchange(&g_ddraw.render.surface_updated, TRUE);
            ReleaseSemaphore(g_ddraw.render.sem, 1, NULL);
        }
    }

    if (!alive)
        KillTimer(hwnd, id);
}

int hud_edits_draw(unsigned char* bits, int pitch)
{
    const IDirectDrawSurfaceImpl* primary = g_ddraw.primary;

    if (g_edits_drawn || !g_hud.dialog_cfg_count || !g_ddraw.hwnd ||
        GetWindowThreadProcessId(g_ddraw.hwnd, NULL) != GetCurrentThreadId())
    {
        return FALSE;
    }

    while (g_edit_count)
    {
        g_edit_count--;
        free(g_edits[g_edit_count].field);
        free(g_edits[g_edit_count].image);
    }

    if (!hud_active() || !bits || !primary || !primary->palette || g_ddraw.bpp != 8)
        return FALSE;

    for (HWND hwnd = NULL; g_edit_count < HUD_MAX_EDITS && (hwnd = FindWindowExA(g_ddraw.hwnd, hwnd, "Edit", NULL)); )
    {
        int i = g_edit_count;
        RECT rc;

        if (!hud_edit_rect(hwnd, &rc))
            continue;

        /* the game may have moved it back */
        real_SetWindowPos(hwnd, NULL, hud_edit_x(g_ddraw.hwnd, rc.left), rc.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

        int w = rc.right - rc.left;
        int h = rc.bottom - rc.top;

        g_edits[i].hwnd = hwnd;
        g_edits[i].rc = rc;
        g_edits[i].field = malloc((size_t)w * h);
        g_edits[i].image = malloc((size_t)w * h);

        if (!g_edits[i].field || !g_edits[i].image)
        {
            free(g_edits[i].field);
            free(g_edits[i].image);
            break;
        }

        for (int y = 0; y < h; y++)
            memcpy(g_edits[i].field + (size_t)y * w, bits + (size_t)(rc.top + y) * pitch + rc.left, w);

        hud_edit_paint(i, primary->palette->data_rgb);
        hud_edit_copy(bits, pitch, &rc, g_edits[i].image);
        g_edit_count++;
    }

    if (g_edit_count)
        SetTimer(g_ddraw.hwnd, IDT_TIMER_HUD_EDIT, 15, hud_edit_timer);

    g_edits_drawn = g_edit_count > 0;

    return g_edits_drawn;
}

void hud_edits_undraw(unsigned char* bits, int pitch)
{
    for (int i = 0; i < g_edit_count; i++)
        hud_edit_copy(bits, pitch, &g_edits[i].rc, g_edits[i].field);

    g_edits_drawn = FALSE;
}

int hud_edit_mouse(UINT msg, WPARAM wparam, int x, int y)
{
    static HWND drag;
    static int anchor;

    if (msg != WM_LBUTTONDOWN && msg != WM_LBUTTONDBLCLK && msg != WM_MOUSEMOVE)
        return FALSE;

    if (msg == WM_MOUSEMOVE)
    {
        if (!drag)
            return FALSE;

        if (!(wparam & MK_LBUTTON) || !IsWindow(drag))
        {
            drag = NULL;
            return FALSE;
        }
    }
    else
    {
        drag = NULL;

        if (!g_hud.dialog_cfg_count || !hud_active())
            return FALSE;

        for (HWND hwnd = NULL; !drag && (hwnd = FindWindowExA(g_ddraw.hwnd, hwnd, "Edit", NULL)); )
        {
            RECT rc;
            POINT pt = { x, y };

            if (IsWindowEnabled(hwnd) && hud_edit_rect(hwnd, &rc) && PtInRect(&rc, pt))
                drag = hwnd;
        }

        if (!drag)
            return FALSE;

        SetFocus(drag);
    }

    RECT rc;

    if (!hud_edit_rect(drag, &rc))
        return FALSE;

    x = max(0, min(rc.right - rc.left - 1, x - rc.left));
    y = max(0, min(rc.bottom - rc.top - 1, y - rc.top));

    int pos = (short)LOWORD(SendMessageA(drag, EM_CHARFROMPOS, 0, MAKELPARAM(x, y)));

    /* past the end of the text */
    if (pos < 0)
        pos = GetWindowTextLengthA(drag);

    if (msg != WM_MOUSEMOVE)
        anchor = pos;

    SendMessageA(drag, EM_SETSEL, anchor, pos);

    return TRUE;
}

/* TRUE if rc lies inside the open dialog (in the game image). */
static int hud_dialog_contains(const RECT* rc)
{
    HUDDIALOG d;

    return
        hud_dialog(&d) &&
        rc->left >= d.rect.src_l && rc->top >= d.rect.src_t &&
        rc->right <= d.rect.src_r && rc->bottom <= d.rect.src_b;
}

int hud_configured()
{
    return g_hud.region_cfg_count > 0 || g_hud.overlay_cfg_count > 0 || g_hud.dialog_cfg_count > 0 || hud_page_configured();
}
