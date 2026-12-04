// =============================================================================
// Meshlets.h — Лабораторная 5 (Mesh Pipeline): подготовка геометрии на CPU
// =============================================================================
//
// 1) WeldVertices   — OBJ-загрузчик выдаёт по вершине на каждый угол треугольника
//                     (без индексации). Склеиваем одинаковые вершины (позиция +
//                     нормаль + UV), получаем обычный индексированный меш.
// 2) BuildMeshlets  — жадно режем список треугольников на блоки (meshlets):
//                     ≤ kMeshletMaxVerts уникальных вершин и ≤ kMeshletMaxPrims
//                     треугольников в блоке.
// 3) ValidateMeshlets — проверка из ТЗ: все треугольники на месте, локальные
//                     индексы не выходят за блок, число треугольников совпадает.
//
// Формат данных (он же лежит в GPU-буферах, см. meshlet_gbuffer.hlsl):
//   Vertices[]            — вершины модели (48 байт: pos, normal, uv, tangent)
//   Meshlets[]            — {VertCount, VertOffset, PrimCount, PrimOffset}
//   UniqueVertexIndices[] — для слота i meshlet'а: индекс вершины в Vertices[]
//                           (meshlet m: элементы [VertOffset, VertOffset+VertCount))
//   PrimitiveIndices[]    — треугольник meshlet'а: 3 ЛОКАЛЬНЫХ индекса (0..63),
//                           упакованы по 8 бит в один uint: i0 | i1<<8 | i2<<16
// =============================================================================

#pragma once

#include <DirectXMath.h>
#include <cstdint>
#include <string>
#include <vector>

struct ObjMeshData;

// Ограничения Mesh Shader (D3D12: ≤ 256 вершин и ≤ 256 примитивов на группу).
// 64 / 126 — значения из рекомендаций NVIDIA и примеров Microsoft: хорошо
// ложатся на 128 потоков группы, а локальный индекс (< 64) влезает в 8 бит.
inline constexpr uint32_t kMeshletMaxVerts = 64u;
inline constexpr uint32_t kMeshletMaxPrims = 126u;

// Совпадает с VSInput в cube_gbuffer.hlsl и с MeshVertex в meshlet_gbuffer.hlsl.
struct MeshletVertex
{
	DirectX::XMFLOAT3 Pos;
	DirectX::XMFLOAT3 Normal;
	DirectX::XMFLOAT2 Tex;
	DirectX::XMFLOAT4 Tangent;
};
static_assert(sizeof(MeshletVertex) == 48, "MeshletVertex layout must match HLSL");

struct Meshlet
{
	uint32_t VertCount;
	uint32_t VertOffset;
	uint32_t PrimCount;
	uint32_t PrimOffset;
};

struct MeshletMesh
{
	std::vector<MeshletVertex> Vertices;
	std::vector<uint32_t> Indices;               // исходный индексный буфер (3 на треугольник)
	std::vector<Meshlet> Meshlets;
	std::vector<uint32_t> UniqueVertexIndices;
	std::vector<uint32_t> PrimitiveIndices;      // упакованные локальные индексы
	DirectX::XMFLOAT3 BoundsMin{};
	DirectX::XMFLOAT3 BoundsMax{};
	uint32_t SourceCornerCount = 0;              // вершин до склейки (для статистики)
};

struct MeshletStats
{
	bool Ok = false;
	uint32_t SourceTriangles = 0;     // треугольников в исходном индексном буфере
	uint32_t MeshletTriangles = 0;    // сумма PrimCount по всем meshlets
	uint32_t Vertices = 0;
	uint32_t MeshletCount = 0;
	uint32_t FullMeshlets = 0;        // упёрлись в лимит вершин или треугольников
	uint32_t PartialMeshlets = 0;     // неполные блоки
	uint32_t BadLocalIndices = 0;     // локальный индекс ≥ VertCount
	uint32_t MismatchedTriangles = 0; // треугольник после разбиения ≠ исходному
	float AvgVerts = 0.f;
	float AvgPrims = 0.f;
};

inline uint32_t PackTriangle(uint32_t i0, uint32_t i1, uint32_t i2)
{
	return (i0 & 0xFFu) | ((i1 & 0xFFu) << 8u) | ((i2 & 0xFFu) << 16u);
}

void WeldVertices(const ObjMeshData& obj, MeshletMesh& out);
void BuildMeshlets(MeshletMesh& mesh);
MeshletStats ValidateMeshlets(const MeshletMesh& mesh);
std::wstring FormatMeshletStats(const MeshletStats& s);
