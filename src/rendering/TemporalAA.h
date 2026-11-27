#pragma once

#include "TemporalAAStructures.h"
#include "../rendering/d3d12/D3d12_GpuUploadBuffer.h"
#include "../rendering/d3d12/d3dx12.h"

#include <DirectXMath.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>
#include <memory>

class TemporalAA
{
public:
	static constexpr UINT kHistoryCount = 2u;
	static constexpr UINT kSrvCount = kHistoryCount;
	static constexpr UINT kHaltonPeriod = 16u;

	void Initialize(ID3D12Device* device, DXGI_FORMAT rtFormat);
	void Resize(ID3D12Device* device, UINT width, UINT height);

	void CreateSrvs(
		ID3D12Device* device,
		UINT heapOffsetFirst,
		UINT descriptorIncrementSize,
		ID3D12DescriptorHeap* shaderVisibleSrvHeap);

	DirectX::XMFLOAT2 ComputeJitterNDC(UINT frameIndex, UINT width, UINT height) const;
	void MarkHistoryInvalid() { m_resetHistory = true; }

	void SetAccumulate(bool enabled)
	{
		if (enabled != m_accumulate)
			m_resetHistory = true;
		m_accumulate = enabled;
	}
	bool Accumulate() const { return m_accumulate; }

	void SetDebugMotionVectors(bool enabled) { m_debugMotionVectors = enabled; }
	bool DebugMotionVectors() const { return m_debugMotionVectors; }

	void Resolve(
		ID3D12GraphicsCommandList* cmd,
		ID3D12Resource* currentColor,
		D3D12_RESOURCE_STATES& currentColorState,
		ID3D12Resource* worldPos,
		DXGI_FORMAT worldPosFormat,
		ID3D12Resource* matExtra,
		ID3D12Resource* destResource,
		D3D12_RESOURCE_STATES& destState,
		D3D12_CPU_DESCRIPTOR_HANDLE destRtv,
		const D3D12_VIEWPORT& viewport,
		const D3D12_RECT& scissor,
		DirectX::FXMMATRIX prevViewProj,
		DirectX::FXMMATRIX currViewProj,
		DirectX::XMFLOAT2 jitterNDC);

private:
	void BuildPipeline(ID3D12Device* device);
	void CreateTargets(ID3D12Device* device);
	void EnsureResolveSrvHeap(ID3D12Device* device);
	void Transition(
		ID3D12GraphicsCommandList* cmd,
		ID3D12Resource* res,
		D3D12_RESOURCE_STATES& tracked,
		D3D12_RESOURCE_STATES next);
	void CopyDistinct(
		ID3D12GraphicsCommandList* cmd,
		ID3D12Resource* dst,
		D3D12_RESOURCE_STATES& dstState,
		ID3D12Resource* src,
		D3D12_RESOURCE_STATES& srcState);

	static float Halton(UINT index, UINT base);

	ID3D12Device* m_device = nullptr;
	UINT m_width = 0;
	UINT m_height = 0;
	DXGI_FORMAT m_rtFormat = DXGI_FORMAT_R8G8B8A8_UNORM;

	Microsoft::WRL::ComPtr<ID3D12Resource> m_history[kHistoryCount];
	D3D12_RESOURCE_STATES m_historyState[kHistoryCount] = {
		D3D12_RESOURCE_STATE_RENDER_TARGET,
		D3D12_RESOURCE_STATE_RENDER_TARGET};

	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_rtvHeap;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_localSrvHeap;
	// Own shader-visible heap: [0]=current, [1]=history, [2]=world — avoids app-heap index bugs.
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_resolveSrvHeap;
	UINT m_rtvIncrement = 0;
	UINT m_srvIncrement = 0;
	D3D12_CPU_DESCRIPTOR_HANDLE m_historySrvCpu[kHistoryCount]{};

	Microsoft::WRL::ComPtr<ID3DBlob> m_vsBc;
	Microsoft::WRL::ComPtr<ID3DBlob> m_psBc;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSig;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoResolve;

	std::unique_ptr<GpuUploadBuffer<TemporalAAConstants>> m_cb;

	UINT m_writeIndex = 0;
	bool m_resetHistory = true;
	bool m_hasPrevFrame = false;
	bool m_accumulate = true;
	bool m_debugMotionVectors = false;
};
