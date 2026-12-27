// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
// Copyright (c) 2026 Raw Processing contributors
#pragma once
namespace rawdev::gui {
inline constexpr char processing_shader[] = R"hlsl(
#ifdef RAWDEV_METAL_TILE
StructuredBuffer<float> raw_packed : register(t0);
#else
StructuredBuffer<float3> raw_image : register(t0);
#endif
Texture2D<float4> image : register(t1);
Texture2D<float4> fine_detail : register(t2);
Texture2D<float4> broad_detail : register(t3);
RWTexture2D<float4> output_image : register(u0);
RWStructuredBuffer<uint> scope_bins : register(u1);
SamplerState linear_sampler : register(s0);
cbuffer Parameters : register(b0) {
    float4 wb0, wb1, wb2;
    float4 grade; // exposure multiplier, contrast exponent, saturation, vibrance
    float4 tone; // highlights, shadows, whites, blacks
    float4 color; // hue cos, hue sin, curve range, vignette EV
    float4 misc; // vignette midpoint
    float4 curve_amount, fringe, fringe_hue;
    float4 noise, sharpening, detail_options, blotch;
    uint4 blur;
    float4 blur_weights[129];
    uint4 source; // width, height, camera orientation
    uint4 curve_count;
    float4 curve_points[320]; // 32 points per Y/R/G/B and selective curve
    uint4 selective_count[2];
    float4 selective_amount[2];
    uint4 geometry; // oriented/rotated width, height, quarter turns, flip flags
    uint4 crop; // left, top, width, height
    float4 rotation; // inverse cos/scale, sin/scale, arbitrary rotation enabled
    uint4 output_size; // width, height, scope dx, scope dy
    float4 view; // left, top, inverse zoom, mip level
    uint4 sampling; // source texture width, height, orientation, scope mode
    uint4 tile; // top-left in the full sensor image, full sensor width/height
};
float3 raw_sample(uint2 p) {
#ifdef RAWDEV_METAL_TILE
    uint i = 3 * (sampling.y + p.y * sampling.x + p.x);
    return float3(raw_packed[i], raw_packed[i+1], raw_packed[i+2]);
#else
    return raw_image[p.y * source.x + p.x];
#endif
}
float luminance(float3 p) { return dot(p, float3(.2627, .6780, .0593)); }
int reflect101(int x, int length) {
    if (x >= 0 && x < length) return x;
    if (length == 1) return 0;
    int period = 2 * (length - 1);
    x = x % period;
    if (x < 0) x += period;
    return x < length ? x : period - x;
}
#ifdef RAWDEV_PACKED_GLOBAL
StructuredBuffer<float> packed_input : register(t10);
RWStructuredBuffer<float> packed_output : register(u7);
#endif
float3 detail_input(int2 p) {
    p = int2(reflect101(p.x,int(source.x)), reflect101(p.y,int(source.y)));
#ifdef RAWDEV_PACKED_GLOBAL
    uint i = 3 * (p.y * source.x + p.x);
    return float3(packed_input[i], packed_input[i+1], packed_input[i+2]);
#else
    return source.w ? image.Load(int3(p,0)).rgb : raw_sample(p);
#endif
}
[numthreads(16,16,1)]
void opponent_main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= source.x || id.y >= source.y) return;
    float3 p = raw_sample(id.xy);
    float l = luminance(p), v = l / .18;
    float a = sign(v) * log(abs(v) + sqrt(v*v + 1));
    output_image[id.xy] = float4(a,(p.r-l)/(abs(l)+.05),(p.b-l)/(abs(l)+.05),1);
}
float3 suppress_band(float3 band, float t, float colorT) {
    float t2 = t*t;
    float ct2 = colorT*colorT;
    float l = t2/(t2+band.x*band.x), c = ct2/(ct2+.5*dot(band.yz,band.yz));
    return band*float3(l,c,c);
}
groupshared float3 noise_tile[676];
[numthreads(16,16,1)]
void noise_main(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID,
                uint3 local : SV_GroupThreadID, uint index : SV_GroupIndex) {
    if (noise.x==0 && noise.y==0) {
        if (id.x<source.x && id.y<source.y)
            output_image[id.xy]=float4(raw_sample(id.xy),1);
        return;
    }
    int radius = int(noise.z), side = 16 + 2*radius;
    [loop] for (uint i=index; i<uint(side*side); i+=256) {
        int2 p = int2(group.xy)*16 + int2(i%side,i/side) - radius;
        p = int2(reflect101(p.x,int(source.x)),reflect101(p.y,int(source.y)));
        noise_tile[i] = image.Load(int3(p,0)).rgb;
    }
    GroupMemoryBarrierWithGroupSync();
    if (id.x >= source.x || id.y >= source.y) return;
    int center = (int(local.y)+radius)*side + int(local.x)+radius;
    float3 original = noise_tile[center], sum=0;
    float3 filtered;
    if (detail_options.x > 0) {
        float3 fine = 0, coarse = 0;
        [unroll] for (int dy=-3;dy<=3;++dy)
            [unroll] for (int dx=-3;dx<=3;++dx) {
                float3 n = noise_tile[center+dy*side+dx];
                coarse += n * ((4-abs(dx))*(4-abs(dy))/256.);
                fine += n * (max(0,2-abs(dx))*max(0,2-abs(dy))/16.);
            }
        float lum = .09*(exp(original.x)-exp(-original.x));
        float ct = detail_options.w*sqrt(lum*lum+.18*.18)/(abs(lum)+.05);
        filtered = original - suppress_band(original-fine,detail_options.x,ct)
                            - detail_options.y*suppress_band(fine-coarse,.5*detail_options.x,.5*ct);
    } else {
        float weight_sum=0;
        [loop] for (int dy=-radius;dy<=radius;++dy)
        [loop] for (int dx=-radius;dx<=radius;++dx) {
            int distance = dx*dx+dy*dy;
            if (distance > radius*radius) continue;
            float3 p = noise_tile[center+dy*side+dx];
            float d = dot(abs(p-original),float3(1,1,1));
            float w = exp(noise.w*d*d - float(distance)/(2*radius*radius));
            sum += p*w;
            weight_sum += w;
        }
        filtered = sum/weight_sum;
    }
    float a = lerp(original.x,filtered.x,noise.x);
    float l = .09 * (exp(a)-exp(-a));
    float r = l + lerp(original.y,filtered.y,noise.y)*(abs(l)+.05);
    float b = l + lerp(original.z,filtered.z,noise.y)*(abs(l)+.05);
    output_image[id.xy] = float4(r,(l-.2627*r-.0593*b)/.678,b,1);
}
[numthreads(16,16,1)]
void detail_blur_main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= source.x || id.y >= source.y) return;
    float sum=0;
    [loop] for (int i=-int(blur.x); i<=int(blur.x); ++i) {
        int2 p = int2(id.xy) + (blur.y ? int2(0,i) : int2(i,0));
        p = int2(reflect101(p.x,int(source.x)),reflect101(p.y,int(source.y)));
        float l = blur.y ? image.Load(int3(p,0)).r : luminance(detail_input(p));
        sum += l*blur_weights[i+int(blur.x)].x;
    }
    output_image[id.xy] = float4(sum,0,0,1);
}
[numthreads(16,16,1)]
void detail_combine_main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= source.x || id.y >= source.y) return;
    float3 p = detail_input(int2(id.xy));
    float l = luminance(p), delta=0;
    if (sharpening.x != 0) {
        float d = l - fine_detail.Load(int3(id.xy,0)).r;
        delta = sharpening.x*d*(abs(d)/(abs(d)+sharpening.z+1e-8));
        if (detail_options.z > 0) {
            float low=l, high=l;
            [unroll] for (int dy=-1;dy<=1;++dy)
                [unroll] for (int dx=-1;dx<=1;++dx) {
                    float v = luminance(detail_input(int2(id.xy)+int2(dx,dy)));
                    low=min(low,v); high=max(high,v);
                }
            delta=lerp(delta,clamp(delta,low-l,high-l),detail_options.z);
        }
    }
    if (sharpening.w != 0)
        delta += sharpening.w*(l-broad_detail.Load(int3(id.xy,0)).r);
    output_image[id.xy] = float4(p+delta,1);
}
)hlsl"
R"hlsl(
float3 blotch_guide(float3 rgb) {
    float l=luminance(rgb);
    return float3(l,(rgb.rb-l)/(abs(l)+.05));
}
[numthreads(16,16,1)]
void blotch_main(uint3 id : SV_DispatchThreadID) {
    if (id.x>=source.x || id.y>=source.y) return;
    float3 rgb=image.Load(int3(id.xy,0)).rgb;
    float3 center=blotch_guide(rgb);
    float2 sum=0;
    float weightSum=6;
    [unroll] for (int k=-2;k<=2;++k) {
        if (k==0) continue;
        int2 at=int2(id.xy)+k*int2(blotch.zw);
        at=int2(reflect101(at.x,int(source.x)),reflect101(at.y,int(source.y)));
        float3 n=blotch_guide(image.Load(int3(at,0)).rgb);
        float dl=(n.x-center.x)/(.15*(.04+max(abs(n.x),abs(center.x))));
        float2 dc=n.yz-center.yz;
        float d=dl*dl+dot(dc,dc)*blotch.y;
        float weight=(abs(k)==1 ? 4. : 1.)/(1.+d*d);
        sum+=weight*dc;
        weightSum+=weight;
    }
    float2 delta=sum*(blotch.x*(abs(center.x)+.05)/weightSum);
    output_image[id.xy]=float4(rgb+float3(delta.x,-dot(delta,float2(.2627,.0593))/.678,delta.y),1);
}
float curve_at(uint start, uint count, float x) {
    if (x <= 0) return curve_points[start].y;
    if (x >= 1) return curve_points[start + count - 1].y;
    [loop] for (uint i = 1; i < count; ++i) {
        float3 b = curve_points[start + i].xyz, a = curve_points[start + i - 1].xyz;
        if (x <= b.x) {
            float h = b.x - a.x, t = (x - a.x) / h;
            float y = lerp(a.y, b.y, t);
            if (misc.y == 2) {
                float s = t*t*(3-2*t);
                y = lerp(a.y,b.y,s) + clamp(2*(b.y-a.y),0,h)*(t-s);
            } else if (misc.y == 1) {
                float t2 = t*t, t3 = t2*t;
                y = (2*t3 - 3*t2 + 1)*a.y + (t3 - 2*t2 + t)*h*a.z +
                    (-2*t3 + 3*t2)*b.y + (t3 - t2)*h*b.z;
            }
            return y;
        }
    }
    return curve_points[start + count - 1].y;
}
// Match the CPU log1p/expm1 pair when adding or subtracting 1 would
// discard significant bits of a low-light curve coordinate.
float encode_curve_light(float v) {
    if (v < .03125)
        return v * (1 + v * (-.5 + v * (1.0/3.0 + v * (-.25 + v * .2))));
    return log(1 + v);
}
float decode_curve_light(float x) {
    if (abs(x) < .0625)
        return x * (1 + x * (.5 + x * (1.0/6.0 + x * (1.0/24.0 + x / 120))));
    return exp(x) - 1;
}
float curve_value(float v, uint channel) {
    uint count = curve_count[channel];
    if (count == 0) return v;
    float n = log(1 + color.z);
    uint start = channel * 32;
    if (v <= 0) return v + decode_curve_light(curve_points[start].y * n) * curve_amount[channel];
    if (v >= color.z) return v + (decode_curve_light(curve_points[start + count - 1].y * n) - color.z) * curve_amount[channel];
    float y = curve_at(start, count, encode_curve_light(v) / n);
    return lerp(v, decode_curve_light(y * n), curve_amount[channel]);
}
float selective_change(uint index, float x) {
    uint count = selective_count[index / 4][index % 4];
    if (count == 0) return 0;
    return (curve_at((4 + index) * 32, count, x) - .5) * selective_amount[index / 4][index % 4];
}
float3 hue_wheel(float turns) {
    float h = 6 * frac(turns);
    return saturate(float3(abs(h - 3) - 1, 2 - abs(h - 2), 2 - abs(h - 4)));
}
float3 selective_color(float3 p) {
    float y = luminance(p);
    float3 rgb = max(float3(dot(p,float3(1.660491002,-.587641139,-.072849863)),
                            dot(p,float3(-.124550475,1.132899897,-.008349423)),
                            dot(p,float3(-.018150763,-.100578898,1.118729661))), 0);
    float hi = max(rgb.r, max(rgb.g, rgb.b)), lo = min(rgb.r, min(rgb.g, rgb.b));
    float delta = hi - lo, hue = 0, saturation = 0;
    if (delta > 1e-6) {
        float sector = hi == rgb.r ? (rgb.g - rgb.b) / delta :
                       hi == rgb.g ? 2 + (rgb.b - rgb.r) / delta : 4 + (rgb.r - rgb.g) / delta;
        hue = (sector < 0 ? sector + 6 : sector) / 6;
        saturation = delta / hi;
    }
    // Sample all six curves before applying any of their corrections.
    float x = encode_curve_light(max(0, y)) / log(1 + color.z);
    float hueWeight = min(1, saturation * 20);
    float shift = selective_change(1, hue) * hueWeight;
    float gain = exp2(4 * (selective_change(3, hue) * hueWeight + selective_change(5, saturation)));
    float sat = (1 + 2 * selective_change(0, x)) * (1 + 2 * selective_change(2, hue) * hueWeight) *
                (1 + 2 * selective_change(4, saturation));
    if (shift != 0) {
        float3 d = (hue_wheel(hue + shift) - hue_wheel(hue)) * delta;
        float3 diff = float3(dot(d,float3(.627403896,.329283038,.043313066)),
                             dot(d,float3(.069097289,.919540395,.011362316)),
                             dot(d,float3(.016391439,.088013308,.895595253)));
        p += diff - luminance(diff);
    }
    return (sat == 1 ? p : y + (p - y) * sat) * gain;
}
float3 balanced(int2 pixel) {
    pixel = clamp(pixel, int2(0,0), int2(source.xy) - 1);
    float3 value = detail_input(pixel);
    return float3(dot(wb0.xyz,value), dot(wb1.xyz,value), dot(wb2.xyz,value));
}
float hue_band(float hue, float center, float width) {
    float d = abs(hue - center);
    return 1 - smoothstep(width*.5,width,min(d,360-d));
}
float fringe_amount(float3 value, float low, float high) {
    float3 rgb = max(float3(dot(value,float3(1.660491002,-.587641139,-.072849863)),
                           dot(value,float3(-.124550475,1.132899897,-.008349423)),
                           dot(value,float3(-.018150763,-.100578898,1.118729661))),0);
    float hi = max(rgb.r,max(rgb.g,rgb.b)), lo = min(rgb.r,min(rgb.g,rgb.b)), delta = hi-lo;
    if (delta < 1e-6 || hi < 1e-6) return 0;
    float hue = hi == rgb.r ? (rgb.g-rgb.b)/delta : hi == rgb.g ? 2+(rgb.b-rgb.r)/delta : 4+(rgb.r-rgb.g)/delta;
    hue *= 60;
    if (hue < 0) hue += 360;
    float saturation = delta/hi, threshold = lerp(.3,.01,fringe.w);
    float contrast = (high-low)/(abs(luminance(value))+.1);
    return max(fringe.x*hue_band(hue,fringe_hue.x,fringe_hue.z),
               fringe.y*hue_band(hue,fringe_hue.y,fringe_hue.w)) *
           smoothstep(threshold,threshold*2+.02,contrast) * smoothstep(.02,.15,saturation) *
           (1-misc.z*smoothstep(.25,.9,saturation));
}
float3 color_pixel(int2 xy) {
    float3 input = detail_input(int2(xy));
    float3 p = float3(dot(wb0.xyz, input), dot(wb1.xyz, input), dot(wb2.xyz, input));
    if (fringe.x > 0 || fringe.y > 0) {
        float low = luminance(p), high = low;
        int radius = int(fringe.z);
        [unroll] for (int iy = -1; iy <= 1; ++iy)
            [unroll] for (int ix = -1; ix <= 1; ++ix) {
                float l = luminance(balanced(int2(xy) + int2(ix,iy)*radius));
                low = min(low,l);
                high = max(high,l);
            }
        p = lerp(p,luminance(p).xxx,fringe_amount(p,low,high));
    }
    float ev = 1;
    if (color.w != 0) {
        float2 vignette_position = (float2(xy) + tile.xy + .5) * 2 / float2(tile.zw) - 1;
        float t = saturate((length(vignette_position) - misc.x) / (sqrt(2.0) - misc.x));
        ev = exp2(color.w * t * t * (3 - 2 * t));
    }
    p *= grade.x * ev;
    // Hue and saturation preserve luminance. Keep the tone target for
    // the master curve to avoid cancellation on near-black signed RGB.
    float curve_luma = luminance(p);
    if (any(tone != 0) || grade.y != 1) {
        float y = curve_luma, positive = max(y, 0);
        float s = positive / .18, h = positive / .6, w = positive / 1.2;
        float stops = 2 * tone.y / (1 + s*s) + 2 * tone.x * (h*h / (1 + h*h)) + tone.z * (w*w / (1 + w*w));
        float target = y * exp2(stops) + .025 * tone.w / (1 + s*s);
        if (grade.y != 1 && target > 0) target = .18 * pow(target / .18, grade.y);
        if (abs(y) > 1e-6) p *= target / y;
        else p += target - y;
        curve_luma = target;
    }
    if (color.x != 1 || color.y != 0) {
        float y = luminance(p), u = p.r - y, v = p.b - y;
        p.r = y + color.x*u - color.y*v;
        p.b = y + color.y*u + color.x*v;
        p.g = (y - .2627*p.r - .0593*p.b) / .6780;
    }
    if (grade.z != 1 || grade.w != 0) {
        float y = luminance(p), lo = min(p.r, min(p.g,p.b)), hi = max(p.r,max(p.g,p.b));
        float s = grade.z * (1 + grade.w * (1 - saturate((hi - lo) / (abs(hi) + .05))));
        p = lerp(y.xxx, p, s);
    }
    if (curve_count.x) {
        float y = curve_luma, target = curve_value(y, 0);
        if (abs(y) > 1e-6) p *= target / y;
        else p += target - y;
    }
    p = float3(curve_value(p.r,1), curve_value(p.g,2), curve_value(p.b,3));
    if (any(selective_count[0] != 0) || any(selective_count[1] != 0))
        p = selective_color(p);
    return p;
}
#ifdef RAWDEV_PACKED_GLOBAL
[numthreads(16,16,1)]
void pack_detail_main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= crop.z || id.y >= crop.w) return;
    uint2 xy = id.xy + crop.xy;
    float3 rgb = image.Load(int3(xy, 0)).rgb;
    uint i = 3 * ((xy.y + tile.y) * tile.z + xy.x + tile.x);
    packed_output[i] = rgb.r;
    packed_output[i+1] = rgb.g;
    packed_output[i+2] = rgb.b;
}
[numthreads(16,16,1)]
void packed_color_main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= source.x || id.y >= source.y) return;
    float3 rgb = color_pixel(int2(id.xy));
    uint i = 3 * (id.y * source.x + id.x);
    packed_output[i] = rgb.r;
    packed_output[i+1] = rgb.g;
    packed_output[i+2] = rgb.b;
}
#endif
[numthreads(16,16,1)]
void color_main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= source.x || id.y >= source.y) return;
    output_image[id.xy] = float4(color_pixel(int2(id.xy)),1);
}
[numthreads(16,16,1)]
void curve_probe_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy != 0)) return;
    output_image[uint2(0,0)] = float4(color_pixel(int2(output_size.zw)),1);
}
#ifdef RAWDEV_D3D_PREVIEW
[numthreads(16,16,1)]
void curve_samples_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= output_size.xy) || id.y * output_size.x + id.x >= output_size.z) return;
    int2 site = int2(fine_detail.Load(int3(id.xy, 0)).xy);
    float weight = output_size.w ? broad_detail.Load(int3(site, 0)).r : 1;
    output_image[id.xy] = float4(color_pixel(site), weight);
}
#endif
int2 to_sensor(int2 p, uint2 size, uint flip) {
    if (flip & 4) p = p.yx;
    if (flip & 1) p.x = int(size.x) - 1 - p.x;
    if (flip & 2) p.y = int(size.y) - 1 - p.y;
    return p;
}
#ifdef RAWDEV_D3D_PREVIEW
[numthreads(16,16,1)]
void curve_photo_main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= output_size.xy)) return;
    uint2 oriented = (sampling.z & 4) ? sampling.yx : sampling.xy;
    uint2 site = ((2 * id.xy + 1) * oriented) / (2 * output_size.xy);
    output_image[id.xy] = image.Load(int3(to_sensor(int2(site), sampling.xy, sampling.z), 0));
}
#endif
float4 geometry_pixel(int2 p) {
    if (any(p < 0) || any(p >= int2(geometry.xy))) return float4(0,0,0,1);
    if (geometry.w & 1) p.x = int(geometry.x) - 1 - p.x;
    if (geometry.w & 2) p.y = int(geometry.y) - 1 - p.y;
    int2 oriented = (source.z & 4) ? int2(source.yx) : int2(source.xy);
    if (geometry.z == 1) p = int2(p.y, oriented.y - 1 - p.x);
    else if (geometry.z == 2) p = oriented - 1 - p;
    else if (geometry.z == 3) p = int2(oriented.x - 1 - p.y, p.x);
    return image.Load(int3(to_sensor(p,source.xy,source.z),0));
}
float cubic(float x) {
    x = abs(x);
    if (x <= 1) return (1.25*x - 2.25)*x*x + 1;
    if (x < 2) return ((-.75*x + 3.75)*x - 6)*x + 3;
    return 0;
}
[numthreads(16,16,1)]
void geometry_main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= crop.z || id.y >= crop.w) return;
    int2 p = int2(id.xy + crop.xy);
    float4 pixel;
    if (rotation.z == 0) pixel = geometry_pixel(p);
    else {
        // Match OpenCV's 10-bit affine steps and 32 interpolation phases.
        int2 fixed_point=int2(round(rotation.x*p.x*1024)+round((-rotation.y*p.y+rotation.w)*1024)+16,
                              round(rotation.y*p.x*1024)+round((rotation.x*p.y+misc.y)*1024)+16);
        float2 mapped=float2(fixed_point >> 5)/32;
        int2 origin = int2(floor(mapped));
        float2 fraction = mapped - origin;
        pixel = 0;
        [unroll] for (int y=-1; y<=2; ++y)
            [unroll] for (int x=-1; x<=2; ++x)
                pixel += geometry_pixel(origin + int2(x,y)) * cubic(x-fraction.x) * cubic(y-fraction.y);
    }
    output_image[id.xy] = float4(pixel.rgb,1);
}
[numthreads(16,16,1)]
void preview_main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= output_size.x || id.y >= output_size.y) return;
    float2 oriented = (sampling.z & 4) ? float2(sampling.yx) : float2(sampling.xy);
    float2 p = sampling.w ? float2(id.xy * output_size.zw) + .5 : view.xy + (float2(id.xy) + .5) * view.z;
    float4 result = 0;
    if (all(p >= 0) && all(p < oriented)) {
        if (sampling.w || view.z <= 1) result = image.Load(int3(to_sensor(int2(floor(p)),sampling.xy,sampling.z),0));
        else {
            if (sampling.z & 4) p = p.yx;
            if (sampling.z & 1) p.x = sampling.x - p.x;
            if (sampling.z & 2) p.y = sampling.y - p.y;
            result = image.SampleLevel(linear_sampler,p/float2(sampling.xy),view.w);
        }
        result.a = 1;
    }
    output_image[id.xy] = result;
}
groupshared uint group_min, group_max, group_negative, group_above;
groupshared uint group_histogram[2048];
uint ordered_float(float v) {
    uint bits=asuint(v);
    return (bits & 0x80000000) ? ~bits : bits ^ 0x80000000;
}
float srgb_encode(float v) {
    v=saturate(v);
    return v<=.0031308 ? v*12.92 : 1.055*pow(v,1.0/2.4)-.055;
}
[numthreads(16,16,1)]
void scopes_main(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex) {
    if (index==0) { group_min=0xffffffff; group_max=0; group_negative=0; group_above=0; }
    for(uint i=index;i<2048;i+=256) group_histogram[i]=0;
    GroupMemoryBarrierWithGroupSync();
    if (id.x<output_size.x && id.y<output_size.y) {
        int2 p=int2(id.xy*output_size.zw);
        int2 sensor=to_sensor(p,sampling.xy,sampling.z);
        if ((sampling.w & 2)==0 || fine_detail.Load(int3(sensor,0)).r>0) {
        float3 rgb=image.Load(int3(sensor,0)).rgb;
        float4 hdr=float4(rgb,luminance(rgb));
        float3 linear_rgb=float3(dot(rgb,float3(1.660491002,-.587641139,-.072849863)),
                             dot(rgb,float3(-.124550475,1.132899897,-.008349423)),
                             dot(rgb,float3(-.018150763,-.100578898,1.118729661)));
        if ((sampling.w & 4)!=0) {
            float m=max(linear_rgb.r,max(linear_rgb.g,linear_rgb.b));
            if(m>.8) {
                float excess=m-.8;
                linear_rgb*=(.8+.2*(excess/(.2+excess)))/m;
            }
        }
        float3 display=float3(srgb_encode(linear_rgb.r),srgb_encode(linear_rgb.g),srgb_encode(linear_rgb.b));
        float4 sdr=float4(display,dot(display,float3(.2126,.7152,.0722)));
        uint column=id.x*256/output_size.x;
        [unroll] for(uint c=0;c<4;++c) {
            uint hb=(uint)floor(saturate((log2(max(hdr[c],1.0/1024))+10)/16)*255+.5);
            uint sb=(uint)floor(saturate(sdr[c])*255+.5);
            InterlockedAdd(group_histogram[c*256+sb],1);
            InterlockedAdd(scope_bins[1024+c*65536+(255-sb)*256+column],1);
            InterlockedAdd(group_histogram[1024+c*256+hb],1);
            InterlockedAdd(scope_bins[263168+1024+c*65536+(255-hb)*256+column],1);
            if(c<3) {
                uint value=ordered_float(rgb[c]);
                InterlockedMin(group_min,value);
                InterlockedMax(group_max,value);
                if(rgb[c]<0) InterlockedAdd(group_negative,1);
                if(rgb[c]>1) InterlockedAdd(group_above,1);
            }
        }
    }
    }
    GroupMemoryBarrierWithGroupSync();
    for(uint i=index;i<2048;i+=256) {
        uint count=group_histogram[i];
        if(count) InterlockedAdd(scope_bins[i<1024 ? i : 263168+i-1024],count);
    }
    if(index==0) {
        InterlockedMax(scope_bins[526336],~group_min);
        InterlockedMax(scope_bins[526337],group_max);
        InterlockedAdd(scope_bins[526338],group_negative);
        InterlockedAdd(scope_bins[526339],group_above);
    }
}
)hlsl";
}
