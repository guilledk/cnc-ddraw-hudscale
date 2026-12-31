#ifndef RENDER_D3D9_H
#define RENDER_D3D9_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include "hud.h"

#define D3D9_TEXTURE_COUNT 2

typedef struct CUSTOMVERTEX { float x, y, z, rhw, u, v; } CUSTOMVERTEX;

typedef struct D3D9RENDERER
{
    HMODULE hmodule;
    D3DPRESENT_PARAMETERS params;
    HWND hwnd;
    LPDIRECT3D9 instance;
    LPDIRECT3DDEVICE9 device;
    LPDIRECT3DVERTEXBUFFER9 vertex_buf;
    LPDIRECT3DVERTEXBUFFER9 hud_vertex_buf;
    int hud_vertex_count;
    int hud_overlay_vertex_start;
    int hud_overlay_count;
    RECT hud_viewport;
    IDirect3DTexture9* hud_overlay_tex[8];
    int hud_overlay_tex_w[8];
    int hud_overlay_tex_h[8];
    BOOL hud_overlay_visible[8];
    BOOL hud_page_visible;
    float hud_page_scale;
    int hud_page_count;
    CUSTOMVERTEX hud_page_fan[HUD_MAX_PAGE_PARTS][4];
    BOOL hud_dialog_visible;
    float hud_dialog_scale;
    CUSTOMVERTEX hud_dialog_fan[12];
    IDirect3DTexture9* hud_cursor_tex;
    BOOL hud_cursor_visible;
    RECT hud_cursor_rect;
    float hud_cursor_dst_x;
    float hud_cursor_dst_y;
    float hud_cursor_scale;
    IDirect3DTexture9* surface_tex[D3D9_TEXTURE_COUNT];
    IDirect3DTexture9* palette_tex[D3D9_TEXTURE_COUNT];
    IDirect3DPixelShader9* pixel_shader;
    IDirect3DPixelShader9* pixel_shader_upscale;
    float scale_w;
    float scale_h;
    int tex_width;
    int tex_height;
} D3D9RENDERER;

#define MAX_D3D9ON12_QUEUES        2

typedef struct _D3D9ON12_ARGS
{
    BOOL Enable9On12;
    IUnknown* pD3D12Device;
    IUnknown* ppD3D12Queues[MAX_D3D9ON12_QUEUES];
    UINT NumQueues;
    UINT NodeMask;
} D3D9ON12_ARGS;

BOOL d3d9_is_available();
DWORD WINAPI d3d9_render_main(void);
BOOL d3d9_create();
BOOL d3d9_reset(BOOL windowed);
BOOL d3d9_release_resources();
BOOL d3d9_release();
BOOL d3d9_on_device_lost();


#endif
