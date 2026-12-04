// =============================================================================
// ObjTexturesDemoApp_SceneLoader.cpp — загрузка сцены Lab 3
// =============================================================================
//
// Rock 07 (Poly Haven, CC0):
//   content/models/rock_07/rock_07.obj + .mtl + textures/*_diff|nor|disp*.jpg
//
// На каждый материал в descriptor heap резервируются 4 подряд SRV:
//   [base+0] diffuse  → shader t0
//   [base+1] normal    → shader t1
//   [base+2] displacement → shader t2
//   [base+3] ARM (AO/R/M) → shader t3 (Lab 8 PBR)
//
// Слот 0 — white.dds (fallback, если у submesh нет материала).
// После загрузки: ComputeSceneFit — центр, масштаб ~10 единиц, стартовая камера.
//
// Ассеты: powershell -File tools/download_rock07.ps1
// =============================================================================

#include "ObjTexturesDemoApp.h"

#include "../importers/Importer_Image_DirectXTex.h"
#include "../importers/Importer_Wavefront_ObjMtl.h"
#include "../math/BoundingBox.h"
#include "../math/SceneFit.h"
#include "../math/MathUtils.h"
#include "../rendering/GBuffer.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cwctype>
#include <filesystem>
#include <unordered_map>
#include <vector>

namespace
{
	constexpr int kInstanceGridX = 8;
	constexpr int kInstanceGridZ = 6;
	constexpr float kRockClearanceAboveSponzaTop = 14.0f;

	std::wstring ToLowerWide(std::wstring s)
	{
		std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) {
			return static_cast<wchar_t>(std::towlower(c));
		});
		return s;
	}

	void ApplyMaterialPipelineHints(MtlMaterial& m)
	{
		const std::wstring probe = ToLowerWide(m.DiffuseTexturePath + L"|" + m.NormalTexturePath);
		if (probe.find(L"sponza") != std::wstring::npos)
		{
			m.UvScale = {1.f, -1.f};
			m.SkipNormalMap = true;
		}
		if (probe.find(L"cerberus") != std::wstring::npos)
			m.UvScale = {1.f, -1.f};

		if (!m.NormalTexturePath.empty())
		{
			const std::wstring norm = ToLowerWide(m.NormalTexturePath);
			if (norm.find(L"_gl") != std::wstring::npos || norm.find(L"ddn") != std::wstring::npos)
				m.NormalFlipY = true;
			else if (norm.find(L"_dx") != std::wstring::npos || norm.find(L"cerberus_n") != std::wstring::npos)
				m.NormalFlipY = false;
		}
	}

	void ApplyPipelineHints(ObjMeshData& data)
	{
		for (auto& kv : data.Materials)
			ApplyMaterialPipelineHints(kv.second);
	}

	// Lab 1: материалы ваз и растений на Sponza
	bool IsVaseFlowerMaterial(const std::string& materialName)
	{
		return materialName == "vase" || materialName == "vase_hanging" || materialName == "vase_round" ||
			materialName == "leaf" || materialName == "Material__57";
	}

	void ApplyVaseVertexAnimHint(const ObjMeshData& data, const ObjSubmeshRange& sm, DrawSubmesh& d, float phaseSeed)
	{
		if (!IsVaseFlowerMaterial(sm.MaterialName))
			return;

		const Aabb bounds = ComputeSubmeshLocalBounds(data, sm);
		if (!bounds.IsValid())
			return;

		d.VertexAnimEnabled = true;
		d.VertexAnimPivotX = 0.5f * (bounds.Min.x + bounds.Max.x);
		d.VertexAnimPivotY = bounds.Min.y;
		d.VertexAnimPivotZ = 0.5f * (bounds.Min.z + bounds.Max.z);
		d.VertexAnimPhase = phaseSeed;
	}

	// Связывает submesh из OBJ с индексом SRV и флагами текстур для ObjectConstants
	std::vector<DrawSubmesh> BuildDrawSubmeshes(
		const ObjMeshData& data,
		const std::unordered_map<std::string, int>& matToSrvBase)
	{
		std::vector<DrawSubmesh> out;
		out.reserve(data.Submeshes.size());
		for (const auto& sm : data.Submeshes)
		{
			DrawSubmesh d{};
			d.StartIndexLocation = sm.StartIndexLocation;
			d.IndexCount = sm.IndexCount;
			ApplyVaseVertexAnimHint(data, sm, d, static_cast<float>(out.size()) * 0.41f);
			auto itMat = data.Materials.find(sm.MaterialName);
			if (itMat == data.Materials.end())
			{
				d.MaterialSrvBase = 0;
				out.push_back(d);
				continue;
			}
			const MtlMaterial& m = itMat->second;
			d.Kd = m.Kd;
			d.Roughness = m.RoughnessFactor;
			d.Metallic = m.MetallicFactor;
			d.NsFallback = m.Ns;
			d.HasDiffuseTexture = !m.DiffuseTexturePath.empty();
			d.HasNormalTexture = !m.NormalTexturePath.empty() && !m.SkipNormalMap;
			d.NormalFlipY = m.NormalFlipY;
			d.SkipNormalMap = m.SkipNormalMap;
			d.UvScale = m.UvScale;
			d.HasRmTexture =
				!m.RmTexturePath.empty() && std::filesystem::exists(std::filesystem::path(m.RmTexturePath));
			if (!d.HasRmTexture)
				d.Metallic = 0.f;
			else if (m.HasMetallicFactor)
				d.Metallic = m.MetallicFactor;
			else
				d.Metallic = 1.f;
			auto tp = matToSrvBase.find(sm.MaterialName);
			d.MaterialSrvBase = (tp != matToSrvBase.end()) ? tp->second : 0;
			out.push_back(d);
		}
		return out;
	}

}

// Возвращает map: имя материала → индекс первого SRV (diffuse) в heap
std::unordered_map<std::string, int> ObjTexturesDemoApp::LoadMaterialTextureSets(
	const ObjMeshData& data,
	UINT& nextSlot)
{
	std::unordered_map<std::string, int> matToSrvBase;

	for (const auto& kv : data.Materials)
	{
		const MtlMaterial& m = kv.second;
		matToSrvBase[kv.first] = static_cast<int>(nextSlot);

		const wchar_t* diffPath =
			m.DiffuseTexturePath.empty() ? L"content/models/white.dds" : m.DiffuseTexturePath.c_str();
		const wchar_t* normPath =
			m.NormalTexturePath.empty() ? L"content/models/white.dds" : m.NormalTexturePath.c_str();
		const wchar_t* dispPath =
			m.DisplacementTexturePath.empty() ? L"content/models/white.dds" : m.DisplacementTexturePath.c_str();
		const wchar_t* rmPath =
			m.RmTexturePath.empty() ? L"content/models/white.dds" : m.RmTexturePath.c_str();

		LoadTextureToSrvSlot(nextSlot + 0u, diffPath);
		LoadTextureToSrvSlot(nextSlot + 1u, normPath);
		LoadTextureToSrvSlot(nextSlot + 2u, dispPath);
		LoadTextureToSrvSlot(nextSlot + 3u, rmPath);
		nextSlot += 4u;
	}

	return matToSrvBase;
}

void ObjTexturesDemoApp::LoadTextureToSrvSlot(UINT heapIndex, const wchar_t* path)
{
	HRESULT hr = LoadTextureImageFromFile12(
		md3dDevice.Get(),
		mCommandList.Get(),
		path,
		mTextureGPU[heapIndex],
		mTextureUploads[heapIndex]);
	if (FAILED(hr))
	{
		std::wstring msg = L"[PCG] Texture load failed, using white.dds fallback:\n";
		msg += path ? path : L"(null)";
		msg += L'\n';
		OutputDebugStringW(msg.c_str());
		hr = LoadTextureImageFromFile12(
			md3dDevice.Get(),
			mCommandList.Get(),
			L"content/models/white.dds",
			mTextureGPU[heapIndex],
			mTextureUploads[heapIndex]);
	}
	ThrowIfFailed(hr);
	CreateSrvForTexture(static_cast<int>(heapIndex), mTextureGPU[heapIndex].Get());
}

void ObjTexturesDemoApp::EnsureCerberusAssets()
{
	namespace fs = std::filesystem;
	const fs::path root = ContentRoot();
	if (root.empty())
		return;

	const auto runChecked = [](const wchar_t* cmd) {
		const int rc = _wsystem(cmd);
		if (rc != 0)
		{
			std::wstring msg = L"[PCG] EnsureCerberusAssets failed (code ";
			msg += std::to_wstring(rc);
			msg += L"): ";
			msg += cmd;
			msg += L"\n";
			OutputDebugStringW(msg.c_str());
		}
	};

	const fs::path cerberusDir = root / L"Stuff" / L"Cerberus_by_Andrew_Maximov";
	const fs::path texDir = cerberusDir / L"Textures";
	const fs::path pbrObj = cerberusDir / L"Cerberus_PBR.obj";
	const auto hasCoreTextures = [&]() {
		return fs::exists(texDir / L"Cerberus_A.jpg") &&
			fs::exists(texDir / L"Cerberus_N.jpg") &&
			fs::exists(texDir / L"Cerberus_R.jpg") &&
			fs::exists(texDir / L"Cerberus_M.jpg");
	};

	if (fs::exists(pbrObj) && hasCoreTextures() && fs::exists(texDir / L"Cerberus_ARM.jpg"))
		return;

	const fs::path zip = root / L"Stuff" / L"PBR models.zip";
	if (!hasCoreTextures() && fs::exists(zip))
	{
		const std::wstring cmd =
			L"powershell -NoProfile -ExecutionPolicy Bypass -Command \"Expand-Archive -LiteralPath '" +
			zip.wstring() + L"' -DestinationPath '" + (root / L"Stuff").wstring() + L"' -Force\"";
		runChecked(cmd.c_str());
	}

	const fs::path baseObj = cerberusDir / L"Cerberus.obj";
	if (!fs::exists(baseObj))
	{
		const std::wstring cmd =
			L"powershell -NoProfile -Command \"Invoke-WebRequest -Uri "
			L"'https://raw.githubusercontent.com/mrdoob/three.js/r165/examples/models/obj/cerberus/Cerberus.obj' "
			L"-OutFile '" +
			baseObj.wstring() + L"' -UseBasicParsing\"";
		runChecked(cmd.c_str());
	}

	if (fs::exists(root / L"tools" / L"pack_cerberus_arm.py"))
		runChecked(L"py -3 tools/pack_cerberus_arm.py");
	if (fs::exists(root / L"tools" / L"prepare_cerberus_obj.py"))
		runChecked(L"py -3 tools/prepare_cerberus_obj.py");

	if ((!fs::exists(pbrObj) || !hasCoreTextures()) &&
		fs::exists(root / L"tools" / L"setup_cerberus.ps1"))
	{
		runChecked(L"powershell -NoProfile -ExecutionPolicy Bypass -File tools/setup_cerberus.ps1");
	}
}

void ObjTexturesDemoApp::EnsureRockAssets()
{
	namespace fs = std::filesystem;
	const fs::path root = ContentRoot();
	if (root.empty())
		return;

	const fs::path rockDir = root / L"content" / L"models" / L"rock_07";
	const fs::path diff = rockDir / L"textures" / L"rock_07_diff_1k.jpg";
	const fs::path obj = rockDir / L"rock_07.obj";
	if (fs::exists(obj) && fs::exists(diff))
		return;

	const fs::path script = root / L"tools" / L"download_rock07.ps1";
	if (fs::exists(script))
	{
		_wsystem(
			L"powershell -NoProfile -ExecutionPolicy Bypass -File tools/download_rock07.ps1");
	}
}

void ObjTexturesDemoApp::LoadModelAndTextures()
{
	// Terrain-only scene: no Sponza / rocks / Cerberus / fence / rain props.
	mSceneGeo.reset();
	mPropGeo.reset();
	mRockGeo.reset();
	mFenceGeo.reset();
	mSceneSubmeshes.clear();
	mPropSubmeshes.clear();
	mRockSubmeshes.clear();
	mInstances.clear();
	mVisibleInstances.clear();
	mMeshInstances.clear();
	mBillboardInstances.clear();
	mLightRainEnabled = false;
	mLightRain.SetEnabled(false);
	mBillboardLodEnabled = false;
	mShadowDrawSponza = false;
	mShadowDrawFence = false;

	// SRV layout: [0]=white, [1]=height, [2]=albedo, then deferred lighting SRVs.
	mTerrainHeightSrvIndex = 1u;
	mTerrainAlbedoSrvIndex = 2u;
	mDeferredSrvHeapBase = 3u;
	const UINT srvCount = mDeferredSrvHeapBase + mRenderer.DeferredSrvDescriptorsNeeded();
	mBillboardInstanceSrvIndex = srvCount;
	BuildDescriptorHeaps(srvCount + 1u);
	BuildConstantBuffers();

	mTextureGPU.assign(srvCount + 1u, {});
	mTextureUploads.assign(srvCount + 1u, {});
	LoadTextureToSrvSlot(0u, L"content/models/white.dds");

	constexpr float kTerrainSize = 8000.0f;   // 5× previous 1600
	constexpr float kHeightScale = 1100.0f;   // 5× previous 220
	const XMFLOAT3 terrainOrigin = {
		-0.5f * kTerrainSize,
		-kHeightScale * 0.08f,
		-0.5f * kTerrainSize};
	mCourtyardAnchor = {0.f, 0.f, 0.f};

	DXGI_FORMAT terrainRtFormats[GBuffer::kRtCount]{};
	for (UINT i = 0; i < GBuffer::kRtCount; ++i)
		terrainRtFormats[i] = GBuffer::RtFormat(i);

	mTerrain.Initialize(
		md3dDevice.Get(),
		mCommandList.Get(),
		mSrvHeap.Get(),
		mTerrainHeightSrvIndex,
		mTerrainAlbedoSrvIndex,
		mCbvSrvUavDescriptorSize,
		terrainRtFormats,
		GBuffer::kRtCount,
		DXGI_FORMAT_D32_FLOAT);

	const std::wstring rootW = ContentRoot().wstring();
	mTerrain.LoadTextures(
		md3dDevice.Get(),
		mCommandList.Get(),
		mSrvHeap.Get(),
		mTerrainHeightSrvIndex,
		mTerrainAlbedoSrvIndex,
		mCbvSrvUavDescriptorSize,
		rootW,
		mTextureGPU,
		mTextureUploads);

	mTerrain.Build(terrainOrigin, kTerrainSize, kHeightScale);
	mSceneWorldBounds = mTerrain.WorldBounds();
	mSponzaWorldBounds = mSceneWorldBounds;

	{
		const float r = 2600.0f; // 5× previous 520
		Aabb nearHills{};
		nearHills.Min = {-r, terrainOrigin.y - 200.0f, -r};
		nearHills.Max = {r, terrainOrigin.y + kHeightScale + 200.0f, r};
		mShadowSceneBounds = nearHills;
	}

	FitCameraToScene();

	mTaaDemoCube.Initialize(
		md3dDevice.Get(),
		mCommandList.Get(),
		terrainRtFormats,
		GBuffer::kRtCount,
		DXGI_FORMAT_D32_FLOAT);
	mTaaDemoCube.SetHome(
		{mCourtyardAnchor.x, mCourtyardAnchor.y + 220.f, mCourtyardAnchor.z + 180.f},
		85.f,
		200.f);

	// Lab 4: площадка для RT теней (переносит туда же движущийся куб) + камера.
	BuildRtShadowScene();
	MoveCameraToRtArea();

	// Lab 5: Sponza → meshlets → Mesh Pipeline. Флаг --lab5 сразу ставит камеру к модели.
	LoadMeshletModel();
	if (wcsstr(GetCommandLineW(), L"--lab5") != nullptr)
		MoveCameraToMeshletModel();
}

void ObjTexturesDemoApp::BuildSceneInstances(
	const Aabb& localBounds,
	float rockScale,
	float floorY,
	const XMFLOAT3& gridCenter,
	float instanceSpacing)
{
	mInstances.clear();
	mInstances.reserve(static_cast<size_t>(kInstanceGridX * kInstanceGridZ));

	for (int iz = 0; iz < kInstanceGridZ; ++iz)
	{
		for (int ix = 0; ix < kInstanceGridX; ++ix)
		{
			const float ox = (static_cast<float>(ix) - (kInstanceGridX - 1) * 0.5f) * instanceSpacing;
			const float oz = (static_cast<float>(iz) - (kInstanceGridZ - 1) * 0.5f) * instanceSpacing;
			const float yaw = static_cast<float>((ix * 17 + iz * 31) % 360) * (XM_PI / 180.f);

			const XMFLOAT3 anchor = {gridCenter.x + ox, floorY, gridCenter.z + oz};
			const XMMATRIX world = ComposeWorldOnFloor(localBounds, rockScale, yaw, anchor);

			SceneInstance inst{};
			XMStoreFloat4x4(&inst.World, world);
			inst.WorldBounds = TransformAabb(localBounds, world);
			mInstances.push_back(inst);
		}
	}

	mInstanceCount = static_cast<UINT>(mInstances.size());

	for (const SceneInstance& inst : mInstances)
		mSceneWorldBounds.Merge(inst.WorldBounds);

	BuildSceneOctree();
}

void ObjTexturesDemoApp::BuildSceneOctree()
{
	mOctreeItems.clear();
	mOctreeItems.reserve(mInstances.size());
	for (uint32_t i = 0; i < static_cast<uint32_t>(mInstances.size()); ++i)
	{
		OctreeItem item{};
		item.Index = i;
		item.Bounds = mInstances[i].WorldBounds;
		mOctreeItems.push_back(item);
	}
	mOctree.Build(mOctreeItems);
}

void ObjTexturesDemoApp::FitCameraToScene()
{
	const Aabb& b = mTerrain.Ready() ? mTerrain.WorldBounds() : mSceneWorldBounds;
	const float cx = 0.5f * (b.Min.x + b.Max.x);
	const float cz = 0.5f * (b.Min.z + b.Max.z);
	const float cy = b.Min.y + (b.Max.y - b.Min.y) * 0.35f + 80.0f;
	const float dist = (std::max)((b.Max.x - b.Min.x) * 0.22f, 220.0f);

	mCameraPos = {cx, cy, cz - dist};
	mYaw = 0.f;
	mPitch = 0.18f;
	mSkipNextMouseLook = true;
	mCourtyardAnchor = {cx, b.Min.y, cz};
}
