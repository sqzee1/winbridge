// d3d11_basic.hlsl - the shaders of tests/d3d11_basic.c (bytecode in d3d11_basic_shaders.h)
// SPDX-License-Identifier: LGPL-2.1-or-later
cbuffer colors : register(b0) { float4 color; };
float4 vs(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 ps(float4 pos : SV_Position) : SV_Target
{
    return pos.x < 8 ? color : float4(0, 1, 0, 1);
}
