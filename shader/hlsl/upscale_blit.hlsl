cbuffer UpscaleConstants : register(b0)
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

Texture2D<float4> g_SourceTex : register(t0);
SamplerState g_LinearSampler : register(s0);

struct VSOutput
{
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOutput VSMain(uint vid : SV_VertexID)
{
    VSOutput o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.pos = float4(uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
    o.uv = uv;
    return o;
}

float4 PSMain(VSOutput input) : SV_TARGET
{
    float2 texel = float2(1.0f / max(1.0f, g_RenderWidth), 1.0f / max(1.0f, g_RenderHeight));
    float3 c  = g_SourceTex.SampleLevel(g_LinearSampler, input.uv, 0).rgb;
    float3 n  = g_SourceTex.SampleLevel(g_LinearSampler, input.uv + float2(0.0f, -texel.y), 0).rgb;
    float3 s  = g_SourceTex.SampleLevel(g_LinearSampler, input.uv + float2(0.0f,  texel.y), 0).rgb;
    float3 w  = g_SourceTex.SampleLevel(g_LinearSampler, input.uv + float2(-texel.x, 0.0f), 0).rgb;
    float3 e  = g_SourceTex.SampleLevel(g_LinearSampler, input.uv + float2( texel.x, 0.0f), 0).rgb;

    float3 avg_neighbors = 0.25f * (n + s + w + e);
    float3 sharpened = saturate(c + (c - avg_neighbors) * g_Sharpness);
    return float4(sharpened, 1.0f);
}
