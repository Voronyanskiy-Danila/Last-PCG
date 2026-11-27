#include "TemporalAA.h"

#include "../rendering/GBuffer.h"
#include "../rendering/d3d12/D3d12_RenderHelpers.h"

#include <algorithm>

using Microsoft::WRL::ComPtr;
using namespace DirectX;

float TemporalAA::Halton(UINT index, UINT base)
{
	float f = 1.0f;
	float r = 0.0f;
	UINT i = index;
	while (i > 0u)
	{
		f /= static_cast<float>(base);
		r += f * static_cast<float>(i % base);
		i /= base;
	}
	return r;
}

XMFLOAT2 TemporalAA::ComputeJitterNDC(UINT frameIndex, UINT width, UINT height) const
{
	const UINT idx = (frameIndex % kHaltonPeriod) + 1u;
	const float hx = Halton(idx, 2u);
	const float hy = Halton(idx, 3u);
	const float w = static_cast<float>((std::max)(width, 1u));
	const float h = static_cast<float>((std::max)(height, 1u));
	return {
		((hx - 0.5f) * 2.0f) / w,
		((hy - 0.5f) * 2.0f) / h};
}

void TemporalAA::Initialize(ID3D12Device* device, DXGI_FORMAT rtFormat)
{
	m_device = device;
	m_rtFormat = rtFormat;
	m_cb = std::make_unique<GpuUploadBuffer<TemporalAAConstants>>(device, 1u, true);
	m_vsBc = Dx12Utils::CompileShader(L"content/shaders/taa.hlsl", nullptr, "VS_Taa", "vs_5_0");
	m_psBc = Dx12Utils::CompileShader(L"content/shaders/taa.hlsl", nullptr, "PS_Taa", "ps_5_0");
	BuildPipeline(device);
	EnsureResolveSrvHeap(device);
}

void TemporalAA::EnsureResolveSrvHeap(ID3D12Device* device)
{
	if (!device)
		return;
	m_srvIncrement = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	if (m_resolveSrvHeap)
		return;
	D3D12_DESCRIPTOR_HEAP_DESC desc{};
	desc.NumDescriptors = 4u;
	desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
	desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
	ThrowIfFailed(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&m_resolveSrvHeap)));
}

void TemporalAA::Resize(ID3D12Device* device, UINT width, UINT height)
{
	m_device = device;
	m_width = width;
	m_height = height;
	if (!device || width == 0u || height == 0u)
		return;

	for (UINT i = 0; i < kHistoryCount; ++i)
	{
		m_history[i].Reset();
		m_historyState[i] = D3D12_RESOURCE_STATE_RENDER_TARGET;
	}
	m_rtvHeap.Reset();
	m_localSrvHeap.Reset();
	m_resolveSrvHeap.Reset();
	m_resetHistory = true;
	m_hasPrevFrame = false;
	m_writeIndex = 0;
	CreateTargets(device);
	EnsureResolveSrvHeap(device);
}

void TemporalAA::CreateTargets(ID3D12Device* device)
{
	m_rtvIncrement = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
	m_srvIncrement = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

	D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
	rtvDesc.NumDescriptors = kHistoryCount;
	rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
	ThrowIfFailed(device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&m_rtvHeap)));

	D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
	srvDesc.NumDescriptors = kHistoryCount;
	srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
	ThrowIfFailed(device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&m_localSrvHeap)));

	CD3DX12_HEAP_PROPERTIES heapDefault(D3D12_HEAP_TYPE_DEFAULT);
	const float clearColor[4] = {0.f, 0.f, 0.f, 0.f};
	CD3DX12_CLEAR_VALUE clearValue(m_rtFormat, clearColor);
	CD3DX12_RESOURCE_DESC texDesc = CD3DX12_RESOURCE_DESC::Tex2D(
		m_rtFormat, m_width, m_height, 1u, 1u, 1u, 0u, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);

	D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
	D3D12_CPU_DESCRIPTOR_HANDLE srv = m_localSrvHeap->GetCPUDescriptorHandleForHeapStart();

	for (UINT i = 0; i < kHistoryCount; ++i)
	{
		ThrowIfFailed(device->CreateCommittedResource(
			&heapDefault,
			D3D12_HEAP_FLAG_NONE,
			&texDesc,
			D3D12_RESOURCE_STATE_RENDER_TARGET,
			&clearValue,
			IID_PPV_ARGS(&m_history[i])));

		device->CreateRenderTargetView(m_history[i].Get(), nullptr, rtv);
		m_historySrvCpu[i] = srv;

		D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
		sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		sd.Format = m_rtFormat;
		sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		sd.Texture2D.MipLevels = 1u;
		device->CreateShaderResourceView(m_history[i].Get(), &sd, srv);

		rtv.ptr += m_rtvIncrement;
		srv.ptr += m_srvIncrement;
		m_historyState[i] = D3D12_RESOURCE_STATE_RENDER_TARGET;
	}
}

void TemporalAA::CreateSrvs(
	ID3D12Device* device,
	UINT heapOffsetFirst,
	UINT descriptorIncrementSize,
	ID3D12DescriptorHeap* shaderVisibleSrvHeap)
{
	if (!device || !shaderVisibleSrvHeap || !m_history[0])
		return;

	D3D12_CPU_DESCRIPTOR_HANDLE dst = shaderVisibleSrvHeap->GetCPUDescriptorHandleForHeapStart();
	dst.ptr += static_cast<SIZE_T>(heapOffsetFirst) * descriptorIncrementSize;
	for (UINT i = 0; i < kHistoryCount; ++i)
	{
		D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
		sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		sd.Format = m_rtFormat;
		sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		sd.Texture2D.MipLevels = 1u;
		device->CreateShaderResourceView(m_history[i].Get(), &sd, dst);
		dst.ptr += descriptorIncrementSize;
	}
}

void TemporalAA::BuildPipeline(ID3D12Device* device)
{
	CD3DX12_DESCRIPTOR_RANGE srvTable{};
	srvTable.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 4u, 0u);

	CD3DX12_ROOT_PARAMETER rp[2]{};
	rp[0].InitAsConstantBufferView(0u, 0u, D3D12_SHADER_VISIBILITY_PIXEL);
	rp[1].InitAsDescriptorTable(1u, &srvTable, D3D12_SHADER_VISIBILITY_PIXEL);

	CD3DX12_STATIC_SAMPLER_DESC samplers[2]{};
	samplers[0].Init(
		0u,
		D3D12_FILTER_MIN_MAG_MIP_LINEAR,
		D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
		D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
		D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
	samplers[1].Init(
		1u,
		D3D12_FILTER_MIN_MAG_MIP_POINT,
		D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
		D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
		D3D12_TEXTURE_ADDRESS_MODE_CLAMP);

	CD3DX12_ROOT_SIGNATURE_DESC rsd{};
	rsd.Init(2u, rp, 2u, samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE);

	ComPtr<ID3DBlob> serialized;
	ComPtr<ID3DBlob> errors;
	ThrowIfFailed(D3D12SerializeRootSignature(
		&rsd, D3D_ROOT_SIGNATURE_VERSION_1, serialized.GetAddressOf(), errors.GetAddressOf()));
	ThrowIfFailed(device->CreateRootSignature(
		0u,
		serialized->GetBufferPointer(),
		serialized->GetBufferSize(),
		IID_PPV_ARGS(&m_rootSig)));

	D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
	pso.pRootSignature = m_rootSig.Get();
	pso.VS = {m_vsBc->GetBufferPointer(), m_vsBc->GetBufferSize()};
	pso.PS = {m_psBc->GetBufferPointer(), m_psBc->GetBufferSize()};
	CD3DX12_RASTERIZER_DESC rs(D3D12_DEFAULT);
	rs.CullMode = D3D12_CULL_MODE_NONE;
	pso.RasterizerState = rs;
	pso.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
	CD3DX12_DEPTH_STENCIL_DESC ds(D3D12_DEFAULT);
	ds.DepthEnable = FALSE;
	ds.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
	pso.DepthStencilState = ds;
	pso.SampleMask = UINT_MAX;
	pso.SampleDesc.Count = 1u;
	pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	pso.NumRenderTargets = 1u;
	pso.RTVFormats[0] = m_rtFormat;
	ThrowIfFailed(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&m_psoResolve)));
}

void TemporalAA::Transition(
	ID3D12GraphicsCommandList* cmd,
	ID3D12Resource* res,
	D3D12_RESOURCE_STATES& tracked,
	D3D12_RESOURCE_STATES next)
{
	if (!cmd || !res || tracked == next)
		return;
	auto b = CD3DX12_RESOURCE_BARRIER::Transition(res, tracked, next);
	cmd->ResourceBarrier(1u, &b);
	tracked = next;
}

void TemporalAA::CopyDistinct(
	ID3D12GraphicsCommandList* cmd,
	ID3D12Resource* dst,
	D3D12_RESOURCE_STATES& dstState,
	ID3D12Resource* src,
	D3D12_RESOURCE_STATES& srcState)
{
	if (!cmd || !dst || !src || dst == src)
		return;
	Transition(cmd, src, srcState, D3D12_RESOURCE_STATE_COPY_SOURCE);
	Transition(cmd, dst, dstState, D3D12_RESOURCE_STATE_COPY_DEST);
	cmd->CopyResource(dst, src);
}

void TemporalAA::Resolve(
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
	FXMMATRIX prevViewProj,
	FXMMATRIX currViewProj,
	XMFLOAT2 jitterNDC)
{
	(void)jitterNDC;
	(void)destRtv;
	if (!cmd || !currentColor || !destResource || !m_history[0] || !m_psoResolve || !m_cb || !m_device)
		return;

	EnsureResolveSrvHeap(m_device);

	const D3D12_RESOURCE_DESC destDesc = destResource->GetDesc();
	const D3D12_RESOURCE_DESC srcDesc = currentColor->GetDesc();
	const bool sizesOk =
		destDesc.Width == m_width && destDesc.Height == m_height &&
		srcDesc.Width == m_width && srcDesc.Height == m_height;

	if (!sizesOk)
	{
		CopyDistinct(cmd, destResource, destState, currentColor, currentColorState);
		Transition(cmd, destResource, destState, D3D12_RESOURCE_STATE_RENDER_TARGET);
		return;
	}

	const UINT readIndex = 1u - m_writeIndex;
	const UINT writeIndex = m_writeIndex;

	const bool shaderResolve =
		worldPos &&
		(m_debugMotionVectors || (m_accumulate && m_hasPrevFrame && !m_resetHistory));

	if (!shaderResolve)
	{
		CopyDistinct(cmd, destResource, destState, currentColor, currentColorState);
		CopyDistinct(
			cmd,
			m_history[writeIndex].Get(),
			m_historyState[writeIndex],
			currentColor,
			currentColorState);
		Transition(cmd, destResource, destState, D3D12_RESOURCE_STATE_RENDER_TARGET);
		Transition(
			cmd,
			m_history[writeIndex].Get(),
			m_historyState[writeIndex],
			D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
		Transition(cmd, currentColor, currentColorState, D3D12_RESOURCE_STATE_RENDER_TARGET);
		m_writeIndex = readIndex;
		m_resetHistory = false;
		m_hasPrevFrame = true;
		return;
	}

	TemporalAAConstants cb{};
	XMStoreFloat4x4(&cb.PrevViewProj, XMMatrixTranspose(prevViewProj));
	XMStoreFloat4x4(&cb.CurrViewProj, XMMatrixTranspose(currViewProj));
	cb.InvScreen_Blend_Reset = {
		1.0f / (std::max)(viewport.Width, 1.0f),
		1.0f / (std::max)(viewport.Height, 1.0f),
		m_accumulate ? 0.82f : 0.0f,
		0.0f};
	cb.Jitter_Debug_Scale = {
		0.f,
		0.f,
		m_debugMotionVectors ? 1.0f : 0.0f,
		m_debugMotionVectors ? 220.0f : 25.0f};
	m_cb->CopyData(0, cb);

	D3D12_CPU_DESCRIPTOR_HANDLE cpu = m_resolveSrvHeap->GetCPUDescriptorHandleForHeapStart();
	auto makeSrv = [&](ID3D12Resource* res, DXGI_FORMAT fmt) {
		D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
		sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		sd.Format = fmt;
		sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		sd.Texture2D.MipLevels = 1u;
		m_device->CreateShaderResourceView(res, &sd, cpu);
		cpu.ptr += m_srvIncrement;
	};
	makeSrv(currentColor, m_rtFormat);
	makeSrv(m_history[readIndex].Get(), m_rtFormat);
	makeSrv(worldPos, worldPosFormat);
	if (matExtra)
		makeSrv(matExtra, GBuffer::RtFormat(3u));
	else
		makeSrv(worldPos, GBuffer::RtFormat(3u));

	Transition(cmd, currentColor, currentColorState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	Transition(
		cmd,
		m_history[readIndex].Get(),
		m_historyState[readIndex],
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	Transition(
		cmd,
		m_history[writeIndex].Get(),
		m_historyState[writeIndex],
		D3D12_RESOURCE_STATE_RENDER_TARGET);

	D3D12_CPU_DESCRIPTOR_HANDLE historyRtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
	historyRtv.ptr += static_cast<SIZE_T>(writeIndex) * m_rtvIncrement;

	ID3D12DescriptorHeap* heaps[] = {m_resolveSrvHeap.Get()};
	cmd->SetDescriptorHeaps(1u, heaps);
	cmd->RSSetViewports(1u, &viewport);
	cmd->RSSetScissorRects(1u, &scissor);
	cmd->OMSetRenderTargets(1u, &historyRtv, FALSE, nullptr);

	cmd->SetPipelineState(m_psoResolve.Get());
	cmd->SetGraphicsRootSignature(m_rootSig.Get());
	cmd->SetGraphicsRootConstantBufferView(0u, m_cb->Resource()->GetGPUVirtualAddress());

	const CD3DX12_GPU_DESCRIPTOR_HANDLE srvGpu(m_resolveSrvHeap->GetGPUDescriptorHandleForHeapStart());
	cmd->SetGraphicsRootDescriptorTable(1u, srvGpu);
	cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	cmd->IASetVertexBuffers(0u, 0u, nullptr);
	cmd->DrawInstanced(3u, 1u, 0u, 0u);

	// Resolved frame → display (always distinct from scene + history RT).
	CopyDistinct(
		cmd,
		destResource,
		destState,
		m_history[writeIndex].Get(),
		m_historyState[writeIndex]);

	Transition(cmd, destResource, destState, D3D12_RESOURCE_STATE_RENDER_TARGET);
	Transition(
		cmd,
		m_history[writeIndex].Get(),
		m_historyState[writeIndex],
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	Transition(cmd, currentColor, currentColorState, D3D12_RESOURCE_STATE_RENDER_TARGET);

	m_writeIndex = readIndex;
	m_resetHistory = false;
	m_hasPrevFrame = true;
}