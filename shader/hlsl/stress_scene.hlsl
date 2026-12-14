cbuffer DrawConstants : register(b0)
{
    float g_Time;
    uint g_DrawIndex;
    uint g_TotalDraws;
    uint g_AluIterations;
    float g_RenderWidth;
    float g_RenderHeight;
    float g_Sharpness;
    float g_Reserved;
};

struct VSOutput
{
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
    float3 col : COLOR0;
};

VSOutput VSMain(uint vid : SV_VertexID)
{
    VSOutput o;
    // Generate a 2-triangle quad per draw call arranged in a deterministic grid.
    uint grid = max(1u, (uint)ceil(sqrt((float)g_TotalDraws)));
    uint gx = g_DrawIndex % grid;
    uint gy = g_DrawIndex / grid;

    static const float2 corners[6] = {
        float2(0.0f, 0.0f),
        float2(1.0f, 0.0f),
        float2(0.0f, 1.0f),
        float2(0.0f, 1.0f),
        float2(1.0f, 0.0f),
        float2(1.0f, 1.0f)
    };

    float2 c = corners[vid % 6];
    float cellSize = 2.0f / (float)grid;
    float wave = 0.08f * sin(g_Time * 2.0f + (float)gx * 0.35f + (float)gy * 0.25f);
    float2 ndc;
    ndc.x = -1.0f + ((float)gx + c.x * 1.15f) * cellSize;
    ndc.y =  1.0f - ((float)gy + c.y * 1.15f) * cellSize + wave;

    o.pos = float4(ndc, 0.25f + 0.5f * ((float)(g_DrawIndex % 17) / 16.0f), 1.0f);
    o.uv = c;
    o.col = float3(
        0.3f + 0.7f * ((float)gx / (float)grid),
        0.3f + 0.7f * ((float)gy / (float)grid),
        0.5f + 0.5f * sin(g_Time + (float)g_DrawIndex * 0.1f)
    );
    return o;
}

float4 PSMain(VSOutput input) : SV_TARGET
{
    // Configurable ALU + trig + FMA lighting loop to stress RDNA2 shader cores deterministically.
    float3 n = normalize(float3(input.uv * 2.0f - 1.0f, 0.75f));
    float3 l = normalize(float3(cos(g_Time), sin(g_Time * 0.7f), 0.8f));
    float3 accum = input.col * 0.15f;

    [loop]
    for (uint i = 0; i < g_AluIterations; ++i)
    {
        float fi = (float)i * 0.137f + g_Time * 0.25f;
        float3 h = normalize(l + float3(sin(fi + input.uv.x * 3.1f), cos(fi + input.uv.y * 3.1f), 1.0f));
        float ndotl = saturate(dot(n, l));
        float ndoth = saturate(dot(n, h));
        float spec = pow(ndoth, 16.0f);
        accum += (input.col * ndotl + spec * 0.35f) * (1.0f / max(1.0f, (float)g_AluIterations));
        n = normalize(n + float3(0.02f * sin(fi), 0.02f * cos(fi), 0.01f));
    }

    return float4(saturate(accum), 1.0f);
}
