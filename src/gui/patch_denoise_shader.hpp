// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
namespace rawdev::gui {
inline constexpr char patch_shader[] = R"hlsl(
float3 patch_guide(float3 rgb) {
    float y=luminance(rgb), s=sqrt(abs(y)+.0064);
    return float3(y/(s+.08),(rgb.rb-y)/s);
}
float4 patch_finish(uint2 id,float4 v) {
    float3 rgb=raw_sample(id.xy), orig=patch_guide(rgb);
    float y=v.w==orig.x ? luminance(rgb) : v.w*(abs(v.w)+.16);
    float2 rb=y+sqrt(abs(y)+.0064)*lerp(orig.yz,v.yz,noise.y);
    return float4(rb.x,(y-dot(rb,float2(.2627,.0593)))/.6780,rb.y,1);
}
groupshared float guide_luma[324];
[numthreads(16,16,1)]
void patch_guide_main(uint3 id:SV_DispatchThreadID,uint3 group:SV_GroupID,uint3 local:SV_GroupThreadID,uint lane:SV_GroupIndex) {
    for (uint k=lane;k<324;k+=256) {
        int2 p=int2(group.xy*16)+int2(k%18,k/18)-1;
        p=int2(reflect101(p.x,int(source.x)),reflect101(p.y,int(source.y)));
        guide_luma[k]=patch_guide(raw_sample(p)).x;
    }
    GroupMemoryBarrierWithGroupSync();
    if (any(id.xy>=source.xy)) return;
    int at=(int(local.y)+1)*18+int(local.x)+1;
    float mean=0;
    [unroll] for(int j=-1;j<=1;++j)
        [unroll] for(int i=-1;i<=1;++i)
            mean+=(2-abs(i))*(2-abs(j))*guide_luma[at+18*j+i];
    output_image[id.xy]=float4(patch_guide(raw_sample(id.xy)),mean/16);
}
groupshared float4 patch_tile[900]; // 16x16 output plus seven pixels on each side.
float patch_structure(float3 tensor) {
    float trace=tensor.x+tensor.z, diff=tensor.x-tensor.z;
    float coherence=sqrt((diff*diff+4*tensor.y*tensor.y)/(trace*trace+1e-16));
    return saturate((coherence-.16)*1.7)*trace/(trace+.4/detail_options.x);
}
float3 patch_gradient(float dx,float dy) { return float3(dx*dx,dx*dy,dy*dy); }
float patch_distance(int a,int b,float meanWeight) {
    float4 d=patch_tile[a]-patch_tile[b];
    return (d.x*d.x+meanWeight*d.w*d.w)*detail_options.x+.18*dot(d.yz*d.yz,detail_options.yz);
}
[numthreads(16,16,1)]
void patch_match_main(uint3 id:SV_DispatchThreadID,uint3 group:SV_GroupID,uint3 local:SV_GroupThreadID,uint lane:SV_GroupIndex) {
    for(uint k=lane;k<900;k+=256) {
        int2 p=int2(group.xy*16)+int2(k%30,k/30)-7;
        p=int2(reflect101(p.x,int(source.x)),reflect101(p.y,int(source.y)));
        patch_tile[k]=image.Load(int3(p,0));
    }
    GroupMemoryBarrierWithGroupSync();
    if (any(id.xy>=source.xy)) return;
    int a=(int(local.y)+7)*30+int(local.x)+7;
    float3 tensor=0;
    [unroll] for(int ky=-4;ky<=4;ky+=2)
        [unroll] for(int kx=-4;kx<=4;kx+=2) {
            int p=a+ky*30+kx;
            tensor+=patch_gradient(patch_tile[p+1].w-patch_tile[p-1].w,patch_tile[p+30].w-patch_tile[p-30].w);
        }
    float coherence=patch_structure(tensor);
    float2 axis=float2(tensor.x-tensor.z,2*tensor.y);
    float2 direction=.5*coherence*axis/max(length(axis),1e-8);
    float meanWeight=1.5+22*coherence;
    float3 orig=patch_tile[a].xyz,delta=0;
    float sum=1;
    const int taps[7]={-6,-3,-1,0,1,3,6};
    [loop] for(int j=0;j<7;++j) {
        [unroll] for(int i=0;i<7;++i) {
            int dx=taps[i],dy=taps[j];
            if(dx==0 && dy==0) continue;
            int b=a+dx+30*dy;
            float d=(2*patch_distance(a,b,meanWeight)+patch_distance(a-1,b-1,meanWeight)+patch_distance(a+1,b+1,meanWeight)
                     +patch_distance(a-30,b-30,meanWeight)+patch_distance(a+30,b+30,meanWeight))/6;
            float excess=.6*max(0,d-1.5);
            float across=max(0,dx*dx*(.5*coherence+direction.x)+2*dx*dy*direction.y+dy*dy*(.5*coherence-direction.x));
            float weight=rcp((1+.025*(dx*dx+dy*dy))*(1+excess*excess)*(1+.65*across));
            delta+=weight*(patch_tile[b].xyz-orig);
            sum+=weight;
        }
    }
    delta/=sum;
    float4 v=float4(orig+delta,orig.x+noise.x*(1-.75*detail_options.w*coherence)*delta.x);
    output_image[id.xy]=noise.z>0 ? v : patch_finish(id.xy,v);
}
[numthreads(16,16,1)]
void patch_band_main(uint3 id:SV_DispatchThreadID) {
    if (any(id.xy>=source.xy)) return;
    float4 center=image.Load(int3(id.xy,0));
    float rel=.032*(abs(center.x)+.08);
    float iy=rcp(max(1.15/detail_options.x,rel*rel));
    const float kernel[5]={1,4,6,4,1};
    float sum=0,delta=0;
    float localY[25];
    [unroll] for(int j=-2;j<=2;++j) {
        [unroll] for(int i=-2;i<=2;++i) {
            int2 p=int2(id.xy)+int(noise.w)*int2(i,j);
            p=int2(reflect101(p.x,int(source.x)),reflect101(p.y,int(source.y)));
            float3 diff=image.Load(int3(p,0)).xyz-center.xyz;
            localY[(j+2)*5+i+2]=diff.x;
            float d=diff.x*diff.x*iy+.05*dot(diff.yz*diff.yz,detail_options.yz);
            float weight=kernel[i+2]*kernel[j+2]/(1+d*d);
            delta+=weight*diff.x;
            sum+=weight;
        }
    }
    float step=delta/sum;
    float3 tensor=0;
    [unroll] for(int ky=1;ky<=3;++ky) [unroll] for(int kx=1;kx<=3;++kx) {
        int at=ky*5+kx;
        tensor+=patch_gradient(localY[at+1]-localY[at-1],localY[at+5]-localY[at-5]);
    }
    float strength=noise.z*(1-.85*patch_structure(tensor));
    float4 v=float4(center.x+step,center.yz,center.w+strength*step);
    output_image[id.xy]=noise.w==4 ? patch_finish(id.xy,v) : v;
}
)hlsl";
}
