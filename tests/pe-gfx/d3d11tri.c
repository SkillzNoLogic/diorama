/* d3d11tri: a spinning triangle with Direct3D 11 (d3d11 -> wined3d -> Vulkan -> MoltenVK).
 * Logs the feature level and the adapter (renderer) name, "[d3d11tri] frame N, X fps" every
 * 60 frames, exits after GFX_FRAMES (default 300) frames: "[d3d11tri] ok, N frames, X fps" or
 * the failing call with its HRESULT. Shaders are compiled at run time (d3dcompiler_47).
 * GFX_D3D11_FL: highest feature level to ask for, e.g. 10_0 or 9_3 (default 11_0).
 * GFX_EARLY=1: create (and release) a D3D11 device before the window exists. */
#define COBJMACROS
#define INITGUID
#include "gfxtest.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <math.h>
#include <string.h>

#define HR(call) do { HRESULT hr_ = (call); if (FAILED(hr_)) fail(#call, "HRESULT %#lx", (unsigned long)hr_); } while (0)

static const char shader_src[] =
    "cbuffer cb : register(b0) { float angle; float aspect; float2 pad; };\n"
    "struct vs_out { float4 pos : SV_Position; float3 color : COLOR; };\n"
    "vs_out vs_main(float2 pos : POSITION, float3 color : COLOR) {\n"
    "    vs_out o; float c = cos(angle), s = sin(angle);\n"
    "    float2 p = float2(c * pos.x - s * pos.y, s * pos.x + c * pos.y);\n"
    "    o.pos = float4(p.x / max(aspect, 1.0), p.y * min(aspect, 1.0), 0.0, 1.0);\n"
    "    o.color = color; return o; }\n"
    "float4 ps_main(vs_out i) : SV_Target { return float4(i.color, 1.0); }\n";

static const char *fl_name(D3D_FEATURE_LEVEL fl)
{
    switch (fl)
    {
    case D3D_FEATURE_LEVEL_11_1: return "11_1";
    case D3D_FEATURE_LEVEL_11_0: return "11_0";
    case D3D_FEATURE_LEVEL_10_1: return "10_1";
    case D3D_FEATURE_LEVEL_10_0: return "10_0";
    case D3D_FEATURE_LEVEL_9_3: return "9_3";
    case D3D_FEATURE_LEVEL_9_2: return "9_2";
    case D3D_FEATURE_LEVEL_9_1: return "9_1";
    default: return "?";
    }
}

static ID3DBlob *compile(const char *entry, const char *target)
{
    ID3DBlob *code = NULL, *errors = NULL;
    HRESULT hr = D3DCompile(shader_src, sizeof(shader_src) - 1, "d3d11tri", NULL, NULL, entry, target, 0, 0, &code, &errors);
    if (FAILED(hr))
        fail("D3DCompile", "%s %s: HRESULT %#lx %s", entry, target, (unsigned long)hr,
             errors ? (const char *)ID3D10Blob_GetBufferPointer(errors) : "");
    return code;
}

int main(void)
{
    static const D3D_FEATURE_LEVEL all[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0,
                                            D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_2, D3D_FEATURE_LEVEL_9_1};
    const D3D_FEATURE_LEVEL *levels = all;
    UINT nlevels = ARRAYSIZE(all);
    DXGI_SWAP_CHAIN_DESC scd = {0};
    IDXGISwapChain *swapchain;
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    D3D_FEATURE_LEVEL fl;
    char env[16];

    gfx_name = "d3d11tri";
    int frames = gfx_frames();
    if (GetEnvironmentVariableA("GFX_D3D11_FL", env, sizeof(env)))
    {
        static const char *names[] = {"11_0", "10_1", "10_0", "9_3", "9_2", "9_1"};
        for (UINT i = 0; i < ARRAYSIZE(names); i++) if (!strcmp(env, names[i])) { levels = all + i; nlevels -= i; }
    }
    if (gfx_early())
    {
        ID3D11Device *early_dev;
        ID3D11DeviceContext *early_ctx;
        D3D_FEATURE_LEVEL early_fl;
        double te = gfx_now();
        HR(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, levels, nlevels, D3D11_SDK_VERSION,
                             &early_dev, &early_fl, &early_ctx));
        out("early: D3D11 device (feature level %s) before any window, %.0f ms", fl_name(early_fl), (gfx_now() - te) * 1000);
        ID3D11DeviceContext_Release(early_ctx);
        ID3D11Device_Release(early_dev);
    }
    HWND hwnd = gfx_window("d3d11tri", 640, 480);

    scd.BufferCount = 2;
    scd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.OutputWindow = hwnd;
    scd.SampleDesc.Count = 1;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    double t0 = gfx_now();
    HR(D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, levels, nlevels, D3D11_SDK_VERSION,
                                     &scd, &swapchain, &dev, &fl, &ctx));
    {
        IDXGIDevice *dxgi_dev;
        IDXGIAdapter *adapter;
        DXGI_ADAPTER_DESC desc;
        char name[128];
        HR(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&dxgi_dev));
        HR(IDXGIDevice_GetAdapter(dxgi_dev, &adapter));
        HR(IDXGIAdapter_GetDesc(adapter, &desc));
        WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name), NULL, NULL);
        out("device created in %.0f ms: feature level %s, adapter \"%s\", vendor %#x device %#x, %lu MB video memory",
            (gfx_now() - t0) * 1000, fl_name(fl), name, desc.VendorId, desc.DeviceId,
            (unsigned long)(desc.DedicatedVideoMemory >> 20));
        IDXGIAdapter_Release(adapter);
        IDXGIDevice_Release(dxgi_dev);
    }

    const char *vs_target = fl >= D3D_FEATURE_LEVEL_10_0 ? "vs_4_0" : "vs_4_0_level_9_1";
    const char *ps_target = fl >= D3D_FEATURE_LEVEL_10_0 ? "ps_4_0" : "ps_4_0_level_9_1";
    t0 = gfx_now();
    ID3DBlob *vsb = compile("vs_main", vs_target), *psb = compile("ps_main", ps_target);
    out("shaders compiled in %.0f ms (%s, %s)", (gfx_now() - t0) * 1000, vs_target, ps_target);
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    ID3D11InputLayout *layout;
    HR(ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &vs));
    HR(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &ps));
    D3D11_INPUT_ELEMENT_DESC elems[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    HR(ID3D11Device_CreateInputLayout(dev, elems, 2, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), &layout));

    static const float verts[] = {0.0f, 0.7f, 1.0f, 0.2f, 0.2f,   0.62f, -0.45f, 0.2f, 1.0f, 0.2f,   -0.62f, -0.45f, 0.2f, 0.4f, 1.0f};
    D3D11_BUFFER_DESC bd = {sizeof(verts), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA init = {verts, 0, 0};
    ID3D11Buffer *vb, *cb;
    HR(ID3D11Device_CreateBuffer(dev, &bd, &init, &vb));
    D3D11_BUFFER_DESC cbd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    HR(ID3D11Device_CreateBuffer(dev, &cbd, NULL, &cb));

    ID3D11RenderTargetView *rtv = NULL;
    UINT width = 0, height = 0;
    struct gfx_counter counter = {0};
    gfx_resized = 1;
    while (counter.frames < frames && !gfx_closed)
    {
        gfx_pump();
        if (gfx_resized)
        {
            RECT rc;
            ID3D11Texture2D *back;
            gfx_resized = 0;
            GetClientRect(hwnd, &rc);
            if (rc.right <= 0 || rc.bottom <= 0) { Sleep(16); continue; }
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
            if (rtv) ID3D11RenderTargetView_Release(rtv);
            if (width) HR(IDXGISwapChain_ResizeBuffers(swapchain, 0, rc.right, rc.bottom, DXGI_FORMAT_UNKNOWN, 0));
            width = rc.right; height = rc.bottom;
            HR(IDXGISwapChain_GetBuffer(swapchain, 0, &IID_ID3D11Texture2D, (void **)&back));
            HR(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)back, NULL, &rtv));
            ID3D11Texture2D_Release(back);
            out("back buffer %ux%u", width, height);
        }
        float consts[4] = {counter.frames * 0.05f, (float)width / (float)height, 0, 0};
        float clear[4] = {0.05f, 0.05f, 0.12f, 1.0f};
        D3D11_VIEWPORT vp = {0, 0, (float)width, (float)height, 0, 1};
        UINT stride = 5 * sizeof(float), offset = 0;
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, consts, 0, 0);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
        ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, clear);
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
        ID3D11DeviceContext_IASetInputLayout(ctx, layout);
        ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &vb, &stride, &offset);
        ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
        ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &cb);
        ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        HR(IDXGISwapChain_Present(swapchain, 1, 0));
        gfx_frame_done(&counter);
    }
    gfx_finish(&counter);
    return 0;
}
