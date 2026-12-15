cbuffer SriConstants : register(b0)
{
    uint g_RenderWidth;
    uint g_RenderHeight;
    uint g_TileWidth;
    uint g_TileHeight;
};

Texture2D<float4> g_PrevColor : register(t0);
Texture2D<float2> g_PrevMV : register(t1);
RWTexture2D<uint> g_SriOut : register(u0);

[numthreads(8, 8, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= g_TileWidth || tid.y >= g_TileHeight)
        return;

    uint2 base_px = tid.xy * 8u;
    float min_luma = 10.0f;
    float max_luma = 0.0f;
    float2 avg_mv = float2(0.0f, 0.0f);
    uint samples = 0u;

    // Sample 4x4 sparse grid inside the 8x8 RDNA 2 VRS tile.
    [unroll]
    for (uint dy = 0; dy < 8; dy += 2)
    {
        [unroll]
        for (uint dx = 0; dx < 8; dx += 2)
        {
            uint2 px = min(base_px + uint2(dx, dy), uint2(g_RenderWidth - 1u, g_RenderHeight - 1u));
            float3 c = g_PrevColor.Load(int3(px, 0)).rgb;
            float luma = dot(c, float3(0.299f, 0.587f, 0.114f));
            min_luma = min(min_luma, luma);
            max_luma = max(max_luma, luma);
            avg_mv += abs(g_PrevMV.Load(int3(px, 0)));
            ++samples;
        }
    }

    avg_mv /= max(1.0f, (float)samples);
    float contrast = max_luma - min_luma;
    float mv_px_x = avg_mv.x * (float)g_RenderWidth;
    float mv_px_y = avg_mv.y * (float)g_RenderHeight;
    float speed_px = length(float2(mv_px_x, mv_px_y));

    // RDNA 2 supported rates: 1x1=0, 1x2=1, 2x1=4, 2x2=5 (AdditionalShadingRatesSupported=FALSE).
    uint rate = 0u;
    if (contrast < 0.05f || speed_px > 4.5f)
    {
        rate = 5u; // 2x2
    }
    else if (contrast < 0.14f || speed_px > 1.8f)
    {
        rate = (mv_px_x >= mv_px_y) ? 4u : 1u; // 2x1 or 1x2
    }

    g_SriOut[tid.xy] = rate;
}
