#pragma once

#include "../scene/TerrainQuadtree.h"
#include "../rendering/d3d12/D3d12_GpuUploadBuffer.h"
#include "../rendering/d3d12/D3d12_RenderHelpers.h"
#include "../math/MathUtils.h"

#include <d3d12.h>
#include <wrl/client.h>
#include <memory>
#include <vector>
#include <string>

struct TerrainConstants
{
	DirectX::XMFLOAT4X4 World = MathUtils::Identity4x4();
	DirectX::XMFLOAT4X4 WorldInvTranspose = MathUtils::Identity4x4();
	DirectX::XMFLOAT4X4 WorldViewProj = MathUtils::Identity4x4();

	DirectX::XMFLOAT3 EyePosW = {0.f, 0.f, 0.f};
	float HeightScale = 80.f;

	DirectX::XMFLOAT2 UvOrigin = {0.f, 0.f};
	DirectX::XMFLOAT2 UvSize = {1.f, 1.f};

	DirectX::XMFLOAT3 AlbedoTint = {1.f, 1.f, 1.f};
	float Roughness = 0.85f;

	// 0 = textured, 1 = solid AlbedoTint (LOD / wire debug)
	float VisualizeMode = 0.f;
	DirectX::XMFLOAT3 _padViz = {0.f, 0.f, 0.f};
};
static_assert(sizeof(TerrainConstants) == 256u, "TerrainConstants must match terrain_gbuffer.hlsl");

class TerrainRenderer
{
public:
	static constexpr UINT kMaxPatches = 256u;
	static constexpr int kGridN = 65;
	static constexpr int kMaxDepth = 3; // 8x8 finest leaves
	static constexpr int kHeightRes = 512;

	void Initialize(
		ID3D12Device* device,
		ID3D12GraphicsCommandList* cmdList,
		ID3D12DescriptorHeap* srvHeap,
		UINT heightSrvIndex,
		UINT albedoSrvIndex,
		UINT descriptorIncrement,
		DXGI_FORMAT* rtvFormats,
		UINT rtvCount,
		DXGI_FORMAT dsvFormat);

	void EnsureHeightmapAssets(const std::wstring& contentRoot);
	void LoadTextures(
		ID3D12Device* device,
		ID3D12GraphicsCommandList* cmdList,
		ID3D12DescriptorHeap* srvHeap,
		UINT heightSrvIndex,
		UINT albedoSrvIndex,
		UINT descriptorIncrement,
		const std::wstring& contentRoot,
		std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>>& textureGpu,
		std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>>& textureUploads);

	void Build(
		const DirectX::XMFLOAT3& originMin,
		float worldSizeXZ,
		float heightScale);

	void Select(const Frustum& frustum, const DirectX::XMFLOAT3& cameraPos);
	void SelectShadowCasters(const DirectX::XMFLOAT3& cameraPos);

	void DrawGBuffer(
		ID3D12GraphicsCommandList* cmd,
		DirectX::CXMMATRIX view,
		DirectX::CXMMATRIX proj,
		const DirectX::XMFLOAT3& eyePosW,
		ID3D12DescriptorHeap* srvHeap,
		UINT heightSrvIndex,
		UINT descriptorIncrement);

	// Draw camera-selected patches into one shadow cascade (heightmap displacement).
	void DrawShadow(
		ID3D12GraphicsCommandList* cmd,
		DirectX::CXMMATRIX lightViewProj,
		ID3D12DescriptorHeap* srvHeap,
		UINT heightSrvIndex,
		UINT descriptorIncrement,
		UINT cascadeIndex);

	void SetWireframeEnabled(bool enabled) { mWireframeEnabled = enabled; }
	void SetLodColorEnabled(bool enabled) { mLodColorEnabled = enabled; }
	bool WireframeEnabled() const { return mWireframeEnabled; }
	bool LodColorEnabled() const { return mLodColorEnabled; }

	// Lab 4: высота поверхности (как в terrain_gbuffer.hlsl — bilinear по R32 карте)
	float HeightAtWorld(float x, float z) const;
	// Lab 4: сетка для BLAS (самый детальный LOD, 513x513), фронт треугольников — вверх.
	void BuildRtMesh(std::vector<DirectX::XMFLOAT3>& positions, std::vector<uint32_t>& indices) const;

	UINT VisiblePatchCount() const { return static_cast<UINT>(mVisible.size()); }
	const Aabb& WorldBounds() const { return mTree.WorldBounds(); }
	bool Ready() const { return m_pso != nullptr && m_geo != nullptr; }
	bool ShadowReady() const { return m_psoShadow != nullptr && m_geo != nullptr && m_shadowCb != nullptr; }

private:
	void BuildGridMesh(ID3D12Device* device, ID3D12GraphicsCommandList* cmdList);
	void BuildPipeline(ID3D12Device* device, DXGI_FORMAT* rtvFormats, UINT rtvCount, DXGI_FORMAT dsvFormat);
	void BuildShadowPipeline(ID3D12Device* device);
	void GenerateHeightmapFiles(const std::wstring& terrainDir);
	bool LoadCpuHeightFromBmp(const std::wstring& heightBmpPath);

	TerrainQuadtree mTree{};
	std::vector<TerrainPatch> mVisible;
	std::vector<TerrainPatch> mShadowVisible;
	std::vector<float> mHeightCpu; // [0,1] samples, size kHeightRes^2
	float mHeightScale = 80.f;
	float mBaseY = 0.f;
	DirectX::XMFLOAT3 mOriginMin = {0.f, 0.f, 0.f};
	float mWorldSize = 1.f;
	float SampleHeight01(float u, float v) const;
	// Smaller → coarser patches sooner (F11 shows red/yellow farther out).
	float mLodFactor = 0.85f;
	// Slightly coarser for shadow casters (cheaper, still covers mountains).
	float mShadowLodFactor = 0.65f;
	bool mWireframeEnabled = false;
	bool mLodColorEnabled = false;

	std::unique_ptr<MeshGeometry> m_geo;
	Microsoft::WRL::ComPtr<ID3DBlob> m_vsBc;
	Microsoft::WRL::ComPtr<ID3DBlob> m_psBc;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSig;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_pso;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoWire;
	Microsoft::WRL::ComPtr<ID3DBlob> m_vsShadowBc;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoShadow;
	std::unique_ptr<GpuUploadBuffer<TerrainConstants>> m_cb;
	std::unique_ptr<GpuUploadBuffer<TerrainConstants>> m_shadowCb;
	UINT m_cbElementSize = 0;
};
