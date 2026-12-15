cbuffer CullConstants : register(b0)
{
    float4 g_Planes[6];
    float3 g_CameraPos;
    float  g_Time;
    float  g_PrevTime;
    uint   g_InstanceCount;
    uint   g_IndexCountPerInstance;
    uint   g_EnableFrustumCull;
};

struct InstanceInput
{
    float3 base_pos;
    float  scale_y;
    float3 extents;
    uint   kind;       // 0=building, 1=vehicle, 2=pedestrian
    uint   tex_slot;
    float  speed;
    float  lane_phase;
    float  reserved;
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

struct IndirectDrawCmd
{
    uint start_instance; // Root constant 0 (b1)
    uint index_count;
    uint instance_count;
    uint start_index;
    int  base_vertex;
    uint start_instance_loc;
};

StructuredBuffer<InstanceInput> g_InstancesIn : register(t0);
RWStructuredBuffer<VisibleInstance> g_VisibleOut : register(u0);
RWStructuredBuffer<IndirectDrawCmd> g_CmdsOut : register(u1);
RWByteAddressBuffer g_CountOut : register(u2);

float3 compute_pos(InstanceInput inst, float t)
{
    float3 p = inst.base_pos;
    if (inst.kind == 1u)
    {
        // Traffic vehicles moving along X/Z city avenues
        float range = 240.0f;
        float offset = fmod(inst.lane_phase + t * inst.speed, range * 2.0f) - range;
        if ((inst.tex_slot & 1u) == 0u)
            p.x = offset;
        else
            p.z = offset;
    }
    else if (inst.kind == 2u)
    {
        // Crowd pedestrians walking sidewalk loops
        float ang = inst.lane_phase + t * inst.speed * 0.35f;
        p.x += cos(ang) * 4.5f;
        p.z += sin(ang) * 4.5f;
    }
    return p;
}

bool sphere_in_frustum(float3 center, float radius)
{
    [unroll]
    for (uint i = 0; i < 6; ++i)
    {
        float dist = dot(g_Planes[i].xyz, center) + g_Planes[i].w;
        if (dist < -radius)
            return false;
    }
    return true;
}

[numthreads(64, 1, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID)
{
    uint idx = tid.x;
    if (idx >= g_InstanceCount)
        return;

    InstanceInput inst = g_InstancesIn[idx];
    float3 cur_pos = compute_pos(inst, g_Time);
    float3 prev_pos = compute_pos(inst, g_PrevTime);

    float3 box_center = cur_pos + float3(0.0f, inst.scale_y * 0.5f, 0.0f);
    float radius = length(float3(inst.extents.x, inst.scale_y * 0.5f, inst.extents.z));

    if (g_EnableFrustumCull != 0u && !sphere_in_frustum(box_center, radius))
        return;

    uint slot = 0;
    g_CountOut.InterlockedAdd(0, 1u, slot);

    VisibleInstance vis;
    vis.cur_pos = cur_pos;
    vis.scale_y = inst.scale_y;
    vis.prev_pos = prev_pos;
    vis.kind = inst.kind;
    vis.extents = inst.extents;
    vis.tex_slot = inst.tex_slot;
    g_VisibleOut[slot] = vis;

    IndirectDrawCmd cmd;
    cmd.start_instance = slot;
    cmd.index_count = g_IndexCountPerInstance;
    cmd.instance_count = 1u;
    cmd.start_index = 0u;
    cmd.base_vertex = 0;
    cmd.start_instance_loc = slot;
    g_CmdsOut[slot] = cmd;
}
