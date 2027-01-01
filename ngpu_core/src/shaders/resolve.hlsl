// skate1 - native D3D layer: Resolve (EDRAM render target -> texture).
// Full-screen triangle; the pixel shader loads the source surface at the
// destination pixel + offset and converts it to what the game's texture
// fetches expect:
//   mode 0: color * scale (a resolve converts the value to the destination
//           format, which is the host texture's)
//   mode 3: color * scale in memory order (x = blue, as D3D's A8R8G8B8 copies
//           lay it out; the game's fetches swizzle it back).
//   mode 4: dashnui mask (k_DXT3A_AS_1_1_1_1 copy of an 8_8_8_8 target in memory order): each component >= 0.5 -> 1, laid out as
//           the texture the guest reads back from memory (red = memory byte 2, green = 1, blue = 0, alpha = 3).
//   mode 5: depth .x of the texel (position * Scale) + Offset : a surface rendered at Scale x the guest size, read back at guest size
//   mode 6: color of the guest texel = mean of the Scale x Scale host texels of a surface rendered at Scale x the guest size (an MSAA resolve:
//           4 samples = 2x2 host texels), no multiplication.
//   mode 9, 10: as mode 6, times the float whose bits are in StencilIndex (exponent bias of the resolve); 10: memory order (x = blue).
//   mode 7: EDRAM bits of a 2_10_10_10_FLOAT target (7e3 components, 2-bit alpha) as an 8_8_8_8 target at the same tiles sees them.
//   mode 8: the opposite. Unreal Engine 3 accumulates its full-size distortion over the scene's tiles, without a clear, and goes on
//           with the scene afterwards.
//   mode 11: k_2_10_10_10 copy (kept in floats by the host) as its fetch reads it: quantized to 10/10/10/2 bits, TextureSign of each
//           component (StencilIndex = the fetch's 8 sign bits: 1 signed, 2 biased 2x-1; gamma is applied by the game's shader), times
//           Scale (exp_adjust).
//   mode 12: alpha of the texel in every component, times Scale (PM4 copy to a single 8-bit channel with red/blue swap: D3D's
//            copy of an A8R8G8B8 target into a D3DFMT_A8 texture, whose fetch reads 000X). 13: mode 6 on that alpha.
//   mode 1: depth packed as D24S8 (depth << 8 | stencil) in an 8_8_8_8
//           texture, as a depth resolve read through an 8_8_8_8 fetch sees
//           it (Skate tags objects in the stencil and reads the tag back).

struct PushConstants
{
    uint SourceIndex;
    uint Mode;
    float Scale;
    int OffsetX;
    int OffsetY;
    uint StencilIndex;
};

[[vk::push_constant]] ConstantBuffer<PushConstants> g_Push;
[[vk::binding(0, 0)]] Texture2D<float4> g_Textures[];
// The same heap, for stencil views.
[[vk::binding(0, 0)]] Texture2D<uint4> g_UintTextures[];

uint PackFloat7e3(float value)
{
    uint bits = asuint(clamp(value, 0.0, 31.875));
    uint biased = bits < 0x3E800000u ? ((bits & 0x7FFFFFu) | 0x800000u) >> min(125u - (bits >> 23), 24u) : bits + 0xC2000000u;
    return ((biased + 0x7FFFu + ((biased >> 16) & 1u)) >> 16) & 0x3FFu;
}

float UnpackFloat7e3(uint value)
{
    uint exponent = value >> 7, mantissa = value & 0x7F;
    // Below 0.25 the mantissa has no implicit bit.
    return exponent == 0 ? float(mantissa) / 512.0 : asfloat(((exponent + 124u) << 23) | (mantissa << 16));
}

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * 2.0 - 1.0, 0.0, 1.0);
}

float4 PSMain(float4 position : SV_Position) : SV_Target
{
    int2 p = int2(position.xy) + int2(g_Push.OffsetX, g_Push.OffsetY);
    if (g_Push.Mode == 5)
        p = int2(position.xy * g_Push.Scale) + int2(g_Push.OffsetX, g_Push.OffsetY);
    if (g_Push.Mode == 4)
    {
        // OffsetX/Y = size of the resolved image: the texels past it were never written by the copy (zero in memory).
        p = int2(position.xy);
        if (p.x >= g_Push.OffsetX || p.y >= g_Push.OffsetY)
            return float4(0, 0, 0, 0);
    }
    if (g_Push.Mode == 6 || g_Push.Mode == 9 || g_Push.Mode == 10 || g_Push.Mode == 13)
    {
        int n = int(g_Push.Scale + 0.5);
        int2 q = int2(position.xy) * n + int2(g_Push.OffsetX, g_Push.OffsetY);
        float4 sum = float4(0, 0, 0, 0);
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < n; ++i)
                sum += g_Textures[g_Push.SourceIndex].Load(int3(q + int2(i, j), 0));
        sum /= float(n * n);
        if (g_Push.Mode == 6)
            return sum;
        sum *= asfloat(g_Push.StencilIndex);
        return g_Push.Mode == 10 ? sum.bgra : g_Push.Mode == 13 ? sum.aaaa : sum;
    }
    float4 value = g_Textures[g_Push.SourceIndex].Load(int3(p, 0));
    if (g_Push.Mode == 11)
    {
        const float4 maximum = float4(1023.0, 1023.0, 1023.0, 3.0);
        const float4 raw = floor(saturate(value) * maximum + 0.5);
        float4 result = raw / maximum;
        // Alpha as the console's fetch gives it, truncated: the light pass compares 2 * 1/3 with 0x3F2AAAAA (material identifier).
        const uint alpha_bits[4] = {0x00000000, 0x3EAAAAAA, 0x3F2AAAAA, 0x3F800000};
        result.a = asfloat(alpha_bits[uint(raw.a)]);
        for (uint c = 0; c < 4; ++c)
        {
            const uint sign = (g_Push.StencilIndex >> (2 * c)) & 3;
            if (sign == 2)
                result[c] = result[c] * 2.0 - 1.0;
            else if (sign == 1)
            {
                const float half_range = c < 3 ? 511.0 : 1.0;
                const float signed_raw = raw[c] > half_range ? raw[c] - (maximum[c] + 1.0) : raw[c];
                result[c] = max(signed_raw, -half_range) / half_range;
            }
        }
        return result * g_Push.Scale;
    }
    if (g_Push.Mode == 5)
        return value;
    if (g_Push.Mode == 1)
    {
        uint stencil = g_UintTextures[g_Push.StencilIndex].Load(int3(p, 0)).x & 0xFF;
        // 16777215.5 rounds to 2^24 in 32-bit float: without the min, depth 1.0 packed as 0.
        uint packed = (min(uint(saturate(value.x) * 16777215.0 + 0.5), 0xFFFFFFu) << 8) | stencil;
        return float4(packed & 0xFF, (packed >> 8) & 0xFF, (packed >> 16) & 0xFF, packed >> 24) / 255.0;
    }
    if (g_Push.Mode == 4)
    {
        return float4(value.b >= 0.5, value.g >= 0.5, value.r >= 0.5, value.a >= 0.5);
    }
    if (g_Push.Mode == 12)
    {
        return value.aaaa * g_Push.Scale;
    }
    if (g_Push.Mode == 3)
    {
        return value.bgra * g_Push.Scale;
    }
    if (g_Push.Mode == 7)
    {
        uint bits = PackFloat7e3(value.r) | (PackFloat7e3(value.g) << 10) | (PackFloat7e3(value.b) << 20) |
                    (uint(saturate(value.a) * 3.0 + 0.5) << 30);
        return float4(bits & 0xFF, (bits >> 8) & 0xFF, (bits >> 16) & 0xFF, bits >> 24) / 255.0;
    }
    if (g_Push.Mode == 8)
    {
        uint4 bytes = uint4(value * 255.0 + 0.5);
        uint bits = bytes.r | (bytes.g << 8) | (bytes.b << 16) | (bytes.a << 24);
        return float4(UnpackFloat7e3(bits & 0x3FF), UnpackFloat7e3((bits >> 10) & 0x3FF), UnpackFloat7e3((bits >> 20) & 0x3FF),
                      float(bits >> 30) / 3.0);
    }
    return value * g_Push.Scale;
}

// Presentation: the front buffer packed as A2B10G10R10 (the presenter's
// guest output format) into an R32_UINT target, read back and copied as is.
uint PSPack(float4 position : SV_Position) : SV_Target
{
    int2 p = int2(position.xy) + int2(g_Push.OffsetX, g_Push.OffsetY);
    // The front buffer copy is in memory order (blue first).
    float4 value = saturate(g_Textures[g_Push.SourceIndex].Load(int3(p, 0))).bgra;
    if (g_Push.StencilIndex != 0)
    {
        // The game's display gamma ramp, 10 bits per channel (blue low, red high).
        uint3 index = uint3(value.rgb * 255.0 + 0.5);
        uint red = g_UintTextures[g_Push.StencilIndex].Load(int3(index.r, 0, 0)).x;
        uint green = g_UintTextures[g_Push.StencilIndex].Load(int3(index.g, 0, 0)).x;
        uint blue = g_UintTextures[g_Push.StencilIndex].Load(int3(index.b, 0, 0)).x;
        return ((red >> 20) & 1023) | (((green >> 10) & 1023) << 10) | ((blue & 1023) << 20) | (3u << 30);
    }
    uint3 rgb = uint3(value.rgb * 1023.0 + 0.5);
    return rgb.r | (rgb.g << 10) | (rgb.b << 20) | (3u << 30);
}
