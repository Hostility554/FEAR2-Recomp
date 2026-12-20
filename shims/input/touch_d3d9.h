#pragma once
#include "../../platform/sdl/virtual_controller.h"
#ifdef FEAR2_TOUCH_CONTROLLER
#include "../d3d9/overlay_draw.h"
namespace platform::touch {
inline void draw_d3d9(IDirect3DDevice9* device, IDirect3DSurface9* target) {
    auto f=frame();
    if(f.vertices.empty() || !target) return;
    D3DSURFACE_DESC desc{}; if(FAILED(target->GetDesc(&desc))) return;
    using V=d3d9::OverlayVertex;
    std::vector<V> vertices; vertices.reserve(f.vertices.size());
    for(auto& v:f.vertices) {
        // D3D9's diffuse DWORD is BGRA; the shared mesh uses RGBA.
        uint32_t c=(v.color&0xff00ff00)|((v.color&255)<<16)|((v.color>>16)&255);
        vertices.push_back({v.x*desc.Width/f.width-.5f,v.y*desc.Height/f.height-.5f,0,1,c});
    }
    d3d9::draw_overlay(device,target,desc,vertices);
}
inline void present_d3d9(IDirect3DDevice9* device, IDirect3DSwapChain9* swap=nullptr) {
    if(!device) return;
    IDirect3DSurface9* target=nullptr;
    HRESULT hr=swap?swap->GetBackBuffer(0,D3DBACKBUFFER_TYPE_MONO,&target):device->GetBackBuffer(0,0,D3DBACKBUFFER_TYPE_MONO,&target);
    if(SUCCEEDED(hr)) { draw_d3d9(device,target); target->Release(); }
}
}
#endif
