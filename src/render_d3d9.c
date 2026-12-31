#include <windows.h>
#include <stdio.h>
#include <d3d9.h>
#include "fps_limiter.h"
#include "dd.h"
#include "ddsurface.h"
#include "d3d9shader.h"
#include "render_d3d9.h"
#include "hud.h"
#include "utils.h"
#include "wndproc.h"
#include "blt.h"
#include "debug.h"
#include "d3d9types.h"
#include "hook.h"
#include "config.h"


#ifdef _DEBUG
#define FAILEDX(stmt) d3d9_check_failed(stmt, #stmt)
#define SUCCEEDEDX(stmt) d3d9_check_succeeded(stmt, #stmt)
static BOOL d3d9_check_failed(HRESULT hr, const char* stmt);
static BOOL d3d9_check_succeeded(HRESULT hr, const char* stmt);
#else
#define FAILEDX(stmt) FAILED(stmt)
#define SUCCEEDEDX(stmt) SUCCEEDED(stmt)
#endif

static BOOL d3d9_create_resources();
static BOOL d3d9_set_states();
static BOOL d3d9_update_vertices(BOOL upscale_hack, BOOL stretch);
static void d3d9_release_hud_overlays();

_Static_assert(
    sizeof(((D3D9RENDERER*)0)->hud_overlay_tex) / sizeof(IDirect3DTexture9*) == HUD_MAX_OVERLAYS,
    "D3D9RENDERER overlay arrays must match HUD_MAX_OVERLAYS");

static D3D9RENDERER g_d3d9;

BOOL d3d9_is_available()
{
    LPDIRECT3D9 d3d9 = NULL;

    if ((g_d3d9.hmodule = real_LoadLibraryA("d3d9.dll")))
    {
        if (g_config.d3d9on12)
        {
            D3D9ON12_ARGS args;
            memset(&args, 0, sizeof(args));
            args.Enable9On12 = TRUE;

            IDirect3D9* (WINAPI * d3d_create9on12)(INT, D3D9ON12_ARGS*, UINT) =
                (void*)real_GetProcAddress(g_d3d9.hmodule, "Direct3DCreate9On12");

            if (d3d_create9on12 && (d3d9 = d3d_create9on12(D3D_SDK_VERSION, &args, 1)))
                IDirect3D9_Release(d3d9);
        }

        if (!d3d9)
        {
            IDirect3D9* (WINAPI * d3d_create9)(UINT) =
                (IDirect3D9 * (WINAPI*)(UINT))real_GetProcAddress(g_d3d9.hmodule, "Direct3DCreate9");

            if (d3d_create9 && (d3d9 = d3d_create9(D3D_SDK_VERSION)))
                IDirect3D9_Release(d3d9);
        }
    }

    return d3d9 != NULL;
}

BOOL d3d9_create()
{
    if (g_d3d9.hwnd == g_ddraw.hwnd && d3d9_create_resources() && d3d9_reset(g_config.windowed))
    {
        return TRUE;
    }
    
    d3d9_release();

    if (!g_d3d9.hmodule)
        g_d3d9.hmodule = real_LoadLibraryA("d3d9.dll");

    if (g_d3d9.hmodule)
    {
        LPDIRECT3D9 d3d9on12 = NULL;
        D3D9ON12_ARGS args;
        memset(&args, 0, sizeof(args));
        args.Enable9On12 = TRUE;

        IDirect3D9* (WINAPI * d3d_create9on12)(INT, D3D9ON12_ARGS*, UINT) = NULL;
        IDirect3D9* (WINAPI * d3d_create9)(UINT) = (void*)real_GetProcAddress(g_d3d9.hmodule, "Direct3DCreate9");

        if (g_config.d3d9on12)
        {
            d3d_create9on12 = (void*)real_GetProcAddress(g_d3d9.hmodule, "Direct3DCreate9On12");
        }

        if ((d3d_create9on12 && (d3d9on12 = g_d3d9.instance = d3d_create9on12(D3D_SDK_VERSION, &args, 1))) ||
            (d3d_create9 && (g_d3d9.instance = d3d_create9(D3D_SDK_VERSION))))
        {
#if _DEBUG 
            D3DADAPTER_IDENTIFIER9 ai = {0};
            D3DCAPS9 caps = { 0 };
            HRESULT adapter_hr = IDirect3D9_GetAdapterIdentifier(g_d3d9.instance, D3DADAPTER_DEFAULT, 0, &ai);
            HRESULT devcaps_hr = IDirect3D9_GetDeviceCaps(g_d3d9.instance, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, &caps);

            if (SUCCEEDEDX(adapter_hr))
            {
                TRACE("+--Direct3D9-------------------------------------\n");
                TRACE("| D3D9On12:            %s (%p)\n", d3d9on12 != NULL ? "True" : "False", GetModuleHandleA("d3d9on12.dll"));
                TRACE("| VendorId:            0x%x\n", ai.VendorId);
                TRACE("| DeviceId:            0x%x\n", ai.DeviceId);
                TRACE("| Revision:            0x%x\n", ai.Revision);
                TRACE("| SubSysId:            0x%x\n", ai.SubSysId);
                TRACE("| Version:             %hu.%hu.%hu.%hu\n", 
                    HIWORD(ai.DriverVersion.HighPart), 
                    LOWORD(ai.DriverVersion.HighPart), 
                    HIWORD(ai.DriverVersion.LowPart), 
                    LOWORD(ai.DriverVersion.LowPart));

                TRACE("| Driver:              %s\n", ai.Driver);
                TRACE("| Description:         %s\n", ai.Description);

                if (SUCCEEDEDX(devcaps_hr))
                {
                    TRACE("| MaxTextureWidth:     %d\n", caps.MaxTextureWidth);
                    TRACE("| MaxTextureHeight:    %d\n", caps.MaxTextureHeight);

                    TRACE("| VertexShaderVersion: %d.%d\n",
                        (caps.VertexShaderVersion >> 8) & 0xFF,
                        caps.VertexShaderVersion & 0xFF);

                    TRACE("| PixelShaderVersion:  %d.%d\n",
                        (caps.PixelShaderVersion >> 8) & 0xFF,
                        caps.PixelShaderVersion & 0xFF);
                }
                TRACE("+------------------------------------------------\n");
            }
#endif
            g_d3d9.hwnd = g_ddraw.hwnd;

            memset(&g_d3d9.params, 0, sizeof(g_d3d9.params));

            g_d3d9.params.Windowed = g_config.windowed || g_config.nonexclusive;
            g_d3d9.params.SwapEffect = D3DSWAPEFFECT_DISCARD;
            g_d3d9.params.hDeviceWindow = g_ddraw.hwnd;
            g_d3d9.params.PresentationInterval = g_config.vsync ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE;
            g_d3d9.params.BackBufferWidth = g_d3d9.params.Windowed ? 0 : g_ddraw.render.width;
            g_d3d9.params.BackBufferHeight = g_d3d9.params.Windowed ? 0 : g_ddraw.render.height;
            g_d3d9.params.FullScreen_RefreshRateInHz = g_d3d9.params.Windowed ? 0 : g_config.refresh_rate;
            g_d3d9.params.BackBufferFormat = g_ddraw.mode.dmBitsPerPel == 16 ? D3DFMT_R5G6B5 : D3DFMT_X8R8G8B8;
            g_d3d9.params.BackBufferCount = 1;

            DWORD behavior_flags[] = {
                D3DCREATE_MULTITHREADED | D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_PUREDEVICE | D3DCREATE_FPU_PRESERVE,
                D3DCREATE_MULTITHREADED | D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_PUREDEVICE | D3DCREATE_FPU_PRESERVE,
                D3DCREATE_MULTITHREADED | D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE,
                D3DCREATE_MULTITHREADED | D3DCREATE_MIXED_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE,
                D3DCREATE_MULTITHREADED | D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE,
            };

            for (int i = 0; i < sizeof(behavior_flags) / sizeof(behavior_flags[0]); i++)
            {
                if (SUCCEEDEDX(
                    IDirect3D9_CreateDevice(
                        g_d3d9.instance,
                        D3DADAPTER_DEFAULT,
                        D3DDEVTYPE_HAL,
                        g_ddraw.hwnd,
                        behavior_flags[i],
                        &g_d3d9.params,
                        &g_d3d9.device)))
                    return g_d3d9.device && d3d9_create_resources() && d3d9_set_states();
            }
        }
    }

    return FALSE;
}

#ifdef _DEBUG
static BOOL d3d9_check_failed(HRESULT hr, const char* stmt)
{
    if (FAILED(hr))
    {
        TRACE("Direct3D9 error %s [%08x] (%s)\n", dbg_d3d9_hr_to_str(hr), hr, stmt);
        return TRUE;
    }

    return FALSE;
}

static BOOL d3d9_check_succeeded(HRESULT hr, const char* stmt)
{
    if (!SUCCEEDED(hr))
    {
        TRACE("Direct3D9 error %s [%08x] (%s)\n", dbg_d3d9_hr_to_str(hr), hr, stmt);

        return FALSE;
    }

    return TRUE;
}
#endif

BOOL d3d9_on_device_lost()
{
    if (g_d3d9.device && IDirect3DDevice9_TestCooperativeLevel(g_d3d9.device) == D3DERR_DEVICENOTRESET)
    {
        return d3d9_reset(g_config.windowed);
    }

    return FALSE;
}

BOOL d3d9_reset(BOOL windowed)
{
    g_d3d9.params.Windowed = windowed || g_config.nonexclusive;
    g_d3d9.params.BackBufferWidth = g_d3d9.params.Windowed ? 0 : g_ddraw.render.width;
    g_d3d9.params.BackBufferHeight = g_d3d9.params.Windowed ? 0 : g_ddraw.render.height;
    g_d3d9.params.FullScreen_RefreshRateInHz = g_d3d9.params.Windowed ? 0 : g_config.refresh_rate;
    g_d3d9.params.BackBufferFormat = g_ddraw.mode.dmBitsPerPel == 16 ? D3DFMT_R5G6B5 : D3DFMT_X8R8G8B8;

    if (g_d3d9.device && SUCCEEDEDX(IDirect3DDevice9_Reset(g_d3d9.device, &g_d3d9.params)))
    {
        BOOL result = d3d9_set_states();

        if (result)
        {
            InterlockedExchange(&g_ddraw.render.palette_updated, TRUE);
            InterlockedExchange(&g_ddraw.render.surface_updated, TRUE);
            ReleaseSemaphore(g_ddraw.render.sem, 1, NULL);
        }

        return result;
    }

    return FALSE;
}

BOOL d3d9_release_resources()
{
    if (g_d3d9.pixel_shader)
    {
        IDirect3DPixelShader9_Release(g_d3d9.pixel_shader);
        g_d3d9.pixel_shader = NULL;
    }

    if (g_d3d9.pixel_shader_upscale)
    {
        IDirect3DPixelShader9_Release(g_d3d9.pixel_shader_upscale);
        g_d3d9.pixel_shader_upscale = NULL;
    }

    for (int i = 0; i < D3D9_TEXTURE_COUNT; i++)
    {
        if (g_d3d9.surface_tex[i])
        {
            IDirect3DTexture9_Release(g_d3d9.surface_tex[i]);
            g_d3d9.surface_tex[i] = NULL;
        }

        if (g_d3d9.palette_tex[i])
        {
            IDirect3DTexture9_Release(g_d3d9.palette_tex[i]);
            g_d3d9.palette_tex[i] = NULL;
        }
    }

    if (g_d3d9.vertex_buf)
    {
        IDirect3DVertexBuffer9_Release(g_d3d9.vertex_buf);
        g_d3d9.vertex_buf = NULL;
    }

    if (g_d3d9.hud_vertex_buf)
    {
        IDirect3DVertexBuffer9_Release(g_d3d9.hud_vertex_buf);
        g_d3d9.hud_vertex_buf = NULL;
    }

    d3d9_release_hud_overlays();

    g_d3d9.hud_vertex_count = 0;

    return TRUE;
}

BOOL d3d9_release()
{
    d3d9_release_resources();

    if (g_d3d9.device)
    {
        while (IDirect3DDevice9_Release(g_d3d9.device));
        g_d3d9.device = NULL;
    }

    if (g_d3d9.instance)
    {
        while (IDirect3D9_Release(g_d3d9.instance));
        g_d3d9.instance = NULL;
    }

    return TRUE;
}

static BOOL d3d9_create_resources()
{
    if (!g_d3d9.device)
        return FALSE;

    d3d9_release_resources();

    BOOL err = FALSE;

    int width = g_ddraw.width;
    int height = g_ddraw.height;

    g_d3d9.tex_width =
        width <= 1024 ? 1024 : width <= 2048 ? 2048 : width <= 4096 ? 4096 : width;

    g_d3d9.tex_height =
        height <= g_d3d9.tex_width ? g_d3d9.tex_width : height <= 2048 ? 2048 : height <= 4096 ? 4096 : height;

    g_d3d9.tex_width = g_d3d9.tex_width > g_d3d9.tex_height ? g_d3d9.tex_width : g_d3d9.tex_height;

    g_d3d9.scale_w = (float)width / g_d3d9.tex_width;;
    g_d3d9.scale_h = (float)height / g_d3d9.tex_height;

    err = err || FAILEDX(
        IDirect3DDevice9_CreateVertexBuffer(
            g_d3d9.device,
            sizeof(CUSTOMVERTEX) * 4, 0,
            D3DFVF_XYZRHW | D3DFVF_TEX1,
            D3DPOOL_MANAGED,
            &g_d3d9.vertex_buf,
            NULL));

    /* Optional: failure only disables HUD scaling */
    if (FAILED(
        IDirect3DDevice9_CreateVertexBuffer(
            g_d3d9.device,
            sizeof(CUSTOMVERTEX) * 4 * (HUD_MAX_REGIONS + HUD_MAX_OVERLAYS), 0,
            D3DFVF_XYZRHW | D3DFVF_TEX1,
            D3DPOOL_MANAGED,
            &g_d3d9.hud_vertex_buf,
            NULL)))
    {
        g_d3d9.hud_vertex_buf = NULL;
    }

    /* Force the HUD quads to be rebuilt for the new textures/resolution */
    SetRectEmpty(&g_d3d9.hud_viewport);
    g_d3d9.hud_vertex_count = 0;

    err = err || !d3d9_update_vertices(InterlockedExchangeAdd(&g_ddraw.upscale_hack_active, 0), TRUE);

    for (int i = 0; i < D3D9_TEXTURE_COUNT; i++)
    {
        if (g_ddraw.bpp == 16 && g_config.rgb555)
        {
            BOOL error = FAILEDX(
                IDirect3DDevice9_CreateTexture(
                    g_d3d9.device,
                    g_d3d9.tex_width,
                    g_d3d9.tex_height,
                    1,
                    0,
                    D3DFMT_X1R5G5B5,
                    D3DPOOL_MANAGED,
                    &g_d3d9.surface_tex[i],
                    0));
            
            if (error)
            {
                err = err || FAILEDX(
                    IDirect3DDevice9_CreateTexture(
                        g_d3d9.device,
                        g_d3d9.tex_width,
                        g_d3d9.tex_height,
                        1,
                        0,
                        D3DFMT_A1R5G5B5,
                        D3DPOOL_MANAGED,
                        &g_d3d9.surface_tex[i],
                        0));
            }
        }
        else if (g_ddraw.bpp == 32)
        {
            BOOL error = FAILEDX(
                IDirect3DDevice9_CreateTexture(
                    g_d3d9.device,
                    g_d3d9.tex_width,
                    g_d3d9.tex_height,
                    1,
                    0,
                    D3DFMT_X8R8G8B8,
                    D3DPOOL_MANAGED,
                    &g_d3d9.surface_tex[i],
                    0));

            if (error)
            {
                err = err || FAILEDX(
                    IDirect3DDevice9_CreateTexture(
                        g_d3d9.device,
                        g_d3d9.tex_width,
                        g_d3d9.tex_height,
                        1,
                        0,
                        D3DFMT_A8R8G8B8,
                        D3DPOOL_MANAGED,
                        &g_d3d9.surface_tex[i],
                        0));
            }
        }
        else
        {
            err = err || FAILEDX(
                IDirect3DDevice9_CreateTexture(
                    g_d3d9.device,
                    g_d3d9.tex_width,
                    g_d3d9.tex_height,
                    1,
                    0,
                    g_ddraw.bpp == 16 ? D3DFMT_R5G6B5 : D3DFMT_L8,
                    D3DPOOL_MANAGED,
                    &g_d3d9.surface_tex[i],
                    0));
        }

        err = err || !g_d3d9.surface_tex[i];

        if (g_ddraw.bpp == 8)
        {
            BOOL error = FAILEDX(
                IDirect3DDevice9_CreateTexture(
                    g_d3d9.device,
                    256,
                    256,
                    1,
                    0,
                    D3DFMT_X8R8G8B8,
                    D3DPOOL_MANAGED,
                    &g_d3d9.palette_tex[i],
                    0));

            if (error)
            {
                err = err || FAILEDX(
                    IDirect3DDevice9_CreateTexture(
                        g_d3d9.device,
                        256,
                        256,
                        1,
                        0,
                        D3DFMT_A8R8G8B8,
                        D3DPOOL_MANAGED,
                        &g_d3d9.palette_tex[i],
                        0));
            }

            err = err || !g_d3d9.palette_tex[i];
        }
    }

    if (g_ddraw.bpp == 8)
    {
        err = err || FAILEDX(
            IDirect3DDevice9_CreatePixelShader(g_d3d9.device, (DWORD*)D3D9_PALETTE_SHADER, &g_d3d9.pixel_shader));

        IDirect3DDevice9_CreatePixelShader(
            g_d3d9.device, 
            (DWORD*)D3D9_PALETTE_SHADER_BILINEAR, 
            &g_d3d9.pixel_shader_upscale);
    }
    else
    {
        if (g_config.d3d9_filter == FILTER_LANCZOS)
        {
            BOOL error = FAILEDX(
                IDirect3DDevice9_CreatePixelShader(
                    g_d3d9.device,
                    (DWORD*)D3D9_LANCZOS2_SHADER,
                    &g_d3d9.pixel_shader_upscale));

            if (error || !g_d3d9.pixel_shader_upscale)
            {
                g_config.d3d9_filter = FILTER_CUBIC;
            }
        }

        if (g_config.d3d9_filter == FILTER_CUBIC)
        {
            IDirect3DDevice9_CreatePixelShader(
                g_d3d9.device,
                (DWORD*)D3D9_CATMULL_ROM_SHADER,
                &g_d3d9.pixel_shader_upscale);
        }
    }

    return g_d3d9.vertex_buf && (g_d3d9.pixel_shader || g_ddraw.bpp == 16 || g_ddraw.bpp == 32) && !err;
}

static BOOL d3d9_set_states()
{
    BOOL err = FALSE;

    err = err || FAILEDX(IDirect3DDevice9_SetFVF(g_d3d9.device, D3DFVF_XYZRHW | D3DFVF_TEX1));
    err = err || FAILEDX(IDirect3DDevice9_SetStreamSource(g_d3d9.device, 0, g_d3d9.vertex_buf, 0, sizeof(CUSTOMVERTEX)));
    err = err || FAILEDX(IDirect3DDevice9_SetTexture(g_d3d9.device, 0, (IDirect3DBaseTexture9*)g_d3d9.surface_tex[0]));

    if (g_ddraw.bpp == 8)
    {
        err = err || FAILEDX(IDirect3DDevice9_SetTexture(g_d3d9.device, 1, (IDirect3DBaseTexture9*)g_d3d9.palette_tex[0]));
        
        BOOL bilinear =
            g_config.d3d9_filter &&
            g_d3d9.pixel_shader_upscale &&
            (g_ddraw.render.viewport.width != g_ddraw.width || g_ddraw.render.viewport.height != g_ddraw.height || g_config.vhack);

        err = err || FAILEDX(
            IDirect3DDevice9_SetPixelShader(
                g_d3d9.device, 
                bilinear ? g_d3d9.pixel_shader_upscale : g_d3d9.pixel_shader));

        if (bilinear)
        {
            float texture_size[4] = { (float)g_d3d9.tex_width, (float)g_d3d9.tex_height, 0, 0 };
            err = err || FAILEDX(IDirect3DDevice9_SetPixelShaderConstantF(g_d3d9.device, 0, texture_size, 1));
        }
    }
    else
    {
        if (g_config.d3d9_filter)
        {
            if (g_config.d3d9_filter == FILTER_LANCZOS &&
                g_d3d9.pixel_shader_upscale &&
                (g_ddraw.render.viewport.width != g_ddraw.width || 
                    g_ddraw.render.viewport.height != g_ddraw.height) &&
                SUCCEEDEDX(IDirect3DDevice9_SetPixelShader(g_d3d9.device, g_d3d9.pixel_shader_upscale)))
            {
                float texture_size[4] = { (float)g_d3d9.tex_width, (float)g_d3d9.tex_height, 0, 0 };
                err = err || FAILEDX(IDirect3DDevice9_SetPixelShaderConstantF(g_d3d9.device, 0, texture_size, 1));
            }
            else if (
                SUCCEEDEDX(IDirect3DDevice9_SetSamplerState(g_d3d9.device, 0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR)) &&
                SUCCEEDEDX(IDirect3DDevice9_SetSamplerState(g_d3d9.device, 0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR)) &&
                g_config.d3d9_filter == FILTER_CUBIC &&
                g_d3d9.pixel_shader_upscale &&
                (g_ddraw.render.viewport.width != g_ddraw.width || 
                    g_ddraw.render.viewport.height != g_ddraw.height) &&
                SUCCEEDEDX(IDirect3DDevice9_SetPixelShader(g_d3d9.device, g_d3d9.pixel_shader_upscale)))
            {
                float texture_size[4] = { (float)g_d3d9.tex_width, (float)g_d3d9.tex_height, 0, 0 };
                err = err || FAILEDX(IDirect3DDevice9_SetPixelShaderConstantF(g_d3d9.device, 0, texture_size, 1));
            }
        }
    }

    /*
    D3DVIEWPORT9 view_data = {
        g_ddraw.render.viewport.x,
        g_ddraw.render.viewport.y,
        g_ddraw.render.viewport.width,
        g_ddraw.render.viewport.height,
        0.0f,
        1.0f };

    err = err || FAILEDX(IDirect3DDevice9_SetViewport(g_d3d9.device, &view_data));
    */
    return !err;
}

static BOOL d3d9_update_vertices(BOOL upscale_hack, BOOL stretch)
{
    float vp_x = stretch ? (float)g_ddraw.render.viewport.x : 0.0f;
    float vp_y = stretch ? (float)g_ddraw.render.viewport.y : 0.0f;

    float vp_w = stretch ? (float)(g_ddraw.render.viewport.width + g_ddraw.render.viewport.x) : (float)g_ddraw.width;
    float vp_h = stretch ? (float)(g_ddraw.render.viewport.height + g_ddraw.render.viewport.y) : (float)g_ddraw.height;

    float s_h = upscale_hack ? g_d3d9.scale_h * ((float)g_ddraw.upscale_hack_height / g_ddraw.height) : g_d3d9.scale_h;
    float s_w = upscale_hack ? g_d3d9.scale_w * ((float)g_ddraw.upscale_hack_width / g_ddraw.width) : g_d3d9.scale_w;

    CUSTOMVERTEX vertices[] =
    {
        { vp_x - 0.5f, vp_h - 0.5f, 0.0f, 1.0f, 0.0f, s_h },
        { vp_x - 0.5f, vp_y - 0.5f, 0.0f, 1.0f, 0.0f, 0.0f },
        { vp_w - 0.5f, vp_h - 0.5f, 0.0f, 1.0f, s_w,  s_h },
        { vp_w - 0.5f, vp_y - 0.5f, 0.0f, 1.0f, s_w,  0.0f }
    };

    void* data;
    if (g_d3d9.vertex_buf && SUCCEEDEDX(IDirect3DVertexBuffer9_Lock(g_d3d9.vertex_buf, 0, 0, (void**)&data, 0)))
    {
        memcpy(data, vertices, sizeof(vertices));

        IDirect3DVertexBuffer9_Unlock(g_d3d9.vertex_buf);
        return TRUE;
    }

    return FALSE;
}

static void d3d9_release_hud_overlays()
{
    for (int i = 0; i < HUD_MAX_OVERLAYS; i++)
    {
        if (g_d3d9.hud_overlay_tex[i])
        {
            IDirect3DTexture9_Release(g_d3d9.hud_overlay_tex[i]);
            g_d3d9.hud_overlay_tex[i] = NULL;
        }

        g_d3d9.hud_overlay_tex_w[i] = 0;
        g_d3d9.hud_overlay_tex_h[i] = 0;
        g_d3d9.hud_overlay_visible[i] = FALSE;
    }

    g_d3d9.hud_overlay_count = 0;
    g_d3d9.hud_overlay_vertex_start = 0;

    if (g_d3d9.hud_cursor_tex)
    {
        IDirect3DTexture9_Release(g_d3d9.hud_cursor_tex);
        g_d3d9.hud_cursor_tex = NULL;
    }

    g_d3d9.hud_cursor_visible = FALSE;
}

static int d3d9_next_pow2(int v)
{
    int p = 16;

    while (p < v)
        p <<= 1;

    return p;
}

/* Append one textured quad (game pixel dst rect, texture coordinates) to `vertices`. */
static void d3d9_hud_quad(
    CUSTOMVERTEX* vertices,
    float dst_l, float dst_t, float dst_r, float dst_b,
    float u0, float v0, float u1, float v1)
{
    /* game pixels -> backbuffer pixels */
    float sx = (float)g_ddraw.render.viewport.width / g_ddraw.width;
    float sy = (float)g_ddraw.render.viewport.height / g_ddraw.height;
    float ox = (float)g_ddraw.render.viewport.x;
    float oy = (float)g_ddraw.render.viewport.y;

    float x0 = ox + dst_l * sx - 0.5f;
    float y0 = oy + dst_t * sy - 0.5f;
    float x1 = ox + dst_r * sx - 0.5f;
    float y1 = oy + dst_b * sy - 0.5f;

    CUSTOMVERTEX quad[4] =
    {
        { x0, y1, 0.0f, 1.0f, u0, v1 },
        { x0, y0, 0.0f, 1.0f, u0, v0 },
        { x1, y1, 0.0f, 1.0f, u1, v1 },
        { x1, y0, 0.0f, 1.0f, u1, v0 }
    };

    memcpy(vertices, quad, sizeof(quad));
}

/* Rebuild the HUD quads (and overlay textures) if the game resolution or the viewport changed. */
static void d3d9_update_hud_vertices()
{
    BOOL changed = hud_update(g_ddraw.width, g_ddraw.height);

    RECT vp = {
        g_ddraw.render.viewport.x,
        g_ddraw.render.viewport.y,
        g_ddraw.render.viewport.x + g_ddraw.render.viewport.width,
        g_ddraw.render.viewport.y + g_ddraw.render.viewport.height };

    if (!changed && EqualRect(&vp, &g_d3d9.hud_viewport))
        return;

    CopyRect(&g_d3d9.hud_viewport, &vp);
    g_d3d9.hud_vertex_count = 0;

    d3d9_release_hud_overlays();

    int region_count = hud_region_count();
    int overlay_count = g_ddraw.bpp == 8 ? hud_overlay_count() : 0;

    if (!g_d3d9.hud_vertex_buf || !hud_active() || !g_ddraw.width || !g_ddraw.height)
        return;

    CUSTOMVERTEX vertices[4 * (HUD_MAX_REGIONS + HUD_MAX_OVERLAYS)];
    int n = 0;

    /* Regions sample the game surface texture directly */
    float tu = 1.0f / g_d3d9.tex_width;
    float tv = 1.0f / g_d3d9.tex_height;

    for (int i = 0; i < region_count; i++)
    {
        const HUDREGION* r = hud_region(i);

        d3d9_hud_quad(
            &vertices[n],
            r->dst_l, r->dst_t, r->dst_r, r->dst_b,
            r->src_l * tu, r->src_t * tv, r->src_r * tu, r->src_b * tv);

        n += 4;
    }

    /* Overlays sample their own colour-keyed ARGB texture */
    g_d3d9.hud_overlay_vertex_start = n;

    for (int i = 0; i < overlay_count; i++)
    {
        const HUDOVERLAY* o = hud_overlay(i);

        int w = o->rect.src_r - o->rect.src_l;
        int h = o->rect.src_b - o->rect.src_t;
        int tex_w = d3d9_next_pow2(w);
        int tex_h = d3d9_next_pow2(h);

        if (FAILED(
            IDirect3DDevice9_CreateTexture(
                g_d3d9.device,
                tex_w,
                tex_h,
                1,
                0,
                D3DFMT_A8R8G8B8,
                D3DPOOL_MANAGED,
                &g_d3d9.hud_overlay_tex[i],
                0)))
        {
            g_d3d9.hud_overlay_tex[i] = NULL;
            break;
        }

        g_d3d9.hud_overlay_tex_w[i] = tex_w;
        g_d3d9.hud_overlay_tex_h[i] = tex_h;

        d3d9_hud_quad(
            &vertices[n],
            o->rect.dst_l, o->rect.dst_t, o->rect.dst_r, o->rect.dst_b,
            0.0f, 0.0f, (float)w / tex_w, (float)h / tex_h);

        n += 4;
        g_d3d9.hud_overlay_count++;
    }

    /* Cursor patch: one texture large enough for the biggest allowed cursor box */
    if (hud_cursor()->enabled && g_ddraw.bpp == 8)
    {
        if (FAILED(
            IDirect3DDevice9_CreateTexture(
                g_d3d9.device, 256, 256, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_d3d9.hud_cursor_tex, 0)))
        {
            g_d3d9.hud_cursor_tex = NULL;
        }
    }

    void* data;
    if (n && SUCCEEDEDX(IDirect3DVertexBuffer9_Lock(g_d3d9.hud_vertex_buf, 0, 0, (void**)&data, 0)))
    {
        memcpy(data, vertices, sizeof(CUSTOMVERTEX) * n);
        IDirect3DVertexBuffer9_Unlock(g_d3d9.hud_vertex_buf);

        g_d3d9.hud_vertex_count = n;
    }
    else if (n)
    {
        d3d9_release_hud_overlays();
    }
}

/*
 * "stack" overlays: keep only the block of text lines that rests on the bottom
 * edge of the source rect, with small gaps between lines and every line ending
 * at the same right margin (eg. the score list). Games leave stray copies of
 * such text behind when the view scrolls over areas they don't repaint; those
 * copies sit above a larger gap or are shifted sideways, so they are dropped.
 */
#define HUD_STACK_BOTTOM_SLACK 40 /* max empty rows between the bottom edge and the first line */
#define HUD_STACK_MAX_GAP 12      /* max empty rows between two lines of the block */
#define HUD_STACK_ALIGN_TOL 3     /* max difference of a line's right end from the margin */

static void d3d9_hud_stack_filter(const HUDOVERLAY* o, const DWORD* lut, int w, int h, unsigned char* keep_row)
{
    /* rightmost key pixel of each row, -1 if the row has none */
    static int row_right[4096];

    for (int y = 0; y < h; y++)
    {
        const unsigned char* src =
            (const unsigned char*)g_ddraw.primary->surface +
            (size_t)(o->rect.src_t + y) * g_ddraw.primary->pitch +
            o->rect.src_l;

        row_right[y] = -1;

        for (int x = w - 1; x >= 0; x--)
        {
            if (lut[src[x]])
            {
                row_right[y] = x;
                break;
            }
        }

        keep_row[y] = 0;
    }

    int margin = -1;
    int gap = 0;
    BOOL started = FALSE;
    int y = h - 1;

    while (y >= 0)
    {
        if (row_right[y] < 0)
        {
            gap++;

            if ((!started && gap > HUD_STACK_BOTTOM_SLACK) || (started && gap > HUD_STACK_MAX_GAP))
                break;

            y--;
            continue;
        }

        /* a text line: run of rows that contain key pixels */
        int line_bottom = y;
        int line_right = -1;

        while (y >= 0 && row_right[y] >= 0)
        {
            line_right = max(line_right, row_right[y]);
            y--;
        }

        int line_top = y + 1;

        if (margin < 0)
            margin = line_right;

        if (abs(line_right - margin) <= HUD_STACK_ALIGN_TOL)
        {
            for (int k = line_top; k <= line_bottom; k++)
                keep_row[k] = 1;
        }

        started = TRUE;
        gap = 0;
    }
}

/* Find an open page or dialog. Must be called with g_ddraw.cs held. */
static void d3d9_update_hud_dialog()
{
    HUDDIALOG d;
    BOOL usable = g_ddraw.bpp == 8 && g_ddraw.primary && g_ddraw.primary->palette;

    hud_dialog_update(
        usable ? (const unsigned char*)g_ddraw.primary->surface : NULL,
        usable ? (int)g_ddraw.primary->pitch : 0,
        usable ? g_ddraw.primary->palette->data_rgb : NULL);

    HUDPAGE page;

    g_d3d9.hud_page_visible = hud_page(&page);
    g_d3d9.hud_page_count = g_d3d9.hud_page_visible ? page.count : 0;
    g_d3d9.hud_page_scale = page.scale;

    for (int i = 0; i < g_d3d9.hud_page_count; i++)
    {
        const HUDREGION* r = &page.parts[i];
        CUSTOMVERTEX* v = g_d3d9.hud_page_fan[i];

        d3d9_hud_quad(
            v,
            r->dst_l, r->dst_t, r->dst_r, r->dst_b,
            (float)r->src_l / g_d3d9.tex_width, (float)r->src_t / g_d3d9.tex_height,
            (float)r->src_r / g_d3d9.tex_width, (float)r->src_b / g_d3d9.tex_height);

        /* triangle strip -> fan order */
        CUSTOMVERTEX last = v[2];
        v[2] = v[3];
        v[3] = last;
    }

    g_d3d9.hud_dialog_visible = hud_dialog(&d);

    if (!g_d3d9.hud_dialog_visible)
        return;

    g_d3d9.hud_dialog_scale = d.scale;

    /* clockwise outline, three points per corner to leave out what shows behind rounded ones */
    float w = (float)(d.rect.src_r - d.rect.src_l);
    float h = (float)(d.rect.src_b - d.rect.src_t);
    float a = (float)d.radius;
    float b = a / 3.0f;

    const float outline[12][2] =
    {
        { 0, a },     { b, b },         { a, 0 },
        { w - a, 0 }, { w - b, b },     { w, a },
        { w, h - a }, { w - b, h - b }, { w - a, h },
        { a, h },     { b, h - b },     { 0, h - a },
    };

    /* game pixels -> backbuffer pixels */
    float sx = (float)g_ddraw.render.viewport.width / g_ddraw.width;
    float sy = (float)g_ddraw.render.viewport.height / g_ddraw.height;

    for (int i = 0; i < 12; i++)
    {
        CUSTOMVERTEX* v = &g_d3d9.hud_dialog_fan[i];

        v->x = g_ddraw.render.viewport.x + (d.rect.dst_l + outline[i][0] * d.scale) * sx - 0.5f;
        v->y = g_ddraw.render.viewport.y + (d.rect.dst_t + outline[i][1] * d.scale) * sy - 0.5f;
        v->z = 0.0f;
        v->rhw = 1.0f;
        v->u = (d.rect.src_l + outline[i][0]) / g_d3d9.tex_width;
        v->v = (d.rect.src_t + outline[i][1]) / g_d3d9.tex_height;
    }
}

/*
 * Cursor patch: while the game's own cursor is over the world and its box
 * touches world pixels hidden under an enlarged region, copy the cursor pixels
 * (key colours only) so they can be drawn on top at normal size.
 * Must be called with g_ddraw.cs held and a valid 8-bit primary surface.
 */
static void d3d9_update_hud_cursor()
{
    g_d3d9.hud_cursor_visible = FALSE;

    const HUDCURSOR* hc = hud_cursor();

    if (!g_d3d9.hud_cursor_tex || !hc->enabled || !g_ddraw.primary || !g_ddraw.primary->palette || g_ddraw.bpp != 8)
        return;

    int cx = InterlockedExchangeAdd((LONG*)&g_ddraw.cursor.x, 0);
    int cy = InterlockedExchangeAdd((LONG*)&g_ddraw.cursor.y, 0);

    HUDDIALOG dlg;
    BOOL in_dialog =
        hud_dialog(&dlg) &&
        cx >= dlg.rect.src_l && cx < dlg.rect.src_r && cy >= dlg.rect.src_t && cy < dlg.rect.src_b;

    /* over the (enlarged) HUD the cursor is drawn inside the region and scaled with it */
    if (!in_dialog && hud_cursor_over_regions(cx, cy))
        return;

    RECT box = {
        max(0, cx + hc->l),
        max(0, cy + hc->t),
        min((int)g_ddraw.width, cx + hc->r),
        min((int)g_ddraw.height, cy + hc->b) };

    if (box.right <= box.left || box.bottom <= box.top)
        return;

    /* only needed if part of the cursor box is hidden, or sticks out of the enlarged dialog */
    BOOL hidden =
        in_dialog &&
        (box.left < dlg.rect.src_l || box.top < dlg.rect.src_t || box.right > dlg.rect.src_r || box.bottom > dlg.rect.src_b);

    for (int y = box.top; y < box.bottom && !hidden && !in_dialog; y += 2)
    {
        for (int x = box.left; x < box.right && !hidden; x += 2)
            hidden = hud_point_hidden(x, y);
    }

    if (!hidden)
        return;

    const RGBQUAD* pal = g_ddraw.primary->palette->data_rgb;
    DWORD lut[256];

    for (int c = 0; c < 256; c++)
    {
        DWORD rgb = ((DWORD)pal[c].rgbRed << 16) | ((DWORD)pal[c].rgbGreen << 8) | pal[c].rgbBlue;
        lut[c] = 0;

        for (int k = 0; k < hc->color_count; k++)
        {
            if (hc->colors[k] == rgb)
            {
                lut[c] = 0xFF000000 | rgb;
                break;
            }
        }
    }

    int w = box.right - box.left;
    int h = box.bottom - box.top;

    RECT rc = { 0, 0, w, h };
    D3DLOCKED_RECT lock_rc;

    if (FAILED(IDirect3DTexture9_LockRect(g_d3d9.hud_cursor_tex, 0, &lock_rc, &rc, 0)))
        return;

    for (int y = 0; y < h; y++)
    {
        const unsigned char* src =
            (const unsigned char*)g_ddraw.primary->surface +
            (size_t)(box.top + y) * g_ddraw.primary->pitch +
            box.left;

        DWORD* dst = (DWORD*)((unsigned char*)lock_rc.pBits + (size_t)y * lock_rc.Pitch);

        for (int x = 0; x < w; x++)
            dst[x] = lut[src[x]];
    }

    IDirect3DTexture9_UnlockRect(g_d3d9.hud_cursor_tex, 0);

    float scale = in_dialog ? dlg.scale : 1.0f;

    g_d3d9.hud_cursor_dst_x = in_dialog ? dlg.rect.dst_l + (box.left - dlg.rect.src_l) * scale : (float)box.left;
    g_d3d9.hud_cursor_dst_y = in_dialog ? dlg.rect.dst_t + (box.top - dlg.rect.src_t) * scale : (float)box.top;
    g_d3d9.hud_cursor_scale = scale;
    g_d3d9.hud_cursor_rect = box;
    g_d3d9.hud_cursor_visible = TRUE;
}

/* "blit" overlays: upload the sprites captured during the last complete frame. */
static void d3d9_update_hud_blit_overlay(int i, const DWORD* lut, int w, int h)
{
    static unsigned short* buf;
    static size_t buf_size;

    size_t need = (size_t)w * h;

    if (need > buf_size)
    {
        free(buf);
        buf = malloc(need * sizeof(unsigned short));
        buf_size = buf ? need : 0;
    }

    if (!buf || !hud_capture_read(i, buf, w, h))
        return;

    RECT rc = { 0, 0, w, h };
    D3DLOCKED_RECT lock_rc;

    if (FAILED(IDirect3DTexture9_LockRect(g_d3d9.hud_overlay_tex[i], 0, &lock_rc, &rc, 0)))
        return;

    BOOL any = FALSE;

    for (int y = 0; y < h; y++)
    {
        const unsigned short* src = buf + (size_t)y * w;
        DWORD* dst = (DWORD*)((unsigned char*)lock_rc.pBits + (size_t)y * lock_rc.Pitch);

        for (int x = 0; x < w; x++)
        {
            DWORD v = src[x] ? lut[src[x] - 1] : 0;
            dst[x] = v;
            any |= v != 0;
        }
    }

    IDirect3DTexture9_UnlockRect(g_d3d9.hud_overlay_tex[i], 0);

    g_d3d9.hud_overlay_visible[i] = any;
}

/*
 * Copy the overlay source rects out of the 8-bit game surface into their ARGB
 * textures, keeping only pixels whose palette colour is one of the overlay's
 * colours (everything else becomes fully transparent).
 * Must be called with g_ddraw.cs held and a valid 8-bit primary surface.
 */
static void d3d9_update_hud_overlays()
{
    if (!g_d3d9.hud_overlay_count || !g_ddraw.primary || !g_ddraw.primary->palette || g_ddraw.bpp != 8)
        return;

    BOOL over_hud = hud_cursor_over_regions(
        InterlockedExchangeAdd((LONG*)&g_ddraw.cursor.x, 0),
        InterlockedExchangeAdd((LONG*)&g_ddraw.cursor.y, 0));

    const RGBQUAD* pal = g_ddraw.primary->palette->data_rgb;

    for (int i = 0; i < g_d3d9.hud_overlay_count; i++)
    {
        const HUDOVERLAY* o = hud_overlay(i);

        g_d3d9.hud_overlay_visible[i] = FALSE;

        if (!g_d3d9.hud_overlay_tex[i] || (o->hover_only && !over_hud))
            continue;

        /* palette index -> ARGB, zero (transparent) for non-key colours */
        DWORD lut[256];

        for (int c = 0; c < 256; c++)
        {
            DWORD rgb = ((DWORD)pal[c].rgbRed << 16) | ((DWORD)pal[c].rgbGreen << 8) | pal[c].rgbBlue;

            /* blit overlays without a colour list take every captured pixel */
            lut[c] = (o->blit || o->text) && !o->color_count ? 0xFF000000 | rgb : 0;

            for (int k = 0; k < o->color_count; k++)
            {
                if (o->colors[k] == rgb)
                {
                    lut[c] = 0xFF000000 | rgb;
                    break;
                }
            }
        }

        int w = o->rect.src_r - o->rect.src_l;
        int h = o->rect.src_b - o->rect.src_t;

        if (o->blit || o->text)
        {
            d3d9_update_hud_blit_overlay(i, lut, w, h);
            continue;
        }

        /* rows to keep; everything else is written transparent */
        static unsigned char keep_row[4096];

        if (h > (int)sizeof(keep_row))
            continue;

        memset(keep_row, 1, h);

        if (o->stack)
            d3d9_hud_stack_filter(o, lut, w, h, keep_row);

        RECT rc = { 0, 0, w, h };
        D3DLOCKED_RECT lock_rc;

        if (FAILED(IDirect3DTexture9_LockRect(g_d3d9.hud_overlay_tex[i], 0, &lock_rc, &rc, 0)))
            continue;

        BOOL any = FALSE;

        for (int y = 0; y < h; y++)
        {
            const unsigned char* src =
                (const unsigned char*)g_ddraw.primary->surface +
                (size_t)(o->rect.src_t + y) * g_ddraw.primary->pitch +
                o->rect.src_l;

            DWORD* dst = (DWORD*)((unsigned char*)lock_rc.pBits + (size_t)y * lock_rc.Pitch);

            if (!keep_row[y])
            {
                memset(dst, 0, (size_t)w * sizeof(DWORD));
                continue;
            }

            for (int x = 0; x < w; x++)
            {
                DWORD v = lut[src[x]];
                dst[x] = v;
                any |= v != 0;
            }
        }

        IDirect3DTexture9_UnlockRect(g_d3d9.hud_overlay_tex[i], 0);

        g_d3d9.hud_overlay_visible[i] = any;
    }
}

/*
 * Draw parts of the game surface enlarged by `scale`: same textures as the main quad;
 * the bilinear palette shader for smooth scaling. Draws the first `count` vertices of
 * the current stream as quads, or of `fan` (if not NULL, resets stream 0) as one polygon.
 */
static void d3d9_draw_hud_surface(float scale, int count, const CUSTOMVERTEX* fan)
{
    IDirect3DPixelShader9* old_ps = NULL;

    if (hud_smooth(scale) && g_ddraw.bpp == 8 && g_d3d9.pixel_shader_upscale)
    {
        float texture_size[4] = { (float)g_d3d9.tex_width, (float)g_d3d9.tex_height, 0, 0 };

        IDirect3DDevice9_GetPixelShader(g_d3d9.device, &old_ps);
        IDirect3DDevice9_SetPixelShader(g_d3d9.device, g_d3d9.pixel_shader_upscale);
        IDirect3DDevice9_SetPixelShaderConstantF(g_d3d9.device, 0, texture_size, 1);
    }

    for (int i = 0; !fan && i < count; i += 4)
    {
        IDirect3DDevice9_DrawPrimitive(g_d3d9.device, D3DPT_TRIANGLESTRIP, i, 2);
    }

    if (fan)
        IDirect3DDevice9_DrawPrimitiveUP(g_d3d9.device, D3DPT_TRIANGLEFAN, count - 2, fan, sizeof(CUSTOMVERTEX));

    if (old_ps)
    {
        IDirect3DDevice9_SetPixelShader(g_d3d9.device, old_ps);
        IDirect3DPixelShader9_Release(old_ps);
    }
}

/* Draw the overlays, or the cursor patch: fixed function, alpha tested ARGB textures. */
static void d3d9_draw_hud_sprites(BOOL cursor)
{
    BOOL smooth = hud_smooth(cursor ? g_d3d9.hud_cursor_scale : hud_scale());
    IDirect3DPixelShader9* old_ps = NULL;
    IDirect3DBaseTexture9* old_tex0 = NULL;
    IDirect3DBaseTexture9* old_tex1 = NULL;
    DWORD old_mag = 0, old_min = 0;

    IDirect3DDevice9_GetPixelShader(g_d3d9.device, &old_ps);
    IDirect3DDevice9_GetTexture(g_d3d9.device, 0, &old_tex0);
    IDirect3DDevice9_GetTexture(g_d3d9.device, 1, &old_tex1);
    IDirect3DDevice9_GetSamplerState(g_d3d9.device, 0, D3DSAMP_MAGFILTER, &old_mag);
    IDirect3DDevice9_GetSamplerState(g_d3d9.device, 0, D3DSAMP_MINFILTER, &old_min);

    IDirect3DDevice9_SetPixelShader(g_d3d9.device, NULL);
    IDirect3DDevice9_SetTexture(g_d3d9.device, 1, NULL);
    IDirect3DDevice9_SetSamplerState(g_d3d9.device, 0, D3DSAMP_MAGFILTER, smooth ? D3DTEXF_LINEAR : D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(g_d3d9.device, 0, D3DSAMP_MINFILTER, smooth ? D3DTEXF_LINEAR : D3DTEXF_POINT);
    IDirect3DDevice9_SetTextureStageState(g_d3d9.device, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice9_SetTextureStageState(g_d3d9.device, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice9_SetTextureStageState(g_d3d9.device, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    IDirect3DDevice9_SetTextureStageState(g_d3d9.device, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    IDirect3DDevice9_SetTextureStageState(g_d3d9.device, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    IDirect3DDevice9_SetRenderState(g_d3d9.device, D3DRS_ALPHATESTENABLE, TRUE);
    IDirect3DDevice9_SetRenderState(g_d3d9.device, D3DRS_ALPHAREF, 0x80);
    IDirect3DDevice9_SetRenderState(g_d3d9.device, D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);

    for (int i = 0; !cursor && i < g_d3d9.hud_overlay_count; i++)
    {
        if (!g_d3d9.hud_overlay_visible[i])
            continue;

        IDirect3DDevice9_SetTexture(g_d3d9.device, 0, (IDirect3DBaseTexture9*)g_d3d9.hud_overlay_tex[i]);
        IDirect3DDevice9_DrawPrimitive(
            g_d3d9.device, D3DPT_TRIANGLESTRIP, g_d3d9.hud_overlay_vertex_start + i * 4, 2);
    }

    /* DrawPrimitiveUP resets stream 0, restored by the caller */
    if (cursor)
    {
        const RECT* b = &g_d3d9.hud_cursor_rect;
        float x = g_d3d9.hud_cursor_dst_x;
        float y = g_d3d9.hud_cursor_dst_y;
        CUSTOMVERTEX quad[4];

        d3d9_hud_quad(
            quad,
            x, y,
            x + (b->right - b->left) * g_d3d9.hud_cursor_scale, y + (b->bottom - b->top) * g_d3d9.hud_cursor_scale,
            0.0f, 0.0f, (b->right - b->left) / 256.0f, (b->bottom - b->top) / 256.0f);

        IDirect3DDevice9_SetTexture(g_d3d9.device, 0, (IDirect3DBaseTexture9*)g_d3d9.hud_cursor_tex);
        IDirect3DDevice9_DrawPrimitiveUP(g_d3d9.device, D3DPT_TRIANGLESTRIP, 2, quad, sizeof(CUSTOMVERTEX));
    }

    IDirect3DDevice9_SetRenderState(g_d3d9.device, D3DRS_ALPHATESTENABLE, FALSE);
    IDirect3DDevice9_SetSamplerState(g_d3d9.device, 0, D3DSAMP_MAGFILTER, old_mag);
    IDirect3DDevice9_SetSamplerState(g_d3d9.device, 0, D3DSAMP_MINFILTER, old_min);
    IDirect3DDevice9_SetTexture(g_d3d9.device, 0, old_tex0);
    IDirect3DDevice9_SetTexture(g_d3d9.device, 1, old_tex1);
    IDirect3DDevice9_SetPixelShader(g_d3d9.device, old_ps);

    if (old_tex0)
        IDirect3DBaseTexture9_Release(old_tex0);

    if (old_tex1)
        IDirect3DBaseTexture9_Release(old_tex1);

    if (old_ps)
        IDirect3DPixelShader9_Release(old_ps);
}

static void d3d9_draw_hud()
{
    if (g_config.hud_debug)
    {
        static int last = -1;
        static LONG flips;

        if (last != (int)g_ddraw.child_window_exists && InterlockedIncrement(&flips) <= 60)
            hud_log("child_window_exists=%d", (int)g_ddraw.child_window_exists);

        last = (int)g_ddraw.child_window_exists;
    }

    /*
     * With child windows (eg. a chat edit box) fixchilds may draw the game unstretched;
     * the HUD quads assume the stretched viewport, so only skip when that differs.
     */
    BOOL unstretched_differs =
        g_ddraw.child_window_exists &&
        (g_ddraw.render.viewport.width != (int)g_ddraw.width || g_ddraw.render.viewport.height != (int)g_ddraw.height ||
            g_ddraw.render.viewport.x || g_ddraw.render.viewport.y);

    if ((!g_d3d9.hud_vertex_count && !g_d3d9.hud_dialog_visible && !g_d3d9.hud_page_visible) ||
        unstretched_differs ||
        InterlockedExchangeAdd(&g_ddraw.upscale_hack_active, 0))
    {
        return;
    }

    /* An open page replaces everything else but a dialog */
    if (g_d3d9.hud_page_visible)
    {
        for (int i = 0; i < g_d3d9.hud_page_count; i++)
            d3d9_draw_hud_surface(g_d3d9.hud_page_scale, 4, g_d3d9.hud_page_fan[i]);

        if (g_d3d9.hud_dialog_visible)
            d3d9_draw_hud_surface(g_d3d9.hud_dialog_scale, ARRAYSIZE(g_d3d9.hud_dialog_fan), g_d3d9.hud_dialog_fan);

        IDirect3DDevice9_SetStreamSource(g_d3d9.device, 0, g_d3d9.vertex_buf, 0, sizeof(CUSTOMVERTEX));
        return;
    }

    IDirect3DDevice9_SetStreamSource(g_d3d9.device, 0, g_d3d9.hud_vertex_buf, 0, sizeof(CUSTOMVERTEX));

    d3d9_draw_hud_surface(hud_scale(), g_d3d9.hud_overlay_vertex_start, NULL);

    BOOL any_overlay = FALSE;

    for (int i = 0; i < g_d3d9.hud_overlay_count; i++)
        any_overlay |= g_d3d9.hud_overlay_visible[i];

    if (any_overlay)
        d3d9_draw_hud_sprites(FALSE);

    /* An open dialog covers the rest of the HUD, and the cursor patch everything */
    if (g_d3d9.hud_dialog_visible)
        d3d9_draw_hud_surface(g_d3d9.hud_dialog_scale, ARRAYSIZE(g_d3d9.hud_dialog_fan), g_d3d9.hud_dialog_fan);

    if (g_d3d9.hud_cursor_visible)
        d3d9_draw_hud_sprites(TRUE);

    IDirect3DDevice9_SetStreamSource(g_d3d9.device, 0, g_d3d9.vertex_buf, 0, sizeof(CUSTOMVERTEX));
}

DWORD WINAPI d3d9_render_main(void)
{
    Sleep(250);

    fpsl_init();

    BOOL needs_update = FALSE;

    DWORD timeout = g_config.minfps > 0 ? g_ddraw.minfps_tick_len : INFINITE;

    while (g_ddraw.render.run &&
        (g_config.minfps < 0 || WaitForSingleObject(g_ddraw.render.sem, timeout) != WAIT_FAILED) &&
        g_ddraw.render.run)
    {
#if _DEBUG
        dbg_draw_frame_info_start();
#endif

        static int tex_index = 0, pal_index = 0;

        fpsl_frame_start();

        EnterCriticalSection(&g_ddraw.cs);

        if (g_ddraw.primary && 
            g_ddraw.primary->bpp == g_ddraw.bpp &&
            g_ddraw.primary->width == g_ddraw.width &&
            g_ddraw.primary->height == g_ddraw.height &&
            (g_ddraw.bpp == 16 || g_ddraw.bpp == 32 || g_ddraw.primary->palette))
        {
            if (g_config.lock_surfaces)
                EnterCriticalSection(&g_ddraw.primary->cs);

            if (g_config.vhack)
            {
                if (util_detect_low_res_screen())
                {
                    if (!InterlockedExchange(&g_ddraw.upscale_hack_active, TRUE))
                        d3d9_update_vertices(TRUE, TRUE);
                }
                else
                {
                    if (InterlockedExchange(&g_ddraw.upscale_hack_active, FALSE))
                        d3d9_update_vertices(FALSE, TRUE);
                }
            }

            D3DLOCKED_RECT lock_rc;

            if (InterlockedExchange(&g_ddraw.render.surface_updated, FALSE) || g_config.minfps == -2)
            {
                if (++tex_index >= D3D9_TEXTURE_COUNT)
                    tex_index = 0;

                RECT rc = { 0, 0, g_ddraw.width, g_ddraw.height };

                if (SUCCEEDEDX(IDirect3DDevice9_SetTexture(g_d3d9.device, 0, (IDirect3DBaseTexture9*)g_d3d9.surface_tex[tex_index])) &&
                    SUCCEEDEDX(IDirect3DTexture9_LockRect(g_d3d9.surface_tex[tex_index], 0, &lock_rc, &rc, 0)))
                {
                    blt_clean(
                        lock_rc.pBits,
                        0,
                        0,
                        g_ddraw.primary->width,
                        g_ddraw.primary->height,
                        lock_rc.Pitch,
                        g_ddraw.primary->surface,
                        0,
                        0,
                        g_ddraw.primary->pitch,
                        g_ddraw.primary->bpp);

                    IDirect3DTexture9_UnlockRect(g_d3d9.surface_tex[tex_index], 0);
                }
            }

            if (g_ddraw.bpp == 8 &&
                (InterlockedExchange(&g_ddraw.render.palette_updated, FALSE) || g_config.minfps == -2))
            {
                if (++pal_index >= D3D9_TEXTURE_COUNT)
                    pal_index = 0;

                RECT rc = { 0,0,256,1 };

                if (SUCCEEDEDX(IDirect3DDevice9_SetTexture(g_d3d9.device, 1, (IDirect3DBaseTexture9*)g_d3d9.palette_tex[pal_index])) &&
                    SUCCEEDEDX(IDirect3DTexture9_LockRect(g_d3d9.palette_tex[pal_index], 0, &lock_rc, &rc, 0)))
                {
                    memcpy(lock_rc.pBits, g_ddraw.primary->palette->data_rgb, 256 * sizeof(int));

                    IDirect3DTexture9_UnlockRect(g_d3d9.palette_tex[pal_index], 0);
                }
            }

            if (hud_configured())
            {
                static DWORD last_verify;
                DWORD now = timeGetTime();

                if (now - last_verify > 2000)
                {
                    last_verify = now;
                    hook_verify_main_iat();
                }
            }

            d3d9_update_hud_vertices();
            d3d9_update_hud_overlays();
            d3d9_update_hud_dialog();
            d3d9_update_hud_cursor();

            if (g_config.fixchilds)
            {
                g_ddraw.child_window_exists = FALSE;
                EnumChildWindows(g_ddraw.hwnd, util_enum_child_proc, (LPARAM)g_ddraw.primary);

                if (g_ddraw.render.width != g_ddraw.width || g_ddraw.render.height != g_ddraw.height)
                {
                    if (g_ddraw.child_window_exists)
                    {
                        IDirect3DDevice9_Clear(g_d3d9.device, 0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);

                        if (!needs_update && d3d9_update_vertices(FALSE, FALSE))
                            needs_update = TRUE;
                    }
                    else if (needs_update)
                    {
                        if (d3d9_update_vertices(FALSE, TRUE))
                            needs_update = FALSE;
                    }
                }
            }

            if (g_config.lock_surfaces)
                LeaveCriticalSection(&g_ddraw.primary->cs);
        }

        LeaveCriticalSection(&g_ddraw.cs);

        if (g_ddraw.render.viewport.x != 0 || g_ddraw.render.viewport.y != 0)
        {
            IDirect3DDevice9_Clear(g_d3d9.device, 0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
        }

        IDirect3DDevice9_BeginScene(g_d3d9.device);
        IDirect3DDevice9_DrawPrimitive(g_d3d9.device, D3DPT_TRIANGLESTRIP, 0, 2);
        d3d9_draw_hud();
        IDirect3DDevice9_EndScene(g_d3d9.device);

        if (g_ddraw.bnet_active)
        {
            IDirect3DDevice9_Clear(g_d3d9.device, 0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
        }

        if (FAILED(IDirect3DDevice9_Present(g_d3d9.device, NULL, NULL, NULL, NULL)))
        {
            DWORD_PTR result;
            SendMessageTimeout(g_ddraw.hwnd, WM_D3D9DEVICELOST, 0, 0, 0, 1000, &result);

            ReleaseSemaphore(g_ddraw.render.sem, 1, NULL);
            Sleep(50);
        }
        else
        {
            /* Force redraw for GDI games (ClueFinders) */
            if (!g_ddraw.primary)
            {
                RedrawWindow(g_ddraw.hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
            }
        }

        if (!g_ddraw.render.run)
            break;

#if _DEBUG
        dbg_draw_frame_info_end();
#endif

        fpsl_frame_end();
    }

    if (g_config.vhack)
        InterlockedExchange(&g_ddraw.upscale_hack_active, FALSE);

    return 0;
}
