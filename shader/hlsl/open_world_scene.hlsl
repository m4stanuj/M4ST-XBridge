cbuffer SceneConstants : register(b0)
{
    float4x4 g_ViewProj;
    float4x4 g_PrevViewProj;
    float4   g_LightPos[8];
    float4   g_LightColor[8];
    float3   g_CameraPos;
    float    g_Time;
    float3   g_SunDir;
    float    g_MipBias;
    uint     g_UseDxrShadows;
    uint     g_UseSamplerFeedback;
    uint     g_NumTexSlices;
    uint     g_AluIterations;
};

cbuffer DrawInstanceCB : register(b1)
{
    uint g_InstanceStart;
};

struct VertexIn
{
    float3 pos    : POSITION;
    float3 normal : NORMAL;
    float2 uv     : TEXCOORD0;
};

struct VisibleInstance
{
    float3 cur_pos;
    float  scale_y;
    float3 prev_pos;
    uint   kind;
    float3 extents;
    uint   tex_slot;
};

StructuredBuffer<VisibleInstance> g_Visible : register(t0);
Texture2DArray<float4> g_Textures : register(t1);
Texture2D<float> g_DxrShadowMask : register(t2);
FeedbackTexture2DArray<SAMPLER_FEEDBACK_MIN_MIP> g_Feedback : register(u0);
SamplerState g_LinearWrap : register(s0);

struct VSOutput
{
    float4 pos       : SV_POSITION;
    float4 cur_clip  : TEXCOORD0;
    float4 prev_clip : TEXCOORD1;
    float3 world_pos : TEXCOORD2;
    float3 normal    : TEXCOORD3;
    float2 uv        : TEXCOORD4;
    nointerpolation uint tex_slot : TEXCOORD5;
    nointerpolation uint kind     : TEXCOORD6;
};

VSOutput VSMain(VertexIn vin, uint instance_id : SV_InstanceID)
{
    uint idx = g_InstanceStart + instance_id;
    VisibleInstance inst = g_Visible[idx];

    float3 local = vin.pos * float3(inst.extents.x * 2.0f, inst.scale_y, inst.extents.z * 2.0f);
    local.y += inst.scale_y * 0.5f;

    float3 cur_world = inst.cur_pos + local;
    float3 prev_world = inst.prev_pos + local;

    VSOutput o;
    o.cur_clip = mul(float4(cur_world, 1.0f), g_ViewProj);
    o.prev_clip = mul(float4(prev_world, 1.0f), g_PrevViewProj);
    o.pos = o.cur_clip;
    o.world_pos = cur_world;
    o.normal = vin.normal;
    o.uv = vin.uv * (inst.kind == 0u ? float2(2.0f, max(1.0f, inst.scale_y * 0.25f)) : float2(1.0f, 1.0f));
    o.tex_slot = inst.tex_slot % max(1u, g_NumTexSlices);
    o.kind = inst.kind;
    return o;
}

struct PSOutput
{
    float4 color  : SV_TARGET0;
    float2 motion : SV_TARGET1;
};

PSOutput PSMain(VSOutput input)
{
    PSOutput o;

    float3 tex_coord = float3(input.uv, (float)input.tex_slot);
    float4 albedo = g_Textures.SampleBias(g_LinearWrap, tex_coord, g_MipBias);

    // GPUOpen RDNA guide: stochastic discard when writing sampler feedback to avoid atomic UAV contention.
    if (g_UseSamplerFeedback != 0u)
    {
        uint2 ipos = uint2(input.pos.xy);
        if (((ipos.x ^ (ipos.y * 7u)) & 63u) == 0u)
        {
            g_Feedback.WriteSamplerFeedbackBias(g_Textures, g_LinearWrap, tex_coord, g_MipBias);
        }
    }

    float3 n = normalize(input.normal);
    float3 l = normalize(g_SunDir);
    float ndotl = saturate(dot(n, l));

    float shadow = 1.0f;
    if (g_UseDxrShadows != 0u)
    {
        shadow = g_DxrShadowMask.Load(int3(int2(input.pos.xy), 0));
    }

    float3 lit = albedo.rgb * (0.14f + 0.72f * ndotl * shadow);

    // Dynamic traffic/street point lights
    float3 v = normalize(g_CameraPos - input.world_pos);
    [loop]
    for (uint i = 0; i < 8; ++i)
    {
        float3 delta = g_LightPos[i].xyz - input.world_pos;
        float dist2 = max(dot(delta, delta), 1.0f);
        float atten = saturate(1.0f - dist2 / (g_LightPos[i].w * g_LightPos[i].w)) / (1.0f + 0.03f * dist2);
        float3 ld = normalize(delta);
        float3 h = normalize(ld + v);
        float spec = pow(saturate(dot(n, h)), 24.0f);
        lit += (albedo.rgb * saturate(dot(n, ld)) + spec * 0.45f) * g_LightColor[i].rgb * atten;
    }

    // Extra configurable material/BRDF ALU work
    float rough = 0.35f;
    [loop]
    for (uint k = 0; k < g_AluIterations; ++k)
    {
        float fk = (float)k * 0.17f + g_Time * 0.5f;
        rough = saturate(rough + 0.01f * sin(fk + input.world_pos.x * 0.1f));
        lit *= (0.998f + 0.002f * cos(fk + rough));
    }

    // Backward motion vector (prevUV - curUV) in UV space [0,1] for FSR 3.1.6 / FG.
    float2 cur_ndc = input.cur_clip.xy / max(abs(input.cur_clip.w), 1e-5f);
    float2 prev_ndc = input.prev_clip.xy / max(abs(input.prev_clip.w), 1e-5f);
    float2 cur_uv = cur_ndc * float2(0.5f, -0.5f) + 0.5f;
    float2 prev_uv = prev_ndc * float2(0.5f, -0.5f) + 0.5f;

    o.color = float4(saturate(lit), 1.0f);
    o.motion = prev_uv - cur_uv;
    return o;
}
