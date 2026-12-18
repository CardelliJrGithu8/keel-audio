// Keel's offscreen passes for layer effects and backdrops (docs/VISUAL_SYSTEM.md §3): a 2x2 box
// reduction and one axis of a separable Gaussian, each drawn as one triangle over its target.
// Colours stay premultiplied, which is what makes averaging them correct; nothing blends.

Texture2D<float4> source : register(t0);
SamplerState sourceSampler : register(s0);

cbuffer PassConstants : register(b0) {
    float2 sourceSize;  // texels
    float2 direction;   // blur: one texel along the pass's axis, in uv
    uint taps;          // blur: pairs of taps on each side of the centre
    float centreWeight; // blur: the centre tap's weight
    float2 padding;
    float4 kernel[32];  // blur: x the weight of a pair of texels, y their weighted offset in texels
};

struct PassOut {
    float4 position : SV_Position;
};

PassOut VsFullscreen(uint vertexId : SV_VertexID) {
    // One triangle over the whole target: (-1, -1), (3, -1), (-1, 3).
    const float2 corner = float2((vertexId << 1) & 2, vertexId & 2);
    PassOut o;
    o.position = float4(corner * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

// A destination texel is the mean of the 2x2 source texels beneath it: one bilinear sample at the
// corner they share.
float4 PsDownsample(PassOut i) : SV_Target {
    return source.SampleLevel(sourceSampler, (i.position.xy * 2.0) / sourceSize, 0);
}

// One axis of the Gaussian. Two neighbouring taps of equal sign are one bilinear sample between
// them at their weighted offset, so a kernel of 2n + 1 texels costs n + 1 samples on each side.
float4 PsBlur(PassOut i) : SV_Target {
    const float2 uv = i.position.xy / sourceSize;
    float4 sum = source.SampleLevel(sourceSampler, uv, 0) * centreWeight;
    for (uint k = 0; k < taps; ++k) {
        const float2 offset = direction * kernel[k].y;
        sum += (source.SampleLevel(sourceSampler, uv + offset, 0) + source.SampleLevel(sourceSampler, uv - offset, 0)) * kernel[k].x;
    }
    return sum;
}
