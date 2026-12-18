#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "hud.h"
#include "config.h"
#include "debug.h"
#include "dd.h"

enum
{
    ANCHOR_TL, ANCHOR_TC, ANCHOR_TR,
    ANCHOR_CL, ANCHOR_C,  ANCHOR_CR,
    ANCHOR_BL, ANCHOR_BC, ANCHOR_BR
};

typedef struct HUDREGIONCFG
{
    int anchor;
    int l, t, r, b;
} HUDREGIONCFG;

static struct
{
    float scale;
    int min_width;
    int cfg_count;
    HUDREGIONCFG cfg[HUD_MAX_REGIONS];

    /* computed for the current resolution */
    volatile LONG width;
    volatile LONG height;
    volatile LONG active;
    int count;
    HUDREGION regions[HUD_MAX_REGIONS];
} g_hud;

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

void hud_load_config()
{
    memset(&g_hud, 0, sizeof(g_hud));

    g_hud.scale = (float)atof(g_config.hud_scale);
    g_hud.min_width = g_config.hud_min_width;

    for (int i = 0; i < HUD_MAX_REGIONS; i++)
    {
        const char* s = g_config.hud_region[i];

        if (!s[0])
            continue;

        char anchor[8] = { 0 };
        HUDREGIONCFG c = { 0 };

        if (sscanf(s, " %7[a-zA-Z] , %d , %d , %d , %d", anchor, &c.l, &c.t, &c.r, &c.b) != 5 ||
            (c.anchor = hud_parse_anchor(anchor)) < 0)
        {
            TRACE("hud: ignoring invalid hud_region%d=%s\n", i + 1, s);
            continue;
        }

        g_hud.cfg[g_hud.cfg_count++] = c;
    }

    TRACE("hud: scale=%f, min_width=%d, regions=%d\n", g_hud.scale, g_hud.min_width, g_hud.cfg_count);
}

static int hud_resolve_start(int v, int dim)
{
    return v < 0 ? dim + v : v;
}

static int hud_resolve_end(int v, int dim)
{
    return v <= 0 ? dim + v : v;
}

int hud_update(int width, int height)
{
    if (InterlockedExchangeAdd(&g_hud.width, 0) == width &&
        InterlockedExchangeAdd(&g_hud.height, 0) == height)
    {
        return FALSE;
    }

    BOOL active =
        g_hud.scale > 1.0f &&
        g_hud.cfg_count > 0 &&
        width >= g_hud.min_width &&
        height > 0;

    /* Disable mapping while the regions are being rewritten */
    InterlockedExchange(&g_hud.active, FALSE);

    int count = 0;

    for (int i = 0; active && i < g_hud.cfg_count; i++)
    {
        HUDREGIONCFG* c = &g_hud.cfg[i];
        HUDREGION* r = &g_hud.regions[count];

        r->src_l = max(0, min(width, hud_resolve_start(c->l, width)));
        r->src_t = max(0, min(height, hud_resolve_start(c->t, height)));
        r->src_r = max(0, min(width, hud_resolve_end(c->r, width)));
        r->src_b = max(0, min(height, hud_resolve_end(c->b, height)));

        if (r->src_r <= r->src_l || r->src_b <= r->src_t)
            continue;

        int col = c->anchor % 3;
        int row = c->anchor / 3;

        r->ax = col == 0 ? (float)r->src_l : col == 1 ? (r->src_l + r->src_r) / 2.0f : (float)r->src_r;
        r->ay = row == 0 ? (float)r->src_t : row == 1 ? (r->src_t + r->src_b) / 2.0f : (float)r->src_b;

        r->dst_l = r->ax + (r->src_l - r->ax) * g_hud.scale;
        r->dst_t = r->ay + (r->src_t - r->ay) * g_hud.scale;
        r->dst_r = r->ax + (r->src_r - r->ax) * g_hud.scale;
        r->dst_b = r->ay + (r->src_b - r->ay) * g_hud.scale;

        TRACE(
            "hud: region %d src=(%d,%d)-(%d,%d) dst=(%.1f,%.1f)-(%.1f,%.1f)\n",
            count, r->src_l, r->src_t, r->src_r, r->src_b, r->dst_l, r->dst_t, r->dst_r, r->dst_b);

        count++;
    }

    g_hud.count = count;

    InterlockedExchange(&g_hud.width, width);
    InterlockedExchange(&g_hud.height, height);
    InterlockedExchange(&g_hud.active, active && count > 0);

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

int hud_region_count()
{
    return hud_active() ? g_hud.count : 0;
}

const HUDREGION* hud_region(int i)
{
    return &g_hud.regions[i];
}

float hud_scale()
{
    return g_hud.scale;
}

void hud_display_to_game(int* x, int* y)
{
    if (!hud_active())
        return;

    float px = *x + 0.5f;
    float py = *y + 0.5f;

    /* Later regions are drawn on top, so test them first */
    for (int i = g_hud.count - 1; i >= 0; i--)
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

void hud_game_to_display(int* x, int* y)
{
    if (!hud_active())
        return;

    for (int i = g_hud.count - 1; i >= 0; i--)
    {
        const HUDREGION* r = &g_hud.regions[i];

        if (*x >= r->src_l && *x < r->src_r && *y >= r->src_t && *y < r->src_b)
        {
            float dx = r->ax + (*x + 0.5f - r->ax) * g_hud.scale;
            float dy = r->ay + (*y + 0.5f - r->ay) * g_hud.scale;

            int w = InterlockedExchangeAdd(&g_hud.width, 0);
            int h = InterlockedExchangeAdd(&g_hud.height, 0);

            *x = max(0, min(w - 1, (int)floorf(dx)));
            *y = max(0, min(h - 1, (int)floorf(dy)));
            return;
        }
    }
}
