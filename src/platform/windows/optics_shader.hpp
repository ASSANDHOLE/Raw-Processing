// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
namespace rawdev::gui {
inline constexpr char optics_shader[] = R"hlsl(
cbuffer Optics : register(b0) {
    uint4 image; // width, height, first output row, output row count
    uint4 slab;  // first source row, row count, first/last contribution
    uint4 flags; // warp, replicate border, explicit coordinates, profile shading
    float4 lens; // center in native pixels, half diagonal, geometry scale
    float4 settings; // sampling scale, shading strength, camera channels
    uint4 offsets, counts; // distortion, red TCA, blue TCA, transmission
    float4 toCamera[3], toWorking[3];
};
struct Coordinates { float2 red, green, blue; };
StructuredBuffer<float3> source : register(t0);
StructuredBuffer<float2> curves : register(t1);
StructuredBuffer<float3> gains : register(t2);
StructuredBuffer<Coordinates> maps : register(t3);
StructuredBuffer<float3> prepared : register(t4);
RWStructuredBuffer<float3> outputPixels : register(u0);

float curve(uint c, float r) {
    uint n = counts[c], start = offsets[c];
    if (n < 2) return 1;
    float2 lo = curves[start], hi = curves[start+n-1];
    if (r <= lo.x) return lo.y;
    if (r >= hi.x) return hi.y;
    uint a=0, b=n-1;
    while (b-a>1) {
        uint m=(a+b)/2;
        if (curves[start+m].x <= r) a=m; else b=m;
    }
    lo=curves[start+a]; hi=curves[start+b];
    precise float value=lo.y + ((r-lo.x)/(hi.x-lo.x))*(hi.y-lo.y);
    return value;
}
[numthreads(16,8,1)]
void prepare(uint3 id : SV_DispatchThreadID) {
    if (id.x >= image.x || id.y >= slab.y) return;
    uint i=id.y*image.x+id.x;
    float3 rgb=source[i];
    if (settings.z != 0)
        rgb=float3(dot(toCamera[0].xyz,rgb),dot(toCamera[1].xyz,rgb),dot(toCamera[2].xyz,rgb));
    if (settings.y > 0) {
        float3 g=1;
        if (flags.w != 0) g=gains[i];
        if (counts.w != 0) {
            float2 p=float2(id.x,id.y+slab.x)/settings.x;
            g*=1.0/curve(3,length(p-lens.xy)/lens.z);
        }
        rgb *= settings.y==1 ? g : pow(g,settings.y);
    }
    outputPixels[i]=rgb;
}

// Same cubic kernel and 32 fractional phases as OpenCV INTER_CUBIC.
float4 cubic(float t) {
    const float a=-0.75;
    float u=1-t, v=t+1;
    float w0=((a*v-5*a)*v+8*a)*v-4*a;
    float w1=((a+2)*t-(a+3))*t*t+1;
    float w2=((a+2)*u-(a+3))*u*u+1;
    return float4(w0,w1,w2,1-w0-w1-w2);
}
float resample(float2 p, uint channel) {
    int2 size=int2(image.xy);
    if (flags.y != 0) {
        if (any(p < -.001) || any(p > float2(size-1)+.001)) return 0;
    } else if (any(p < -2) || any(p > float2(size+1))) return 0;
    float2 q=round(p*32.0)/32.0;
    int2 base=int2(floor(q));
    float4 wx=cubic(q.x-base.x), wy=cubic(q.y-base.y);
    float value=0;
    [unroll] for (int y=0;y<4;++y) {
        int sy=base.y+y-1;
        if (flags.y != 0) sy=clamp(sy,0,size.y-1);
        if (sy < int(slab.x) || sy >= int(slab.x+slab.y)) continue;
        float row=0;
        [unroll] for (int x=0;x<4;++x) {
            int sx=base.x+x-1;
            if (flags.y != 0) sx=clamp(sx,0,size.x-1);
            if (sx>=0 && sx<size.x)
                row+=wx[x]*prepared[(sy-int(slab.x))*image.x+sx][channel];
        }
        value+=wy[y]*row;
    }
    return value;
}
[numthreads(16,8,1)]
void warp(uint3 id : SV_DispatchThreadID) {
    if (id.x>=image.x || id.y>=image.w) return;
    uint index=id.y*image.x+id.x, y=id.y+image.z;
    float3 rgb=0;
    if (flags.x==0) {
        if (y>=slab.x && y<slab.x+slab.y)
            rgb=prepared[(y-slab.x)*image.x+id.x];
    } else {
        Coordinates uv;
        if (flags.z!=0) uv=maps[index];
        else {
            precise float2 d=(float2(id.x,y)/settings.x-lens.xy)/lens.w;
            precise float2 mapped=(lens.xy+d)-lens.xy;
            precise float radius=length(d)/lens.z;
            precise float factor=curve(0,radius);
            // Avoid fused multiply-add changing the chosen 1/32-pixel phase at sharp edges.
            precise float2 red=(lens.xy+mapped*(factor*curve(1,radius)))*settings.x;
            precise float2 green=(lens.xy+mapped*factor)*settings.x;
            precise float2 blue=(lens.xy+mapped*(factor*curve(2,radius)))*settings.x;
            uv.red=red; uv.green=green; uv.blue=blue;
        }
        rgb=float3(resample(uv.red,0),resample(uv.green,1),resample(uv.blue,2));
    }
    if (!slab.z) rgb+=outputPixels[index];
    if (slab.w && settings.z!=0)
        rgb=float3(dot(toWorking[0].xyz,rgb),dot(toWorking[1].xyz,rgb),dot(toWorking[2].xyz,rgb));
    outputPixels[index]=rgb;
}
)hlsl";
}
