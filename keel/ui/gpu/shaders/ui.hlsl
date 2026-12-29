// Keel UI compositing shader (docs/UI_DESIGN.md §4, docs/VISUAL_SYSTEM.md §2). One instanced quad
// per shape; coverage comes from analytic rectangle edges, a rounded-rectangle signed distance, an
// 8-bit mask the CPU rasterised, or a Gaussian-blurred rounded rectangle in closed form. Colours
// are premultiplied; the blend state is ONE / INV_SRC_ALPHA, and an emissive paint scales its
// alpha down so that its colour adds to what is below instead of covering it.

struct Instance {
    float4 rect;     // target pixels: x, y, width, height (the quad)
    float4 extra;    // per kind: atlas origin, corner radii, source rectangle, effect mapping
    float4 clip;     // target pixels: x, y, width, height
    float4 color;    // premultiplied
    float4 gradient; // linear: x0, y0, x1, y1; radial: cx, cy, radius, unused; pattern: origin x, y, period, angle
    float4 aux;      // pattern: second colour; soft shape: its rectangle (inset: the hole); effect: channel shift; backdrop: source origin, uv scale
    float4 params;   // per kind; w is the emission of every kind
    uint kind;       // 0 rect, 1 rounded rect, 2 coverage mask, 3 image, 4 layer, 5 rounded rect stroke,
                     // 6 soft rounded rect, 7 layer effect, 8 backdrop, 9 soft arc, 10 soft line
    uint paintKind;  // 0 solid, 1 linear, 2 radial, 3 + pattern kind
    uint ramp;       // gradient ramp row
    float opacity;
};

StructuredBuffer<Instance> instances : register(t0);
Texture2D<float> coverageAtlas : register(t1);
Texture2D<float4> imageAtlas : register(t2);
Texture2D<float4> ramps : register(t3);
Texture2D<float4> layerTexture : register(t4);
Texture2D<float4> effectTexture : register(t5);
SamplerState linearClamp : register(s0);
SamplerState linearBorder : register(s1); // transparent beyond the edge: a layer has nothing outside itself

cbuffer FrameConstants : register(b0) {
    float2 viewportSize;
    uint firstInstance;
    float imageAtlasSize;
    float rampRows;
    float3 padding;
};

// Every colour vision's transform in linear light (keel/ui/paint/color_vision.hpp), set once by the
// renderer. Vision v has seven rows from v * 7: the matrix for colours below its dividing plane, the
// matrix for those above it, and the plane's normal (zero for a single matrix).
cbuffer VisionConstants : register(b1) {
    float4 visionRows[28];
};

// Per-instance data rides on flat varyings so that the pixel shader reads no buffers.
struct VsOut {
    float4 position : SV_Position;
    float2 pixel : TEXCOORD0;
    nointerpolation float4 rect : TEXCOORD1;
    nointerpolation float4 extra : TEXCOORD2;
    nointerpolation float4 clip : TEXCOORD3;
    nointerpolation float4 color : TEXCOORD4;
    nointerpolation float4 gradient : TEXCOORD5;
    nointerpolation uint3 flags : TEXCOORD6; // kind, paintKind, ramp
    nointerpolation float opacity : TEXCOORD7;
    nointerpolation float4 aux : TEXCOORD8;
    nointerpolation float4 params : TEXCOORD9;
};

VsOut VsMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID) {
    const Instance inst = instances[firstInstance + instanceId];
    // Two triangles: 0-1-2 and 2-1-3 over the corners (0,0) (1,0) (0,1) (1,1).
    const uint corner = (vertexId == 1 || vertexId == 4) ? 1 : (vertexId == 2 || vertexId == 3) ? 2 : (vertexId == 5) ? 3 : 0;
    const float2 c = float2(corner & 1u, corner >> 1);
    // One pixel of slack around the rectangle so that anti-aliased edges are shaded.
    const float2 px = inst.rect.xy - 1.0 + c * (inst.rect.zw + 2.0);
    VsOut o;
    o.pixel = px;
    o.position = float4(px / viewportSize * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.rect = inst.rect;
    o.extra = inst.extra;
    o.clip = inst.clip;
    o.color = inst.color;
    o.gradient = inst.gradient;
    o.flags = uint3(inst.kind, inst.paintKind, inst.ramp);
    o.opacity = inst.opacity;
    o.aux = inst.aux;
    o.params = inst.params;
    return o;
}

// Area of the pixel square centred on p that lies inside r.
float rectCoverage(float2 p, float4 r) {
    const float2 lo = r.xy;
    const float2 hi = r.xy + r.zw;
    const float2 cov = clamp(min(p + 0.5, hi) - max(p - 0.5, lo), 0.0, 1.0);
    return cov.x * cov.y;
}

// Signed distance to the boundary of a rounded rectangle with per-corner radii (tl, tr, br, bl);
// negative inside. With `square`, a corner of zero radius keeps a square outside (a mitered
// stroke); otherwise it rounds off at the offset distance (a round join, and every fill).
float roundedDistance(float2 p, float4 r, float4 radii, bool square) {
    const float2 halfSize = r.zw * 0.5;
    const float2 q = p - (r.xy + halfSize);
    const float rad = (q.x < 0.0) ? ((q.y < 0.0) ? radii.x : radii.w) : ((q.y < 0.0) ? radii.y : radii.z);
    const float2 d2 = abs(q) - halfSize + rad;
    if (square && rad <= 0.0) {
        return max(d2.x, d2.y);
    }
    return length(max(d2, 0.0)) + min(max(d2.x, d2.y), 0.0) - rad;
}

float roundedCoverage(float2 p, float4 r, float4 radii) {
    return clamp(0.5 - roundedDistance(p, r, radii, false), 0.0, 1.0);
}

// A stroke `width` wide along the boundary of the rounded rectangle whose outer bounds are `outer`.
float ringCoverage(float2 p, float4 outer, float4 radii, float width, bool square) {
    const float half = width * 0.5;
    const float4 centre = float4(outer.xy + half, outer.zw - width);
    const float d = roundedDistance(p, centre, radii, square);
    return clamp(0.5 - (abs(d) - half), 0.0, 1.0);
}

// ---- soft shapes ---------------------------------------------------------------------------------

// The standard normal distribution function, through Abramowitz and Stegun's rational
// approximation 7.1.27 of the error function (absolute error below 5e-4).
float normalCdf(float x) {
    const float z = abs(x) * 0.70710678;
    float t = 1.0 + z * (0.278393 + z * (0.230389 + z * (0.000972 + z * 0.078108)));
    t *= t;
    t *= t;
    const float e = 1.0 - 1.0 / t;
    return 0.5 + 0.5 * (x < 0.0 ? -e : e);
}

// Where the horizontal line at height y crosses the rounded rectangle r with radii (tl, tr, br,
// bl): the x of its left and right edges, or an empty span (left above right) off the shape.
float2 rowSpan(float y, float4 r, float4 radii) {
    const float top = r.y;
    const float bottom = r.y + r.w;
    if (y <= top || y >= bottom) {
        return float2(1.0, -1.0);
    }
    float left = r.x;
    float right = r.x + r.z;
    const float upL = top + radii.x - y;
    const float downL = y - (bottom - radii.w);
    const float upR = top + radii.y - y;
    const float downR = y - (bottom - radii.z);
    if (upL > 0.0) {
        left = r.x + radii.x - sqrt(max(radii.x * radii.x - upL * upL, 0.0));
    } else if (downL > 0.0) {
        left = r.x + radii.w - sqrt(max(radii.w * radii.w - downL * downL, 0.0));
    }
    if (upR > 0.0) {
        right = r.x + r.z - radii.y + sqrt(max(radii.y * radii.y - upR * upR, 0.0));
    } else if (downR > 0.0) {
        right = r.x + r.z - radii.z + sqrt(max(radii.z * radii.z - downR * downR, 0.0));
    }
    return float2(left, right);
}

// The rounded rectangle r blurred by a Gaussian of `sigma` pixels, at p. A row of the shape is a
// segment, and a segment blurred along its own axis is exactly the difference of the distribution
// at its two ends; the rows are then summed over eight bands, each weighted by the Gaussian's exact
// mass over the band. Only the variation of a row's span inside one band (at the corners) is
// approximated, so straight edges are exact and corners are within a level or two of 8 bits.
float softCoverage(float2 p, float4 r, float4 radii, float sigma) {
    if (r.z <= 0.0 || r.w <= 0.0) {
        return 0.0;
    }
    if (sigma < 0.25) {
        return roundedCoverage(p, r, radii);
    }
    // Deep inside or far outside the answer is known without the integral.
    const float d = roundedDistance(p, r, radii, false);
    if (d < -3.0 * sigma) {
        return 1.0;
    }
    if (d > 3.0 * sigma) {
        return 0.0;
    }
    // Away from the corners the shape is a plain rectangle to the Gaussian, and a blurred rectangle
    // is the product of two differences of the distribution: exact, and four evaluations instead of
    // twenty-five. Only a point whose blur reaches a corner both across and down needs the bands.
    const float inv = 1.0 / sigma;
    const float reach = 3.0 * sigma;
    const float cornerTop = max(radii.x, radii.y);
    const float cornerBottom = max(radii.z, radii.w);
    const float cornerLeft = max(radii.x, radii.w);
    const float cornerRight = max(radii.y, radii.z);
    const bool clearRows = p.y - reach >= r.y + cornerTop && p.y + reach <= r.y + r.w - cornerBottom;
    const bool clearColumns = p.x - reach >= r.x + cornerLeft && p.x + reach <= r.x + r.z - cornerRight;
    if (clearRows || clearColumns) {
        const float across = normalCdf((p.x - r.x) * inv) - normalCdf((p.x - r.x - r.z) * inv);
        const float down = normalCdf((p.y - r.y) * inv) - normalCdf((p.y - r.y - r.w) * inv);
        return saturate(across * down);
    }
    const float lo = max(r.y, p.y - 3.0 * sigma);
    const float hi = min(r.y + r.w, p.y + 3.0 * sigma);
    if (hi <= lo) {
        return 0.0;
    }
    const float band = (hi - lo) / 8.0;
    float below = normalCdf((lo - p.y) * inv);
    float sum = 0.0;
    [unroll] for (int i = 0; i < 8; ++i) {
        const float above = normalCdf((lo + band * (i + 1) - p.y) * inv);
        const float2 span = rowSpan(lo + band * (i + 0.5), r, radii);
        if (span.y > span.x) {
            sum += (above - below) * (normalCdf((p.x - span.x) * inv) - normalCdf((p.x - span.y) * inv));
        }
        below = above;
    }
    return saturate(sum);
}

// The Gaussian's profile across a band `halfWidth` either side of a centre line, at signed distance
// v from it: exact for a straight band.
float bandProfile(float v, float halfWidth, float inv) {
    return normalCdf((v + halfWidth) * inv) - normalCdf((v - halfWidth) * inv);
}

// A straight stroke from seg.xy to seg.zw, blurred: a rotated rectangle, which the Gaussian blurs
// separably along and across its own axes, so the product is exact. Its ends extend `capExtension`
// beyond the endpoints (a square end half the width; a round one the area-equal π/4 of it).
float softLineCoverage(float2 p, float4 seg, float halfWidth, float capExtension, float sigma) {
    const float2 axis = seg.zw - seg.xy;
    const float len = length(axis);
    const float2 dir = len > 1.0e-4 ? axis / len : float2(1.0, 0.0);
    const float2 q = p - seg.xy;
    const float u = dot(q, dir);
    const float v = dot(q, float2(-dir.y, dir.x));
    const float inv = 1.0 / max(sigma, 0.25);
    return bandProfile(v, halfWidth, inv) * (normalCdf((u + capExtension) * inv) - normalCdf((u - len - capExtension) * inv));
}

// A stroke along the arc of radius arc.z about arc.xy, arc.w either side of it, from angles.x through
// angles.y radians, its ends extended by angles.z, blurred. Across the stroke the profile is the
// band's; along it the ends fall off over the arc length, exact while sigma is small against the
// radius.
float softArcCoverage(float2 p, float4 arc, float4 angles, float sigma) {
    const float2 d = p - arc.xy;
    const float r = length(d);
    const float inv = 1.0 / max(sigma, 0.25);
    const float halfSweep = 0.5 * abs(angles.y);
    if (halfSweep >= 3.1415926) {
        return bandProfile(r - arc.z, arc.w, inv); // a whole ring
    }
    const float middle = angles.x + 0.5 * angles.y;
    float delta = atan2(d.y, d.x) - middle;
    delta -= 6.2831853 * floor((delta + 3.1415927) / 6.2831853);
    const float along = delta * arc.z;
    const float half = halfSweep * arc.z + angles.z;
    return bandProfile(r - arc.z, arc.w, inv) * (normalCdf((along + half) * inv) - normalCdf((along - half) * inv));
}

// ---- patterns ------------------------------------------------------------------------------------

// A 32-bit integer hash of a lattice cell and a seed (a multiply-xorshift finaliser): the same bits
// on every GPU and in the tests' C++ copy (keel/ui/gpu/tests/effects_test.cpp).
uint hashCell(int2 c, uint seed) {
    uint h = asuint(c.x) * 0x8da6b343u ^ asuint(c.y) * 0xd8163841u ^ seed * 0xcb1ab31fu;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}

float cellRandom(int2 c, uint seed) { return (float)(hashCell(c, seed) >> 8) * (1.0 / 16777216.0); }

// The fraction of the interval [u - w/2, u + w/2] where frac(u) lies below `duty`: a square wave
// box-filtered over one pixel, so bands are anti-aliased at any angle and period.
float filteredBand(float u, float duty, float w) {
    const float a = u - 0.5 * w;
    const float b = u + 0.5 * w;
    const float fa = floor(a) * duty + min(frac(a), duty);
    const float fb = floor(b) * duty + min(frac(b), duty);
    return saturate((fb - fa) / w);
}

float valueNoise(float2 q, uint seed) {
    const float2 i = floor(q);
    float2 f = q - i;
    f = f * f * (3.0 - 2.0 * f);
    const int2 c = int2(i);
    const float a = cellRandom(c, seed);
    const float b = cellRandom(c + int2(1, 0), seed);
    const float d = cellRandom(c + int2(0, 1), seed);
    const float e = cellRandom(c + int2(1, 1), seed);
    return lerp(lerp(a, b, f.x), lerp(d, e, f.x), f.y);
}

// How much of the first colour a pattern puts at p (target pixels): 0..1.
float patternMix(uint kind, float2 p, float4 geometry, float weight, uint seed) {
    const float period = geometry.z;
    float s;
    float c;
    sincos(geometry.w, s, c);
    const float2 d = p - geometry.xy;
    // Pattern units: one lattice period per unit, x along the angle.
    const float2 q = float2(d.x * c + d.y * s, -d.x * s + d.y * c) / period;
    const float w = 1.0 / period; // one pixel, in pattern units
    if (kind == 0) { // stripes
        return filteredBand(q.y, weight, w);
    }
    if (kind == 1) { // grid
        const float thickness = weight;
        const float gx = filteredBand(q.x + 0.5 * thickness, thickness, w);
        const float gy = filteredBand(q.y + 0.5 * thickness, thickness, w);
        return 1.0 - (1.0 - gx) * (1.0 - gy);
    }
    if (kind == 2) { // dots
        const float2 f = frac(q + 0.5) - 0.5;
        const float radius = 0.5 * weight * period;
        return saturate(0.5 - (length(f) * period - radius));
    }
    if (kind == 3) { // checker: a band of half duty over two periods is one square per period
        const float bx = filteredBand(0.5 * q.x, 0.5, 0.5 * w);
        const float by = filteredBand(0.5 * q.y, 0.5, 0.5 * w);
        return bx * (1.0 - by) + (1.0 - bx) * by;
    }
    if (kind == 4) { // grain
        return cellRandom(int2(floor(q)), seed);
    }
    if (kind == 5) { // noise: four octaves of value noise, sharpened by the weight
        float v = 0.0;
        float amplitude = 0.5;
        float2 x = q;
        [unroll] for (int o = 0; o < 4; ++o) {
            v += amplitude * valueNoise(x, seed + (uint)o * 101u);
            x = x * 2.03 + 17.0;
            amplitude *= 0.5;
        }
        v /= 0.9375;
        const float soft = max(0.5 * (1.0 - weight), 0.5 * w);
        return smoothstep(0.5 - soft, 0.5 + soft, v);
    }
    if (kind == 6) { // cells: walls where the two nearest feature points are nearly equidistant
        const int2 base = int2(floor(q));
        float nearest = 8.0;
        float second = 8.0;
        [unroll] for (int y = -1; y <= 1; ++y) {
            [unroll] for (int x = -1; x <= 1; ++x) {
                const int2 cell = base + int2(x, y);
                const float2 feature = float2(cell) + float2(cellRandom(cell, seed), cellRandom(cell, seed ^ 0x5bd1e995u));
                const float dist = length(q - feature);
                if (dist < nearest) {
                    second = nearest;
                    nearest = dist;
                } else if (dist < second) {
                    second = dist;
                }
            }
        }
        const float wall = second - nearest; // 0 on a wall
        return 1.0 - smoothstep(weight * 0.5 - w, weight * 0.5 + w, wall);
    }
    // brushed: a random tone per fibre, drifting slowly along it
    const float row = floor(q.y);
    const float tone = cellRandom(int2(0, (int)row), seed);
    const float drift = valueNoise(float2(q.x * 0.035 + tone * 97.0, row), seed ^ 0x27d4eb2du);
    return saturate(0.65 * tone + 0.35 * drift);
}

// ---- colour vision -------------------------------------------------------------------------------

float decodeSrgb(float v) { return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4); }
float encodeSrgb(float v) { return v <= 0.0031308 ? v * 12.92 : 1.055 * pow(v, 1.0 / 2.4) - 0.055; }

// An sRGB colour as someone with colour vision v sees it: in linear light, by the matrix for the side
// of v's dividing plane the colour lies on, clipped to the display's gamut.
float3 seenWith(float3 rgb, uint v) {
    const float3 lin = float3(decodeSrgb(rgb.r), decodeSrgb(rgb.g), decodeSrgb(rgb.b));
    const uint row = v * 7u + (dot(visionRows[v * 7u + 6u].xyz, lin) < 0.0 ? 0u : 3u);
    const float3 seen = saturate(float3(dot(visionRows[row].xyz, lin), dot(visionRows[row + 1u].xyz, lin), dot(visionRows[row + 2u].xyz, lin)));
    return float3(encodeSrgb(seen.r), encodeSrgb(seen.g), encodeSrgb(seen.b));
}

// ---- compositing ---------------------------------------------------------------------------------

float4 PsMain(VsOut i) : SV_Target {
    const float2 p = i.pixel;
    const uint kind = i.flags.x;
    const uint paintKind = i.flags.y;
    float coverage = 0.0;
    float4 color = i.color;
    if (kind == 0) {
        coverage = rectCoverage(p, i.rect);
    } else if (kind == 1) {
        coverage = roundedCoverage(p, i.rect, i.extra);
    } else if (kind == 2) {
        const int2 local = int2(floor(p)) - int2(i.rect.xy);
        if (all(local >= 0) && all(local < int2(i.rect.zw))) {
            coverage = coverageAtlas.Load(int3(int2(i.extra.xy) + local, 0));
        }
    } else if (kind == 3) {
        coverage = rectCoverage(p, i.rect);
        const float2 uv = (i.extra.xy + (p - i.rect.xy) / i.rect.zw * i.extra.zw) / imageAtlasSize;
        color = imageAtlas.Sample(linearClamp, uv) * i.opacity;
    } else if (kind == 5) {
        coverage = ringCoverage(p, i.rect, i.extra, i.gradient.x, i.gradient.y < 0.5);
    } else if (kind == 6) {
        if (i.params.y > 0.5) {
            // Inset: inside the shape, shaded where the (shrunk, displaced) hole's blur does not reach.
            const float4 radii = min(max(i.extra - i.params.z, 0.0), 0.5 * min(i.aux.z, i.aux.w));
            coverage = roundedCoverage(p, i.rect, i.extra) * (1.0 - softCoverage(p, i.aux, max(radii, 0.0), i.params.x));
        } else {
            coverage = softCoverage(p, i.aux, i.extra, i.params.x);
        }
    } else if (kind == 9) {
        coverage = softArcCoverage(p, i.aux, i.extra, i.params.x);
    } else if (kind == 10) {
        coverage = softLineCoverage(p, i.aux, i.extra.x, i.extra.y, i.params.x);
    } else if (kind == 7) {
        coverage = rectCoverage(p, i.rect);
        const float2 local = p - i.rect.xy;
        const float2 texel = 1.0 / max(i.extra.zw, 1.0);
        const uint mode = (uint)(i.params.y + 0.5);
        if (mode == 2) {
            // Pixelate: each block shows the average of four samples of the content inside it.
            const float block = i.params.z;
            const float2 centre = (floor(local / block) + 0.5) * block;
            const float q = 0.25 * block;
            color = 0.25 * (layerTexture.Sample(linearBorder, (centre + float2(-q, -q)) * texel) +
                            layerTexture.Sample(linearBorder, (centre + float2(q, -q)) * texel) +
                            layerTexture.Sample(linearBorder, (centre + float2(-q, q)) * texel) +
                            layerTexture.Sample(linearBorder, (centre + float2(q, q)) * texel));
        } else if (mode == 3) {
            // Chromatic: red and blue taken from either side of the content along the split.
            const float4 r = layerTexture.Sample(linearBorder, (local + i.aux.xy) * texel);
            const float4 g = layerTexture.Sample(linearBorder, local * texel);
            const float4 b = layerTexture.Sample(linearBorder, (local - i.aux.xy) * texel);
            color = float4(r.r, g.g, b.b, max(max(r.a, g.a), b.a));
        } else if (mode == 4) {
            // Colour vision: each pixel of the content as someone with a dichromacy sees it. The
            // pixel is loaded, not sampled: a filtered sample at a layer's edge takes in a trace of
            // what lies beyond it.
            const float4 c = layerTexture.Load(int3(int2(floor(local)), 0));
            const float3 straight = c.a > 0.0 ? saturate(c.rgb / c.a) : float3(0.0, 0.0, 0.0);
            color = float4(seenWith(straight, (uint)(i.params.z + 0.5)) * c.a, c.a);
        } else {
            const float4 blurred = effectTexture.Sample(linearBorder, local * i.extra.xy);
            color = mode == 0 ? i.color * blurred.a : blurred;
        }
        color *= i.params.x * i.opacity;
        color.a = min(color.a, 1.0);
        color.rgb = min(color.rgb, 1.0);
    } else if (kind == 8) {
        coverage = roundedCoverage(p, i.rect, i.extra);
        const float4 blurred = effectTexture.Sample(linearClamp, (p - i.aux.xy) * i.aux.zw);
        const float luma = dot(blurred.rgb, float3(0.2126, 0.7152, 0.0722));
        const float3 toned = lerp(luma.xxx, blurred.rgb, i.params.x) * i.params.y;
        color = float4(clamp(toned, 0.0, blurred.a), blurred.a) * i.opacity;
    } else {
        coverage = rectCoverage(p, i.rect);
        const float2 uv = (i.extra.xy + (p - i.rect.xy)) / i.extra.zw;
        color = layerTexture.Sample(linearClamp, uv) * i.opacity;
    }
    if (kind < 3 || kind == 5 || kind == 6 || kind == 9 || kind == 10) {
        if (paintKind == 1) {
            const float2 d = i.gradient.zw - i.gradient.xy;
            const float t = dot(p - i.gradient.xy, d) / max(dot(d, d), 1.0e-6);
            color = ramps.Sample(linearClamp, float2(saturate(t), (i.flags.z + 0.5) / rampRows));
        } else if (paintKind == 2) {
            const float t = length(p - i.gradient.xy) / max(i.gradient.z, 1.0e-6);
            color = ramps.Sample(linearClamp, float2(saturate(t), (i.flags.z + 0.5) / rampRows));
        } else if (paintKind >= 3) {
            const float mix = patternMix(paintKind - 3, p, i.gradient, i.params.x, (uint)i.params.y);
            color = lerp(i.aux, i.color, mix);
        }
        color *= i.opacity;
    }
    coverage *= rectCoverage(p, i.clip);
    float4 result = color * coverage;
    // Emission: light adds to what is below instead of covering it.
    result.a *= 1.0 - i.params.w;
    return result;
}
