// Simple solid cube → deferred G-buffer (TAA demo motion).

cbuffer CubeCB : register(b0)
{
	float4x4 gWorld;
	float4x4 gWorldInvTranspose;
	float4x4 gWorldViewProj;
	float4x4 gPrevWorldViewProj;

	float3   gEyePosW;
	float    gEmissive;   // Lab 4: излучение материала (0..1) → albedo.a = 1 - e
	float3   gAlbedo;
	float    gRoughness;
};

struct VSInput
{
	float3 PosL     : POSITION;
	float3 NormalL  : NORMAL;
	float2 Tex      : TEXCOORD0;
	float4 TangentL : TANGENT;
};

struct PSInput
{
	float4 PosH     : SV_POSITION;
	float3 PosW     : POSITION;
	float3 NormalW  : NORMAL;
	float2 TexC     : TEXCOORD0;
	float4 CurrClip : TEXCOORD1;
	float4 PrevClip : TEXCOORD2;
};

float2 NdcToUv(float2 ndc)
{
	return ndc * float2(0.5, -0.5) + 0.5;
}

float2 ClipToUv(float4 clipPos)
{
	float2 ndc = clipPos.xy / max(abs(clipPos.w), 1e-5);
	return NdcToUv(ndc);
}

struct GBufferOut
{
	float4 Albedo   : SV_Target0;
	float4 Normal   : SV_Target1;
	float4 Position : SV_Target2;
	float4 MatExtra : SV_Target3;
};

PSInput VS_Cube(VSInput vin)
{
	PSInput o;
	const float4 posL = float4(vin.PosL, 1.0);
	float4 posW = mul(posL, gWorld);
	o.PosW = posW.xyz;
	o.NormalW = normalize(mul(vin.NormalL, (float3x3)gWorldInvTranspose));
	o.CurrClip = mul(posL, gWorldViewProj);
	o.PrevClip = mul(posL, gPrevWorldViewProj);
	o.PosH = o.CurrClip;
	o.TexC = vin.Tex;
	return o;
}

float4 VS_CubeShadow(VSInput vin) : SV_POSITION
{
	return mul(float4(vin.PosL, 1.0), gWorldViewProj);
}

GBufferOut PS_Cube(PSInput pin)
{
	GBufferOut o;
	o.Albedo = float4(gAlbedo, 1.0 - saturate(gEmissive));
	o.Normal = float4(normalize(pin.NormalW), 0.0);
	o.Position = float4(pin.PosW, 1.0);
	// w=1 → packed velocity in .gb (UNORM-safe); lighting skips metallic/ao on these pixels.
	const float2 vel = ClipToUv(pin.CurrClip) - ClipToUv(pin.PrevClip);
	const float2 enc = saturate(vel * 2.0 + 0.5);
	o.MatExtra = float4(gRoughness, enc.x, enc.y, 1.0);
	return o;
}