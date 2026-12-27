// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
namespace rawdev::gui {
inline constexpr char mask_shader[] = R"hlsl(
struct MaskShapeData { uint4 info; float4 options; uint4 reference; float4 feather; };
Texture2DArray<float2> mask_coordinates : register(t4);
Texture2DArray<float> raster_masks : register(t5);
cbuffer MaskParameters : register(b1) {
    uint4 mask_count;
    float4 mask_group;
    float4 mask_range;
    float4 mask_extra;
    MaskShapeData mask_shapes[64];
    float4 mask_points[2048];
    float4 mask_stops[1024];
};
RWTexture2D<float> output_mask : register(u2);
float mask_smooth(float t) { t=saturate(t); return t*t*(3-2*t); }
float mask_segment(float2 p,float2 a,float2 b) {
    float2 v=b-a;
    return length(p-a-saturate(dot(p-a,v)/max(dot(v,v),1e-12))*v);
}
float mask_tangent(uint first,uint k,uint n) {
    if(k==0 || k+1>=n) return 0;
    float2 l=mask_stops[first+k-1].xy,m=mask_stops[first+k].xy,r=mask_stops[first+k+1].xy;
    float u=(m.y-l.y)/(m.x-l.x),v=(r.y-m.y)/(r.x-m.x);
    return u*v>0?2*u*v/(u+v):0;
}
float shape_weight(uint index,float2 p) {
    MaskShapeData s=mask_shapes[index];
    if(s.reference.x>0) {
        float side=mask_count.y;
        float2 pixel=clamp(p/float2(tile.zw)*(side-1),0,side-1);
        int2 lo=int2(floor(pixel)),hi=min(lo+1,int2(side-1,side-1));
        float2 f=pixel-lo; int layer=int(s.reference.x)-1;
        p=lerp(lerp(mask_coordinates.Load(int4(lo,layer,0)),mask_coordinates.Load(int4(hi.x,lo.y,layer,0)),f.x),
               lerp(mask_coordinates.Load(int4(lo.x,hi.y,layer,0)),mask_coordinates.Load(int4(hi,layer,0)),f.x),f.y);
        if(p.x < -1e8) return 0;
    }
    uint start=s.info.x, count=s.info.y, type=s.info.z;
    float2 a=mask_points[start].xy, b=mask_points[start+count-1].xy;
    float d=-1,w=0;
    if(type==5) {
        float2 uv=(p-a)/(b-a);
        if(all(uv>=0)&&all(uv<=1)) {
            float2 pixel=clamp(uv*float2(s.reference.zw)-.5,0,float2(s.reference.zw)-1);
            int2 lo=int2(floor(pixel)), hi=min(lo+1,int2(s.reference.zw)-1);
            float2 f=pixel-lo; int layer=int(s.reference.y)-1;
            w=lerp(lerp(raster_masks.Load(int4(lo,layer,0)),raster_masks.Load(int4(hi.x,lo.y,layer,0)),f.x),
                   lerp(raster_masks.Load(int4(lo.x,hi.y,layer,0)),raster_masks.Load(int4(hi,layer,0)),f.x),f.y);
        }
    } else if(type==4) {
        float2 v=b-a;
        float t=saturate(dot(p-a,v)/max(dot(v,v),1e-12));
        uint n=s.reference.z;
        if(n>=2) {
            uint first=index*16,k=1;
            [loop] while(k+1<n && t>mask_stops[first+k].x) ++k;
            float2 lo=mask_stops[first+k-1].xy,hi=mask_stops[first+k].xy;
            float width=hi.x-lo.x, f=saturate((t-lo.x)/width);
            w=mask_points[start].w!=0 ? lerp(lo.y,hi.y,f) :
                saturate(lerp(lo.y,hi.y,mask_smooth(f)) + width*f*(1-f)*
                    ((1-f)*mask_tangent(first,k-1,n)-f*mask_tangent(first,k,n)));
        } else {
            float mid=mask_points[start].z;
            if(mid!=.5) t=t*(1-mid)/(t*(1-mid)+(1-t)*mid);
            w=mask_points[start].w!=0?t:mask_smooth(t);
        }
    } else {
        if(type==0) d=min(min(p.x-min(a.x,b.x),max(a.x,b.x)-p.x),min(p.y-min(a.y,b.y),max(a.y,b.y)-p.y));
        else if(type==1) {
            float2 r=max(abs(b-a)*.5,1e-5);
            float2 axis=mask_points[start].zw;
            float2 v=p-(a+b)*.5;
            float2 local=float2(dot(v,axis),dot(v,float2(-axis.y,axis.x)));
            d=(1-length(local/r))*min(r.x,r.y);
        } else if(type==2) {
            bool inside=false; float edge=1e9;
            [loop] for(uint i=0,j=count-1;i<count;j=i++) {
                float2 u=mask_points[start+i].xy,v=mask_points[start+j].xy;
                edge=min(edge,mask_segment(p,u,v));
                if((u.y>p.y)!=(v.y>p.y))
                    if(p.x<(v.x-u.x)*(p.y-u.y)/(v.y-u.y)+u.x) inside=!inside;
            }
            d=inside?edge:-edge;
        } else {
            float edge=length(p-a);
            [loop] for(uint i=1;i<count;++i)
                edge=min(edge,mask_segment(p,mask_points[start+i-1].xy,mask_points[start+i].xy));
            d=s.options.y-edge;
        }
        if(s.feather.x!=0) {
            if(type==0 && d<0) d=-length(max(max(min(a,b)-p,p-max(a,b)),0));
            float width=s.feather.z-s.feather.y;
            float t=width>0?saturate((-d-s.feather.y)/width):0;
            w=width<=0?float(-d<=s.feather.y):s.feather.w==1?1-t:s.feather.w==2?1-t*t:
                s.feather.w==3?(1-t)*(1-t):1-mask_smooth(t);
        } else w=s.options.x>0?mask_smooth(d/s.options.x):float(d>=0);
    }
    return (s.options.w!=0?1-w:w)*s.options.z;
}
[numthreads(16,16,1)]
void mask_main(uint3 id : SV_DispatchThreadID) {
    if(id.x>=source.x || id.y>=source.y) return;
    float w=mask_count.w ? 1 : (mask_count.z ? fine_detail.Load(int3(id.xy,0)).r : 0);
    bool active=mask_count.w!=0 || mask_count.z!=0;
    [loop] for(uint i=0;i<(mask_count.z ? 0 : mask_count.x);++i) {
        uint bits=mask_shapes[i].info.w;
        if((bits&512)!=0) continue;
        active=true;
        uint op=bits&3, parent=bits>>2;
        float v=shape_weight(i,float2(id.xy+tile.xy)+.5);
        if(parent>0) v*=shape_weight(parent-1,float2(id.xy+tile.xy)+.5);
        w=op==0?max(w,v):op==1?w*(1-v):w*v;
    }
    float3 p=detail_input(int2(id.xy));
    if(mask_group.z!=0) {
        float ev=log2(max(luminance(p),1e-12)/.18);
        w*=mask_smooth((ev-mask_range.x+mask_range.z)/mask_range.z)*mask_smooth((mask_range.y+mask_range.z-ev)/mask_range.z);
    }
    if(mask_group.w!=0) {
        float3 rgb=max(float3(dot(p,float3(1.660491002,-.587641139,-.072849863)),
                              dot(p,float3(-.124550475,1.132899897,-.008349423)),
                              dot(p,float3(-.018150763,-.100578898,1.118729661))),0);
        float hi=max(rgb.r,max(rgb.g,rgb.b)),lo=min(rgb.r,min(rgb.g,rgb.b)),delta=hi-lo;
        float hue=hi==rgb.r?(rgb.g-rgb.b)/max(delta,1e-6):hi==rgb.g?2+(rgb.b-rgb.r)/max(delta,1e-6):4+(rgb.r-rgb.g)/max(delta,1e-6);
        hue*=60; if(hue<0) hue+=360;
        float d=abs(hue-mask_range.w);d=min(d,abs(360-d));
        w*=delta<1e-6?0:1-mask_smooth((d-mask_extra.x*.5)/(mask_extra.x*.5));
    }
    output_mask[id.xy]=!active?0:(mask_group.y!=0?1-w:w)*mask_group.x;
}
[numthreads(16,16,1)]
void mask_exclude_main(uint3 id : SV_DispatchThreadID) {
    if(id.x>=source.x || id.y>=source.y) return;
    float field=fine_detail.Load(int3(id.xy,0)).r;
    output_mask[id.xy]=field*(1-broad_detail.Load(int3(id.xy,0)).r);
}
[numthreads(16,16,1)]
void mask_protect_main(uint3 id : SV_DispatchThreadID) {
    if(id.x>=source.x || id.y>=source.y) return;
    float field=fine_detail.Load(int3(id.xy,0)).r;
    output_mask[id.xy]=saturate(field+broad_detail.Load(int3(id.xy,0)).r);
}
[numthreads(16,16,1)]
void mask_blend_main(uint3 id : SV_DispatchThreadID) {
    if(id.x>=source.x || id.y>=source.y) return;
    float3 a=detail_input(int2(id.xy)),b=fine_detail.Load(int3(id.xy,0)).rgb;
    float w=broad_detail.Load(int3(id.xy,0)).r;
    output_image[id.xy]=float4(w==0?a:lerp(a,b,w),1);
}
)hlsl";
}
