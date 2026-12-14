cbuffer ComputeConstants : register(b0)
{
    float g_Time;
    uint g_ElementCount;
    uint g_Iterations;
    uint g_Reserved;
};

RWStructuredBuffer<float4> g_Buffer : register(u0);

[numthreads(64, 1, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= g_ElementCount)
        return;

    float4 v = float4(
        sin(g_Time + (float)tid.x * 0.001f),
        cos(g_Time * 0.7f + (float)tid.x * 0.002f),
        0.5f,
        1.0f
    );

    [loop]
    for (uint i = 0; i < g_Iterations; ++i)
    {
        float f = (float)i * 0.071f + g_Time;
        v.x = mad(v.y, sin(f), v.z * 0.999f);
        v.y = mad(v.z, cos(f), v.x * 0.999f);
        v.z = frac(abs(v.x + v.y)) + 0.1f;
    }

    // RDNA 2 wave reduction verification
    float wave_sum = WaveActiveSum(v.x);
    g_Buffer[tid.x] = float4(v.xyz, wave_sum * 0.001f);
}
