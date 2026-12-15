cbuffer DxrConstants : register(b0)
{
    float4x4 g_InvViewProj;
    float3   g_SunDir;
    uint     g_Width;
    uint     g_Height;
    float    g_Bias;
    float2   g_Pad;
};

RaytracingAccelerationStructure g_TLAS : register(t0);
Texture2D<float> g_Depth : register(t1);
RWTexture2D<float> g_ShadowOut : register(u0);

[numthreads(8, 4, 1)] // Recommended 8x4 threadgroup for RDNA 2 RayQuery
void CSMain(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= g_Width || tid.y >= g_Height)
        return;

    float depth = g_Depth.Load(int3(tid.xy, 0));
    if (depth >= 0.9999f)
    {
        g_ShadowOut[tid.xy] = 1.0f;
        return;
    }

    float2 uv = (float2(tid.xy) + 0.5f) / float2((float)g_Width, (float)g_Height);
    float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    float4 world_h = mul(float4(ndc, depth, 1.0f), g_InvViewProj);
    float3 world_pos = world_h.xyz / max(world_h.w, 1e-5f);

    RayDesc ray;
    ray.Origin = world_pos + float3(0.0f, g_Bias, 0.0f);
    ray.Direction = normalize(g_SunDir);
    ray.TMin = 0.05f;
    ray.TMax = 350.0f;

    RayQuery<RAY_FLAG_CULL_NON_OPAQUE |
             RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES |
             RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;

    q.TraceRayInline(g_TLAS, RAY_FLAG_NONE, 0xFF, ray);
    q.Proceed();

    g_ShadowOut[tid.xy] = (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? 0.28f : 1.0f;
}
