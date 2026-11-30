// shittim-logon / macos / src / transition_mac.h
//
// Metal click-through unlock transition runner (`Runner`).
//
// Modes:
//   UnlockSplash  Shittim Chest splash + seamless equilateral-triangle dissolve on unlock
//   UnlockFlash   bloomed silhouette glow + triangle particle burst / soft room fade

#pragma once

#include "host.h"

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace mactrans {

enum class Mode {
    None,
    UnlockSplash,
    UnlockFlash,
};

struct alignas(16) TransCB {
    float invTarget[2];
    float texel[2];
    float tint[4];
    float params[4]; // x=t, y=dur, z=fadeIn, w=holdEnd
    float misc[4];   // x=screenAspect, y=splashAspect, z=iconAspect, w=zoom
    float flags[4];  // x=isDay, y=hasSplash, z=hasIcon, w=hasLattice
    float extra[4];  // x=hasSnap, y=baseFade, z=softMosaic, w=haloStrength
};
static_assert(sizeof(TransCB) == 96, "TransCB size mismatch");

struct TransVertex {
    float x, y;
    float u, v;
    float r, g, b, a;
};
static_assert(sizeof(TransVertex) == 32, "TransVertex size mismatch");

inline const char *kTransShaderSource = R"MSL(
#include <metal_stdlib>
using namespace metal;

struct TransCB {
    float2 invTarget;
    float2 texel;
    float4 tint;
    float4 params; // t, dur, fadeIn, holdEnd
    float4 misc;   // screenAspect, splashAspect, iconAspect, zoom
    float4 flags;  // isDay, hasSplash, hasIcon, hasLattice
    float4 extra;  // hasSnap, baseFade, softMosaic, haloStrength
};

struct TransVtx {
    packed_float2 pos;
    packed_float2 uv;
    packed_float4 col;
};

struct FullOut {
    float4 pos [[position]];
    float2 uv;
};

struct QuadOut {
    float4 pos [[position]];
    float2 uv;
    float4 col;
};

vertex FullOut VSTransFull(uint id [[vertex_id]]) {
    FullOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

vertex QuadOut VSTransQuad(const device TransVtx *v [[buffer(0)]], constant TransCB &cb [[buffer(1)]],
                           uint id [[vertex_id]]) {
    QuadOut o;
    float2 p = float2(v[id].pos);
    o.pos = float4(p.x * cb.invTarget.x * 2.0 - 1.0, 1.0 - p.y * cb.invTarget.y * 2.0, 0.0, 1.0);
    o.uv = float2(v[id].uv);
    o.col = float4(v[id].col);
    return o;
}

inline float2 CoverUV(float2 uv, float screenAspect, float texAspect, float zoom) {
    float2 p = uv - float2(0.5);
    float z = max(0.01, zoom);
    if (screenAspect > texAspect) {
        return float2(p.x / z, p.y * (texAspect / screenAspect) / z) + float2(0.5);
    } else {
        return float2(p.x * (screenAspect / texAspect) / z, p.y / z) + float2(0.5);
    }
}

inline float2 ContainIconUV(float2 uv, float screenAspect, float iconAspect, float heightFrac) {
    float2 p = uv - float2(0.5);
    float h = max(0.05, heightFrac);
    float w = h * max(0.1, iconAspect);
    float2 iso = float2(p.x * screenAspect, p.y);
    return float2(iso.x / w, iso.y / h) + float2(0.5);
}

inline float3 EquilateralLattice(float2 iso, float rows) {
    float2 a = float2(iso.x * rows - iso.y * rows * 0.57735027, iso.y * rows * 1.15470054);
    float2 id = floor(a);
    float2 f = a - id;
    float upper = step(1.0, f.x + f.y);
    float h = fract(sin(dot(float2(id.x * 2.0 + upper, id.y), float2(127.1, 311.7))) * 43758.5453);
    float dEdge = min(min(f.x, f.y), abs(1.0 - (f.x + f.y)));
    return float3(h, dEdge, upper);
}

fragment float4 PSTransSplash(FullOut i [[stage_in]], constant TransCB &cb [[buffer(0)]],
                              texture2d<float> splashTex [[texture(0)]],
                              texture2d<float> iconTex [[texture(1)]],
                              texture2d<float> snapTex [[texture(2)]],
                              sampler clampSmp [[sampler(0)]]) {
    const float t = cb.params.x;
    const float dur = max(0.01, cb.params.y);
    const float fadeIn = cb.params.z;
    const float holdEnd = cb.params.w;
    const float screenA = cb.misc.x;
    const float splashA = cb.misc.y;
    const float iconA = cb.misc.z;
    const float zoom = cb.misc.w;
    const float2 uv = i.uv;
    const float2 p = uv - float2(0.5);
    const float2 iso = float2(p.x * screenA, p.y);

    // 1. Seamless equilateral triangle mosaic grid (x = cell random [0..1], y = edge distance).
    const float3 triCell = EquilateralLattice(iso, 8.0);
    const float cell = triCell.x;
    const float dEdge = triCell.y;

    // 2. Backdrop splash (day / night) or procedural gradient fallback + icon.
    float3 splashRgb;
    float3 haloGlow = float3(0.0);
    const float pulse = sin(clamp(t / max(0.05, holdEnd), 0.0, 1.0) * 3.14159265);
    if (cb.flags.y > 0.5) {
        float2 suv = CoverUV(uv, screenA, splashA, zoom);
        splashRgb = splashTex.sample(clampSmp, suv).rgb;
        // Soft breathing halo strictly aligned to the splash artwork's own central white emblem.
        float lum = dot(splashRgb, float3(0.333));
        float centerMask = exp(-dot(iso, iso) * 14.0);
        float emblem = smoothstep(0.90, 0.99, lum) * centerMask;
        haloGlow = (cb.tint.rgb * 0.45 + float3(0.55)) * (emblem * cb.extra.w * 0.42 * (0.25 + 0.75 * pulse));
    } else {
        float3 topC = cb.flags.x > 0.5 ? float3(0.75, 0.90, 0.96) : float3(0.79, 0.78, 0.95);
        float3 botC = cb.flags.x > 0.5 ? float3(0.89, 0.87, 0.94) : float3(0.89, 0.80, 0.94);
        splashRgb = mix(topC, botC, clamp(uv.y, 0.0, 1.0));
        splashRgb += float3(0.03) * (cell - 0.5);
        if (cb.flags.z > 0.5) {
            float iconFrac = 0.36 * (1.0 + (zoom - 1.0) * 1.1);
            float2 iuv = ContainIconUV(uv, screenA, iconA, iconFrac);
            if (iuv.x >= 0.0 && iuv.x <= 1.0 && iuv.y >= 0.0 && iuv.y <= 1.0) {
                float4 core = iconTex.sample(clampSmp, iuv);
                splashRgb = mix(splashRgb, core.rgb, core.a);
                haloGlow = cb.tint.rgb * (core.a * cb.extra.w * 0.35 * pulse);
            }
        }
    }

    // 3. Diagonal luminous lattice light sweep across hold phase.
    float holdFrac = clamp(t / max(0.05, holdEnd), 0.0, 1.0);
    float diag = uv.x * 0.72 + uv.y * 0.28;
    float sweepCenter = mix(-0.18, 1.18, holdFrac);
    float sweep = exp(-pow((diag - sweepCenter) / 0.14, 2.0));
    float shimmer = sweep * (0.25 + 0.75 * cell);

    // 4. Seamless geometric equilateral-triangle mosaic dissolve reveal after holdEnd.
    float tileMask = 1.0;
    float edgeGlow = 0.0;
    if (t > holdEnd) {
        float dis = clamp((t - holdEnd) / max(0.001, dur - holdEnd), 0.0, 1.0);
        float rad = length(iso) / max(0.01, length(float2(0.5 * screenA, 0.5)));
        float keyVal = mix(cell, rad, 0.32);
        float wipe = dis * 1.18 - 0.06;
        tileMask = smoothstep(wipe - 0.09, wipe + 0.015, keyVal);
        float band = saturate(1.0 - abs(keyVal - wipe) / 0.10);
        float triBorder = smoothstep(0.09, 0.0, dEdge);
        edgeGlow = band * (0.45 + 0.75 * triBorder) * sin(dis * 3.14159265);
    }

    // 5. Entry ramp from optional premultiplied snapshot (zero cut on unlock).
    float coverA = fadeIn > 0.001 ? smoothstep(0.0, fadeIn, t) : 1.0;
    float3 outRgb = splashRgb * coverA;
    float outA = coverA;
    if (cb.extra.x > 0.5 && coverA < 0.999) {
        float4 snap = snapTex.sample(clampSmp, uv);
        outRgb += snap.rgb * (1.0 - coverA);
        outA += snap.a * (1.0 - coverA);
    }

    float3 fxRgb = haloGlow * coverA * tileMask
                 + cb.tint.rgb * (shimmer * 0.20 * coverA * tileMask + edgeGlow * 0.55);

    return float4(saturate(outRgb * tileMask + fxRgb), saturate(outA * tileMask));
}

fragment float4 PSTransSnapFade(FullOut i [[stage_in]], constant TransCB &cb [[buffer(0)]],
                                texture2d<float> snapTex [[texture(0)]],
                                sampler clampSmp [[sampler(0)]]) {
    float2 zUv = (i.uv - float2(0.5)) / max(0.01, cb.misc.w) + float2(0.5);
    if (zUv.x < 0.0 || zUv.x > 1.0 || zUv.y < 0.0 || zUv.y > 1.0) return float4(0.0);
    float4 snap = snapTex.sample(clampSmp, zUv);
    float alpha = clamp(cb.extra.y, 0.0, 1.0);
    if (cb.extra.z > 0.5) {
        float2 p = i.uv - float2(0.5);
        float2 iso = float2(p.x * cb.misc.x, p.y);
        float cell = EquilateralLattice(iso, 8.0).x;
        float dis = 1.0 - alpha;
        float wipe = dis * 1.18 - 0.06;
        alpha = smoothstep(wipe - 0.14, wipe + 0.02, mix(cell, 0.5, 0.35));
    }
    return float4(snap.rgb * alpha, snap.a * alpha);
}

fragment float4 PSTransGlow(FullOut i [[stage_in]], constant TransCB &cb [[buffer(0)]],
                            texture2d<float> silTex [[texture(0)]],
                            sampler clampSmp [[sampler(0)]]) {
    float a = silTex.sample(clampSmp, i.uv).a;
    return float4(cb.tint.rgb * (a * cb.tint.a), 0.0);
}

fragment float4 PSTransTri(QuadOut i [[stage_in]], texture2d<float> triTex [[texture(0)]],
                           sampler clampSmp [[sampler(0)]]) {
    float4 s = triTex.sample(clampSmp, i.uv);
    float4 out = s * i.col;
    return out;
}

fragment float4 PSTransDownThreshold(FullOut i [[stage_in]], constant TransCB &cb [[buffer(0)]],
                                     texture2d<float> texA [[texture(0)]], sampler clampSmp [[sampler(0)]]) {
    float2 o = cb.texel;
    float3 s = texA.sample(clampSmp, i.uv + float2(-o.x, -o.y)).rgb + texA.sample(clampSmp, i.uv + float2( o.x, -o.y)).rgb
             + texA.sample(clampSmp, i.uv + float2(-o.x,  o.y)).rgb + texA.sample(clampSmp, i.uv + float2( o.x,  o.y)).rgb;
    return float4(max(0.0, s * 0.25 - cb.params.x), 0.0);
}

fragment float4 PSTransDownsample(FullOut i [[stage_in]], constant TransCB &cb [[buffer(0)]],
                                  texture2d<float> texA [[texture(0)]], sampler clampSmp [[sampler(0)]]) {
    float2 o = cb.texel * 0.5;
    float3 s = texA.sample(clampSmp, i.uv + float2(-o.x, -o.y)).rgb + texA.sample(clampSmp, i.uv + float2( o.x, -o.y)).rgb
             + texA.sample(clampSmp, i.uv + float2(-o.x,  o.y)).rgb + texA.sample(clampSmp, i.uv + float2( o.x,  o.y)).rgb;
    return float4(s * 0.25, 0.0);
}

fragment float4 PSTransBlur(FullOut i [[stage_in]], constant TransCB &cb [[buffer(0)]],
                            texture2d<float> texA [[texture(0)]], sampler clampSmp [[sampler(0)]]) {
    float2 t = cb.texel;
    float3 s = texA.sample(clampSmp, i.uv - t * 2.0).rgb * 0.0625 + texA.sample(clampSmp, i.uv - t).rgb * 0.25
             + texA.sample(clampSmp, i.uv).rgb * 0.375 + texA.sample(clampSmp, i.uv + t).rgb * 0.25
             + texA.sample(clampSmp, i.uv + t * 2.0).rgb * 0.0625;
    return float4(s, 0.0);
}

fragment float4 PSTransUpsample(FullOut i [[stage_in]], constant TransCB &cb [[buffer(0)]],
                                texture2d<float> texA [[texture(0)]], sampler clampSmp [[sampler(0)]]) {
    return float4(texA.sample(clampSmp, i.uv).rgb * cb.params.y, 0.0);
}

fragment float4 PSTransResolve(FullOut i [[stage_in]],
                               texture2d<float> baseTex [[texture(0)]],
                               texture2d<float> fxTex [[texture(1)]],
                               sampler clampSmp [[sampler(0)]]) {
    float4 s = baseTex.sample(clampSmp, i.uv);
    float3 f = fxTex.sample(clampSmp, i.uv).rgb;
    return float4(saturate(s.rgb + f), saturate(s.a));
}
)MSL";

struct Tex {
    id<MTLTexture> tex = nil;
    int w = 0, h = 0;

    bool Upload(ID3D11Device *dev, const uint8_t *rgba, int width, int height, bool mips = false) {
        tex = nil; w = h = 0;
        if (!dev || !rgba || width <= 0 || height <= 0) return false;
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                     width:(NSUInteger)width
                                                                                    height:(NSUInteger)height
                                                                                 mipmapped:mips ? YES : NO];
        d.usage = MTLTextureUsageShaderRead;
        d.storageMode = MTLStorageModeShared;
        id<MTLTexture> t = [dev->dev newTextureWithDescriptor:d];
        if (!t) return false;
        [t replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)width, (NSUInteger)height)
             mipmapLevel:0
               withBytes:rgba
             bytesPerRow:(NSUInteger)width * 4];
        if (mips) {
            dev->EndEncoder();
            id<MTLBlitCommandEncoder> b = [dev->Cmd() blitCommandEncoder];
            [b generateMipmapsForTexture:t];
            [b endEncoding];
        }
        tex = t; w = width; h = height;
        return true;
    }

    bool LoadPng(ID3D11Device *dev, const std::string &path, bool normalizeAlphaToRgb = false, bool mips = true) {
        try {
            sl::Image img = sl::loadPng(path);
            if (img.width <= 0 || img.height <= 0) return false;
            if (normalizeAlphaToRgb) {
                uint8_t maxA = 0;
                for (size_t i = 3; i < img.rgba.size(); i += 4)
                    if (img.rgba[i] > maxA) maxA = img.rgba[i];
                if (maxA == 0) return false;
                for (size_t i = 0; i < img.rgba.size(); i += 4) {
                    const uint8_t v = (uint8_t)std::min(255, int(img.rgba[i + 3]) * 255 / maxA);
                    img.rgba[i + 0] = v;
                    img.rgba[i + 1] = v;
                    img.rgba[i + 2] = v;
                    img.rgba[i + 3] = 255;
                }
            }
            return Upload(dev, img.rgba.data(), img.width, img.height, mips);
        } catch (const std::exception &) {
            return false;
        }
    }

    bool CopyFrom(ID3D11Device *dev, id<MTLTexture> src) {
        if (!dev || !src) { tex = nil; w = h = 0; return false; }
        const int sw = (int)src.width, sh = (int)src.height;
        if (!tex || w != sw || h != sh || tex.pixelFormat != src.pixelFormat) {
            MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:src.pixelFormat
                                                                                         width:(NSUInteger)sw
                                                                                        height:(NSUInteger)sh
                                                                                     mipmapped:NO];
            d.usage = MTLTextureUsageShaderRead;
            d.storageMode = MTLStorageModePrivate;
            tex = [dev->dev newTextureWithDescriptor:d];
            if (!tex) { w = h = 0; return false; }
            w = sw; h = sh;
        }
        dev->EndEncoder();
        id<MTLBlitCommandEncoder> b = [dev->Cmd() blitCommandEncoder];
        [b copyFromTexture:src
               sourceSlice:0
               sourceLevel:0
              sourceOrigin:MTLOriginMake(0, 0, 0)
                sourceSize:MTLSizeMake((NSUInteger)sw, (NSUInteger)sh, 1)
                 toTexture:tex
          destinationSlice:0
          destinationLevel:0
         destinationOrigin:MTLOriginMake(0, 0, 0)];
        [b endEncoding];
        return true;
    }
};

struct RT {
    id<MTLTexture> tex = nil;
    int w = 0, h = 0;
    MTLPixelFormat fmt = MTLPixelFormatInvalid;

    bool Create(ID3D11Device *dev, int width, int height, MTLPixelFormat pf, bool shared = false) {
        tex = nil; w = h = 0; fmt = MTLPixelFormatInvalid;
        if (!dev || width <= 0 || height <= 0) return false;
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf
                                                                                     width:(NSUInteger)width
                                                                                    height:(NSUInteger)height
                                                                                 mipmapped:NO];
        d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        d.storageMode = shared ? MTLStorageModeShared : MTLStorageModePrivate;
        tex = [dev->dev newTextureWithDescriptor:d];
        if (!tex) return false;
        w = width; h = height; fmt = pf;
        return true;
    }
};

struct Runner {
    id<MTLLibrary> lib = nil;
    id<MTLFunction> vsFull = nil, vsQuad = nil;
    id<MTLFunction> psSplash = nil, psSnapFade = nil, psGlow = nil, psTri = nil;
    id<MTLFunction> psDownT = nil, psDown = nil, psBlur = nil, psUp = nil, psResolve = nil;
    id<MTLSamplerState> clampSmp = nil;

    id<MTLRenderPipelineState> pipeSplash = nil, pipeSnapFade = nil, pipeGlow = nil, pipeTri = nil;
    id<MTLRenderPipelineState> pipeDownT = nil, pipeDown = nil, pipeBlur = nil, pipeUp = nil, pipeResolve = nil;

    Tex splashDay, splashNight, icon;
    id<MTLTexture> flashTriTex = nil;
    Tex snapCopy, silCopy;
    RT baseRT, fxRT, outRT;
    RT mip0, mipTmp0, mip1, mipTmp1;

    bool ready = false;
    int W = 0, H = 0;
    ID3D11Device *device = nullptr;
    void (*logFn)(const wchar_t *, ...) = nullptr;

    Mode mode = Mode::None;
    bool isDay = false;
    bool flashForeground = true;
    bool haveSnap = false;
    bool haveSil = false;
    float t = 0.0f;
    float dur = 0.0f;
    float fadeIn = 0.0f;
    float holdEnd = 0.0f;
    fx::Flash flash;

    static id<MTLRenderPipelineState> MakePipe(ID3D11Device *dev, id<MTLFunction> vs, id<MTLFunction> fs,
                                               MTLPixelFormat pf, bool blendEnable,
                                               MTLBlendFactor srcRgb, MTLBlendFactor dstRgb,
                                               MTLBlendFactor srcA, MTLBlendFactor dstA) {
        if (!vs || !fs) return nil;
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = vs;
        d.fragmentFunction = fs;
        MTLRenderPipelineColorAttachmentDescriptor *c = d.colorAttachments[0];
        c.pixelFormat = pf;
        c.writeMask = MTLColorWriteMaskAll;
        c.blendingEnabled = blendEnable ? YES : NO;
        if (blendEnable) {
            c.rgbBlendOperation = c.alphaBlendOperation = MTLBlendOperationAdd;
            c.sourceRGBBlendFactor = srcRgb;
            c.destinationRGBBlendFactor = dstRgb;
            c.sourceAlphaBlendFactor = srcA;
            c.destinationAlphaBlendFactor = dstA;
        }
        return [dev->dev newRenderPipelineStateWithDescriptor:d error:nil];
    }

    bool Init(ID3D11Device *dev, const std::string &assetDir, int width, int height,
              void (*log)(const wchar_t *, ...)) {
        ready = false;
        W = width; H = height;
        if (!dev || !dev->dev || W <= 0 || H <= 0) return false;

        NSError *err = nil;
        lib = [dev->dev newLibraryWithSource:[NSString stringWithUTF8String:kTransShaderSource] options:nil error:&err];
        if (!lib) {
            if (log) log(L"trans: shader library failed: %hs", err ? err.localizedDescription.UTF8String : "?");
            return false;
        }

        vsFull = [lib newFunctionWithName:@"VSTransFull"];
        vsQuad = [lib newFunctionWithName:@"VSTransQuad"];
        psSplash = [lib newFunctionWithName:@"PSTransSplash"];
        psSnapFade = [lib newFunctionWithName:@"PSTransSnapFade"];
        psGlow = [lib newFunctionWithName:@"PSTransGlow"];
        psTri = [lib newFunctionWithName:@"PSTransTri"];
        psDownT = [lib newFunctionWithName:@"PSTransDownThreshold"];
        psDown = [lib newFunctionWithName:@"PSTransDownsample"];
        psBlur = [lib newFunctionWithName:@"PSTransBlur"];
        psUp = [lib newFunctionWithName:@"PSTransUpsample"];
        psResolve = [lib newFunctionWithName:@"PSTransResolve"];

        pipeSplash = MakePipe(dev, vsFull, psSplash, MTLPixelFormatBGRA8Unorm, false,
                              MTLBlendFactorOne, MTLBlendFactorZero, MTLBlendFactorOne, MTLBlendFactorZero);
        pipeSnapFade = MakePipe(dev, vsFull, psSnapFade, MTLPixelFormatBGRA8Unorm, false,
                                MTLBlendFactorOne, MTLBlendFactorZero, MTLBlendFactorOne, MTLBlendFactorZero);
        pipeResolve = MakePipe(dev, vsFull, psResolve, MTLPixelFormatBGRA8Unorm, false,
                               MTLBlendFactorOne, MTLBlendFactorZero, MTLBlendFactorOne, MTLBlendFactorZero);
        pipeGlow = MakePipe(dev, vsFull, psGlow, MTLPixelFormatRGBA16Float, true,
                            MTLBlendFactorOne, MTLBlendFactorOne, MTLBlendFactorZero, MTLBlendFactorOne);
        pipeTri = MakePipe(dev, vsQuad, psTri, MTLPixelFormatRGBA16Float, true,
                           MTLBlendFactorSourceAlpha, MTLBlendFactorOne, MTLBlendFactorZero, MTLBlendFactorOne);
        pipeDownT = MakePipe(dev, vsFull, psDownT, MTLPixelFormatRGBA16Float, false,
                             MTLBlendFactorOne, MTLBlendFactorZero, MTLBlendFactorOne, MTLBlendFactorZero);
        pipeDown = MakePipe(dev, vsFull, psDown, MTLPixelFormatRGBA16Float, false,
                            MTLBlendFactorOne, MTLBlendFactorZero, MTLBlendFactorOne, MTLBlendFactorZero);
        pipeBlur = MakePipe(dev, vsFull, psBlur, MTLPixelFormatRGBA16Float, false,
                            MTLBlendFactorOne, MTLBlendFactorZero, MTLBlendFactorOne, MTLBlendFactorZero);
        pipeUp = MakePipe(dev, vsFull, psUp, MTLPixelFormatRGBA16Float, true,
                          MTLBlendFactorOne, MTLBlendFactorOne, MTLBlendFactorZero, MTLBlendFactorOne);

        if (!pipeSplash || !pipeSnapFade || !pipeResolve || !pipeGlow || !pipeTri ||
            !pipeDownT || !pipeDown || !pipeBlur || !pipeUp) {
            if (log) log(L"trans: pipeline creation failed");
            return false;
        }

        MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
        sd.minFilter = MTLSamplerMinMagFilterLinear;
        sd.magFilter = MTLSamplerMinMagFilterLinear;
        sd.mipFilter = MTLSamplerMipFilterLinear;
        sd.sAddressMode = sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
        clampSmp = [dev->dev newSamplerStateWithDescriptor:sd];

        splashDay.LoadPng(dev, assetDir + "/enter_splash_day.png", false, true);
        splashNight.LoadPng(dev, assetDir + "/enter_splash.png", false, true);
        icon.LoadPng(dev, assetDir + "/Tran_Shitim_Icon.png", false, true);
        dev->Flush(false);

        if (log) log(L"trans: Metal ready (%dx%d), assets splashDay=%d splashNight=%d icon=%d",
                     W, H, splashDay.tex != nil, splashNight.tex != nil, icon.tex != nil);
        device = dev;
        logFn = log;
        ready = clampSmp != nil;
        return ready;
    }

    // Full-screen targets exist only while a transition plays: at 5K they are a quarter of
    // a gigabyte, and the overlay is resident all day.
    bool EnsureTargets(bool full) {
        if (!device) return false;
        const bool ok = (outRT.tex || outRT.Create(device, W, H, MTLPixelFormatBGRA8Unorm, true)) &&
            (!full || ((baseRT.tex || baseRT.Create(device, W, H, MTLPixelFormatBGRA8Unorm, false)) &&
                       (fxRT.tex || fxRT.Create(device, W, H, MTLPixelFormatRGBA16Float, false)) &&
                       (mip0.tex || mip0.Create(device, std::max(8, W / 4), std::max(8, H / 4), MTLPixelFormatRGBA16Float, false)) &&
                       (mipTmp0.tex || mipTmp0.Create(device, std::max(8, W / 4), std::max(8, H / 4), MTLPixelFormatRGBA16Float, false)) &&
                       (mip1.tex || mip1.Create(device, std::max(4, W / 8), std::max(4, H / 8), MTLPixelFormatRGBA16Float, false)) &&
                       (mipTmp1.tex || mipTmp1.Create(device, std::max(4, W / 8), std::max(4, H / 8), MTLPixelFormatRGBA16Float, false))));
        if (!ok && logFn) logFn(L"trans: render targets failed at %dx%d", W, H);
        return ok;
    }

    void Release() {
        Reset();
        baseRT = RT{}; fxRT = RT{}; outRT = RT{};
        mip0 = RT{}; mipTmp0 = RT{}; mip1 = RT{}; mipTmp1 = RT{};
        snapCopy = Tex{}; silCopy = Tex{};
    }

    void Reset() {
        mode = Mode::None;
        t = 0.0f;
        dur = 0.0f;
        haveSnap = false;
        haveSil = false;
        flashTriTex = nil;
        flash = fx::Flash{};
    }

    bool Active() const { return mode != Mode::None; }
    bool Finished() const { return mode != Mode::None && t >= dur; }

    bool BeginUnlockSplash(ID3D11Device *dev, bool day, id<MTLTexture> snapSrc) {
        if (!ready || !dev || !EnsureTargets(false)) return false;
        Reset();
        mode = Mode::UnlockSplash;
        isDay = day;
        t = 0.0f;
        fadeIn = 0.12f;
        holdEnd = 0.36f;
        dur = 0.85f;
        haveSnap = snapSrc && snapCopy.CopyFrom(dev, snapSrc);
        if (haveSnap) dev->Flush(false);
        return true;
    }

    void SeedFallbackParticles(const std::string &character, uint32_t seed) {
        fx::Silhouette s;
        s.width = W; s.height = H;
        s.ref = std::max(120.0f, float(std::min(W, H)) * 0.42f);
        const int gx = 9, gy = 7;
        for (int y = 0; y < gy; y++) {
            for (int x = 0; x < gx; x++) {
                s.px.push_back(0.18f + 0.64f * float(x) / float(gx - 1));
                s.py.push_back(0.18f + 0.64f * float(y) / float(gy - 1));
            }
        }
        int tc = 0;
        flash = fx::Flash{};
        flash.tint = fx::TintFor(character, tc);
        flash.tintCount = tc;
        flash.gain = 1.65f;
        flash.count = 18;
        flash.triAlpha = 0.34f;
        flash.Begin(s, seed);
    }

    bool BeginUnlockFlash(ID3D11Device *dev, SpineLayer *layer, const std::string &character,
                          bool day, bool isForeground, id<MTLTexture> snapSrc) {
        if (!ready || !dev || !EnsureTargets(true)) return false;
        Reset();
        mode = Mode::UnlockFlash;
        isDay = day;
        flashForeground = isForeground;
        t = 0.0f;
        flashTriTex = (layer && layer->triGpu.tex) ? layer->triGpu.tex->tex : nil;

        haveSnap = snapSrc && snapCopy.CopyFrom(dev, snapSrc);
        if (isForeground) {
            dur = 0.72f;
            flash = fx::Flash{};
            int tc = 0;
            flash.tint = fx::TintFor(character, tc);
            flash.tintCount = tc;
            flash.gain = layer ? layer->flashGain : 2.40f;

            // Prefer live frame silhouette when already in Present, else enterSilRT.
            if (layer && layer->phase == fx::Phase::Present && haveSnap) {
                haveSil = silCopy.CopyFrom(dev, snapCopy.tex);
            } else if (layer && layer->enterSilRT.tex && layer->enterSilRT.tex->tex) {
                haveSil = silCopy.CopyFrom(dev, layer->enterSilRT.tex->tex);
            } else if (haveSnap) {
                haveSil = silCopy.CopyFrom(dev, snapCopy.tex);
            }

            if (layer && !layer->enterFlash.sil.empty()) {
                flash.Begin(layer->enterFlash.sil, 0x5EED1001u);
            } else if (layer && layer->gpuReady && layer->enterSilRT.tex) {
                const fx::Silhouette s = layer->SilhouetteFromReadback(dev, dev, layer->sceneRT.w, layer->sceneRT.h);
                if (!s.empty()) flash.Begin(s, 0x5EED1001u);
                else SeedFallbackParticles(character, 0x5EED1002u);
            } else {
                SeedFallbackParticles(character, 0x5EED1002u);
            }
            flash.life = 0.44f;
            flash.triAlpha = 0.34f;
        } else {
            dur = 0.55f;
            if (layer && layer->arrive.onStage() && layer->arriveSilRT.tex && layer->arriveSilRT.tex->tex) {
                haveSil = silCopy.CopyFrom(dev, layer->arriveSilRT.tex->tex);
            }
            SeedFallbackParticles(character, 0x5EED2001u);
            flash.life = 0.40f;
        }

        if (!haveSnap && !haveSil && flash.parts.empty()) return false;
        dev->Flush(false);
        return true;
    }

    void Step(float dt) {
        if (mode == Mode::None) return;
        t += std::max(0.0f, dt);
        if (mode == Mode::UnlockFlash) flash.Step(dt);
    }

    static void ClearRT(ID3D11Device *dev, id<MTLTexture> target) {
        dev->EndEncoder();
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
        d.colorAttachments[0].texture = target;
        d.colorAttachments[0].loadAction = MTLLoadActionClear;
        d.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
        d.colorAttachments[0].storeAction = MTLStoreActionStore;
        [[dev->Cmd() renderCommandEncoderWithDescriptor:d] endEncoding];
    }

    void RunFullPass(ID3D11Device *dev, id<MTLTexture> target, id<MTLRenderPipelineState> pipe,
                     bool clearFirst, const TransCB &cb,
                     id<MTLTexture> t0, id<MTLTexture> t1, id<MTLTexture> t2, id<MTLTexture> t3) {
        dev->EndEncoder();
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
        d.colorAttachments[0].texture = target;
        d.colorAttachments[0].loadAction = clearFirst ? MTLLoadActionClear : MTLLoadActionLoad;
        d.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
        d.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> e = [dev->Cmd() renderCommandEncoderWithDescriptor:d];
        [e setRenderPipelineState:pipe];
        [e setCullMode:MTLCullModeNone];
        [e setFragmentBytes:&cb length:sizeof(TransCB) atIndex:0];
        [e setFragmentTexture:t0 atIndex:0];
        [e setFragmentTexture:t1 atIndex:1];
        [e setFragmentTexture:t2 atIndex:2];
        [e setFragmentTexture:t3 atIndex:3];
        [e setFragmentSamplerState:clampSmp atIndex:0];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [e endEncoding];
    }

    id<MTLTexture> Render(ID3D11Device *dev) {
        if (!ready || !dev || mode == Mode::None) return nil;

        TransCB cb{};
        cb.invTarget[0] = 1.0f / float(W);
        cb.invTarget[1] = 1.0f / float(H);
        cb.params[0] = t;
        cb.params[1] = dur;
        cb.params[2] = fadeIn;
        cb.params[3] = holdEnd;

        int tintCount = 0;
        if (mode == Mode::UnlockSplash) {
            const std::string tintSkel = scenes::Resolve(isDay ? "day_1" : "night_1").character;
            const fx::Key *tintKeys = fx::TintFor(tintSkel, tintCount);
            const float u = dur > 0 ? std::min(1.0f, t / dur) : 1.0f;
            float tintC[3] = { 0.45f, 0.78f, 1.0f };
            if (tintKeys && tintCount > 0) fx::sampleKeys(tintKeys, tintCount, u, tintC, nullptr);
            cb.tint[0] = tintC[0]; cb.tint[1] = tintC[1]; cb.tint[2] = tintC[2]; cb.tint[3] = 1.0f;

            const Tex &sp = isDay ? (splashDay.tex ? splashDay : splashNight) : (splashNight.tex ? splashNight : splashDay);
            cb.misc[0] = float(W) / float(H);
            cb.misc[1] = sp.h > 0 ? float(sp.w) / float(sp.h) : cb.misc[0];
            cb.misc[2] = icon.h > 0 ? float(icon.w) / float(icon.h) : 1.0f;
            const float prog = dur > 0 ? std::min(1.0f, t / dur) : 1.0f;
            cb.misc[3] = 1.0f + 0.025f * prog;

            cb.flags[0] = isDay ? 1.0f : 0.0f;
            cb.flags[1] = sp.tex ? 1.0f : 0.0f;
            cb.flags[2] = icon.tex ? 1.0f : 0.0f;
            cb.flags[3] = 0.0f;
            cb.extra[0] = haveSnap ? 1.0f : 0.0f;
            cb.extra[1] = 1.0f;
            cb.extra[2] = 0.0f;
            cb.extra[3] = 0.45f;

            RunFullPass(dev, outRT.tex, pipeSplash, true, cb, sp.tex, icon.tex,
                        haveSnap ? snapCopy.tex : nil, nil);
            return outRT.tex;
        }

        // Mode::UnlockFlash
        float baseAlpha = 0.0f;
        float zoom = 1.0f;
        if (haveSnap) {
            if (flashForeground) {
                const float u = std::min(1.0f, std::max(0.0f, (t - 0.03f) / 0.25f));
                baseAlpha = 1.0f - (u * u * (3.0f - 2.0f * u));
            } else {
                const float u = std::min(1.0f, t / std::max(0.1f, dur));
                baseAlpha = 1.0f - (u * u * (3.0f - 2.0f * u));
                zoom = 1.0f + 0.035f * u;
            }
        }

        cb.misc[0] = float(W) / float(H);
        cb.misc[3] = zoom;
        cb.flags[3] = 0.0f;
        cb.extra[1] = baseAlpha;
        cb.extra[2] = flashForeground ? 0.0f : 1.0f;

        if (haveSnap && baseAlpha > 0.002f) {
            RunFullPass(dev, baseRT.tex, pipeSnapFade, true, cb, snapCopy.tex, nil, nil, nil);
        } else {
            ClearRT(dev, baseRT.tex);
        }

        ClearRT(dev, fxRT.tex);
        bool anyFx = false;

        // Glow from character/room silhouette.
        if (haveSil && silCopy.tex && flash.life > 0.0f) {
            const float u = t / flash.life;
            const float m = fx::magnitude(u);
            if (m > 0.004f && flash.tint && flash.tintCount > 0) {
                float c[3];
                fx::sampleKeys(flash.tint, flash.tintCount, u, c, nullptr);
                TransCB gcb = cb;
                const float gainMul = flashForeground ? 0.85f * m : 0.50f * m;
                gcb.tint[0] = c[0]; gcb.tint[1] = c[1]; gcb.tint[2] = c[2];
                gcb.tint[3] = flash.gain * m * gainMul;
                RunFullPass(dev, fxRT.tex, pipeGlow, false, gcb, silCopy.tex, nil, nil, nil);
                anyFx = true;
            }
        }

        // Spinning triangle particles bursting from silhouette.
        if (!flash.parts.empty() && flashTriTex) {
            std::vector<TransVertex> verts;
            std::vector<uint32_t> indices;
            int nk = 0;
            const fx::Key *tk = fx::TriKeys(nk);
            for (const auto &p : flash.parts) {
                if (t < 0.0f || t > p.life) continue;
                const float u2 = t / p.life;
                float c[3], a = 0.0f;
                fx::sampleKeys(tk, nk, u2, c, &a);
                const float sz = p.s0 * fx::sizeOverLife(u2);
                if (sz < 1.0f || a < 0.01f) continue;

                const float draw = a * flash.triAlpha;
                const float half = sz * 0.5f;
                const float cx = p.px * W, cy = p.py * H;
                const float cs = std::cos(p.rot), sn = std::sin(p.rot);
                const float u0 = p.tile * 0.5f, u1 = u0 + 0.5f;
                const uint32_t base = (uint32_t)verts.size();

                const float ox[4] = { -half,  half, half, -half };
                const float oy[4] = { -half, -half, half,  half };
                const float uu[4] = { u0, u1, u1, u0 };
                const float vv[4] = { 0, 0, 1, 1 };
                for (int k = 0; k < 4; k++) {
                    TransVertex v;
                    v.x = cx + ox[k] * cs - oy[k] * sn;
                    v.y = cy + ox[k] * sn + oy[k] * cs;
                    v.u = uu[k]; v.v = vv[k];
                    v.r = c[0] * 2.1f; v.g = c[1] * 2.1f; v.b = c[2] * 2.1f; v.a = draw;
                    verts.push_back(v);
                }
                const uint32_t qidx[6] = { 0, 1, 2, 0, 2, 3 };
                for (uint32_t qk : qidx) indices.push_back(base + qk);
            }
            if (!indices.empty()) {
                id<MTLBuffer> vb = [dev->dev newBufferWithBytes:verts.data()
                                                        length:verts.size() * sizeof(TransVertex)
                                                       options:MTLResourceStorageModeShared];
                id<MTLBuffer> ib = [dev->dev newBufferWithBytes:indices.data()
                                                        length:indices.size() * sizeof(uint32_t)
                                                       options:MTLResourceStorageModeShared];
                dev->EndEncoder();
                MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
                d.colorAttachments[0].texture = fxRT.tex;
                d.colorAttachments[0].loadAction = MTLLoadActionLoad;
                d.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLRenderCommandEncoder> e = [dev->Cmd() renderCommandEncoderWithDescriptor:d];
                [e setRenderPipelineState:pipeTri];
                [e setCullMode:MTLCullModeNone];
                [e setVertexBuffer:vb offset:0 atIndex:0];
                [e setVertexBytes:&cb length:sizeof(TransCB) atIndex:1];
                [e setFragmentTexture:flashTriTex atIndex:0];
                [e setFragmentSamplerState:clampSmp atIndex:0];
                [e drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                              indexCount:(NSUInteger)indices.size()
                               indexType:MTLIndexTypeUInt32
                             indexBuffer:ib
                       indexBufferOffset:0];
                [e endEncoding];
                anyFx = true;
            }
        }

        // Lightweight 2-level Metal bloom over fxRT.
        if (anyFx) {
            TransCB bcb = cb;
            bcb.texel[0] = 1.0f / float(W); bcb.texel[1] = 1.0f / float(H);
            bcb.params[0] = 0.70f; // threshold
            RunFullPass(dev, mip0.tex, pipeDownT, true, bcb, fxRT.tex, nil, nil, nil);

            bcb.texel[0] = 1.0f / float(mip0.w); bcb.texel[1] = 0.0f;
            RunFullPass(dev, mipTmp0.tex, pipeBlur, true, bcb, mip0.tex, nil, nil, nil);
            bcb.texel[0] = 0.0f; bcb.texel[1] = 1.0f / float(mip0.h);
            RunFullPass(dev, mip0.tex, pipeBlur, true, bcb, mipTmp0.tex, nil, nil, nil);

            bcb.texel[0] = 1.0f / float(mip0.w); bcb.texel[1] = 1.0f / float(mip0.h);
            RunFullPass(dev, mip1.tex, pipeDown, true, bcb, mip0.tex, nil, nil, nil);

            bcb.texel[0] = 1.0f / float(mip1.w); bcb.texel[1] = 0.0f;
            RunFullPass(dev, mipTmp1.tex, pipeBlur, true, bcb, mip1.tex, nil, nil, nil);
            bcb.texel[0] = 0.0f; bcb.texel[1] = 1.0f / float(mip1.h);
            RunFullPass(dev, mip1.tex, pipeBlur, true, bcb, mipTmp1.tex, nil, nil, nil);

            bcb.params[1] = 1.0f;
            RunFullPass(dev, mip0.tex, pipeUp, false, bcb, mip1.tex, nil, nil, nil);
            bcb.params[1] = 0.55f;
            RunFullPass(dev, fxRT.tex, pipeUp, false, bcb, mip0.tex, nil, nil, nil);
        }

        RunFullPass(dev, outRT.tex, pipeResolve, true, cb, baseRT.tex, fxRT.tex, nil, nil);
        return outRT.tex;
    }
};

}
