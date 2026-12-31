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
        (g_hud.region_cfg_count > 0 || g_hud.overlay_cfg_count > 0) &&
        width >= g_hud.min_width &&
        height > 0;

    /* Disable mapping while the layout is being rewritten */
    InterlockedExchange(&g_hud.active, FALSE);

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
    InterlockedExchange(&g_hud.active, enabled && (region_count > 0 || overlay_count > 0));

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

void hud_display_to_game(int* x, int* y)
{
    if (!hud_active())
        return;

    float px = *x + 0.5f;
    float py = *y + 0.5f;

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

static int hud_in_any_dst(float px, float py)
{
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
    if (!hud_in_any_dst(*x + 0.5f, *y + 0.5f))
        return;

    int best_x = *x, best_y = *y;
    int best_d = INT_MAX;

    for (int i = 0; i < g_hud.region_count; i++)
    {
        const HUDREGION* r = &g_hud.regions[i];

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

            if (cx < 0 || cy < 0 || cx >= w || cy >= h || hud_in_any_dst(cx + 0.5f, cy + 0.5f))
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

    for (int i = 0; i < g_hud.region_count; i++)
    {
        const HUDREGION* r = &g_hud.regions[i];

        if (x >= r->src_l && x < r->src_r && y >= r->src_t && y < r->src_b)
            return FALSE;
    }

    return hud_in_any_dst(x + 0.5f, y + 0.5f);
}

/* ---- blit capture ("blit" overlays) ---- */

static CRITICAL_SECTION g_cap_cs;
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

    if (!hud_active())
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

    if (!hdc || !rc || !hud_active())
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

int hud_smooth()
{
    if (g_hud.filter >= 0)
        return g_hud.filter > 0;

    /* sharp pixels for whole factors (2x, 3x), smooth for in between sizes */
    return fabsf(g_hud.scale - floorf(g_hud.scale + 0.5f)) > 0.01f;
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
    if (!rc || !hud_active())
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

    if (!bits || rc->right <= rc->left || rc->bottom <= rc->top)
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

int hud_configured()
{
    return g_hud.region_cfg_count > 0 || g_hud.overlay_cfg_count > 0;
}
