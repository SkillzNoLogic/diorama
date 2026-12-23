#define COBJMACROS
#include <initguid.h>
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <stdio.h>
static int fails; static ID3D11Device*D; static ID3D11DeviceContext*C;
#define HR(x) do{HRESULT h_=(x); if(FAILED(h_)){printf("FAIL %s = %08lx\n",#x,h_);fflush(stdout);ExitProcess(1);}}while(0)
static const char vs[]="float4 main(uint i:SV_VertexID):SV_Position{return float4(i==1?3:-1,i==2?-3:1,0,1);}";
static const char psu[]="Texture2D<uint4> t:register(t0); float4 main(float4 p:SV_Position):SV_Target{return float4(t.Load(int3(p.xy,0)))/255.0;}";
static const char psf[]="Texture2D<float4> t:register(t0); float4 main(float4 p:SV_Position):SV_Target{return t.Load(int3(p.xy,0));}";
static ID3D11VertexShader*VS; static ID3D11PixelShader*PU,*PF;
static ID3D11Texture2D*tex(DXGI_FORMAT f,UINT bind,UINT mips,UINT arr,UINT samples,int staging){D3D11_TEXTURE2D_DESC d={256,128,mips,arr,f,{samples,0},staging?D3D11_USAGE_STAGING:D3D11_USAGE_DEFAULT,staging?0:bind,staging?D3D11_CPU_ACCESS_READ:0,0};ID3D11Texture2D*t;HR(ID3D11Device_CreateTexture2D(D,&d,0,&t));return t;}
static ID3D11RenderTargetView*rtv(ID3D11Texture2D*t,DXGI_FORMAT f,UINT mip,UINT layer,int ms){D3D11_RENDER_TARGET_VIEW_DESC d={f};if(ms)d.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2DMS;else{d.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2DARRAY;d.Texture2DArray.MipSlice=mip;d.Texture2DArray.FirstArraySlice=layer;d.Texture2DArray.ArraySize=1;}ID3D11RenderTargetView*v;HR(ID3D11Device_CreateRenderTargetView(D,(ID3D11Resource*)t,&d,&v));return v;}
static ID3D11ShaderResourceView*srv(ID3D11Texture2D*t,DXGI_FORMAT f){D3D11_SHADER_RESOURCE_VIEW_DESC d={f,D3D11_SRV_DIMENSION_TEXTURE2D};d.Texture2D.MipLevels=1;ID3D11ShaderResourceView*v;HR(ID3D11Device_CreateShaderResourceView(D,(ID3D11Resource*)t,&d,&v));return v;}
static void check(const char*n,ID3D11Texture2D*t,DXGI_FORMAT f,UINT mips,UINT arr,UINT sub,const BYTE*e,int len){ID3D11Texture2D*s=tex(f,0,mips,arr,1,1);D3D11_MAPPED_SUBRESOURCE m;ID3D11DeviceContext_CopyResource(C,(ID3D11Resource*)s,(ID3D11Resource*)t);HR(ID3D11DeviceContext_Map(C,(ID3D11Resource*)s,sub,D3D11_MAP_READ,0,&m));BYTE*p=(BYTE*)m.pData+3*m.RowPitch+5*len;int ok=1;for(int i=0;i<len;i++)if(abs(p[i]-e[i])>1)ok=0;printf("%s %-58s",ok?"ok  ":"FAIL",n);for(int i=0;i<len;i++)printf(" %02x",p[i]);puts("");fflush(stdout);if(!ok)fails++;ID3D11DeviceContext_Unmap(C,(ID3D11Resource*)s,sub);ID3D11Texture2D_Release(s);}
#define B(...) (const BYTE[]){__VA_ARGS__}
static void clear(ID3D11RenderTargetView*v,float r,float g,float b,float a){float c[4]={r,g,b,a};ID3D11DeviceContext_ClearRenderTargetView(C,v,c);}
static void draw(ID3D11RenderTargetView*v,ID3D11ShaderResourceView*s,ID3D11PixelShader*p){D3D11_VIEWPORT vp={0,0,256,128,0,1};ID3D11DeviceContext_OMSetRenderTargets(C,1,&v,0);ID3D11DeviceContext_RSSetViewports(C,1,&vp);ID3D11DeviceContext_IASetPrimitiveTopology(C,4);ID3D11DeviceContext_VSSetShader(C,VS,0,0);ID3D11DeviceContext_PSSetShader(C,p,0,0);ID3D11DeviceContext_PSSetShaderResources(C,0,1,&s);ID3D11DeviceContext_Draw(C,3,0);}
static ID3DBlob*comp(const char*s,const char*t){ID3DBlob*b=0,*e=0;HRESULT h=D3DCompile(s,strlen(s),0,0,0,"main",t,0,0,&b,&e);if(FAILED(h)){printf("FAIL compile %s\n",e?(char*)ID3D10Blob_GetBufferPointer(e):"");ExitProcess(1);}return b;}
int main(int argc,char**argv){
 int frames=argc>1?atoi(argv[1]):0; IDXGISwapChain*sc; D3D_FEATURE_LEVEL fl;
 WNDCLASSA wc={0};wc.lpfnWndProc=DefWindowProcA;wc.lpszClassName="fmt";RegisterClassA(&wc);HWND w=CreateWindowA("fmt","fmt",WS_OVERLAPPEDWINDOW|WS_VISIBLE,50,50,640,480,0,0,0,0);
 DXGI_SWAP_CHAIN_DESC sd={{640,400,{0},DXGI_FORMAT_R8G8B8A8_UNORM},{1,0},DXGI_USAGE_RENDER_TARGET_OUTPUT|DXGI_USAGE_SHADER_INPUT,2,w,TRUE,DXGI_SWAP_EFFECT_DISCARD};
 HR(D3D11CreateDeviceAndSwapChain(0,D3D_DRIVER_TYPE_HARDWARE,0,0,0,0,D3D11_SDK_VERSION,&sd,&sc,&D,&fl,&C));printf("feature level %x\n",fl);
 ID3DBlob*b=comp(vs,"vs_4_0");HR(ID3D11Device_CreateVertexShader(D,ID3D10Blob_GetBufferPointer(b),ID3D10Blob_GetBufferSize(b),0,&VS));b=comp(psu,"ps_4_0");HR(ID3D11Device_CreatePixelShader(D,ID3D10Blob_GetBufferPointer(b),ID3D10Blob_GetBufferSize(b),0,&PU));b=comp(psf,"ps_4_0");HR(ID3D11Device_CreatePixelShader(D,ID3D10Blob_GetBufferPointer(b),ID3D10Blob_GetBufferSize(b),0,&PF));
 enum{TL=DXGI_FORMAT_R8G8B8A8_TYPELESS,UN=DXGI_FORMAT_R8G8B8A8_UNORM,SR=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,UI=DXGI_FORMAT_R8G8B8A8_UINT};
 UINT RS=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
 ID3D11Texture2D*out=tex(UN,RS,1,1,1,0);ID3D11RenderTargetView*ov=rtv(out,UN,0,0,0);
 { ID3D11Texture2D*t=tex(TL,RS,1,1,1,0);ID3D11RenderTargetView*u=rtv(t,UN,0,0,0),*s=rtv(t,SR,0,0,0);ID3D11ShaderResourceView*f=srv(t,UN);
  clear(u,1,.5,.25,0);check("typeless, UNORM clear",t,TL,1,1,0,B(255,128,64,0),4);clear(s,1,.5,.25,0);check("typeless, sRGB clear",t,TL,1,1,0,B(255,188,137,0),4);
  draw(ov,f,PF);check("draw from UNORM view",out,UN,1,1,0,B(255,188,137,0),4);
  clear(u,1,.5,.25,0);draw(ov,f,PF);
  ID3D11ShaderResourceView*i=srv(t,UI); /* late: image replaced, while f is bound */
  check("late UINT view keeps the contents",t,TL,1,1,0,B(255,128,64,0),4);
  draw(ov,i,PU);check("draw from late UINT view",out,UN,1,1,0,B(255,128,64,0),4);
  clear(u,0,1,0,1);check("old UNORM target view after that",t,TL,1,1,0,B(0,255,0,255),4);
  draw(ov,f,PF);check("draw from old UNORM view after that",out,UN,1,1,0,B(0,255,0,255),4);
  clear(s,.5,0,0,1);draw(ov,i,PU);check("old sRGB target view, UINT read",out,UN,1,1,0,B(188,0,0,255),4);
  ID3D11RenderTargetView*ir=rtv(t,UI,0,0,0);clear(ir,200,100,50,25);check("UINT target clear",t,TL,1,1,0,B(200,100,50,25),4);}
 { ID3D11Texture2D*t=tex(TL,RS,1,1,1,0);ID3D11RenderTargetView*u=rtv(t,UN,0,0,0);ID3D11ShaderResourceView*f=srv(t,UN);
  ID3D11Texture2D*t2=tex(TL,RS,1,1,1,0);ID3D11RenderTargetView*u2=rtv(t2,UN,0,0,0);clear(u2,.2,.4,.6,.8);
  clear(u,1,0,1,0);draw(u,srv(t2,UN),PF); /* t is the bound target: replaced in mid render pass */
  ID3D11ShaderResourceView*i=srv(t,UI);check("target bound while replaced",t,TL,1,1,0,B(51,102,153,204),4);
  ID3D11DeviceContext_Draw(C,3,0);clear(u,0,0,1,1);ID3D11DeviceContext_Draw(C,3,0);check("draw to it without setting it again",t,TL,1,1,0,B(51,102,153,204),4);(void)i;(void)f;}
 { ID3D11Texture2D*t=tex(TL,RS,1,1,1,0);ID3D11RenderTargetView*u=rtv(t,UN,0,0,0);ID3D11ShaderResourceView*f=srv(t,UN);clear(u,1,0,0,1);draw(ov,f,PF);srv(t,UI);clear(u,0,1,1,0);ID3D11DeviceContext_Draw(C,3,0);check("source bound while replaced, drawn without setting",out,UN,1,1,0,B(0,255,255,0),4);}
 { ID3D11Texture2D*t=tex(TL,RS,3,2,1,0);ID3D11RenderTargetView*v[6];for(int k=0;k<6;k++){v[k]=rtv(t,UN,k%3,k/3,0);clear(v[k],(k+1)/10.f,0,0,1);}
  srv(t,UI);for(int k=0;k<6;k++){char n[64];sprintf(n,"mips and layers after replacing, sub-resource %d",k);BYTE e[4]={(BYTE)((k+1)*25.5+.5),0,0,255};check(n,t,TL,3,2,k,e,4);}}
 { ID3D11Texture2D*t=tex(TL,RS,1,1,4,0);ID3D11RenderTargetView*u=rtv(t,UN,0,0,1);clear(u,1,.5,.25,1);D3D11_SHADER_RESOURCE_VIEW_DESC d={UI,D3D11_SRV_DIMENSION_TEXTURE2DMS};ID3D11ShaderResourceView*v;HR(ID3D11Device_CreateShaderResourceView(D,(ID3D11Resource*)t,&d,&v));ID3D11DeviceContext_ResolveSubresource(C,(ID3D11Resource*)out,0,(ID3D11Resource*)t,0,UN);check("4x MSAA, replaced, resolved",out,UN,1,1,0,B(255,128,64,255),4);}
 { ID3D11Texture2D*t=tex(TL,RS|D3D11_BIND_UNORDERED_ACCESS,1,1,1,0);D3D11_UNORDERED_ACCESS_VIEW_DESC d={UN,D3D11_UAV_DIMENSION_TEXTURE2D};ID3D11UnorderedAccessView*v;HR(ID3D11Device_CreateUnorderedAccessView(D,(ID3D11Resource*)t,&d,&v));UINT c[4]={10,20,30,40};ID3D11DeviceContext_ClearUnorderedAccessViewUint(C,v,c);check("UAV clear with integers",t,TL,1,1,0,B(10,20,30,40),4);}
 { enum{HT=DXGI_FORMAT_R16G16B16A16_TYPELESS,HF=DXGI_FORMAT_R16G16B16A16_FLOAT};ID3D11Texture2D*t=tex(HT,RS,1,1,1,0);clear(rtv(t,HF,0,0,0),1,.5,.25,0);check("RGBA16 typeless, FLOAT clear",t,HT,1,1,0,B(0,0x3c,0,0x38,0,0x34,0,0),8);
   clear(rtv(t,DXGI_FORMAT_R16G16B16A16_UINT,0,0,0),258,3,4,5);check("RGBA16 typeless, late UINT clear",t,HT,1,1,0,B(2,1,3,0,4,0,5,0),8);}
 { enum{RT=DXGI_FORMAT_R32_TYPELESS};ID3D11Texture2D*t=tex(RT,RS,1,1,1,0);clear(rtv(t,DXGI_FORMAT_R32_FLOAT,0,0,0),1,0,0,0);check("R32 typeless, FLOAT clear",t,RT,1,1,0,B(0,0,0x80,0x3f),4);}
 ID3D11Texture2D*bb;HR(IDXGISwapChain_GetBuffer(sc,0,&IID_ID3D11Texture2D,(void**)&bb));ID3D11RenderTargetView*bv;D3D11_RENDER_TARGET_VIEW_DESC bd={SR,D3D11_RTV_DIMENSION_TEXTURE2D};HR(ID3D11Device_CreateRenderTargetView(D,(ID3D11Resource*)bb,&bd,&bv));
 {D3D11_TEXTURE2D_DESC q;ID3D11Texture2D_GetDesc(bb,&q);clear(bv,1,.5,.25,1);D3D11_TEXTURE2D_DESC z=q;z.Usage=D3D11_USAGE_STAGING;z.BindFlags=0;z.CPUAccessFlags=D3D11_CPU_ACCESS_READ;z.MiscFlags=0;ID3D11Texture2D*s;HR(ID3D11Device_CreateTexture2D(D,&z,0,&s));ID3D11DeviceContext_CopyResource(C,(ID3D11Resource*)s,(ID3D11Resource*)bb);D3D11_MAPPED_SUBRESOURCE m;HR(ID3D11DeviceContext_Map(C,(ID3D11Resource*)s,0,1,0,&m));BYTE*p=m.pData;int ok=p[0]==255&&abs(p[1]-188)<2&&abs(p[2]-137)<2;printf("%s sRGB view of the back buffer %02x %02x %02x\n",ok?"ok  ":"FAIL",p[0],p[1],p[2]);if(!ok)fails++;}
 LARGE_INTEGER f0,a,z;QueryPerformanceFrequency(&f0);QueryPerformanceCounter(&a);double last=0,mx=0;
 for(int i=0;i<frames;i++){clear(bv,i%60/60.f,.5,.25,1);draw(bv,srv(out,UN),PF);HRESULT h=IDXGISwapChain_Present(sc,0,0);if(h)printf("present %08lx\n",h);QueryPerformanceCounter(&z);double t=(double)(z.QuadPart-a.QuadPart)/f0.QuadPart;if(i>10&&t-last>mx)mx=t-last;last=t;MSG g;while(PeekMessageA(&g,0,0,0,1))DispatchMessageA(&g);}
 if(frames)printf("%d frames in %.3f s = %.1f fps, longest %.1f ms\n",frames,last,frames/last,mx*1000);
 printf("%s: %d failures\n",fails?"FAILED":"PASSED",fails);fflush(stdout);return fails;}
