#pragma once

#include "../rendering/d3d12/D3d12_GpuUploadBuffer.h"
#include "../rendering/d3d12/D3d12_RenderHelpers.h"
#include "../math/MathUtils.h"

#include <d3d12.h>
#include <wrl/client.h>
#include <memory>

struct CubeGBufferConstants
{
	DirectX::XMFLOAT4X4 World = MathUtils::Identity4x4();
	DirectX::XMFLOAT4X4 WorldInvTranspose = MathUtils::Identity4x4();
	DirectX::XMFLOAT4X4 WorldViewProj = MathUtils::Identity4x4();
	DirectX::XMFLOAT4X4 PrevWorldViewProj = MathUtils::Identity4x4();

	DirectX::XMFLOAT3 EyePosW = {0.f, 0.f, 0.f};
	float Emissive = 0.f; // Lab 4: излучение материала (cube_gbuffer.hlsl gEmissive)
	DirectX::XMFLOAT3 Albedo = {0.92f, 0.38f, 0.28f};
	float Roughness = 0.35f;
};

class MovingCubeRenderer
{
public:
	void Initialize(
		ID3D12Device* device,
		ID3D12GraphicsCommandList* cmdList,
		DXGI_FORMAT* rtvFormats,
		UINT rtvCount,
		DXGI_FORMAT dsvFormat);

	void SetHome(const DirectX::XMFLOAT3& home, float halfExtent = 55.f, float travelAmplitude = 140.f);
	void Tick(float totalTimeSec);

	void DrawGBuffer(
		ID3D12GraphicsCommandList* cmd,
		DirectX::CXMMATRIX view,
		DirectX::CXMMATRIX proj,
		const DirectX::XMFLOAT3& eyePosW);

	void EndFrame(DirectX::CXMMATRIX view, DirectX::CXMMATRIX proj);
	void InvalidateTemporal();

	void DrawShadow(ID3D12GraphicsCommandList* cmd, DirectX::CXMMATRIX lightViewProj, UINT cascadeIndex);

	bool Ready() const { return m_geo != nullptr && m_pso != nullptr; }
	DirectX::XMFLOAT3 Center() const { return m_center; }
	// Lab 4: та же матрица идёт в экземпляр TLAS (тень обновляется при движении).
	DirectX::XMMATRIX WorldMatrix() const;
	void SetPaused(bool paused) { m_paused = paused; }
	bool Paused() const { return m_paused; }

private:
	void BuildMesh(ID3D12Device* device, ID3D12GraphicsCommandList* cmdList);
	void BuildPipeline(ID3D12Device* device, DXGI_FORMAT* rtvFormats, UINT rtvCount, DXGI_FORMAT dsvFormat);
	void BuildShadowPipeline(ID3D12Device* device);

	std::unique_ptr<MeshGeometry> m_geo;
	std::unique_ptr<GpuUploadBuffer<CubeGBufferConstants>> m_cb;
	std::unique_ptr<GpuUploadBuffer<CubeGBufferConstants>> m_shadowCb;
	UINT m_cbElementSize = 0;

	Microsoft::WRL::ComPtr<ID3DBlob> m_vsBc;
	Microsoft::WRL::ComPtr<ID3DBlob> m_psBc;
	Microsoft::WRL::ComPtr<ID3DBlob> m_vsShadowBc;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSig;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_pso;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoShadow;

	DirectX::XMFLOAT3 m_home = {0.f, 0.f, 0.f};
	DirectX::XMFLOAT3 m_center = {0.f, 0.f, 0.f};
	float m_halfExtent = 55.f;
	float m_travelAmplitude = 140.f;
	float m_animSpeed = 0.85f;
	float m_spinY = 0.f;
	bool m_paused = false;
	float m_animTime = 0.f;
	float m_lastTotalTime = -1.f;
	DirectX::XMFLOAT4X4 m_prevWorldViewProj = MathUtils::Identity4x4();
	bool m_prevWvpValid = false;
};