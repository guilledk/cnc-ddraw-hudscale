#ifndef HUD_H
#define HUD_H

/*
 * HUD scaling: redraw selected screen regions (a game's HUD/interface panels)
 * enlarged by an integer-ish factor on top of the normal frame, and map mouse
 * input inside the enlarged regions back to the original small regions.
 *
 * Regions are configured in ddraw.ini (usually in the game's section):
 *
 *   hud_scale=2.0          ; 0 or 1 disables
 *   hud_min_width=1280     ; only active while the game renders at least this wide
 *   hud_region1=bl,0,-220,1024,0
 *   ...                    ; up to HUD_MAX_REGIONS
 *
 * A region is "anchor,left,top,right,bottom" in game pixels.
 *   left/top    : negative values count from the right/bottom edge (width + v)
 *   right/bottom: zero or negative values count from the right/bottom edge (width + v)
 *   anchor      : the point of the region that stays fixed while it grows:
 *                 tl, tr, bl, br (corners), tc, bc (top/bottom centre),
 *                 cl, cr (left/right centre), c (centre)
 */

#define HUD_MAX_REGIONS 8

typedef struct HUDREGION
{
    /* source rectangle in game pixels (right/bottom exclusive) */
    int src_l, src_t, src_r, src_b;
    /* destination rectangle in game pixels after scaling around the anchor */
    float dst_l, dst_t, dst_r, dst_b;
    /* anchor point in game pixels */
    float ax, ay;
} HUDREGION;

void hud_load_config();

/* Recompute regions for the given game resolution. Returns TRUE if the layout changed. */
int hud_update(int width, int height);

/* TRUE while scaling applies (enabled, regions configured, game wide enough). */
int hud_active();

int hud_region_count();
const HUDREGION* hud_region(int i);
float hud_scale();

/* Mouse mapping, both in game pixel coordinates. */
void hud_display_to_game(int* x, int* y);
void hud_game_to_display(int* x, int* y);

#endif
