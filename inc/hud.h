#ifndef HUD_H
#define HUD_H

#include <windows.h>

/*
 * HUD scaling: redraw selected screen regions (a game's HUD/interface panels)
 * enlarged by `hud_scale` on top of the normal frame, and map mouse input
 * inside the enlarged regions back to the original small regions.
 *
 * Configured in ddraw.ini (usually in the game's section):
 *
 *   hud_scale=auto         ; auto (default): from the game resolution, height / 1080 in
 *                          ; 0.25 steps (1080p off, 1440p 1.25, 2160p 2.0); or a number
 *   hud_size=100           ; personal preference in percent on top of hud_scale
 *                          ; (eg. 125 = a quarter bigger, 80 = smaller)
 *   hud_filter=-1          ; -1 auto (sharp for whole factors, smooth otherwise), 0 sharp, 1 smooth
 *   hud_min_width=1280     ; only active while the game renders at least this wide
 *
 * Regions: interactive panels, drawn opaque, mouse input remapped.
 *
 *   hud_region1=anchor,left,top,right,bottom
 *     right may be "fit": the region grows until its enlarged copy meets the next
 *     region to its right (left anchored regions only), at any scale
 *
 * Overlays: text drawn straight onto the game world (tooltips, scores, chat).
 * Only pixels matching one of the listed colours are drawn (everything else is
 * transparent), the result is scaled around the anchor and then moved by
 * (dx, dy) game pixels. Overlays never receive mouse input.
 *
 *   hud_overlay1=anchor,left,top,right,bottom,dx,dy,mode,RRGGBB[|RRGGBB...]
 *     dx/dy may end in "x" to mean "times (scale - 1)", eg. -250x moves up by the
 *     extra height a 250 px tall bar gets when enlarged
 *     mode: always - draw every frame
 *           hover  - draw only while the cursor is over a HUD region
 *           stack  - draw every frame, but only the block of right-aligned text
 *                    lines resting on the bottom edge (drops stray copies the
 *                    game leaves behind when scrolling, eg. score trails)
 *           blit   - draw only the colour-keyed sprites (text, icons) the game
 *                    blitted into the rect during the last frame, ignoring
 *                    whatever else is in the rect; colours may be * (any)
 *                    (Blt only, BltFast sprites like the cursor are ignored).
 *                    Sprites fully inside the rect are not drawn into the game
 *                    image at all, so only the enlarged copy is visible.
 *           text   - like always, but only inside the bounds of text the game
 *                    drew with GDI (TextOut/DrawText) during the last frame,
 *                    so stray pixels of the key colours elsewhere are ignored
 *
 * Cursor patch: games that draw their own cursor draw it into the world even
 * where an enlarged region hides the world. While the cursor is over the world
 * and its box (offsets from the hotspot) touches a hidden area, the cursor
 * pixels (matching the colours) are drawn on top at normal size.
 *
 *   hud_cursor=left,top,right,bottom,RRGGBB[|RRGGBB...]
 *
 * Dialogs: windows the game opens over the world (menu, objectives, options...)
 * at a size and position of their own. They are found in the game image by their
 * frame, drawn enlarged around their centre (moved and shrunk as needed to stay on
 * screen) on top of everything else, and mouse input is remapped like for regions.
 * Only the largest one found is used. 8-bit games only.
 *
 *   hud_dialog1=corner,RRGGBB,RRGGBB[,radius]
 *     a solid patch of the first colour in every corner, inside a frame line of the
 *     second colour, which has a 2 px border around it
 *   hud_dialog1=border,RRGGBB,RRGGBB[,radius]
 *     a 1 px rectangle of the first colour with another one of the second colour
 *     2 px further inside
 *     radius: size of rounded corners in pixels, left out of the enlarged copy (default 0)
 *
 * Page: a full-screen page showing a strip as wide as the screen (eg. a technology
 * tree), with a row of buttons at the bottom right of the screen. While it is open the
 * strip and the buttons are enlarged to fill the screen instead of the regions and
 * overlays. The strip is then wider than the screen: the view follows the mouse sideways.
 *
 *   hud_page=RRGGBB,footer
 *     colour of the solid lines along the top and bottom of the strip, and the height
 *     of the button row in pixels
 *
 * Form: a page that the game stretches to the whole screen, but not its text (eg. to save
 * a game). While it is open its labels and the contents of its buttons, text inputs and
 * lists are enlarged in place, instead of the regions and overlays. The view of a list that does not fit
 * follows the mouse once that is in the lower half.
 *
 *   hud_form=RRGGBB,RRGGBB
 *     colour of the outline of all controls, and of the second line that only buttons have
 *
 * Box: a page of a fixed size in the centre of a black screen (eg. to set hotkeys). It is
 * enlarged around its centre.
 *
 *   hud_box=width,height
 *     size of the page in pixels
 *
 * Coordinates are game pixels:
 *   left/top    : negative values count from the right/bottom edge (width + v)
 *   right/bottom: zero or negative values count from the right/bottom edge (width + v)
 *   anchor      : the point of the rectangle that stays fixed while it grows:
 *                 tl, tr, bl, br (corners), tc, bc (top/bottom centre),
 *                 cl, cr (left/right centre), c (centre)
 */

#define HUD_MAX_REGIONS 8
#define HUD_MAX_OVERLAYS 8
#define HUD_MAX_OVERLAY_COLORS 16
#define HUD_MAX_DIALOGS 4

typedef struct HUDREGION
{
    /* source rectangle in game pixels (right/bottom exclusive) */
    int src_l, src_t, src_r, src_b;
    /* destination rectangle in game pixels after scaling (and moving) */
    float dst_l, dst_t, dst_r, dst_b;
    /* anchor point in game pixels (before moving) */
    float ax, ay;
} HUDREGION;

typedef struct HUDDIALOG
{
    HUDREGION rect;
    /* hud_scale, or less if the enlarged dialog would not fit the screen */
    float scale;
    /* rounded corners, in game pixels before scaling */
    int radius;
} HUDDIALOG;

typedef struct HUDCURSOR
{
    int enabled;
    int l, t, r, b;
    int color_count;
    unsigned int colors[HUD_MAX_OVERLAY_COLORS];
} HUDCURSOR;

typedef struct HUDOVERLAY
{
    HUDREGION rect;
    int hover_only;
    /* keep only a right-aligned block of text lines resting on the bottom edge */
    int stack;
    /* draw the sprites the game blitted into the rect this frame instead of its pixels */
    int blit;
    /* draw only (key colour) pixels inside text the game drew with GDI into the rect this frame */
    int text;
    int color_count;
    /* 0x00RRGGBB */
    unsigned int colors[HUD_MAX_OVERLAY_COLORS];
} HUDOVERLAY;

void hud_load_config();

/* Recompute layout for the given game resolution. Returns TRUE if it changed. */
int hud_update(int width, int height);

/* TRUE while scaling applies (enabled, something configured, game wide enough). */
int hud_active();

float hud_scale();

/*
 * Look for an open page or dialog in the full-size 8-bit game image. Called by the renderer
 * for the frame it is about to draw.
 */
void hud_dialog_update(const unsigned char* bits, int pitch, const RGBQUAD* pal);

/* The dialog found by the last hud_dialog_update. Returns FALSE if none is open. */
int hud_dialog(HUDDIALOG* out);

/*
 * The enlarged parts of the open page or form, later ones are on top, without those that
 * are behind a dialog. Returns FALSE if no page or form is open.
 */
#define HUD_MAX_PAGE_PARTS 24

typedef struct HUDPAGE
{
    float scale;
    int count;
    HUDREGION parts[HUD_MAX_PAGE_PARTS];
} HUDPAGE;

int hud_page(HUDPAGE* out);

/*
 * Text inputs of a dialog are real edit controls on top of the game window, which would be
 * neither enlarged nor below the cursor, and make Wine blank the screen when they come and
 * go. They are kept outside of the window and drawn into the game image instead, so that
 * they are part of the dialog.
 *
 * hud_edits_draw adds them to an image the game is about to present and hud_edits_undraw
 * takes them out again afterwards, if it returned TRUE.
 */
int hud_edits_draw(unsigned char* bits, int pitch);
void hud_edits_undraw(unsigned char* bits, int pitch);

/* Where to create an edit control that the game wants at x, so that it is never seen on its own. */
int hud_edit_x(HWND parent, int x);

/* Mouse input (game pixels) for the hidden edit controls. Returns TRUE if one of them used it. */
int hud_edit_mouse(UINT msg, WPARAM wparam, int x, int y);

/* TRUE if any HUD region, overlay or dialog is configured (whether or not it applies right now). */
int hud_configured();

/* TRUE if something enlarged by `scale` should be filtered smoothly (hud_filter, or auto for non whole factors). */
int hud_smooth(float scale);

int hud_region_count();
const HUDREGION* hud_region(int i);

const HUDCURSOR* hud_cursor();

/* TRUE if the game point is hidden under an enlarged region (inside a dst, outside every src). */
int hud_point_hidden(int x, int y);

int hud_overlay_count();
const HUDOVERLAY* hud_overlay(int i);

/* TRUE if the game cursor (game pixels, after mapping) is over a HUD region. */
int hud_cursor_over_regions(int x, int y);

/* Mouse mapping, both in game pixel coordinates. */
void hud_display_to_game(int* x, int* y);
void hud_game_to_display(int* x, int* y);

/*
 * Blit capture for "blit" overlays: the DirectDraw surface code reports
 * colour-keyed sprite blits into the full-size game surface and the end of
 * each frame; the renderer reads the last complete frame.
 */
/* Returns TRUE if a "blit" overlay fully contains the sprite: the caller then skips drawing it. */
int hud_capture_blt(
    const RECT* dst, const unsigned char* src, int src_pitch, const RECT* src_rc, DWORD key_low, DWORD key_high);
/* End of a game frame; bits/pitch: the full-size game image being presented (may be NULL). */
void hud_capture_present(const unsigned char* bits, int pitch);

/* Report text drawn with GDI onto a DC (only the full-size 8-bit game surface is captured). */
void hud_capture_text(HDC hdc, const RECT* rc);

/*
 * Text fully inside a "text" overlay is only shown enlarged: save the game pixels under
 * it before drawing (NULL if not applicable) and restore them after capturing.
 */
void* hud_text_save(HDC hdc, const RECT* rc);
void hud_text_restore(void* save);

/* Copy the last captured frame of overlay i (palette index + 1 per pixel, 0 = empty). FALSE if none. */
int hud_capture_read(int i, unsigned short* out, int w, int h);

/* Remember mouse messages already converted to game coordinates by the message hooks */
void hud_note_converted(UINT message, LPARAM lparam, LONG time);
int hud_was_converted(UINT message, LPARAM lparam, LONG time);

/* Debug log to hud_debug.log in the game folder, only if hud_debug=1 */
void hud_log(const char* fmt, ...);

#endif
