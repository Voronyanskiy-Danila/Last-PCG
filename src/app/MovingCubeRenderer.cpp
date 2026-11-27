#include "MovingCubeRenderer.h"

#include "../rendering/GBuffer.h"
#include "../rendering/d3d12/D3d12_RenderHelpers.h"
#include "../rendering/d3d12/d3dx12.h"

#include <cmath>
#include <vector>

using namespace DirectX;
using Microsoft::WRL::ComPtr;

namespace
{
struct V
{
	XMFLOAT3 Pos;
	XMFLOAT3 Normal;
	XMFLOAT2 Tex;
	XMFLOAT4 Tangent;
};
} // namespace

void MovingCubeRenderer::SetHome(const XMFLOAT3& home, float halfExtent, float travelAmplitude)
{
	m_home = home;
	m_center = home;
	m_halfExtent = halfExtent;
	m_travelAmplitude = travelAmplitude;
}

void MovingCubeRenderer::Tick(float totalTimeSec)
{
	// Lab 4: собственное время анимации, чтобы можно было поставить на паузу (P).
	const float dt = (m_lastTotalTime < 0.f) ? 0.f : (totalTimeSec - m_lastTotalTime);
	m_lastTotalTime = totalTimeSec;
	if (!m_paused)
		m_animTime += dt;
	m_center = m_home;
	m_center.z += std::sinf(m_animTime * m_animSpeed) * m_travelAmplitude;
	m_spinY = m_animTime * 0.55f;
}

XMMATRIX MovingCubeRenderer::WorldMatrix() const
{
	return XMMatrixScaling(m_halfExtent, m_halfExtent, m_halfExtent) *
		XMMatrixRotationY(m_spinY) *
		XMMatrixTranslation(m_center.x, m_center.y, m_center.z);
}

void MovingCubeRenderer::BuildMesh(ID3D12Device* device, ID3D12GraphicsCommandList* cmdList)
{
	// Unit cube [-1, 1]^3 — 24 verts / 36 indices.
	const V verts[] = {
		{{-1, -1, -1}, {0, 0, -1}, {0, 1}, {1, 0, 0, 1}},
		{{-1, 1, -1}, {0, 0, -1}, {0, 0}, {1, 0, 0, 1}},
		{{1, 1, -1}, {0, 0, -1}, {1, 0}, {1, 0, 0, 1}},
		{{1, -1, -1}, {0, 0, -1}, {1, 1}, {1, 0, 0, 1}},
		{{-1, -1, 1}, {0, 0, 1}, {1, 1}, {-1, 0, 0, 1}},
		{{1, -1, 1}, {0, 0, 1}, {0, 1}, {-1, 0, 0, 1}},
		{{1, 1, 1}, {0, 0, 1}, {0, 0}, {-1, 0, 0, 1}},
		{{-1, 1, 1}, {0, 0, 1}, {1, 0}, {-1, 0, 0, 1}},
		{{-1, 1, -1}, {-1, 0, 0}, {1, 0}, {0, 0, 1, 1}},
		{{-1, 1, 1}, {-1, 0, 0}, {1, 1}, {0, 0, 1, 1}},
		{{-1, -1, 1}, {-1, 0, 0}, {0, 1}, {0, 0, 1, 1}},
		{{-1, -1, -1}, {-1, 0, 0}, {0, 0}, {0, 0, 1, 1}},
		{{1, -1, -1}, {1, 0, 0}, {1, 1}, {0, 0, -1, 1}},
		{{1, 1, -1}, {1, 0, 0}, {1, 0}, {0, 0, -1, 1}},
		{{1, 1, 1}, {1, 0, 0}, {0, 0}, {0, 0, -1, 1}},
		{{1, -1, 1}, {1, 0, 0}, {0, 1}, {0, 0, -1, 1}},
		{{-1, -1, 1}, {0, -1, 0}, {0, 1}, {1, 0, 0, 1}},
		{{1, -1, 1}, {0, -1, 0}, {1, 1}, {1, 0, 0, 1}},
		{{1, -1, -1}, {0, -1, 0}, {1, 0}, {1, 0, 0, 1}},
		{{-1, -1, -1}, {0, -1, 0}, {0, 0}, {1, 0, 0, 1}},
		{{-1, 1, -1}, {0, 1, 0}, {0, 0}, {1, 0, 0, 1}},
		{{-1, 1, 1}, {0, 1, 0}, {0, 1}, {1, 0, 0, 1}},
		{{1, 1, 1}, {0, 1, 0}, {1, 1}, {1, 0, 0, 1}},
		{{1, 1, -1}, {0, 1, 0}, {1, 0}, {1, 0, 0, 1}},
	};
	const uint16_t indices[] = {
		0, 1, 2, 0, 2, 3,
		4, 5, 6, 4, 6, 7,
		8, 9, 10, 8, 10, 11,
		12, 13, 14, 12, 14, 15,
		16, 17, 18, 16, 18, 19,
		20, 21, 22, 20, 22, 23,
	};

	m_geo = std::make_unique<MeshGeometry>();
	m_geo->Name = "TaaDemoCube";
	m_geo->VertexByteStride = sizeof(V);
	m_geo->VertexBufferByteSize = sizeof(verts);
	m_geo->IndexFormat = DXGI_FORMAT_R16_UINT;
	m_geo->IndexBufferByteSize = sizeof(indices);
	m_geo->IndexCount = static_cast<UINT>(_countof(indices));

	ThrowIfFailed(D3DCreateBlob(m_geo->VertexBufferByteSize, &m_geo->VertexBufferCPU));
	memcpy(m_geo->VertexBufferCPU->GetBufferPointer(), verts, m_geo->VertexBufferByteSize);
	ThrowIfFailed(D3DCreateBlob(m_geo->IndexBufferByteSize, &m_geo->IndexBufferCPU));
	memcpy(m_geo->IndexBufferCPU->GetBufferPointer(), indices, m_geo->IndexBufferByteSize);

	m_geo->VertexBufferGPU = Dx12Utils::CreateDefaultBuffer(
		device, cmdList, verts, m_geo->VertexBufferByteSize, m_geo->VertexBufferUploader);
	m_geo->IndexBufferGPU = Dx12Utils::CreateDefaultBuffer(
		device, cmdList, indices, m_geo->IndexBufferByteSize, m_geo->IndexBufferUploader);
}

void MovingCubeRenderer::BuildPipeline(
	ID3D12Device* device,
	DXGI_FORMAT* rtvFormats,
	UINT rtvCount,
	DXGI_FORMAT dsvFormat)
{
	m_vsBc = Dx12Utils::CompileShader(L"content/shaders/cube_gbuffer.hlsl", nullptr, "VS_Cube", "vs_5_0");
	m_psBc = Dx12Utils::CompileShader(L"content/shaders/cube_gbuffer.hlsl", nullptr, "PS_Cube", "ps_5_0");

	CD3DX12_ROOT_PARAMETER rp{};
	rp.InitAsConstantBufferView(0u, 0u, D3D12_SHADER_VISIBILITY_ALL);

	CD3DX12_ROOT_SIGNATURE_DESC rsd(
		1u,
		&rp,
		0u,
		nullptr,
		D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);

	ComPtr<ID3DBlob> serialized;
	ComPtr<ID3DBlob> errors;
	ThrowIfFailed(D3D12SerializeRootSignature(
		&rsd, D3D_ROOT_SIGNATURE_VERSION_1, serialized.GetAddressOf(), errors.GetAddressOf()));
	if (errors)
		OutputDebugStringA(static_cast<char*>(errors->GetBufferPointer()));
	ThrowIfFailed(device->CreateRootSignature(
		0u,
		serialized->GetBufferPointer(),
		serialized->GetBufferSize(),
		IID_PPV_ARGS(&m_rootSig)));

	D3D12_INPUT_ELEMENT_DESC layout[] = {
		{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
		{"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
		{"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
		{"TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
	};

	D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
	pso.InputLayout = {layout, _countof(layout)};
	pso.pRootSignature = m_rootSig.Get();
	pso.VS = {m_vsBc->GetBufferPointer(), m_vsBc->GetBufferSize()};
	pso.PS = {m_psBc->GetBufferPointer(), m_psBc->GetBufferSize()};
	CD3DX12_RASTERIZER_DESC rs(D3D12_DEFAULT);
	rs.CullMode = D3D12_CULL_MODE_NONE;
	pso.RasterizerState = rs;
	pso.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
	pso.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
	pso.SampleMask = UINT_MAX;
	pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	pso.NumRenderTargets = rtvCount;
	for (UINT i = 0; i < rtvCount; ++i)
		pso.RTVFormats[i] = rtvFormats[i];
	pso.DSVFormat = dsvFormat;
	pso.SampleDesc.Count = 1u;
	ThrowIfFailed(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&m_pso)));
}

void MovingCubeRenderer::BuildShadowPipeline(ID3D12Device* device)
{
	m_vsShadowBc = Dx12Utils::CompileShader(
		L"content/shaders/cube_gbuffer.hlsl", nullptr, "VS_CubeShadow", "vs_5_0");

	D3D12_INPUT_ELEMENT_DESC layout[] = {
		{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
		{"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
		{"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
		{"TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
	};

	D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
	pso.InputLayout = {layout, _countof(layout)};
	pso.pRootSignature = m_rootSig.Get();
	pso.VS = {m_vsShadowBc->GetBufferPointer(), m_vsShadowBc->GetBufferSize()};
	pso.PS = {};
	CD3DX12_RASTERIZER_DESC rs(D3D12_DEFAULT);
	rs.CullMode = D3D12_CULL_MODE_NONE;
	rs.DepthBias = 40000;
	rs.SlopeScaledDepthBias = 1.0f;
	pso.RasterizerState = rs;
	pso.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
	pso.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
	pso.SampleMask = UINT_MAX;
	pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	pso.NumRenderTargets = 0u;
	pso.DSVFormat = DXGI_FORMAT_D32_FLOAT;
	pso.SampleDesc.Count = 1u;
	ThrowIfFailed(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&m_psoShadow)));
}

void MovingCubeRenderer::Initialize(
	ID3D12Device* device,
	ID3D12GraphicsCommandList* cmdList,
	DXGI_FORMAT* rtvFormats,
	UINT rtvCount,
	DXGI_FORMAT dsvFormat)
{
	m_cbElementSize = Dx12Utils::CalcConstantBufferByteSize(sizeof(CubeGBufferConstants));
	m_cb = std::make_unique<GpuUploadBuffer<CubeGBufferConstants>>(device, 1u, true);
	m_shadowCb = std::make_unique<GpuUploadBuffer<CubeGBufferConstants>>(device, 4u, true);
	BuildMesh(device, cmdList);
	BuildPipeline(device, rtvFormats, rtvCount, dsvFormat);
	BuildShadowPipeline(device);
}

void MovingCubeRenderer::DrawGBuffer(
	ID3D12GraphicsCommandList* cmd,
	CXMMATRIX view,
	CXMMATRIX proj,
	const XMFLOAT3& eyePosW)
{
	if (!Ready())
		return;

	const XMMATRIX world = WorldMatrix();
	const XMMATRIX wvp = world * view * proj;

	CubeGBufferConstants cb{};
	XMStoreFloat4x4(&cb.World, XMMatrixTranspose(world));
	XMStoreFloat4x4(&cb.WorldInvTranspose, XMMatrixTranspose(MathUtils::InverseTranspose(world)));
	XMStoreFloat4x4(&cb.WorldViewProj, XMMatrixTranspose(wvp));
	if (m_prevWvpValid)
		cb.PrevWorldViewProj = m_prevWorldViewProj;
	else
		cb.PrevWorldViewProj = cb.WorldViewProj;
	cb.EyePosW = eyePosW;
	cb.Albedo = {0.92f, 0.38f, 0.28f};
	cb.Roughness = 0.35f;
	m_cb->CopyData(0, cb);

	cmd->SetGraphicsRootSignature(m_rootSig.Get());
	cmd->SetPipelineState(m_pso.Get());
	cmd->SetGraphicsRootConstantBufferView(0u, m_cb->Resource()->GetGPUVirtualAddress());

	const D3D12_VERTEX_BUFFER_VIEW vbv = m_geo->VertexBufferView();
	const D3D12_INDEX_BUFFER_VIEW ibv = m_geo->IndexBufferView();
	cmd->IASetVertexBuffers(0u, 1u, &vbv);
	cmd->IASetIndexBuffer(&ibv);
	cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	cmd->DrawIndexedInstanced(m_geo->IndexCount, 1u, 0u, 0, 0u);
}

void MovingCubeRenderer::EndFrame(CXMMATRIX view, CXMMATRIX proj)
{
	const XMMATRIX world = WorldMatrix();
	XMStoreFloat4x4(&m_prevWorldViewProj, XMMatrixTranspose(world * view * proj));
	m_prevWvpValid = true;
}

void MovingCubeRenderer::InvalidateTemporal()
{
	m_prevWvpValid = false;
}

void MovingCubeRenderer::DrawShadow(ID3D12GraphicsCommandList* cmd, CXMMATRIX lightViewProj, UINT cascadeIndex)
{
	if (!Ready() || !m_psoShadow || cascadeIndex >= 3u)
		return;

	const XMMATRIX world = WorldMatrix();
	const XMMATRIX wvp = world * lightViewProj;

	CubeGBufferConstants cb{};
	XMStoreFloat4x4(&cb.World, XMMatrixTranspose(world));
	XMStoreFloat4x4(&cb.WorldInvTranspose, XMMatrixTranspose(MathUtils::InverseTranspose(world)));
	XMStoreFloat4x4(&cb.WorldViewProj, XMMatrixTranspose(wvp));
	m_shadowCb->CopyData(static_cast<int>(cascadeIndex), cb);

	cmd->SetPipelineState(m_psoShadow.Get());
	cmd->SetGraphicsRootSignature(m_rootSig.Get());
	cmd->SetGraphicsRootConstantBufferView(
		0u,
		m_shadowCb->Resource()->GetGPUVirtualAddress() +
			static_cast<UINT64>(cascadeIndex) * static_cast<UINT64>(m_cbElementSize));

	const D3D12_VERTEX_BUFFER_VIEW vbv = m_geo->VertexBufferView();
	const D3D12_INDEX_BUFFER_VIEW ibv = m_geo->IndexBufferView();
	cmd->IASetVertexBuffers(0u, 1u, &vbv);
	cmd->IASetIndexBuffer(&ibv);
	cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	cmd->DrawIndexedInstanced(m_geo->IndexCount, 1u, 0u, 0, 0u);
}