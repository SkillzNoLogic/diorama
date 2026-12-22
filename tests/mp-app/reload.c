/* Plays 0.3 s through WASAPI, then unloads mmdevapi.dll (and with it the unix audio driver)
 * while the process goes on, three times. The DLL is used without CoCreateInstance: COM keeps
 * DLLs without DllCanUnloadNow, and mmdevapi.dll has none. After that, it plays once more and exits
 * without unloading, as games do. "reload-audio ok <n>": n times mmdevapi.dll really left the process. */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <stdio.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

#define CHECK(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) { printf("reload-audio FAIL %s 0x%08lx\n", #x, hr_); return 1; } } while (0)

int main(void)
{
    static const GUID clsid = {0xbcde0395, 0xe52f, 0x467c, {0x8e,0x3d,0xc4,0x57,0x92,0x91,0x69,0x2e}};
    static const GUID iid_enum = {0xa95664d2, 0x9614, 0x4f35, {0xa7,0x46,0xde,0x8d,0xb6,0x36,0x17,0xe6}};
    static const GUID iid_client = {0x1cb9ad4c, 0xdbfa, 0x4c32, {0xb1,0x78,0xc2,0xf5,0x68,0xa7,0x03,0xb2}};
    static const GUID iid_render = {0xf294acfc, 0x3146, 0x4483, {0xa7,0xbf,0xad,0xdc,0xa7,0xc2,0x60,0xe2}};
    int i, unloaded = 0;

    for (i = 0; i < 4; i++)
    {
        HRESULT (WINAPI *get_class)(REFCLSID, REFIID, void **);
        HMODULE module;
        IClassFactory *factory;
        IMMDeviceEnumerator *devenum;
        IMMDevice *device;
        IAudioClient *client;
        IAudioRenderClient *render;
        WAVEFORMATEX *fmt;
        UINT32 size;
        BYTE *data;

        CHECK(CoInitializeEx(NULL, COINIT_MULTITHREADED));
        module = LoadLibraryA("mmdevapi.dll");
        if (!module || !(get_class = (void *)GetProcAddress(module, "DllGetClassObject"))) return 1;
        CHECK(get_class(&clsid, &IID_IClassFactory, (void **)&factory));
        CHECK(IClassFactory_CreateInstance(factory, NULL, &iid_enum, (void **)&devenum));
        IClassFactory_Release(factory);
        CHECK(IMMDeviceEnumerator_GetDefaultAudioEndpoint(devenum, eRender, eConsole, &device));
        CHECK(IMMDevice_Activate(device, &iid_client, CLSCTX_ALL, NULL, (void **)&client));
        CHECK(IAudioClient_GetMixFormat(client, &fmt));
        CHECK(IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED, 0, 3000000, 0, fmt, NULL));
        CHECK(IAudioClient_GetBufferSize(client, &size));
        CHECK(IAudioClient_GetService(client, &iid_render, (void **)&render));
        CHECK(IAudioRenderClient_GetBuffer(render, size, &data));
        CHECK(IAudioRenderClient_ReleaseBuffer(render, size, AUDCLNT_BUFFERFLAGS_SILENT));
        CHECK(IAudioClient_Start(client));
        Sleep(300);
        if (i == 3) break;      /* still playing */
        IAudioClient_Stop(client);
        IAudioRenderClient_Release(render);
        IAudioClient_Release(client);
        IMMDevice_Release(device);
        IMMDeviceEnumerator_Release(devenum);
        CoTaskMemFree(fmt);
        FreeLibrary(module);
        CoUninitialize();
        if (!GetModuleHandleA("mmdevapi.dll")) unloaded++;
        Sleep(200);             /* a thread left in the driver's code would crash here */
    }
    printf("reload-audio ok %d\n", unloaded);
    fflush(stdout);
    return 0;
}
