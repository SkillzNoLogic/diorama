/* d3d9tri: a spinning triangle with Direct3D 9 and the fixed-function pipeline (no shaders:
 * FVF XYZ|DIFFUSE, world/view/projection transforms, lighting off), which wined3d's Vulkan
 * renderer has to emulate. Logs the adapter identifier (renderer string) and the caps that
 * matter, "[d3d9tri] frame N, X fps" every 60 frames, exits after GFX_FRAMES (default 300)
 * frames: "[d3d9tri] ok, N frames, X fps" or the failing call with its HRESULT. */
#define COBJMACROS
#include "gfxtest.h"
#include <d3d9.h>
#include <math.h>
#include <string.h>

#define HR(call) do { HRESULT hr_ = (call); if (FAILED(hr_)) fail(#call, "HRESULT %#lx", (unsigned long)hr_); } while (0)

struct vertex { float x, y, z; DWORD color; };

static void matrix_identity(D3DMATRIX *m)
{
    memset(m, 0, sizeof(*m));
    m->_11 = m->_22 = m->_33 = m->_44 = 1.0f;
}

int main(void)
{
    D3DPRESENT_PARAMETERS pp = {0};
    D3DADAPTER_IDENTIFIER9 id;
    IDirect3DDevice9 *dev;
    IDirect3D9 *d3d;
    D3DCAPS9 caps;

    gfx_name = "d3d9tri";
    int frames = gfx_frames();
    HWND hwnd = gfx_window("d3d9tri", 640, 480);

    if (!(d3d = Direct3DCreate9(D3D_SDK_VERSION))) fail("Direct3DCreate9", "returned NULL");
    HR(IDirect3D9_GetAdapterIdentifier(d3d, D3DADAPTER_DEFAULT, 0, &id));
    out("adapter \"%s\", driver %s, vendor %#lx device %#lx", id.Description, id.Driver,
        (unsigned long)id.VendorId, (unsigned long)id.DeviceId);
    HR(IDirect3D9_GetDeviceCaps(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, &caps));
    out("caps: vertex shader %lu.%lu, pixel shader %lu.%lu, max texture %lux%lu, max simultaneous textures %lu, "
        "hardware T&L %s", (unsigned long)D3DSHADER_VERSION_MAJOR(caps.VertexShaderVersion),
        (unsigned long)D3DSHADER_VERSION_MINOR(caps.VertexShaderVersion),
        (unsigned long)D3DSHADER_VERSION_MAJOR(caps.PixelShaderVersion),
        (unsigned long)D3DSHADER_VERSION_MINOR(caps.PixelShaderVersion), (unsigned long)caps.MaxTextureWidth,
        (unsigned long)caps.MaxTextureHeight, (unsigned long)caps.MaxSimultaneousTextures,
        caps.DevCaps & D3DDEVCAPS_HWTRANSFORMANDLIGHT ? "yes" : "no");

    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_UNKNOWN;
    pp.hDeviceWindow = hwnd;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    double t0 = gfx_now();
    HR(IDirect3D9_CreateDevice(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
                               D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev));
    out("device created in %.0f ms", (gfx_now() - t0) * 1000);

    static const struct vertex tri[3] = {
        {0.0f, 0.7f, 0.5f, D3DCOLOR_XRGB(255, 50, 50)},
        {0.62f, -0.45f, 0.5f, D3DCOLOR_XRGB(50, 255, 50)},
        {-0.62f, -0.45f, 0.5f, D3DCOLOR_XRGB(50, 100, 255)}};
    IDirect3DVertexBuffer9 *vb;
    void *p;
    HR(IDirect3DDevice9_CreateVertexBuffer(dev, sizeof(tri), D3DUSAGE_WRITEONLY, D3DFVF_XYZ | D3DFVF_DIFFUSE,
                                           D3DPOOL_MANAGED, &vb, NULL));
    HR(IDirect3DVertexBuffer9_Lock(vb, 0, 0, &p, 0));
    memcpy(p, tri, sizeof(tri));
    HR(IDirect3DVertexBuffer9_Unlock(vb));

    D3DMATRIX m;
    matrix_identity(&m);
    HR(IDirect3DDevice9_SetTransform(dev, D3DTS_VIEW, &m));
    HR(IDirect3DDevice9_SetTransform(dev, D3DTS_PROJECTION, &m));
    HR(IDirect3DDevice9_SetRenderState(dev, D3DRS_LIGHTING, FALSE));
    HR(IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE));
    HR(IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, FALSE));

    struct gfx_counter counter = {0};
    int lost = 0;
    while (counter.frames < frames && !gfx_closed)
    {
        RECT rc;
        float a = counter.frames * 0.05f, aspect;
        gfx_pump();
        GetClientRect(hwnd, &rc);
        aspect = rc.bottom > 0 ? (float)rc.right / (float)rc.bottom : 1.0f;
        matrix_identity(&m);
        m._11 = cosf(a) / (aspect > 1 ? aspect : 1); m._12 = sinf(a) * (aspect < 1 ? aspect : 1);
        m._21 = -sinf(a) / (aspect > 1 ? aspect : 1); m._22 = cosf(a) * (aspect < 1 ? aspect : 1);
        HR(IDirect3DDevice9_SetTransform(dev, D3DTS_WORLD, &m));
        HR(IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(13, 13, 31), 1.0f, 0));
        HR(IDirect3DDevice9_BeginScene(dev));
        HR(IDirect3DDevice9_SetStreamSource(dev, 0, vb, 0, sizeof(struct vertex)));
        HR(IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZ | D3DFVF_DIFFUSE));
        HR(IDirect3DDevice9_DrawPrimitive(dev, D3DPT_TRIANGLELIST, 0, 1));
        HR(IDirect3DDevice9_EndScene(dev));
        HRESULT hr = IDirect3DDevice9_Present(dev, NULL, NULL, NULL, NULL);
        if (hr == D3DERR_DEVICELOST) { lost++; Sleep(16); continue; }
        if (FAILED(hr)) fail("IDirect3DDevice9_Present", "HRESULT %#lx", (unsigned long)hr);
        gfx_frame_done(&counter);
    }
    if (lost) out("device lost %d time(s)", lost);
    gfx_finish(&counter);
    return 0;
}
