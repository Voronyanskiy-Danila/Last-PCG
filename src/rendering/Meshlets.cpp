// =============================================================================
// Meshlets.cpp — Лабораторная 5: склейка вершин, разбиение на meshlets, проверка
// =============================================================================

#include "Meshlets.h"

#include "../importers/Importer_Wavefront_ObjMtl.h"

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <unordered_map>

using namespace DirectX;

namespace
{
// Ключ склейки: точные биты позиции, нормали и UV (8 float).
struct VertexKey
{
	float V[8];
	bool operator==(const VertexKey& o) const { return std::memcmp(V, o.V, sizeof(V)) == 0; }
};

struct VertexKeyHash
{
	size_t operator()(const VertexKey& k) const
	{
		uint32_t bits[8];
		std::memcpy(bits, k.V, sizeof(bits));
		size_t h = 1469598103934665603ull;
		for (uint32_t b : bits)
			h = (h ^ b) * 1099511628211ull;
		return h;
	}
};
} // namespace

void WeldVertices(const ObjMeshData& obj, MeshletMesh& out)
{
	out.Vertices.clear();
	out.Indices.clear();
	out.SourceCornerCount = static_cast<uint32_t>(obj.Positions.size());

	std::unordered_map<VertexKey, uint32_t, VertexKeyHash> map;
	map.reserve(obj.Positions.size());
	out.Indices.reserve(obj.Indices32.size());

	XMFLOAT3 mn{1e30f, 1e30f, 1e30f};
	XMFLOAT3 mx{-1e30f, -1e30f, -1e30f};

	for (uint32_t src : obj.Indices32)
	{
		const XMFLOAT3 p = obj.Positions[src];
		const XMFLOAT3 n = src < obj.Normals.size() ? obj.Normals[src] : XMFLOAT3{0.f, 1.f, 0.f};
		const XMFLOAT2 t = src < obj.Texcoords.size() ? obj.Texcoords[src] : XMFLOAT2{0.f, 0.f};

		const VertexKey key{{p.x, p.y, p.z, n.x, n.y, n.z, t.x, t.y}};
		auto it = map.find(key);
		if (it == map.end())
		{
			const uint32_t idx = static_cast<uint32_t>(out.Vertices.size());
			out.Vertices.push_back({p, n, t, {1.f, 0.f, 0.f, 1.f}});
			it = map.emplace(key, idx).first;

			mn = {(std::min)(mn.x, p.x), (std::min)(mn.y, p.y), (std::min)(mn.z, p.z)};
			mx = {(std::max)(mx.x, p.x), (std::max)(mx.y, p.y), (std::max)(mx.z, p.z)};
		}
		out.Indices.push_back(it->second);
	}

	out.BoundsMin = mn;
	out.BoundsMax = mx;
}

void BuildMeshlets(MeshletMesh& mesh)
{
	mesh.Meshlets.clear();
	mesh.UniqueVertexIndices.clear();
	mesh.PrimitiveIndices.clear();

	// localOf[v] — локальный номер глобальной вершины v в ТЕКУЩЕМ meshlet'е (или -1).
	std::vector<int32_t> localOf(mesh.Vertices.size(), -1);
	std::vector<uint32_t> used; // какие вершины пометили — чтобы быстро сбросить
	used.reserve(kMeshletMaxVerts);

	Meshlet cur{0u, 0u, 0u, 0u};

	auto flush = [&]() {
		if (cur.PrimCount > 0u)
			mesh.Meshlets.push_back(cur);
		for (uint32_t v : used)
			localOf[v] = -1;
		used.clear();
		cur.VertCount = 0u;
		cur.PrimCount = 0u;
		cur.VertOffset = static_cast<uint32_t>(mesh.UniqueVertexIndices.size());
		cur.PrimOffset = static_cast<uint32_t>(mesh.PrimitiveIndices.size());
	};

	const size_t triCount = mesh.Indices.size() / 3u;
	for (size_t t = 0; t < triCount; ++t)
	{
		const uint32_t v[3] = {mesh.Indices[t * 3 + 0], mesh.Indices[t * 3 + 1], mesh.Indices[t * 3 + 2]};

		// Сколько НОВЫХ вершин добавит треугольник (повторы внутри треугольника считаем 1 раз).
		uint32_t newVerts = 0u;
		for (int k = 0; k < 3; ++k)
		{
			bool dupInTri = false;
			for (int j = 0; j < k; ++j)
				dupInTri |= v[j] == v[k];
			if (!dupInTri && localOf[v[k]] < 0)
				++newVerts;
		}

		// Не влезает — закрываем текущий блок и начинаем новый.
		if (cur.VertCount + newVerts > kMeshletMaxVerts || cur.PrimCount + 1u > kMeshletMaxPrims)
			flush();

		uint32_t local[3];
		for (int k = 0; k < 3; ++k)
		{
			if (localOf[v[k]] < 0)
			{
				localOf[v[k]] = static_cast<int32_t>(cur.VertCount++);
				mesh.UniqueVertexIndices.push_back(v[k]);
				used.push_back(v[k]);
			}
			local[k] = static_cast<uint32_t>(localOf[v[k]]);
		}
		mesh.PrimitiveIndices.push_back(PackTriangle(local[0], local[1], local[2]));
		++cur.PrimCount;
	}
	flush();
}

MeshletStats ValidateMeshlets(const MeshletMesh& mesh)
{
	MeshletStats s{};
	s.SourceTriangles = static_cast<uint32_t>(mesh.Indices.size() / 3u);
	s.Vertices = static_cast<uint32_t>(mesh.Vertices.size());
	s.MeshletCount = static_cast<uint32_t>(mesh.Meshlets.size());

	// Треугольники идут в meshlets в исходном порядке → сверяем один к одному.
	uint32_t srcTri = 0u;
	uint64_t sumVerts = 0u;
	for (const Meshlet& m : mesh.Meshlets)
	{
		s.MeshletTriangles += m.PrimCount;
		sumVerts += m.VertCount;
		if (m.VertCount == kMeshletMaxVerts || m.PrimCount == kMeshletMaxPrims)
			++s.FullMeshlets;
		else
			++s.PartialMeshlets;

		for (uint32_t p = 0; p < m.PrimCount; ++p, ++srcTri)
		{
			const uint32_t packed = mesh.PrimitiveIndices[m.PrimOffset + p];
			const uint32_t local[3] = {packed & 0xFFu, (packed >> 8u) & 0xFFu, (packed >> 16u) & 0xFFu};
			bool bad = false;
			for (uint32_t k = 0; k < 3; ++k)
			{
				if (local[k] >= m.VertCount)
				{
					++s.BadLocalIndices;
					bad = true;
					continue;
				}
				// Локальный индекс → глобальная вершина → должна совпасть с исходным индексом.
				const uint32_t global = mesh.UniqueVertexIndices[m.VertOffset + local[k]];
				if (srcTri >= s.SourceTriangles || global != mesh.Indices[srcTri * 3u + k])
					bad = true;
			}
			if (bad)
				++s.MismatchedTriangles;
		}
	}

	s.AvgVerts = s.MeshletCount ? static_cast<float>(sumVerts) / s.MeshletCount : 0.f;
	s.AvgPrims = s.MeshletCount ? static_cast<float>(s.MeshletTriangles) / s.MeshletCount : 0.f;
	s.Ok = s.MeshletTriangles == s.SourceTriangles && s.BadLocalIndices == 0u && s.MismatchedTriangles == 0u;
	return s;
}

std::wstring FormatMeshletStats(const MeshletStats& s)
{
	wchar_t buf[512];
	swprintf_s(
		buf,
		L"Meshlets: %s | source tris %u, tris in meshlets %u | verts %u | meshlets %u "
		L"(full %u, partial %u) | avg %.1f verts, %.1f tris | bad local idx %u, mismatched tris %u",
		s.Ok ? L"OK" : L"FAILED",
		s.SourceTriangles,
		s.MeshletTriangles,
		s.Vertices,
		s.MeshletCount,
		s.FullMeshlets,
		s.PartialMeshlets,
		s.AvgVerts,
		s.AvgPrims,
		s.BadLocalIndices,
		s.MismatchedTriangles);
	return buf;
}
