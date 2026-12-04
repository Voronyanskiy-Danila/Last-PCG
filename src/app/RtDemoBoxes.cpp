// =============================================================================
// RtDemoBoxes.cpp — Лабораторная 4: боксы тестовой площадки RT теней
// =============================================================================

#include "RtDemoBoxes.h"

#include "../rendering/d3d12/D3d12_RenderHelpers.h"
#include "../rendering/d3d12/d3dx12.h"

#include <algorithm>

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

// Слоты CB: [0, kMaxBoxes) — G-buffer, далее 3 каскада CSM по kMaxBoxes.
constexpr UINT kCbSlots = RtDemoBoxes::kMaxBoxes * 4u;

void BuildCubeVerts(std::vector<V>& v, std::vector<uint32_t>& idx)
{
	struct Face
	{
		XMFLOAT3 n, t, b;
	};
	const Face faces[6] = {
		{{1, 0, 0}, {0, 0, 1}, {0, 1, 0}},
		{{-1, 0, 0}, {0, 0, -1}, {0, 1, 0}},
		{{0, 1, 0}, {1, 0, 0}, {0, 0, 1}},
		{{0, -1, 0}, {1, 0, 0}, {0, 0, -1}},
		{{0, 0, 1}, {-1, 0, 0}, {0, 1, 0}},
		{{0, 0, -1}, {1, 0, 0}, {0, 1, 0}},
	};
	for (const Face& f : faces)
	{
		const uint32_t base = static_cast<uint32_t>(v.size());
		const XMVECTOR n = XMLoadFloat3(&f.n);
		const XMVECTOR t = XMLoadFloat3(&f.t);
		const XMVECTOR b = XMLoadFloat3(&f.b);
		const float s[4][2] = {{-1, -1}, {-1, 1}, {1, 1}, {1, -1}};
		for (int k = 0; k < 4; ++k)
		{
			V vert{};
			XMStoreFloat3(&vert.Pos, n + t * s[k][0] + b * s[k][1]);
			vert.Normal = f.n;
			vert.Tex = {s[k][0] * 0.5f + 0.5f, s[k][1] * 0.5f + 0.5f};
			vert.Tangent = {f.t.x, f.t.y, f.t.z, 1.f};
			v.push_back(vert);
		}
		// Растеризация без отсечения; в TLAS инстансы с CULL_DISABLE — порядок не важен.
		const uint32_t q[6] = {0, 1, 2, 0, 2, 3};
		for (uint32_t k : q)
			idx.push_back(base + k);
	}
}
} // namespace

void RtDemoBoxes::UnitCubeMesh(std::vector<XMFLOAT3>& positions, std::vector<uint32_t>& indices)
{
	std::vector<V> v;
	// BuildCubeVerts дописывает индексы в конец: без clear() в BLAS куба попадали
	// индексы террейна (1.5M шт., почти все вне 24 вершин) → чтение за границей VB.
	// Аппаратный GPU это прощал, WARP падает с access violation.
	indices.clear();
	BuildCubeVerts(v, indices);
	positions.clear();
	for (const V& x : v)
		positions.push_back(x.Pos);
}

void RtDemoBoxes::Initialize(
	ID3D12Device* device,
	ID3D12GraphicsCommandList* cmdList,
	const DXGI_FORMAT* rtvFormats,
	UINT rtvCount,
	DXGI_FORMAT dsvFormat)
{
	std::vector<V> verts;
	std::vector<uint32_t> idx;
	BuildCubeVerts(verts, idx);

	m_geo = std::make_unique<MeshGeometry>();
	m_geo->Name = "RtDemoBox";
	m_geo->VertexByteStride = sizeof(V);
	m_geo->VertexBufferByteSize = static_cast<UINT>(verts.size() * sizeof(V));
	m_geo->IndexFormat = DXGI_FORMAT_R32_UINT;
	m_geo->IndexBufferByteSize = static_cast<UINT>(idx.size() * sizeof(uint32_t));
	m_geo->IndexCount = static_cast<UINT>(idx.size());
	m_geo->VertexBufferGPU = Dx12Utils::CreateDefaultBuffer(
		device, cmdList, verts.data(), m_geo->VertexBufferByteSize, m_geo->VertexBufferUploader);
	m_geo->IndexBufferGPU = Dx12Utils::CreateDefaultBuffer(
		device, cmdList, idx.data(), m_geo->IndexBufferByteSize, m_geo->IndexBufferUploader);

	m_cbElementSize = Dx12Utils::CalcConstantBufferByteSize(sizeof(CubeGBufferConstants));
	m_cb = std::make_unique<GpuUploadBuffer<CubeGBufferConstants>>(device, kCbSlots, true);

	ComPtr<ID3DBlob> vs = Dx12Utils::CompileShader(L"content/shaders/cube_gbuffer.hlsl", nullptr, "VS_Cube", "vs_5_0");
	ComPtr<ID3DBlob> ps = Dx12Utils::CompileShader(L"content/shaders/cube_gbuffer.hlsl", nullptr, "PS_Cube", "ps_5_0");
	ComPtr<ID3DBlob> vsShadow =
		Dx12Utils::CompileShader(L"content/shaders/cube_gbuffer.hlsl", nullptr, "VS_CubeShadow", "vs_5_0");

	CD3DX12_ROOT_PARAMETER rp{};
	rp.InitAsConstantBufferView(0u, 0u, D3D12_SHADER_VISIBILITY_ALL);
	CD3DX12_ROOT_SIGNATURE_DESC rsd(1u, &rp, 0u, nullptr, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);
	ComPtr<ID3DBlob> serialized;
	ComPtr<ID3DBlob> errors;
	ThrowIfFailed(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors));
	ThrowIfFailed(device->CreateRootSignature(
		0u, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&m_rootSig)));

	D3D12_INPUT_ELEMENT_DESC layout[] = {
		{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
		{"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
		{"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
		{"TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
	};

	D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
	pso.InputLayout = {layout, _countof(layout)};
	pso.pRootSignature = m_rootSig.Get();
	pso.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
	pso.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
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

	D3D12_GRAPHICS_PIPELINE_STATE_DESC sh = pso;
	sh.VS = {vsShadow->GetBufferPointer(), vsShadow->GetBufferSize()};
	sh.PS = {};
	rs.DepthBias = 40000;
	rs.SlopeScaledDepthBias = 1.0f;
	sh.RasterizerState = rs;
	sh.NumRenderTargets = 0u;
	for (UINT i = 0; i < 8u; ++i)
		sh.RTVFormats[i] = DXGI_FORMAT_UNKNOWN;
	sh.DSVFormat = DXGI_FORMAT_D32_FLOAT;
	ThrowIfFailed(device->CreateGraphicsPipelineState(&sh, IID_PPV_ARGS(&m_psoShadow)));
}

UINT RtDemoBoxes::Add(const Box& b)
{
	if (m_boxes.size() >= kMaxBoxes)
		return kMaxBoxes - 1u;
	m_boxes.push_back(b);
	m_prevWvp.push_back(MathUtils::Identity4x4());
	m_prevValid = false;
	return static_cast<UINT>(m_boxes.size() - 1u);
}

XMMATRIX RtDemoBoxes::WorldMatrix(UINT i) const
{
	const Box& b = m_boxes[i];
	return XMMatrixScaling(b.HalfExtents.x, b.HalfExtents.y, b.HalfExtents.z) * XMMatrixRotationY(b.Yaw) *
		XMMatrixTranslation(b.Center.x, b.Center.y, b.Center.z);
}

void RtDemoBoxes::DrawGBuffer(ID3D12GraphicsCommandList* cmd, CXMMATRIX view, CXMMATRIX proj, const XMFLOAT3& eyePosW)
{
	if (!Ready() || m_boxes.empty())
		return;

	cmd->SetGraphicsRootSignature(m_rootSig.Get());
	cmd->SetPipelineState(m_pso.Get());
	const D3D12_VERTEX_BUFFER_VIEW vbv = m_geo->VertexBufferView();
	const D3D12_INDEX_BUFFER_VIEW ibv = m_geo->IndexBufferView();
	cmd->IASetVertexBuffers(0u, 1u, &vbv);
	cmd->IASetIndexBuffer(&ibv);
	cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

	for (UINT i = 0; i < static_cast<UINT>(m_boxes.size()); ++i)
	{
		const Box& b = m_boxes[i];
		if (!b.Visible)
			continue;
		const XMMATRIX world = WorldMatrix(i);
		CubeGBufferConstants cb{};
		XMStoreFloat4x4(&cb.World, XMMatrixTranspose(world));
		XMStoreFloat4x4(&cb.WorldInvTranspose, XMMatrixTranspose(MathUtils::InverseTranspose(world)));
		XMStoreFloat4x4(&cb.WorldViewProj, XMMatrixTranspose(world * view * proj));
		cb.PrevWorldViewProj = m_prevValid ? m_prevWvp[i] : cb.WorldViewProj;
		cb.EyePosW = eyePosW;
		cb.Emissive = b.Emissive;
		cb.Albedo = b.Albedo;
		cb.Roughness = b.Roughness;
		m_cb->CopyData(static_cast<int>(i), cb);
		cmd->SetGraphicsRootConstantBufferView(
			0u, m_cb->Resource()->GetGPUVirtualAddress() + static_cast<UINT64>(i) * m_cbElementSize);
		cmd->DrawIndexedInstanced(m_geo->IndexCount, 1u, 0u, 0, 0u);
	}
}

void RtDemoBoxes::EndFrame(CXMMATRIX view, CXMMATRIX proj)
{
	for (UINT i = 0; i < static_cast<UINT>(m_boxes.size()); ++i)
		XMStoreFloat4x4(&m_prevWvp[i], XMMatrixTranspose(WorldMatrix(i) * view * proj));
	m_prevValid = true;
}

void RtDemoBoxes::DrawShadow(ID3D12GraphicsCommandList* cmd, CXMMATRIX lightViewProj, UINT cascadeIndex)
{
	if (!Ready() || m_boxes.empty() || cascadeIndex >= 3u)
		return;

	cmd->SetPipelineState(m_psoShadow.Get());
	cmd->SetGraphicsRootSignature(m_rootSig.Get());
	const D3D12_VERTEX_BUFFER_VIEW vbv = m_geo->VertexBufferView();
	const D3D12_INDEX_BUFFER_VIEW ibv = m_geo->IndexBufferView();
	cmd->IASetVertexBuffers(0u, 1u, &vbv);
	cmd->IASetIndexBuffer(&ibv);
	cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

	for (UINT i = 0; i < static_cast<UINT>(m_boxes.size()); ++i)
	{
		const Box& b = m_boxes[i];
		if (!b.Visible || !b.CastsShadow)
			continue;
		const UINT slot = kMaxBoxes * (1u + cascadeIndex) + i;
		CubeGBufferConstants cb{};
		XMStoreFloat4x4(&cb.WorldViewProj, XMMatrixTranspose(WorldMatrix(i) * lightViewProj));
		m_cb->CopyData(static_cast<int>(slot), cb);
		cmd->SetGraphicsRootConstantBufferView(
			0u, m_cb->Resource()->GetGPUVirtualAddress() + static_cast<UINT64>(slot) * m_cbElementSize);
		cmd->DrawIndexedInstanced(m_geo->IndexCount, 1u, 0u, 0, 0u);
	}
}
