// deferred_lighting.hlsl — Lab 8: deferred PBR (Cook-Torrance GGX / Beckmann + IBL)
// Lab 4 (RT тени): видимость источника из t9 (rt_shadows.hlsl) умножает ТОЛЬКО
// прямой свет выбранного источника; IBL (окружение) и прочие огни — независимы.

Texture2D    gBufAlbedo   : register(t0);
Texture2D    gBufNormal   : register(t1);
Texture2D    gBufPosition : register(t2);
Texture2D    gBufMatExtra : register(t3);

static const uint kLightTypeDirectional = 0;
static const uint kLightTypePoint = 1;
static const uint kLightTypeSpot = 2;
static const float kPi = 3.14159265;

struct GpuLight
{
	float3 Position;
	uint   Type;
	float3 Direction;
	float  Range;
	float3 Color;
	float  Intensity;
	float  SpotInnerCos;
	float  SpotOuterCos;
	float2 Padding;
};

StructuredBuffer<GpuLight> gLights : register(t4);
Texture2DArray<float> gShadowMap : register(t5);
TextureCube gIrradianceMap : register(t6);
TextureCube gPrefilteredEnvMap : register(t7);
Texture2D   gIntegrationMap : register(t8);

cbuffer LightingCB : register(b0)
{
	float4 gEyeWorld;
	float4 gDirLightDirection;
	float4 gDirColorIntensity;
	uint   gNumLights;
	float  gMaxEnvMipLevel;
	float  gHasIblEnv;
	float  gUseBeckmann;
	float3 gCamRightW;
	float  gTanHalfFovY;
	float3 gCamUpW;
	float  gAspect;
	float3 gCamForwardW;
	float  gAtmEnabled;
	float  gAtmRayleigh;
	float  gAtmMie;
	float  gAtmMieG;
	float  gAtmAerial;
};

cbuffer ShadowLightingCB : register(b1)
{
	float4x4 gLightViewProj[3];
	float4x4 gViewMatrix;
	float4   gCascadeSplits;
	float    gCameraNear;
	float    gShadowBias;
	float2   gShadowMapInvSize;
};

// Lab 4 — мягкие RT тени
Texture2D<float2> gRtShadow : register(t9); // x = видимость [0..1], y = радиус фильтра (px)

cbuffer RtLightingCB : register(b2)
{
	float4 gRtShadowParams;     // x = режим (0 нет, 1 CSM, 2 RT hard, 3 RT soft), y = debug view, z = тип света (0 sun, 1 sphere)
	float4 gSpherePosRadius;    // xyz = позиция сферического света, w = радиус
	float4 gSphereColorRange;   // rgb = цвет·интенсивность, w = range
};

SamplerState gPointClamp : register(s0);
SamplerComparisonState gShadowSampler : register(s1);
SamplerState gIblSampler : register(s2);

struct VSQuadOut
{
	float4 PosH : SV_POSITION;
	float2 TexC : TEXCOORD0;
};

VSQuadOut VS_Light(uint vid : SV_VertexID)
{
	VSQuadOut o;
	float2 full = float2((vid << 1u) & 2u, vid & 2u);
	o.PosH = float4(full.x * 2.f - 1.f, -full.y * 2.f + 1.f, 0.f, 1.f);
	o.TexC = float2(full.x * 0.5f, full.y * 0.5f);
	return o;
}

float3 ReinhardToneMap(float3 x)
{
	return x / (float3(1.f, 1.f, 1.f) + x);
}

float GetViewDepth(float3 worldPos)
{
	float4 v = mul(float4(worldPos, 1.0f), gViewMatrix);
	return max(v.z, 0.0f);
}

uint SelectCascade(float viewDepth)
{
	uint cascade = 2u;
	if (viewDepth < gCascadeSplits.x)
		cascade = 0u;
	else if (viewDepth < gCascadeSplits.y)
		cascade = 1u;
	else if (viewDepth < gCascadeSplits.z)
		cascade = 2u;
	return cascade;
}

float SampleShadowPcf(uint cascade, float3 worldPos)
{
	float4 posL = mul(float4(worldPos, 1.0f), gLightViewProj[cascade]);
	float3 proj = posL.xyz / max(abs(posL.w), 1e-5f);
	float2 uv = proj.xy * 0.5f + 0.5f;
	uv.y = 1.0f - uv.y;

	float depth = saturate(proj.z);
	float shadow = 1.0f;

	if (!any(uv < 0.0f) && !any(uv > 1.0f))
	{
		shadow = 0.0f;
		[unroll]
		for (int y = -1; y <= 1; ++y)
		{
			[unroll]
			for (int x = -1; x <= 1; ++x)
			{
				float2 offset = float2(x, y) * gShadowMapInvSize;
				shadow += gShadowMap.SampleCmpLevelZero(
					gShadowSampler,
					float3(uv + offset, (float)cascade),
					depth - gShadowBias);
			}
		}
		shadow /= 9.0f;
	}
	return shadow;
}

float CalcDirectionalShadow(float3 worldPos)
{
	float result = 1.0f;
	if (dot(worldPos, worldPos) >= 1e-4f)
	{
		const float viewDepth = GetViewDepth(worldPos);
		uint cascade = SelectCascade(viewDepth);
		float s = SampleShadowPcf(cascade, worldPos);

		if (cascade > 0u)
		{
			float blendEnd;
			float blendRange;
			if (cascade == 1u)
			{
				blendEnd = gCascadeSplits.x;
				blendRange = max(blendEnd - gCameraNear, 1e-3f);
			}
			else
			{
				blendEnd = gCascadeSplits.y;
				blendRange = max(blendEnd - gCascadeSplits.x, 1e-3f);
			}
			const float t = saturate((viewDepth - (blendEnd - blendRange * 0.15f)) / (blendRange * 0.15f));
			const float sPrev = SampleShadowPcf(cascade - 1u, worldPos);
			s = lerp(sPrev, s, t);
		}
		result = s;
	}
	return result;
}

float DistributionGGX(float3 N, float3 H, float roughness)
{
	float a = roughness * roughness;
	float a2 = a * a;
	float NdotH = saturate(dot(N, H));
	float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
	return a2 / max(kPi * denom * denom, 1e-4);
}

float GeometrySchlickGGX(float NdotX, float roughness)
{
	float r = roughness + 1.0;
	float k = (r * r) / 8.0;
	return NdotX / max(NdotX * (1.0 - k) + k, 1e-4);
}

float GeometrySmith(float3 N, float3 V, float3 L, float roughness)
{
	float gv = GeometrySchlickGGX(saturate(dot(N, V)), roughness);
	float gl = GeometrySchlickGGX(saturate(dot(N, L)), roughness);
	return gv * gl;
}

float DistributionBeckmann(float3 N, float3 H, float roughness)
{
	float a = roughness * roughness;
	float a2 = a * a;
	float NdotH = saturate(dot(N, H));
	float NdotH2 = NdotH * NdotH;
	float result = 0.0;
	if (NdotH2 >= 1e-4)
	{
		float tan2 = (1.0 - NdotH2) / NdotH2;
		float expTerm = exp(-tan2 / max(a2, 1e-4));
		result = expTerm / max(kPi * a2 * NdotH2 * NdotH2, 1e-4);
	}
	return result;
}

float GeometrySchlickBeckmann(float NdotX, float roughness)
{
	float k = roughness * sqrt(2.0 / kPi);
	return NdotX / max(NdotX * (1.0 - k) + k, 1e-4);
}

float GeometrySmithBeckmann(float3 N, float3 V, float3 L, float roughness)
{
	float gv = GeometrySchlickBeckmann(saturate(dot(N, V)), roughness);
	float gl = GeometrySchlickBeckmann(saturate(dot(N, L)), roughness);
	return gv * gl;
}

float3 FresnelSchlick(float cosTheta, float3 F0)
{
	return F0 + (1.0 - F0) * pow(1.0 - cosTheta, 5.0);
}

float3 FresnelSchlickRoughness(float cosTheta, float3 F0, float roughness)
{
	float3 oneMinusRoughness = float3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness);
	return F0 + (max(oneMinusRoughness, F0) - F0) * pow(1.0 - cosTheta, 5.0);
}

// PBR attenuation: inverse-square (+1 avoids singularity) with smooth range cutoff
float PbrLightAttenuation(float dist, float range)
{
	float distAtt = 1.0 / (dist * dist + 1.0);
	float rangeAtt = saturate(1.0 - pow(dist / max(range, 1e-4), 4.0));
	rangeAtt *= rangeAtt;
	return distAtt * rangeAtt;
}

// Cook-Torrance BRDF (metallic workflow)
float3 EvaluatePBR(
	float3 N,
	float3 V,
	float3 L,
	float3 albedo,
	float roughness,
	float metallic,
	float3 radiance,
	float atten)
{
	float NdotL = saturate(dot(N, L));
	float3 result = float3(0, 0, 0);
	if (NdotL > 0.0)
	{
		float3 H = normalize(V + L);
		float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);

		const bool useBeckmann = gUseBeckmann > 0.5;
		float NDF = useBeckmann
			? DistributionBeckmann(N, H, roughness)
			: DistributionGGX(N, H, roughness);
		float G = useBeckmann
			? GeometrySmithBeckmann(N, V, L, roughness)
			: GeometrySmith(N, V, L, roughness);
		float3 F = FresnelSchlick(saturate(dot(H, V)), F0);

		float3 numerator = NDF * G * F;
		float denom = max(4.0 * saturate(dot(N, V)) * NdotL, 1e-4);
		float3 specular = numerator / denom;

		float3 kS = F;
		float3 kD = (1.0 - kS) * (1.0 - metallic);
		float3 diffuse = kD * albedo / kPi;

		result = (diffuse + specular) * radiance * NdotL * atten;
	}
	return result;
}

// Split-sum IBL (irradiance + prefiltered env + BRDF LUT from Stuff/)
float3 EvaluateIBL(
	float3 N,
	float3 V,
	float3 albedo,
	float roughness,
	float metallic,
	float ao)
{
	float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);
	float NdotV = saturate(dot(N, V));
	float3 kS = FresnelSchlickRoughness(NdotV, F0, roughness);
	float3 kD = (1.0 - kS) * (1.0 - metallic);

	float3 irradiance = gIrradianceMap.Sample(gIblSampler, N).rgb;
	float3 diffuse = irradiance * albedo;

	float3 R = reflect(-V, N);
	float lod = roughness * gMaxEnvMipLevel;
	float3 prefiltered = gPrefilteredEnvMap.SampleLevel(gIblSampler, R, lod).rgb;
	float2 brdf = gIntegrationMap.Sample(gIblSampler, float2(NdotV, roughness)).rg;
	float3 specular = prefiltered * (F0 * brdf.x + brdf.y);

	return (kD * diffuse + specular) * ao;
}

float3 CameraRayDirection(float2 uv)
{
	float2 ndc = float2(uv.x * 2.f - 1.f, 1.f - uv.y * 2.f);
	return normalize(
		gCamForwardW
		+ gCamRightW * (ndc.x * gTanHalfFovY * gAspect)
		+ gCamUpW * (ndc.y * gTanHalfFovY));
}

float3 SunDirectionW()
{
	float dLen2 = dot(gDirLightDirection.xyz, gDirLightDirection.xyz);
	if (dLen2 > 1e-8)
		return normalize(-gDirLightDirection.xyz);
	return float3(0.0, 1.0, 0.0);
}

// Preetham relative optical mass (зенитный угол → удлинение оптического пути).
float RelativeOpticalMass(float cosZenith)
{
	float c = saturate(cosZenith);
	float zenithDeg = degrees(acos(c));
	return 1.0 / (c + 0.15 * pow(max(93.885 - zenithDeg, 1e-3), -1.253));
}

// Фаза Рэлея (молекулы воздуха).
float RayleighPhase(float cosTheta)
{
	return (3.0 / (16.0 * kPi)) * (1.0 + cosTheta * cosTheta);
}

// Фаза Ми ≈ Хеньи–Гринстейн (аэрозоли); g ∈ (0,1) — вперёд.
float MiePhaseHG(float cosTheta, float g)
{
	float g2 = g * g;
	float num = (1.0 - g2) * (1.0 + cosTheta * cosTheta);
	float den = (2.0 + g2) * pow(max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4), 1.5);
	return (3.0 / (8.0 * kPi)) * (num / den);
}

// Коэффициенты рассеяния (1/м): Рэлей ∝ λ^-4, Ми почти серый.
void AtmosphereBetas(out float3 betaR, out float3 betaM)
{
	// Физические σR для RGB (~680/550/440 нм), слегка усилены под масштаб сцены.
	const float3 kBetaR0 = float3(5.8e-6, 13.5e-6, 33.1e-6) * 10.0;
	const float3 kBetaM0 = float3(2.0e-5, 2.0e-5, 2.0e-5) * 10.0;
	betaR = kBetaR0 * max(gAtmRayleigh, 0.0);
	betaM = kBetaM0 * max(gAtmMie, 0.0);
}

// Экстинкция солнечного света: полный β·s_zenith с demo-scale даёт почти 0 → чёрный кадр.
float3 SunExtinction(float3 betaR, float3 betaM, float3 sunDir)
{
	float sunMass = RelativeOpticalMass(sunDir.y);
	const float kZenithR = 8400.0;
	const float kZenithM = 1250.0;
	// Мягче физического пути: сохраняем красноватый закат, не гасим сцену.
	const float kSunOdScale = 0.18;
	float3 od = (betaR * (sunMass * kZenithR) + betaM * (sunMass * kZenithM)) * kSunOdScale;
	float3 sunFex = exp(-od);
	return max(sunFex, float3(0.12, 0.10, 0.08));
}

// Ми: смесь HG (гало у солнца) и изотропной фазы (серая дымка по всему небу).
float MiePhaseHaze(float cosTheta, float g)
{
	float hg = MiePhaseHG(cosTheta, saturate(g));
	float iso = 1.0 / (4.0 * kPi);
	return lerp(iso, hg, 0.65);
}

// Хоффман–Притам: однократное рассеяние, плотность ≈ const у поверхности.
// L = L0 * Fex + Lin, Fex = exp(-(βR+βM)·s)
void HoffmanScatter(
	float3 viewDir,
	float3 sunDir,
	float distanceM,
	float3 surfaceLin,
	out float3 outColor,
	out float3 outExtinction)
{
	float3 betaR, betaM;
	AtmosphereBetas(betaR, betaM);
	float3 betaE = betaR + betaM + 1e-6;

	float cosTheta = dot(viewDir, sunDir);
	float phaseR = RayleighPhase(cosTheta);
	float phaseM = MiePhaseHaze(cosTheta, gAtmMieG);

	float3 Fex = exp(-betaE * max(distanceM, 0.0));
	float3 Esun = gDirColorIntensity.xyz * gDirColorIntensity.w * SunExtinction(betaR, betaM, sunDir);

	float3 Lin = ((betaR * phaseR + betaM * phaseM) / betaE) * Esun * (1.0 - Fex);
	outExtinction = Fex;
	outColor = surfaceLin * Fex + Lin;
}

float3 SampleSimpleSky(float3 dirW, float3 sunDir)
{
	const float elev = dirW.y;
	const float3 zenith = float3(0.20, 0.42, 0.82);
	const float3 horizon = float3(0.72, 0.80, 0.92);
	const float3 ground = float3(0.10, 0.09, 0.08);
	float3 sky = (elev >= 0.0)
		? lerp(horizon, zenith, pow(saturate(elev), 0.35))
		: lerp(horizon, ground, pow(saturate(-elev), 0.55));

	float sunDot = saturate(dot(dirW, sunDir));
	sky += pow(sunDot, 256.0) * float3(1.4, 1.15, 0.75);
	sky += pow(sunDot, 6.0) * float3(0.45, 0.28, 0.12);
	return sky;
}

float3 SampleAtmosphereSky(float3 dirW, float3 sunDir)
{
	float3 betaR, betaM;
	AtmosphereBetas(betaR, betaM);

	float mass = RelativeOpticalMass(dirW.y);
	const float kZenithR = 8400.0;
	const float kZenithM = 1250.0;
	float sR = mass * kZenithR;
	float sM = mass * kZenithM;

	float cosTheta = dot(dirW, sunDir);
	float phaseR = RayleighPhase(cosTheta);
	float phaseM = MiePhaseHaze(cosTheta, gAtmMieG);

	float3 Esun = gDirColorIntensity.xyz * gDirColorIntensity.w * SunExtinction(betaR, betaM, sunDir);

	// Разные оптические пути для Рэлея и Ми (внутренняя «сфера» Ми).
	float3 FexR = exp(-betaR * sR);
	float3 FexM = exp(-betaM * sM);
	float3 sky = Esun * (phaseR * (1.0 - FexR) + phaseM * (1.0 - FexM));

	// Диск / гало солнца — яркая область в мировом направлении на солнце.
	float sunDot = saturate(dot(dirW, sunDir));
	sky += pow(sunDot, 512.0) * Esun * 4.0;
	sky += pow(sunDot, 16.0) * Esun * 0.45;

	if (dirW.y < 0.0)
	{
		float3 ground = float3(0.08, 0.07, 0.06);
		float3 dummyExt;
		HoffmanScatter(dirW, sunDir, 1200.0, ground, sky, dummyExt);
	}
	return max(sky, 0.0);
}

float3 SampleEnvironmentBackground(float2 uv)
{
	float3 dirW = CameraRayDirection(uv);
	float3 sunDir = SunDirectionW();
	if (gAtmEnabled > 0.5)
		return SampleAtmosphereSky(dirW, sunDir);
	return SampleSimpleSky(dirW, sunDir);
}

float4 PS_Light(VSQuadOut pin, float4 posSs : SV_Position) : SV_Target
{
	uint w, h, levels;
	gBufAlbedo.GetDimensions(0, w, h, levels);
	float2 dims = float2(max(w, 1u), max(h, 1u));
	float2 uv = posSs.xy / dims;

	float4 albedoS = gBufAlbedo.Sample(gPointClamp, uv);
	float3 albedo = albedoS.rgb;

	float4 nS = gBufNormal.Sample(gPointClamp, uv);
	float nLen2 = dot(nS.xyz, nS.xyz);

	float4 pS = gBufPosition.Sample(gPointClamp, uv);
	float3 pw = pS.xyz;

	if (nLen2 < 1e-6f || dot(pw, pw) < 1e-4f)
		return float4(ReinhardToneMap(SampleEnvironmentBackground(uv)), 1.f);

	float3 N = nS.xyz * rsqrt(nLen2);

	float4 mx = gBufMatExtra.Sample(gPointClamp, uv);
	float roughness = max(mx.r, 0.04);
	const bool packedVel = mx.w > 0.99;
	float metallic = packedVel ? 0.0 : saturate(mx.g);
	float ao = packedVel ? 1.0 : saturate(mx.b);

	float3 eye = gEyeWorld.xyz;
	float3 vw = eye - pw;
	float vLen2 = dot(vw, vw);
	float3 V = vLen2 > 1e-10f ? vw * rsqrt(vLen2) : float3(0.f, 0.f, -1.f);

	float3 Lo = float3(0, 0, 0);

	// Lab 4: видимость основного источника (нет / CSM / RT hard / RT soft).
	const int shadowMode = (int)(gRtShadowParams.x + 0.5);
	const bool sphereLight = gRtShadowParams.z > 0.5;
	float2 rtVis = gRtShadow.Load(int3(int2(posSs.xy), 0));
	float visibility = 1.0;
	if (shadowMode == 1 && !sphereLight)
		visibility = CalcDirectionalShadow(pw);
	else if (shadowMode >= 2)
		visibility = saturate(rtVis.x);

	const int debugView = (int)(gRtShadowParams.y + 0.5);
	if (debugView == 1)
		return float4(visibility.xxx, 1.0); // маска видимости источника
	if (debugView == 2)
	{
		// радиус фильтра (px): синий 0 → зелёный → красный = макс.
		float r = saturate(rtVis.y / 32.0);
		float3 heat = r < 0.5 ? lerp(float3(0.05, 0.1, 0.6), float3(0.1, 0.9, 0.2), r * 2.0)
							  : lerp(float3(0.1, 0.9, 0.2), float3(1.0, 0.15, 0.05), (r - 0.5) * 2.0);
		return float4(heat * (0.35 + 0.65 * visibility), 1.0);
	}

	float3 dd = gDirLightDirection.xyz;
	float dDirs = dot(dd, dd);
	if (!sphereLight && dDirs > 1e-8f)
	{
		float3 L = normalize(-dd);
		float3 sunCol = gDirColorIntensity.xyz * gDirColorIntensity.w;
		if (gAtmEnabled > 0.5)
		{
			float3 betaR, betaM;
			AtmosphereBetas(betaR, betaM);
			sunCol *= SunExtinction(betaR, betaM, L);
		}
		Lo += EvaluatePBR(N, V, L, albedo, roughness, metallic, sunCol, visibility);
	}
	else if (sphereLight)
	{
		// Локальный сферический источник (единственный «теневой» свет в этом режиме).
		float3 toL = gSpherePosRadius.xyz - pw;
		float dist = length(toL);
		if (dist > 1e-3 && dist < gSphereColorRange.w)
		{
			float3 L = toL / dist;
			float att = PbrLightAttenuation(dist, gSphereColorRange.w);
			Lo += EvaluatePBR(N, V, L, albedo, roughness, metallic, gSphereColorRange.rgb, att * visibility);
		}
	}

	const uint MAX_L = 48u;
	uint nLights = min(gNumLights, MAX_L);

	for (uint i = 0u; i < nLights; ++i)
	{
		GpuLight Ld = gLights[i];
		if (Ld.Type == kLightTypeDirectional)
			continue;

		float3 col = Ld.Color * Ld.Intensity;

		if (Ld.Type == kLightTypePoint)
		{
			float3 toL = Ld.Position - pw;
			float dist = length(toL);
			if (dist < 1e-5f || dist > Ld.Range)
				continue;

			float3 L = toL / dist;
			float att = PbrLightAttenuation(dist, Ld.Range);
			Lo += EvaluatePBR(N, V, L, albedo, roughness, metallic, col, att);
		}
		else if (Ld.Type == kLightTypeSpot)
		{
			float3 toL = Ld.Position - pw;
			float dist = length(toL);
			if (dist < 1e-5f || dist > Ld.Range)
				continue;

			float3 L = toL / dist;
			float3 dirL = Ld.Direction;
			float dLen2 = dot(dirL, dirL);
			if (dLen2 < 1e-8f)
				continue;
			dirL = normalize(dirL);
			float cosAngle = dot(-L, dirL);
			float outer = max(Ld.SpotOuterCos, 1e-4f);

			float spot = saturate((cosAngle - outer) / max(Ld.SpotInnerCos - outer, 1e-4f));
			if (spot <= 0.f)
				continue;

			float att = PbrLightAttenuation(dist, Ld.Range) * spot;
			Lo += EvaluatePBR(N, V, L, albedo, roughness, metallic, col, att);
		}
	}

	float3 hdrLinear = Lo + EvaluateIBL(N, V, albedo, roughness, metallic, ao);

	// Lab 4: излучение материала (albedo.a = 1 − e) — не зависит от тени источника.
	const float emissive = saturate(1.0 - albedoS.a);
	hdrLinear += albedo * emissive * 40.0;

	// Атмосферная перспектива: Бугер–Ламберт–Бер + in-scatter до tone mapping.
	if (gAtmEnabled > 0.5 && gAtmAerial > 0.5)
	{
		float3 sunDir = SunDirectionW();
		float3 viewDir = -V; // от камеры к поверхности
		float dist = sqrt(max(vLen2, 0.0));
		float3 atmCol;
		float3 atmExt;
		HoffmanScatter(viewDir, sunDir, dist, hdrLinear, atmCol, atmExt);
		hdrLinear = atmCol;
	}

	return float4(ReinhardToneMap(hdrLinear), 1.f);
}
