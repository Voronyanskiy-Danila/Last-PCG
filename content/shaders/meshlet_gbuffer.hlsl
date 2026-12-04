// =============================================================================
// meshlet_gbuffer.hlsl — Лабораторная 5: Mesh Pipeline → deferred G-buffer
// =============================================================================
//   MS_Meshlet      — одна группа = один meshlet. Читает блок из буферов,
//                     SetMeshOutputCounts, трансформирует вершины, отдаёт
//                     треугольники с локальными индексами.
//   PS_Cube         — СУЩЕСТВУЮЩИЙ pixel shader из cube_gbuffer.hlsl (обычный вид).
//   PS_MeshletColor — тот же PS_Cube, но albedo = цвет блока (диагностика).
//
// Константы объекта (b0, CubeCB) и выход вершины совпадают с cube_gbuffer.hlsl,
// поэтому обычный VS-конвейер и Mesh-конвейер дают одинаковую картинку.
// =============================================================================

#include "cube_gbuffer.hlsl" // CubeCB (b0), PSInput, GBufferOut, PS_Cube

#define MAX_VERTS 64   // = kMeshletMaxVerts (Meshlets.h)
#define MAX_PRIMS 126  // = kMeshletMaxPrims
#define GROUP_SIZE 128 // ≥ max(MAX_VERTS, MAX_PRIMS): по потоку на вершину/треугольник

struct MeshVertex // 48 байт, = MeshletVertex (C++) = VSInput
{
	float3 Pos;
	float3 Normal;
	float2 Tex;
	float4 Tangent;
};

struct MeshletDesc
{
	uint VertCount;
	uint VertOffset;
	uint PrimCount;
	uint PrimOffset;
};

// b1 — root constants: какие meshlets рисует этот DispatchMesh.
cbuffer MeshletDrawCB : register(b1)
{
	uint gMeshletOffset; // номер первого meshlet'а (SV_GroupID.x добавляется к нему)
	uint gMeshletCount;  // сколько meshlets в этом вызове
	uint gPad0;
	uint gPad1;
};

StructuredBuffer<MeshVertex>  gVertices            : register(t0);
StructuredBuffer<uint>        gUniqueVertexIndices : register(t1);
StructuredBuffer<uint>        gPrimitiveIndices    : register(t2);
StructuredBuffer<MeshletDesc> gMeshlets            : register(t3);

// Выход вершины = PSInput из cube_gbuffer.hlsl + номер meshlet'а в конце.
// PS_Cube читает только первые поля, PS_MeshletColor — все.
struct MeshletPSInput
{
	float4 PosH     : SV_POSITION;
	float3 PosW     : POSITION;
	float3 NormalW  : NORMAL;
	float2 TexC     : TEXCOORD0;
	float4 CurrClip : TEXCOORD1;
	float4 PrevClip : TEXCOORD2;
	nointerpolation uint MeshletId : MESHLET_ID;
};

uint3 UnpackTriangle(uint packed)
{
	return uint3(packed & 0xFF, (packed >> 8) & 0xFF, (packed >> 16) & 0xFF);
}

[numthreads(GROUP_SIZE, 1, 1)]
[outputtopology("triangle")]
void MS_Meshlet(
	uint gtid : SV_GroupThreadID,
	uint gid  : SV_GroupID,
	out vertices MeshletPSInput verts[MAX_VERTS],
	out indices  uint3          tris[MAX_PRIMS])
{
	const uint meshletIndex = gMeshletOffset + gid;
	const MeshletDesc m = gMeshlets[meshletIndex];

	// Сколько вершин и треугольников реально выдаёт этот блок (последние блоки неполные).
	SetMeshOutputCounts(m.VertCount, m.PrimCount);

	// Треугольники: поток gtid → треугольник gtid, индексы ЛОКАЛЬНЫЕ (0..VertCount-1).
	if (gtid < m.PrimCount)
		tris[gtid] = UnpackTriangle(gPrimitiveIndices[m.PrimOffset + gtid]);

	// Вершины: поток gtid → слот gtid → глобальная вершина модели.
	if (gtid < m.VertCount)
	{
		const uint vertexIndex = gUniqueVertexIndices[m.VertOffset + gtid];
		const MeshVertex v = gVertices[vertexIndex];

		// Те же вычисления, что VS_Cube в cube_gbuffer.hlsl.
		const float4 posL = float4(v.Pos, 1.0);
		MeshletPSInput o;
		o.PosW = mul(posL, gWorld).xyz;
		o.NormalW = normalize(mul(v.Normal, (float3x3)gWorldInvTranspose));
		o.CurrClip = mul(posL, gWorldViewProj);
		o.PrevClip = mul(posL, gPrevWorldViewProj);
		o.PosH = o.CurrClip;
		o.TexC = v.Tex;
		o.MeshletId = meshletIndex;
		verts[gtid] = o;
	}
}

float3 MeshletColor(uint id)
{
	uint h = id * 2654435761u; // хэш номера → устойчивый «случайный» цвет
	h ^= h >> 15;
	h *= 2246822519u;
	h ^= h >> 13;
	const float3 c = float3(h & 0xFF, (h >> 8) & 0xFF, (h >> 16) & 0xFF) / 255.0;
	return 0.15 + 0.85 * c;
}

GBufferOut PS_MeshletColor(MeshletPSInput pin)
{
	PSInput base;
	base.PosH = pin.PosH;
	base.PosW = pin.PosW;
	base.NormalW = pin.NormalW;
	base.TexC = pin.TexC;
	base.CurrClip = pin.CurrClip;
	base.PrevClip = pin.PrevClip;

	GBufferOut o = PS_Cube(base);
	o.Albedo.rgb = MeshletColor(pin.MeshletId);
	return o;
}
