// =============================================================================
// rt_shadows.hlsl — Лабораторная 4: мягкие RT тени (Inline Ray Tracing, SM 6.5)
// =============================================================================
// Компилируется DXC (cs_6_5). Проходы (все compute, 8x8):
//   CS_Trace     — из точки G-buffer лучи к источнику через RayQuery (TLAS t6).
//                  Hard: 1 луч в центр. Soft: N случайных лучей по диску источника
//                  (угловой размер солнца / радиус сферы) → видимость = доля промахов.
//                  Попутно — среднее расстояние до блокера → оценка ширины полутени.
//   CS_Temporal  — накопление во времени (репроекция как в TAA из Лаб. 2:
//                  prevViewProj / packed velocity объекта) + отбраковка истории
//                  по позиции/нормали + clamp по окрестности (mean ± k·σ).
//   CS_SpatialH/V— раздельный фильтр Гаусса с переменным радиусом (из оценки
//                  полутени, как у Imagination) и весами по нормали/плоскости,
//                  чтобы тень не «переливалась» между разными поверхностями.
// =============================================================================

cbuffer RtShadowCB : register(b0)
{
	float4x4 gPrevViewProj;
	float4   gLight;      // xyz: sun = направление НА солнце, sphere = позиция; w = тип (0 sun, 1 sphere)
	float4   gLightParams;// x = tan(угл. радиуса) | радиус сферы; y = лучей/пиксель; z = номер кадра; w = режим (1 hard, 2 soft)
	float4   gEye;        // xyz = камера; w = tan(fovY/2)
	float4   gScreen;     // xy = размер; zw = 1/размер
	float4   gDenoise;    // x = temporal on, y = spatial on, z = reset history, w = max длина истории
	float4   gMisc;       // x = макс. радиус фильтра (px), y = смещение луча (bias), z = k для clamp, w = 0
};

Texture2D<float4> gIn0 : register(t0);
Texture2D<float4> gIn1 : register(t1);
Texture2D<float4> gIn2 : register(t2);
Texture2D<float4> gPos : register(t3);   // G-buffer world position
Texture2D<float4> gNrm : register(t4);   // G-buffer world normal
Texture2D<float4> gMatX : register(t5);  // G-buffer MatExtra (packed velocity у движущихся объектов)
RaytracingAccelerationStructure gScene : register(t6);

RWTexture2D<float2> gOut0 : register(u0);
RWTexture2D<float4> gOut1 : register(u1);

SamplerState gPointClamp  : register(s0);
SamplerState gLinearClamp : register(s1);

static const float kPi = 3.14159265;

bool IsSky(float3 p, float3 n)
{
	return dot(p, p) < 1e-4 || dot(n, n) < 1e-6;
}

// ---------------------------------------------------------------- random ----
uint PcgHash(uint v)
{
	uint state = v * 747796405u + 2891336453u;
	uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
	return (word >> 22u) ^ word;
}

float2 R2(uint i)
{
	// Последовательность R2 (Roberts): хорошо покрывает диск при малом числе лучей.
	const float g = 1.32471795724474602596;
	return frac(0.5 + float2(1.0 / g, 1.0 / (g * g)) * (float)i);
}

// Равномерная точка в единичном круге (concentric mapping Ширли–Чиу).
float2 ConcentricDisk(float2 u)
{
	float2 o = 2.0 * u - 1.0;
	if (o.x == 0.0 && o.y == 0.0)
		return 0.0.xx;
	float r, theta;
	if (abs(o.x) > abs(o.y))
	{
		r = o.x;
		theta = (kPi / 4.0) * (o.y / o.x);
	}
	else
	{
		r = o.y;
		theta = (kPi / 2.0) - (kPi / 4.0) * (o.x / o.y);
	}
	return r * float2(cos(theta), sin(theta));
}

void Basis(float3 n, out float3 t, out float3 b)
{
	float3 up = abs(n.y) < 0.999 ? float3(0, 1, 0) : float3(1, 0, 0);
	t = normalize(cross(up, n));
	b = cross(n, t);
}

// ----------------------------------------------------------- ray query ------
// Back-face culling: у террейна фронт смотрит вверх. Если точка из-за LOD
// оказалась чуть под настоящей поверхностью, луч выходит через «изнанку» и не
// даёт ложной самотени. Боксы помечены CULL_DISABLE на уровне инстанса.
// Возвращает расстояние до ближайшего перекрытия или -1 при промахе.
float TraceShadowRay(float3 origin, float3 dir, float tMax, bool anyHit)
{
	RayDesc ray;
	ray.Origin = origin;
	ray.Direction = dir;
	ray.TMin = 0.0;
	ray.TMax = tMax;

	float hitT = -1.0;
	if (anyHit)
	{
		RayQuery<RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_FORCE_OPAQUE |
				 RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
		q.TraceRayInline(gScene, RAY_FLAG_NONE, 0xFF, ray);
		q.Proceed();
		if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
			hitT = q.CommittedRayT();
	}
	else
	{
		// Ближайшее перекрытие нужно для оценки полутени.
		RayQuery<RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_FORCE_OPAQUE |
				 RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
		q.TraceRayInline(gScene, RAY_FLAG_NONE, 0xFF, ray);
		q.Proceed();
		if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
			hitT = q.CommittedRayT();
	}
	return hitT;
}

// ---------------------------------------------------------------- trace -----
// gOut0 = (visibility, penumbraWidthWorld | -1 если перекрытий не найдено)
[numthreads(8, 8, 1)]
void CS_Trace(uint3 id : SV_DispatchThreadID)
{
	if (any(id.xy >= (uint2)gScreen.xy))
		return;

	const float3 P = gPos.Load(int3(id.xy, 0)).xyz;
	const float3 Nraw = gNrm.Load(int3(id.xy, 0)).xyz;
	if (IsSky(P, Nraw))
	{
		gOut0[id.xy] = float2(1.0, -1.0);
		return;
	}
	const float3 N = normalize(Nraw);

	const bool sphere = gLight.w > 0.5;
	const bool soft = gLightParams.w > 1.5;
	const float size = gLightParams.x;

	float3 Lc;
	float distL = 1e30;
	if (sphere)
	{
		float3 toL = gLight.xyz - P;
		distL = length(toL);
		Lc = toL / max(distL, 1e-4);
	}
	else
	{
		Lc = normalize(gLight.xyz);
	}

	// Обратная сторона к источнику — собственная тень поверхности.
	if (dot(N, Lc) <= 0.0)
	{
		gOut0[id.xy] = float2(0.0, -1.0);
		return;
	}

	// Защита от самопересечений: сдвиг вдоль нормали, растущий с дистанцией
	// (точность G-buffer и расхождение LOD террейна с BLAS).
	const float distEye = length(P - gEye.xyz);
	const float bias = gMisc.y * (1.0 + distEye * 0.002);
	const float3 O = P + N * bias;

	if (!soft || size <= 0.0)
	{
		// Жёсткая тень: один луч в центр источника.
		const float tMax = sphere ? max(distL - bias, 0.0) : 1e6;
		const float t = TraceShadowRay(O, Lc, tMax, true);
		gOut0[id.xy] = float2(t < 0.0 ? 1.0 : 0.0, 0.0);
		return;
	}

	const uint spp = (uint)max(gLightParams.y, 1.0);
	const uint frame = (uint)gLightParams.z;
	const uint pixSeed = PcgHash(id.x + id.y * 4096u);
	// Cranley–Patterson rotation: R2 по кадрам + случайный сдвиг на пиксель.
	const float2 rot = float2(PcgHash(pixSeed) & 0xFFFFu, PcgHash(pixSeed ^ 0x9E3779B9u) & 0xFFFFu) / 65536.0;

	float3 T, B;
	Basis(Lc, T, B);

	float visible = 0.0;
	float blockerSum = 0.0;
	float blockerCount = 0.0;

	for (uint s = 0; s < spp; ++s)
	{
		const float2 u = frac(R2(frame * spp + s) + rot);
		const float2 d = ConcentricDisk(u);

		float3 dir;
		float tMax;
		if (sphere)
		{
			// Точка на диске сферы, обращённом к приёмнику; луч ограничен до неё.
			const float3 target = gLight.xyz + (T * d.x + B * d.y) * size;
			const float3 toT = target - O;
			tMax = length(toT);
			dir = toT / max(tMax, 1e-4);
			tMax = max(tMax - 1e-2, 0.0);
		}
		else
		{
			// Направление внутри конуса углового размера солнца.
			dir = normalize(Lc + (T * d.x + B * d.y) * size);
			tMax = 1e6;
		}

		if (dot(dir, N) <= 0.0)
			continue; // точка источника под горизонтом поверхности

		const float t = TraceShadowRay(O, dir, tMax, false);
		if (t < 0.0)
		{
			visible += 1.0;
		}
		else
		{
			blockerSum += t;
			blockerCount += 1.0;
		}
	}

	const float vis = visible / (float)spp;

	// Оценка ширины полутени по подобию треугольников:
	//   солнце:  w = 2 · dBlocker · tan(θ)
	//   сфера:   w = 2 · R · dBlocker / (dLight − dBlocker)
	float penumbra = -1.0;
	if (blockerCount > 0.0)
	{
		const float dB = blockerSum / blockerCount;
		if (sphere)
			penumbra = 2.0 * size * dB / max(distL - dB, 1e-2);
		else
			penumbra = 2.0 * dB * size;
	}
	gOut0[id.xy] = float2(vis, penumbra);
}

// ------------------------------------------------------------- temporal -----
// t0 = raw (vis, penumbra), t1 = history (vis, len), t2 = prev position (xyz, w=1 static / 2 object)
// u0 = new history, u1 = new position
float2 DecodePackedVelocity(float2 enc)
{
	return (enc - 0.5) * 0.5; // как в taa.hlsl / cube_gbuffer.hlsl
}

float2 NdcToUv(float2 ndc)
{
	return ndc * float2(0.5, -0.5) + 0.5;
}

[numthreads(8, 8, 1)]
void CS_Temporal(uint3 id : SV_DispatchThreadID)
{
	if (any(id.xy >= (uint2)gScreen.xy))
		return;

	const int3 px = int3(id.xy, 0);
	const float cur = gIn0.Load(px).x;
	const float3 P = gPos.Load(px).xyz;
	const float3 Nraw = gNrm.Load(px).xyz;
	const float4 matX = gMatX.Load(px);
	const bool isObject = matX.w > 0.99;

	if (IsSky(P, Nraw))
	{
		gOut0[id.xy] = float2(1.0, 1.0);
		gOut1[id.xy] = float4(0, 0, 0, 0);
		return;
	}
	const float3 N = normalize(Nraw);
	gOut1[id.xy] = float4(P, isObject ? 2.0 : 1.0);

	if (gDenoise.x < 0.5 || gDenoise.z > 0.5)
	{
		gOut0[id.xy] = float2(cur, 1.0);
		return;
	}

	// Репроекция: где эта точка была в прошлом кадре (как в TAA, Лаб. 2).
	const float2 uv = (float2(id.xy) + 0.5) * gScreen.zw;
	float2 prevUv;
	if (isObject)
	{
		prevUv = uv - DecodePackedVelocity(matX.gb);
	}
	else
	{
		float4 c = mul(float4(P, 1.0), gPrevViewProj);
		prevUv = NdcToUv(c.xy / max(abs(c.w), 1e-5));
	}

	float historyLen = 0.0;
	float history = cur;
	if (all(prevUv >= 0.0) && all(prevUv <= 1.0))
	{
		const int2 prevPx = int2(prevUv * gScreen.xy);
		const float4 prevP = gIn2.Load(int3(prevPx, 0));
		const float distEye = length(P - gEye.xyz);
		bool valid = prevP.w > 0.5;
		if (valid && !isObject)
		{
			// Отбраковка (disocclusion): та же поверхность — близкая позиция и плоскость.
			const float3 d = prevP.xyz - P;
			const float tol = 0.5 + distEye * 0.01;
			valid = prevP.w < 1.5 && dot(d, d) < tol * tol && abs(dot(d, N)) < tol * 0.5;
		}
		else if (valid)
		{
			valid = prevP.w > 1.5; // объект → объект
		}

		if (valid)
		{
			const float2 h = gIn1.SampleLevel(gLinearClamp, prevUv, 0).xy;
			history = h.x;
			historyLen = h.y;
		}
	}

	// Clamp истории по окрестности текущего кадра (mean ± k·σ): убирает шлейфы
	// от движущейся тени, шум внутри полутени при этом не «зажимается».
	float m1 = 0.0, m2 = 0.0, wsum = 0.0;
	[unroll] for (int y = -1; y <= 1; ++y)
	{
		[unroll] for (int x = -1; x <= 1; ++x)
		{
			const int3 q = int3(clamp(int2(id.xy) + int2(x, y), int2(0, 0), int2(gScreen.xy) - 1), 0);
			const float3 nq = gNrm.Load(q).xyz;
			if (dot(nq, nq) < 1e-6 || dot(normalize(nq), N) < 0.8)
				continue;
			const float v = gIn0.Load(q).x;
			m1 += v;
			m2 += v * v;
			wsum += 1.0;
		}
	}
	m1 /= max(wsum, 1.0);
	m2 /= max(wsum, 1.0);
	const float sigma = sqrt(max(m2 - m1 * m1, 0.0));
	const float k = gMisc.z;
	const float clamped = clamp(history, m1 - k * sigma - 0.02, m1 + k * sigma + 0.02);
	if (abs(clamped - history) > 0.15)
		historyLen = min(historyLen, 3.0); // реакция на изменение (движение тени)
	history = clamped;

	const float len = min(historyLen + 1.0, gDenoise.w);
	const float alpha = 1.0 / len;
	gOut0[id.xy] = float2(lerp(history, cur, alpha), len);
}

// -------------------------------------------------------------- spatial -----
float PixelWorldSize(float distEye)
{
	return 2.0 * distEye * gEye.w * gScreen.w; // мир на 1 пиксель по вертикали
}

float GeometryWeight(float3 N, float3 P, float3 Nq, float3 Pq, float planeTol)
{
	if (dot(Nq, Nq) < 1e-6 || dot(Pq, Pq) < 1e-4)
		return 0.0;
	const float wn = pow(saturate(dot(N, normalize(Nq))), 32.0);
	const float plane = abs(dot(N, Pq - P));
	const float wp = exp(-plane / planeTol);
	return wn * wp;
}

// t0 = вход (vis), t1 = raw (penumbra в .y), out u0 = (vis, radiusPx)
void SpatialPass(uint2 pix, int2 axis, bool horizontal)
{
	const int3 px = int3(pix, 0);
	const float3 P = gPos.Load(px).xyz;
	const float3 Nraw = gNrm.Load(px).xyz;
	const float centerVis = gIn0.Load(px).x;
	if (IsSky(P, Nraw))
	{
		gOut0[pix] = float2(1.0, 0.0);
		return;
	}
	const float3 N = normalize(Nraw);
	const float distEye = length(P - gEye.xyz);
	const float pixWorld = PixelWorldSize(distEye);

	float radius;
	if (horizontal)
	{
		radius = 0.0;
		if (gDenoise.y > 0.5 && gLightParams.w > 1.5)
		{
			// Радиус фильтра = половина ширины полутени в пикселях. Оценку берём как
			// максимум в окрестности: пиксели у внешней границы полутени могли
			// не поймать ни одного перекрытия.
			float wMax = -1.0;
			[unroll] for (int y = -2; y <= 2; ++y)
			{
				[unroll] for (int x = -2; x <= 2; ++x)
				{
					const int3 q = int3(clamp(int2(pix) + int2(x, y) * 3, int2(0, 0), int2(gScreen.xy) - 1), 0);
					const float3 nq = gNrm.Load(q).xyz;
					if (dot(nq, nq) < 1e-6 || dot(normalize(nq), N) < 0.8)
						continue;
					wMax = max(wMax, gIn1.Load(q).y);
				}
			}
			if (wMax >= 0.0)
				radius = clamp(0.5 * wMax / max(pixWorld, 1e-4), 1.0, gMisc.x);
		}
	}
	else
	{
		radius = gIn0.Load(px).y;
	}

	if (radius < 0.5)
	{
		gOut0[pix] = float2(centerVis, radius);
		return;
	}

	const float sigma = max(radius * 0.5, 0.5);
	const float stepPx = max(1.0, radius / 8.0);
	const int taps = (int)ceil(radius / stepPx);
	const float planeTol = max(pixWorld * stepPx * 2.0, 0.05) + distEye * 0.002;

	float sum = 0.0;
	float wsum = 0.0;
	for (int i = -taps; i <= taps; ++i)
	{
		const float offs = (float)i * stepPx;
		const int2 q2 = int2(pix) + int2(round(axis * offs));
		if (any(q2 < 0) || any(q2 >= int2(gScreen.xy)))
			continue;
		const int3 q = int3(q2, 0);
		float w = exp(-0.5 * offs * offs / (sigma * sigma));
		if (i != 0)
			w *= GeometryWeight(N, P, gNrm.Load(q).xyz, gPos.Load(q).xyz, planeTol);
		if (w <= 1e-4)
			continue;
		sum += gIn0.Load(q).x * w;
		wsum += w;
	}
	gOut0[pix] = float2(sum / max(wsum, 1e-4), radius);
}

[numthreads(8, 8, 1)]
void CS_SpatialH(uint3 id : SV_DispatchThreadID)
{
	if (any(id.xy >= (uint2)gScreen.xy))
		return;
	SpatialPass(id.xy, int2(1, 0), true);
}

[numthreads(8, 8, 1)]
void CS_SpatialV(uint3 id : SV_DispatchThreadID)
{
	if (any(id.xy >= (uint2)gScreen.xy))
		return;
	SpatialPass(id.xy, int2(0, 1), false);
}
