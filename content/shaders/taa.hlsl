// taa.hlsl — resolve: lerp(current, history, weight) per Sugu Lee TAA tutorial.
// Current = point, history = linear at (uv - velocity). Sky = no history.

cbuffer TaaCB : register(b0)
{
	float4x4 gPrevViewProj;
	float4x4 gCurrViewProj;
	float4   gInvScreen_Blend_Reset; // xy = 1/size, z = historyWeight, w = reset (1 = passthrough)
	float4   gJitter_Debug_Scale;    // z = motionViz, w = vizScale
};

Texture2D    gCurrentColor : register(t0);
Texture2D    gHistoryColor : register(t1);
Texture2D    gWorldPos     : register(t2);
Texture2D    gMatExtra     : register(t3);
SamplerState gLinearClamp    : register(s0);
SamplerState gPointClamp     : register(s1);

struct VSOut
{
	float4 PosH : SV_POSITION;
	float2 TexC : TEXCOORD0;
};

VSOut VS_Taa(uint vid : SV_VertexID)
{
	VSOut o;
	float2 full = float2((vid << 1u) & 2u, vid & 2u);
	o.PosH = float4(full.x * 2.f - 1.f, -full.y * 2.f + 1.f, 0.f, 1.f);
	o.TexC = float2(full.x * 0.5f, full.y * 0.5f);
	return o;
}

float2 NdcToUv(float2 ndc)
{
	return ndc * float2(0.5, -0.5) + 0.5;
}

float2 ClipToUv(float4 clipPos)
{
	float2 ndc = clipPos.xy / max(abs(clipPos.w), 1e-5);
	return NdcToUv(ndc);
}

float3 NeighborhoodClamp(float2 uv, float3 historyRgb)
{
	float2 texel = gInvScreen_Blend_Reset.xy;
	float3 cmin = float3(1e10, 1e10, 1e10);
	float3 cmax = float3(-1e10, -1e10, -1e10);
	[unroll] for (int y = -1; y <= 1; ++y)
	{
		[unroll] for (int x = -1; x <= 1; ++x)
		{
			float3 n = gCurrentColor.SampleLevel(
				gPointClamp, uv + float2(x, y) * texel, 0).rgb;
			cmin = min(cmin, n);
			cmax = max(cmax, n);
		}
	}
	return clamp(historyRgb, cmin, cmax);
}

float3 EncodeMotion(float2 motionUv)
{
	const float s = gJitter_Debug_Scale.w;
	const float2 v = motionUv * s;
	const float mag = length(v);
	float3 c;
	c.r = saturate(v.x * 0.5 + 0.5);
	c.g = saturate(v.y * 0.5 + 0.5);
	c.b = saturate(mag * 0.4);
	// Lift: tiny camera pan must not read as flat gray.
	c.rgb = max(c.rgb, saturate(mag * 0.22));
	return c;
}

// Decode velocity packed in MatExtra.g/b as UNORM (see cube_gbuffer.hlsl).
float2 DecodePackedVelocity(float2 enc)
{
	// Inverse of cube_gbuffer: saturate(vel * 2 + 0.5) → about ±0.25 UV.
	return (enc - 0.5) * 0.5;
}

float2 ComputeScreenVelocity(float2 uv, float3 worldPos)
{
	if (dot(worldPos, worldPos) < 1e-4)
		return 0.0.xx;

	// Standard TAA camera motion: where this surface point was on the previous frame.
	// (Per-pixel worldPos history cancels to ~0 on terrain interior when only the camera moves.)
	return uv - ClipToUv(mul(float4(worldPos, 1.0), gPrevViewProj));
}

float4 PS_Taa(VSOut pin, float4 posSs : SV_POSITION) : SV_Target
{
	float2 uv = posSs.xy * gInvScreen_Blend_Reset.xy;

	float3 current = gCurrentColor.SampleLevel(gPointClamp, uv, 0).rgb;
	float3 worldPos = gWorldPos.SampleLevel(gPointClamp, uv, 0).xyz;
	float4 matX = gMatExtra.SampleLevel(gPointClamp, uv, 0);
	float2 velocity = ComputeScreenVelocity(uv, worldPos);
	// w≈1 in UNORM8 marks object-packed velocity in .gb (cannot use w≥1.5 on UNORM).
	if (matX.w > 0.99)
		velocity = DecodePackedVelocity(matX.gb);
	const bool motionViz = gJitter_Debug_Scale.z > 0.5;
	if (!motionViz && length(velocity) > 0.35)
		velocity = 0.0.xx;

	if (gJitter_Debug_Scale.z > 0.5)
		return float4(EncodeMotion(velocity), 1.0);

	if (gInvScreen_Blend_Reset.w > 0.5)
		return float4(current, 1.0);

	// Procedural sky — no temporal (prevents terrain ghosts on empty gbuffer).
	if (dot(worldPos, worldPos) < 1e-4)
		return float4(current, 1.0);

	float2 historyUv = saturate(uv - velocity);
	float3 history = gHistoryColor.SampleLevel(gLinearClamp, historyUv, 0).rgb;
	history = NeighborhoodClamp(uv, history);

	float w = saturate(gInvScreen_Blend_Reset.z);
	// mix(current, history, w) in spirit: (1-w)*current + w*history
	float3 color = lerp(current, history, w);
	return float4(color, 1.0);
}