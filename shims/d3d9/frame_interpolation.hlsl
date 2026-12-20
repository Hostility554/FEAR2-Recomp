// Screen-space midpoint estimation for D3D9. All displacements below are
// half the motion between endpoints, expressed in 320x180 guide pixels.
sampler2D older : register(s0);
sampler2D newer : register(s1);
sampler2D flow : register(s2);
float4 params : register(c0); // guide texel xy, search step, use earlier estimate
float luma(float3 c) { return dot(c, float3(.25,.625,.125)); }
float4 patch4(sampler2D tex, float2 uv, float2 p) {
    return float4(luma(tex2D(tex,uv+p).rgb),luma(tex2D(tex,uv-p).rgb),
                  luma(tex2D(tex,uv+float2(p.x,-p.y)).rgb),
                  luma(tex2D(tex,uv+float2(-p.x,p.y)).rgb));
}
float errorAt(float2 uv, float2 v, float2 p) {
    float2 d=v*params.xy;
    float4 diff=abs(patch4(older,uv-d,p)-patch4(newer,uv+d,p));
    return dot(diff,float4(.25,.25,.25,.25)) + .0015*dot(abs(v),float2(1,1));
}
float4 estimate(float2 uv:TEXCOORD0):COLOR0 {
    float2 base=(tex2D(flow,uv).rg*255.-128.)*(params.w/8.);
    float2 p=params.xy*max(.75,params.z*.75);
    // Retest the coarse match at the new patch size, and give short
    // motion a fresh search independent of an ambiguous coarse result.
    float2 best=base;
    float cost=errorAt(uv,base,p);
    [unroll] for(int i=-1;i<=1;i++) {
        [unroll] for(int j=-1;j<=1;j++) {
            float2 v=base*step(params.z,1.01)+float2(i,j)*params.z;
            float err=errorAt(uv,v,p);
            best=err<cost?v:best;
            cost=min(cost,err);
        }
    }
    return float4((best*8.+128.)/255.,saturate(cost*4.),1.);
}
float4 midpoint(float2 uv:TEXCOORD0):COLOR0 {
    float3 motion=tex2D(flow,uv).rgb;
    float2 d=(motion.rg*255.-128.)*(params.xy/8.);
    float3 a=tex2D(older,uv-d).rgb;
    float3 b=tex2D(newer,uv+d).rgb;
    float3 cur=tex2D(newer,uv).rgb;
    float3 prev=tex2D(older,uv).rgb;
    // Unchanged areas (including much of the HUD) keep the native pixel.
    // Reject a poor match, disocclusion, flash or out-of-frame sample.
    float3 delta=abs(cur-prev);
    float3 residual=abs(a-b);
    float changed=saturate((max(delta.x,max(delta.y,delta.z))-.002)*125.);
    float confidence=saturate(1.3-2.8*max(residual.x,max(residual.y,residual.z))-motion.b);
    float2 edge=min(uv,1.-uv)-abs(d);
    return float4(lerp(cur,(a+b)*.5,changed*confidence*step(0.,min(edge.x,edge.y))),1.);
}
