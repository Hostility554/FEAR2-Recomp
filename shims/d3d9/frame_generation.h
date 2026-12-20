#pragma once
#include <d3d9.h>
#include <algorithm>
#include <cstdint>
#include "frame_shaders.h"

namespace frame_gen {
template<class T> inline void drop(T*& p) { if (p) p->Release(); p=nullptr; }

struct Target {
    IDirect3DTexture9* texture=nullptr;
    IDirect3DSurface9* surface=nullptr;
    UINT width=0,height=0;
    void release() { drop(surface); drop(texture); }
    HRESULT create(IDirect3DDevice9* dev, UINT w, UINT h, D3DFORMAT fmt) {
        width=w; height=h;
        HRESULT hr=dev->CreateTexture(w,h,1,D3DUSAGE_RENDERTARGET,fmt,D3DPOOL_DEFAULT,&texture,nullptr);
        if (FAILED(hr)) return hr;
        return texture->GetSurfaceLevel(0,&surface);
    }
};

// Save guest state, including the surfaces that D3DSBT_ALL does not cover.
struct Scene {
    IDirect3DDevice9* dev;
    IDirect3DStateBlock9* saved=nullptr;
    IDirect3DSurface9* targets[4]{};
    IDirect3DSurface9* depth=nullptr;
    UINT count=0;
    bool begun=false;
    explicit Scene(IDirect3DDevice9* d):dev(d) {}
    HRESULT begin() {
        D3DCAPS9 caps{};
        HRESULT hr=dev->GetDeviceCaps(&caps);
        if (FAILED(hr)) return hr;
        hr=dev->CreateStateBlock(D3DSBT_ALL,&saved);
        if (FAILED(hr)) return hr;
        count=std::min<UINT>(4u,caps.NumSimultaneousRTs);
        for (UINT i=0;i<count;i++) dev->GetRenderTarget(i,&targets[i]);
        dev->GetDepthStencilSurface(&depth);
        if (!targets[0]) return D3DERR_INVALIDCALL;
        hr=dev->BeginScene();
        if (FAILED(hr)) return hr;
        begun=true;
        dev->SetDepthStencilSurface(nullptr);
        for (UINT i=1;i<count;i++) dev->SetRenderTarget(i,nullptr);
        dev->SetVertexShader(nullptr);
        dev->SetStreamSourceFreq(0,1);
        hr=dev->SetFVF(D3DFVF_XYZRHW|D3DFVF_TEX1);
        if (FAILED(hr)) return hr;
        for (auto key:{D3DRS_ZENABLE,D3DRS_ZWRITEENABLE,D3DRS_ALPHATESTENABLE,
                      D3DRS_ALPHABLENDENABLE,D3DRS_SEPARATEALPHABLENDENABLE,D3DRS_STENCILENABLE,
                      D3DRS_FOGENABLE,D3DRS_LIGHTING,D3DRS_SCISSORTESTENABLE,
                      D3DRS_CLIPPLANEENABLE,D3DRS_SRGBWRITEENABLE}) dev->SetRenderState(key,0);
        dev->SetRenderState(D3DRS_COLORWRITEENABLE,15);
        dev->SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE);
        dev->SetRenderState(D3DRS_FILLMODE,D3DFILL_SOLID);
        dev->SetRenderState(D3DRS_MULTISAMPLEMASK,~0u);
        for (unsigned i=0;i<3;i++) {
            dev->SetSamplerState(i,D3DSAMP_ADDRESSU,D3DTADDRESS_CLAMP);
            dev->SetSamplerState(i,D3DSAMP_ADDRESSV,D3DTADDRESS_CLAMP);
            dev->SetSamplerState(i,D3DSAMP_MINFILTER,D3DTEXF_LINEAR);
            dev->SetSamplerState(i,D3DSAMP_MAGFILTER,D3DTEXF_LINEAR);
            dev->SetSamplerState(i,D3DSAMP_MIPFILTER,D3DTEXF_NONE);
            dev->SetSamplerState(i,D3DSAMP_SRGBTEXTURE,0);
        }
        return D3D_OK;
    }
    HRESULT pass(const Target& dst,IDirect3DPixelShader9* ps,const Target& a,
                 const Target& b,const Target& field,float step,bool refine) {
        // Unbind the old motion field before switching ping-pong targets.
        dev->SetTexture(2,nullptr);
        HRESULT hr=dev->SetRenderTarget(0,dst.surface);
        if (FAILED(hr)) return hr;
        D3DVIEWPORT9 vp{0,0,dst.width,dst.height,0,1};
        const float constants[]={1.f/320,1.f/180,step,refine ? 1.f : 0.f};
        if (FAILED(hr=dev->SetViewport(&vp)) ||
            FAILED(hr=dev->SetTexture(0,a.texture)) || FAILED(hr=dev->SetTexture(1,b.texture)) ||
            FAILED(hr=dev->SetTexture(2,field.texture)) || FAILED(hr=dev->SetPixelShader(ps)) ||
            FAILED(hr=dev->SetPixelShaderConstantF(0,constants,1))) return hr;
        struct Vertex { float x,y,z,w,u,v; };
        const float r=float(dst.width)-.5f,d=float(dst.height)-.5f;
        const Vertex q[]={{-.5f,-.5f,0,1,0,0},{r,-.5f,0,1,1,0},{-.5f,d,0,1,0,1},{r,d,0,1,1,1}};
        return dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,q,sizeof(Vertex));
    }
    ~Scene() {
        if (begun) {
            dev->EndScene();
            for (UINT i=0;i<count;i++) dev->SetRenderTarget(i,targets[i]);
            dev->SetDepthStencilSurface(depth);
            saved->Apply();
        }
        drop(saved); drop(depth);
        for (auto& t:targets) drop(t);
    }
};

struct Generator {
    IDirect3DDevice9* device=nullptr;
    IDirect3DPixelShader9 *search=nullptr,*resolve=nullptr;
    Target color[2],guide[2],field[2],fine;
    D3DFORMAT format=D3DFMT_UNKNOWN;
    uint64_t last_ms=0;
    unsigned current=0;
    bool ready=false;
    void reset() {
        for (auto& t:color) t.release();
        for (auto& t:guide) t.release();
        for (auto& t:field) t.release();
        fine.release(); drop(search); drop(resolve);
        device=nullptr; current=0; last_ms=0; ready=false;
    }
    HRESULT init(IDirect3DDevice9* dev,const D3DSURFACE_DESC& d) {
        device=dev; format=d.Format;
        HRESULT hr=dev->CreatePixelShader(estimate_code,&search);
        if (FAILED(hr)) return hr;
        if (FAILED(hr=dev->CreatePixelShader(midpoint_code,&resolve))) return hr;
        for (auto& t:color) if (FAILED(hr=t.create(dev,d.Width,d.Height,d.Format))) return hr;
        for (auto& t:guide) if (FAILED(hr=t.create(dev,320,180,d.Format))) return hr;
        for (auto& t:field) if (FAILED(hr=t.create(dev,160,90,D3DFMT_A8R8G8B8))) return hr;
        return fine.create(dev,320,180,D3DFMT_A8R8G8B8);
    }
    HRESULT interpolate(IDirect3DSurface9* back) {
        Scene scene(device);
        HRESULT hr=scene.begin();
        if (FAILED(hr)) return hr;
        const unsigned old=current^1;
        for (unsigned i=0;i<4;i++) {
            const Target& seed=i ? field[(i-1)&1] : guide[old];
            hr=scene.pass(field[i&1],search,guide[old],guide[current],seed,4.f/(1u<<i),i!=0);
            if (FAILED(hr)) return hr;
        }
        // Refine half-displacements at quarter-guide-pixel precision.
        // Resolve directly to the borrowed backbuffer, so generated and
        // native frames see the same final DXVK presentation filter.
        hr=scene.pass(fine,search,guide[old],guide[current],field[1],.25f,true);
        if (FAILED(hr)) return hr;
        const Target output{nullptr,back,color[current].width,color[current].height};
        return scene.pass(output,resolve,color[old],color[current],fine,0,true);
    }
    // No GPU readbacks. Keep both endpoints clean of the port's own overlay.
    // S_FALSE means that the first frame has only seeded history.
    HRESULT prepare(IDirect3DDevice9* dev, IDirect3DSurface9* back, uint64_t now) {
        D3DSURFACE_DESC desc{};
        HRESULT hr=back->GetDesc(&desc);
        if (FAILED(hr)) return hr;
        if (dev!=device || desc.Width!=color[0].width || desc.Height!=color[0].height || desc.Format!=format) {
            reset();
            if (FAILED(hr=init(dev,desc))) return hr;
        }
        const bool pair=ready && now>=last_ms && now-last_ms<=75;
        current^=1;
        ready=false;
        if (FAILED(hr=dev->StretchRect(back,nullptr,color[current].surface,nullptr,D3DTEXF_NONE)) ||
            FAILED(hr=dev->StretchRect(color[current].surface,nullptr,guide[current].surface,nullptr,D3DTEXF_LINEAR)))
            return hr;
        last_ms=now; ready=true;
        if (!pair) return S_FALSE;
        hr=interpolate(back);
        if (FAILED(hr)) restore(back);
        return hr;
    }
    HRESULT restore(IDirect3DSurface9* back) {
        return device->StretchRect(color[current].surface,nullptr,back,nullptr,D3DTEXF_NONE);
    }
};
} // namespace frame_gen
