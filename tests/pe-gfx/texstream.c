/* texstream: what SDL's Direct3D renderers do every frame (a game like Crispy Doom): a streaming
 * BGRA texture rewritten every frame (Map/Lock with DISCARD, or UpdateSubresource/UpdateTexture),
 * then many small draws (DrawPrimitiveUP in D3D9, small constant-buffer updates in D3D11), with
 * the texture growing every 30 frames from 320x200 to 2560x1440. This pushes large and many small
 * packets through wined3d's command stream (CSMT) queues. docs/m4/graphics.md.
 *
 * GFX_API = d3d11 | d3d9 | both (default both: d3d11 first, then d3d9, GFX_FRAMES each, default 600).
 * A watchdog ends the program with "[texstream] FAIL hang: ..." if no frame completes for 5 s
 * (the CSMT bug: "Invalid opcode", the game thread spinning). Final line:
 * "[texstream] ok, N frames, X fps" (both APIs together). */
#define COBJMACROS
#define INITGUID
#include "gfxtest.h"
#include <d3d11.h>
#include <d3d9.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <string.h>

#define HR(call) do { HRESULT hr_ = (call); if (FAILED(hr_)) fail(#call, "HRESULT %#lx", (unsigned long)hr_); } while (0)

static const struct { int w, h; } sizes[] = {{320, 200}, {640, 400}, {1024, 768}, {1280, 720}, {1920, 1080}, {2560, 1440}};
#define NSIZES (sizeof(sizes) / sizeof(sizes[0]))
#define DRAWS_PER_FRAME 64

static volatile LONG frames_done;
static volatile LONG cur_w, cur_h;
static const char *volatile cur_api = "start";

static DWORD WINAPI watchdog(void *arg)
{
    LONG last = -1;
    double since = gfx_now();
    for (;;)
    {
        Sleep(250);
        if (frames_done != last) { last = frames_done; since = gfx_now(); continue; }
        if (gfx_now() - since > 5.0)
        {
            out("FAIL hang: no frame for 5 s (%s, frame %ld, texture %ldx%ld)", cur_api, last, cur_w, cur_h);
            ExitProcess(2);
        }
    }
}

/* fill a BGRA image: diagonal stripes moving with the frame number */
static void fill(BYTE *dst, int pitch, int w, int h, int frame)
{
    for (int y = 0; y < h; y++)
    {
        DWORD *row = (DWORD *)(dst + (size_t)y * pitch);
        for (int x = 0; x < w; x++)
        {
            int v = (x + y + frame * 4) & 255;
            row[x] = 0xff000000 | (v << 16) | ((255 - v) << 8) | ((frame * 3) & 255);
        }
    }
}

/* ---- Direct3D 11 ------------------------------------------------------------------------- */
static const char d3d11_src[] =
    "cbuffer cb : register(b0) { float4 rect; };\n"   /* x, y, w, h in clip space */
    "Texture2D tex : register(t0); SamplerState smp : register(s0);\n"
    "struct vs_out { float4 pos : SV_Position; float2 uv : TEXCOORD; };\n"
    "vs_out vs_main(uint id : SV_VertexID) {\n"
    "    float2 c = float2(id & 1, id >> 1); vs_out o;\n"
    "    o.pos = float4(rect.x + c.x * rect.z, rect.y - c.y * rect.w, 0, 1); o.uv = c; return o; }\n"
    "float4 ps_main(vs_out i) : SV_Target { return tex.Sample(smp, i.uv); }\n";

static ID3DBlob *compile(const char *entry, const char *target)
{
    ID3DBlob *code = NULL, *errors = NULL;
    HRESULT hr = D3DCompile(d3d11_src, sizeof(d3d11_src) - 1, "texstream", NULL, NULL, entry, target, 0, 0, &code, &errors);
    if (FAILED(hr)) fail("D3DCompile", "%s: %#lx %s", entry, (unsigned long)hr, errors ? (char *)ID3D10Blob_GetBufferPointer(errors) : "");
    return code;
}

static int run_d3d11(HWND hwnd, int frames, struct gfx_counter *counter)
{
    DXGI_SWAP_CHAIN_DESC scd = {0};
    IDXGISwapChain *sc;
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    D3D_FEATURE_LEVEL fl;
    RECT rc;

    cur_api = "d3d11";
    GetClientRect(hwnd, &rc);
    scd.BufferCount = 2;
    scd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.OutputWindow = hwnd;
    scd.SampleDesc.Count = 1;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    HR(D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &scd, &sc, &dev, &fl, &ctx));
    ID3DBlob *vsb = compile("vs_main", "vs_4_0"), *psb = compile("ps_main", "ps_4_0");
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    HR(ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &vs));
    HR(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &ps));
    D3D11_BUFFER_DESC cbd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ID3D11Buffer *cb;
    HR(ID3D11Device_CreateBuffer(dev, &cbd, NULL, &cb));
    D3D11_SAMPLER_DESC sd = {D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP,
                             D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_NEVER, {0}, 0, D3D11_FLOAT32_MAX};
    ID3D11SamplerState *smp;
    HR(ID3D11Device_CreateSamplerState(dev, &sd, &smp));
    ID3D11Texture2D *back;
    ID3D11RenderTargetView *rtv;
    HR(IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&back));
    HR(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)back, NULL, &rtv));
    ID3D11Texture2D_Release(back);
    out("d3d11: feature level %#x, back buffer %ldx%ld", fl, rc.right, rc.bottom);

    ID3D11Texture2D *dyn = NULL, *def = NULL;
    ID3D11ShaderResourceView *dyn_srv = NULL, *def_srv = NULL;
    BYTE *staging = NULL;
    int size_idx = -1;
    for (int f = 0; f < frames && !gfx_closed; f++)
    {
        gfx_pump();
        int idx = (f / 30) % NSIZES, w = sizes[idx].w, h = sizes[idx].h;
        if (idx != size_idx)
        {
            if (dyn) { ID3D11ShaderResourceView_Release(dyn_srv); ID3D11Texture2D_Release(dyn); }
            if (def) { ID3D11ShaderResourceView_Release(def_srv); ID3D11Texture2D_Release(def); }
            D3D11_TEXTURE2D_DESC td = {w, h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DYNAMIC,
                                       D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE, 0};
            HR(ID3D11Device_CreateTexture2D(dev, &td, NULL, &dyn));
            HR(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)dyn, NULL, &dyn_srv));
            td.Usage = D3D11_USAGE_DEFAULT; td.CPUAccessFlags = 0;
            HR(ID3D11Device_CreateTexture2D(dev, &td, NULL, &def));
            HR(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)def, NULL, &def_srv));
            free(staging);
            staging = malloc((size_t)w * h * 4);
            size_idx = idx; cur_w = w; cur_h = h;
            out("d3d11: frame %d, texture %dx%d (%d KB per upload)", f, w, h, w * h * 4 / 1024);
        }
        ID3D11ShaderResourceView *srv;
        if (f & 1)
        {
            D3D11_MAPPED_SUBRESOURCE map;
            HR(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)dyn, 0, D3D11_MAP_WRITE_DISCARD, 0, &map));
            fill(map.pData, map.RowPitch, w, h, f);
            ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)dyn, 0);
            srv = dyn_srv;
        }
        else
        {
            fill(staging, w * 4, w, h, f);
            ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)def, 0, NULL, staging, w * 4, 0);
            srv = def_srv;
        }
        float clear[4] = {0.05f, 0.05f, 0.12f, 1};
        D3D11_VIEWPORT vp = {0, 0, (float)rc.right, (float)rc.bottom, 0, 1};
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
        ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, clear);
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
        ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
        ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
        ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &cb);
        ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &srv);
        ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &smp);
        for (int i = 0; i < DRAWS_PER_FRAME; i++)   /* an 8x8 grid of tiles, one small update + draw each */
        {
            float rect[4] = {-1.0f + (i % 8) * 0.25f, 1.0f - (i / 8) * 0.25f, 0.24f, 0.24f};
            ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, rect, 0, 0);
            ID3D11DeviceContext_Draw(ctx, 4, 0);
        }
        HR(IDXGISwapChain_Present(sc, 0, 0));
        gfx_frame_done(counter);
        InterlockedIncrement(&frames_done);
    }
    ID3D11DeviceContext_ClearState(ctx);
    ID3D11DeviceContext_Flush(ctx);
    if (dyn) { ID3D11ShaderResourceView_Release(dyn_srv); ID3D11Texture2D_Release(dyn); }
    if (def) { ID3D11ShaderResourceView_Release(def_srv); ID3D11Texture2D_Release(def); }
    ID3D11RenderTargetView_Release(rtv);
    IDXGISwapChain_Release(sc);
    ID3D11DeviceContext_Release(ctx);
    ID3D11Device_Release(dev);
    free(staging);
    return 0;
}

/* ---- Direct3D 9 -------------------------------------------------------------------------- */
struct tlvertex { float x, y, z, rhw, u, v; };

static int run_d3d9(HWND hwnd, int frames, struct gfx_counter *counter)
{
    D3DPRESENT_PARAMETERS pp = {0};
    IDirect3D9 *d3d;
    IDirect3DDevice9 *dev;
    RECT rc;

    cur_api = "d3d9";
    GetClientRect(hwnd, &rc);
    if (!(d3d = Direct3DCreate9(D3D_SDK_VERSION))) fail("Direct3DCreate9", "NULL");
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_UNKNOWN;
    pp.hDeviceWindow = hwnd;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    HR(IDirect3D9_CreateDevice(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev));
    out("d3d9: device created, back buffer %ldx%ld", rc.right, rc.bottom);
    HR(IDirect3DDevice9_SetRenderState(dev, D3DRS_LIGHTING, FALSE));
    HR(IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE));
    HR(IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, FALSE));
    HR(IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MINFILTER, D3DTEXF_POINT));
    HR(IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MAGFILTER, D3DTEXF_POINT));
    HR(IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZRHW | D3DFVF_TEX1));

    IDirect3DTexture9 *dyn = NULL, *def = NULL, *sys = NULL;
    int size_idx = -1;
    for (int f = 0; f < frames && !gfx_closed; f++)
    {
        gfx_pump();
        int idx = (f / 30) % NSIZES, w = sizes[idx].w, h = sizes[idx].h;
        if (idx != size_idx)
        {
            if (dyn) IDirect3DTexture9_Release(dyn);
            if (def) IDirect3DTexture9_Release(def);
            if (sys) IDirect3DTexture9_Release(sys);
            HR(IDirect3DDevice9_CreateTexture(dev, w, h, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &dyn, NULL));
            HR(IDirect3DDevice9_CreateTexture(dev, w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &def, NULL));
            HR(IDirect3DDevice9_CreateTexture(dev, w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL));
            size_idx = idx; cur_w = w; cur_h = h;
            out("d3d9: frame %d, texture %dx%d (%d KB per upload)", f, w, h, w * h * 4 / 1024);
        }
        D3DLOCKED_RECT lr;
        IDirect3DTexture9 *tex;
        if (f & 1)
        {
            HR(IDirect3DTexture9_LockRect(dyn, 0, &lr, NULL, D3DLOCK_DISCARD));
            fill(lr.pBits, lr.Pitch, w, h, f);
            HR(IDirect3DTexture9_UnlockRect(dyn, 0));
            tex = dyn;
        }
        else
        {
            HR(IDirect3DTexture9_LockRect(sys, 0, &lr, NULL, 0));
            fill(lr.pBits, lr.Pitch, w, h, f);
            HR(IDirect3DTexture9_UnlockRect(sys, 0));
            HR(IDirect3DDevice9_UpdateTexture(dev, (IDirect3DBaseTexture9 *)sys, (IDirect3DBaseTexture9 *)def));
            tex = def;
        }
        HR(IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(13, 13, 31), 1.0f, 0));
        HR(IDirect3DDevice9_BeginScene(dev));
        HR(IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)tex));
        for (int i = 0; i < DRAWS_PER_FRAME; i++)   /* SDL's renderer: one DrawPrimitiveUP per copy */
        {
            float tw = rc.right / 8.0f, th = rc.bottom / 8.0f, x = (i % 8) * tw, y = (i / 8) * th;
            struct tlvertex q[4] = {{x, y, 0, 1, 0, 0}, {x + tw - 1, y, 0, 1, 1, 0},
                                    {x, y + th - 1, 0, 1, 0, 1}, {x + tw - 1, y + th - 1, 0, 1, 1, 1}};
            HR(IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(q[0])));
        }
        HR(IDirect3DDevice9_EndScene(dev));
        HRESULT hr = IDirect3DDevice9_Present(dev, NULL, NULL, NULL, NULL);
        if (FAILED(hr) && hr != D3DERR_DEVICELOST) fail("IDirect3DDevice9_Present", "HRESULT %#lx", (unsigned long)hr);
        gfx_frame_done(counter);
        InterlockedIncrement(&frames_done);
    }
    if (dyn) IDirect3DTexture9_Release(dyn);
    if (def) IDirect3DTexture9_Release(def);
    if (sys) IDirect3DTexture9_Release(sys);
    IDirect3DDevice9_Release(dev);
    IDirect3D9_Release(d3d);
    return 0;
}

int main(void)
{
    char api[16] = "both";
    struct gfx_counter counter = {0};

    gfx_name = "texstream";
    int frames = gfx_frames() == 300 && !GetEnvironmentVariableA("GFX_FRAMES", NULL, 0) ? 600 : gfx_frames();
    GetEnvironmentVariableA("GFX_API", api, sizeof(api));
    CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
    HWND hwnd = gfx_window("texstream", 800, 500);
    if (strcmp(api, "d3d9")) run_d3d11(hwnd, frames, &counter);
    if (strcmp(api, "d3d11")) run_d3d9(hwnd, frames, &counter);
    gfx_finish(&counter);
    return 0;
}
