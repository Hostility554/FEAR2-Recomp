// Windows host smoke test. Use a hidden 640x360 D3D9 device and a known
// translation, so repeated or simply blended frames cannot satisfy the test.
#define NOMINMAX
#include <windows.h>
#include <d3d9.h>
#include <cstdio>
#include <vector>
#include <cmath>
#include "../../shims/d3d9/frame_generation.h"
#pragma comment(lib,"d3d9.lib")
#define CHECK(x) do { HRESULT result=(x); if (FAILED(result)) {std::printf("failed line %u hr=%08x\n",__LINE__,unsigned(result));return 1;} } while (0)
#ifndef TEST_SCALE
#define TEST_SCALE 1
#endif
constexpr int W=640*TEST_SCALE,H=360*TEST_SCALE;
using Image=std::vector<DWORD>;
DWORD pattern(int px,int py) {
    double x=double(px)/TEST_SCALE,y=double(py)/TEST_SCALE;
    double u=.49+.18*std::sin(.21*x)+.16*std::sin(.13*y+.115*x)+.13*std::sin(.06*x-.27*y);
    return 0xff000000|(unsigned(u*255)*0x10101u);
}
Image read(IDirect3DDevice9* device,IDirect3DSurface9* input,IDirect3DSurface9* staging) {
    Image result(W*H);
    D3DLOCKED_RECT bits{};
    if (FAILED(device->GetRenderTargetData(input,staging)) ||
        FAILED(staging->LockRect(&bits,nullptr,D3DLOCK_READONLY))) std::abort();
    for(int y=0;y<H;y++)
        std::memcpy(&result[y*W],static_cast<char*>(bits.pBits)+bits.Pitch*y,4*W);
    staging->UnlockRect();
    return result;
}
int main() {
    HWND hwnd=CreateWindowW(L"STATIC",L"Interpolation test",WS_POPUP,0,0,W,H,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    IDirect3D9* api=Direct3DCreate9(D3D_SDK_VERSION);
    if(!api || !hwnd) return 2;
    D3DPRESENT_PARAMETERS pp{};
    pp.Windowed=TRUE; pp.hDeviceWindow=hwnd; pp.SwapEffect=D3DSWAPEFFECT_DISCARD;
    pp.BackBufferWidth=W; pp.BackBufferHeight=H; pp.BackBufferFormat=D3DFMT_A8R8G8B8;
    pp.PresentationInterval=D3DPRESENT_INTERVAL_IMMEDIATE;
    IDirect3DDevice9* dev=nullptr;
    CHECK(api->CreateDevice(0,D3DDEVTYPE_HAL,hwnd,D3DCREATE_HARDWARE_VERTEXPROCESSING,&pp,&dev));
    IDirect3DSurface9 *back=nullptr,*staging=nullptr;
    CHECK(dev->GetBackBuffer(0,0,D3DBACKBUFFER_TYPE_MONO,&back));
    CHECK(dev->CreateOffscreenPlainSurface(W,H,pp.BackBufferFormat,D3DPOOL_SYSTEMMEM,&staging,nullptr));
    frame_gen::Generator gen;
    for (int move : {2,4,6,8,12,16}) {
        gen.reset();
        for (int i=0;i<4;i++){
            const int shift=i ? move*TEST_SCALE : 0;
            D3DLOCKED_RECT bits{};
            CHECK(staging->LockRect(&bits,nullptr,0));
            for(int y=0;y<H;++y) {
                auto* line=(DWORD*)((char*)bits.pBits+y*bits.Pitch);
                for(int x=0;x<W;++x) line[x]=pattern(x-shift,y);
            }
            CHECK(staging->UnlockRect());
            CHECK(dev->UpdateSurface(staging,nullptr,back,nullptr));
            auto real=read(dev,back,staging);
            CHECK(dev->SetRenderState(D3DRS_ALPHABLENDENABLE,TRUE));
            HRESULT hr=gen.prepare(dev,back,i==3 ? 500 : 100+i*33);
            CHECK(hr);
            DWORD blend=0;
            CHECK(dev->GetRenderState(D3DRS_ALPHABLENDENABLE,&blend));
            if(!blend || (hr==S_FALSE)!=(i==0 || i==3)) return 3;
            if(hr==S_OK) {
                auto out=read(dev,back,staging);
                double error=0,repeat=0,blendError=0;
                for(int y=16;y<H-16;y++) for(int x=16;x<W-16;x++) {
                    int expected=pattern(x-(i==1 ? move/2 : move)*TEST_SCALE,y)&255;
                    int current=real[y*W+x]&255;
                    error+=std::abs(int(out[y*W+x]&255)-expected);
                    repeat+=std::abs(current-expected);
                    blendError+=std::abs((current+int(pattern(x,y)&255))/2-expected);
                }
                double area=(W-32)*(H-32);
                if(i==1) std::printf("shift %d mean absolute error: motion %.3f repeat %.3f blend %.3f\n",
                            move,error/area,repeat/area,blendError/area);
                // Full-resolution midpoints should beat both baselines.
                // The restored full-resolution native frame must match exactly.
                if ((i==1 && (error>=repeat || error>=blendError)) ||
                    (i==2 && error/area>1.0)) return 4;
                CHECK(dev->Present(nullptr,nullptr,nullptr,nullptr));
                CHECK(gen.restore(back));
                if(read(dev,back,staging)!=real) return 5;
            }
            CHECK(dev->Present(nullptr,nullptr,nullptr,nullptr));
        }
    }
    gen.reset(); staging->Release(); back->Release();
    CHECK(dev->Reset(&pp));
    dev->Release(); api->Release(); DestroyWindow(hwnd);
    puts("PASS: midpoint, stationary scene, long-gap reseed, native restore and device reset");
}
