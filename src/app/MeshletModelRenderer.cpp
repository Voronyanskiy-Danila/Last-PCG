// =============================================================================
// MeshletModelRenderer.cpp — Лабораторная 5: Mesh Pipeline
// =============================================================================

#include "MeshletModelRenderer.h"

#include "../rendering/d3d12/D3d12_RenderHelpers.h"
#include "../rendering/d3d12/DxcShaderCompiler.h"
#include "../rendering/d3d12/d3dx12.h"

#include <algorithm>

using namespace DirectX;
using Microsoft::WRL::ComPtr;

namespace
{
constexpr wchar_t kShaderFile[] = L"content/shaders/meshlet_gbuffer.hlsl";
constexpr wchar_t kCubeShaderFile[] = L"content/shaders/cube_gbuffer.hlsl";

// Root signature (одна на оба конвейера):
//   [0] CBV  b0 — CubeCB: матрицы объекта/камеры, albedo (как у cube_gbuffer.hlsl)
//   [1] 4×32 b1 — root constants: первый meshlet и их число для DispatchMesh
//   [2] SRV  t0 — вершины
//   [3] SRV  t1 — уникальные индексы вершин meshlets
//   [4] SRV  t2 — упакованные локальные индексы треугольников
//   [5] SRV  t3 — описания meshlets
enum RootParam : UINT
{
	kRootCb = 0,
	kRootDrawConstants,
	kRootVertices,
	kRootUniqueVertexIndices,
	kRootPrimitiveIndices,
	kRootMeshlets,
	kRootCount
};

// DispatchMesh: не больше 65535 групп по одной оси → режем на порции.
constexpr UINT kMaxGroupsPerDispatch = 65535u;

// Pipeline State Stream для Mesh Shader PSO. Обычный D3D12_GRAPHICS_PIPELINE_STATE_DESC
// не знает про MS, поэтому PSO собирается из «подобъектов» (тип + данные) и
// создаётся через ID3D12Device2::CreatePipelineState.
template <D3D12_PIPELINE_STATE_SUBOBJECT_TYPE TType, typename TData>
struct alignas(void*) PsoSubobject
{
	D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type = TType;
	TData Data{};
};

struct MeshPsoStream
{
	PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, ID3D12RootSignature*> RootSignature;
	PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS, D3D12_SHADER_BYTECODE> MS;
	PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, D3D12_SHADER_BYTECODE> PS;
	PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, D3D12_RASTERIZER_DESC> Rasterizer;
	PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, D3D12_BLEND_DESC> Blend;
	PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, D3D12_DEPTH_STENCIL_DESC> DepthStencil;
	PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, DXGI_FORMAT> DsvFormat;
	PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, D3D12_RT_FORMAT_ARRAY> RtvFormats;
	PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, DXGI_SAMPLE_DESC> SampleDesc;
	PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, UINT> SampleMask;
};

DxcShaderCompiler::Bytecode CompileOrThrow(const wchar_t* file, const wchar_t* entry, const wchar_t* target)
{
	DxcShaderCompiler::Bytecode bc;
	std::wstring err;
	if (!DxcShaderCompiler::CompileFromFile(file, entry, target, bc, &err))
		throw std::wstring(L"Shader ") + entry + L" (" + target + L"): " + err;
	return bc;
}
} // namespace

bool MeshletModelRenderer::Initialize(
	ID3D12Device* device,
	ID3D12GraphicsCommandList* cmdList,
	const DXGI_FORMAT* rtvFormats,
	UINT rtvCount,
	DXGI_FORMAT dsvFormat,
	MeshletMesh&& mesh)
{
	m_ready = false;
	m_meshSupported = false;
	m_mesh = std::move(mesh);
	m_stats = ValidateMeshlets(m_mesh);

	// Mesh Shader: D3D12_OPTIONS7.MeshShaderTier ≥ 1 и Shader Model 6.5.
	D3D12_FEATURE_DATA_D3D12_OPTIONS7 o7{};
	D3D12_FEATURE_DATA_SHADER_MODEL sm{D3D_SHADER_MODEL_6_5};
	const bool tierOk = SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &o7, sizeof(o7))) &&
		o7.MeshShaderTier >= D3D12_MESH_SHADER_TIER_1;
	const bool smOk = SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm))) &&
		sm.HighestShaderModel >= D3D_SHADER_MODEL_6_5;
	m_meshSupported = tierOk && smOk;

	std::wstring dxcErr;
	if (!DxcShaderCompiler::IsAvailable(&dxcErr))
	{
		m_status = L"MS: " + dxcErr;
		return false;
	}

	m_cb = std::make_unique<GpuUploadBuffer<CubeGBufferConstants>>(device, 1u, true);
	m_shadowCb = std::make_unique<GpuUploadBuffer<CubeGBufferConstants>>(device, 4u, true);
	m_cbElementSize = Dx12Utils::CalcConstantBufferByteSize(sizeof(CubeGBufferConstants));

	try
	{
		CreateBuffers(device, cmdList);
		BuildRootSignature(device);
		BuildClassicPso(device, rtvFormats, rtvCount, dsvFormat);
		BuildShadowPso(device);
		if (m_meshSupported)
			BuildMeshPsos(device, rtvFormats, rtvCount, dsvFormat);
	}
	catch (DxException& e)
	{
		m_status = L"MS: " + e.ToString();
		MessageBoxW(nullptr, m_status.c_str(), L"Mesh pipeline", MB_OK);
		return false;
	}
	catch (std::wstring& msg)
	{
		m_status = L"MS: " + msg;
		MessageBoxW(nullptr, m_status.c_str(), L"Mesh pipeline: shader compile error", MB_OK);
		return false;
	}

	m_status = m_meshSupported ? L"Mesh Shader tier 1" : L"no Mesh Shader support (VS only)";
	m_ready = true;
	return true;
}

void MeshletModelRenderer::CreateBuffers(ID3D12Device* device, ID3D12GraphicsCommandList* cmdList)
{
	auto upload = [&](const auto& vec, ComPtr<ID3D12Resource>& gpu, ComPtr<ID3D12Resource>& up) {
		const UINT64 bytes = static_cast<UINT64>(vec.size()) * sizeof(vec[0]);
		// CreateDefaultBuffer: DEFAULT heap + копия через upload heap, в конце GENERIC_READ
		// (подходит и как VB/IB, и как SRV для Mesh Shader).
		gpu = Dx12Utils::CreateDefaultBuffer(device, cmdList, vec.data(), bytes, up);
	};
	upload(m_mesh.Vertices, m_vertexBuffer, m_vertexUpload);
	upload(m_mesh.UniqueVertexIndices, m_uniqueVertBuffer, m_uniqueVertUpload);
	upload(m_mesh.PrimitiveIndices, m_primBuffer, m_primUpload);
	upload(m_mesh.Meshlets, m_meshletBuffer, m_meshletUpload);
	upload(m_mesh.Indices, m_indexBuffer, m_indexUpload);
}

void MeshletModelRenderer::BuildRootSignature(ID3D12Device* device)
{
	CD3DX12_ROOT_PARAMETER rp[kRootCount]{};
	rp[kRootCb].InitAsConstantBufferView(0u);
	rp[kRootDrawConstants].InitAsConstants(4u, 1u);
	rp[kRootVertices].InitAsShaderResourceView(0u);
	rp[kRootUniqueVertexIndices].InitAsShaderResourceView(1u);
	rp[kRootPrimitiveIndices].InitAsShaderResourceView(2u);
	rp[kRootMeshlets].InitAsShaderResourceView(3u);

	// Input assembler нужен только обычному конвейеру (VS); Mesh Shader его не использует.
	CD3DX12_ROOT_SIGNATURE_DESC rsd(
		kRootCount, rp, 0u, nullptr, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);

	ComPtr<ID3DBlob> serialized;
	ComPtr<ID3DBlob> errors;
	ThrowIfFailed(D3D12SerializeRootSignature(
		&rsd, D3D_ROOT_SIGNATURE_VERSION_1, serialized.GetAddressOf(), errors.GetAddressOf()));
	ThrowIfFailed(device->CreateRootSignature(
		0u, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&m_rootSig)));
}

void MeshletModelRenderer::BuildClassicPso(
	ID3D12Device* device, const DXGI_FORMAT* rtvFormats, UINT rtvCount, DXGI_FORMAT dsvFormat)
{
	// Тот же компилятор (DXC), что и для Mesh Shader, — одинаковая математика → одинаковая глубина.
	const auto vs = CompileOrThrow(kCubeShaderFile, L"VS_Cube", L"vs_6_5");
	const auto ps = CompileOrThrow(kCubeShaderFile, L"PS_Cube", L"ps_6_5");

	D3D12_INPUT_ELEMENT_DESC layout[] = {
		{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
		{"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
		{"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
		{"TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
	};

	D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
	pso.InputLayout = {layout, _countof(layout)};
	pso.pRootSignature = m_rootSig.Get();
	pso.VS = vs.View();
	pso.PS = ps.View();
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
	ThrowIfFailed(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&m_psoClassic)));
}

void MeshletModelRenderer::BuildMeshPsos(
	ID3D12Device* device, const DXGI_FORMAT* rtvFormats, UINT rtvCount, DXGI_FORMAT dsvFormat)
{
	ComPtr<ID3D12Device2> device2;
	ThrowIfFailed(device->QueryInterface(IID_PPV_ARGS(&device2)));

	const auto ms = CompileOrThrow(kShaderFile, L"MS_Meshlet", L"ms_6_5");
	const auto psNormal = CompileOrThrow(kShaderFile, L"PS_Cube", L"ps_6_5");        // существующий PS
	const auto psColor = CompileOrThrow(kShaderFile, L"PS_MeshletColor", L"ps_6_5"); // диагностика

	auto create = [&](D3D12_SHADER_BYTECODE ps, D3D12_COMPARISON_FUNC depthFunc, bool shadow,
					  ComPtr<ID3D12PipelineState>& out) {
		MeshPsoStream s{};
		s.RootSignature.Data = m_rootSig.Get();
		s.MS.Data = ms.View();
		s.PS.Data = ps;
		CD3DX12_RASTERIZER_DESC rs(D3D12_DEFAULT);
		rs.CullMode = D3D12_CULL_MODE_NONE;
		if (shadow)
		{
			// Как у остальных объектов в CSM (MovingCubeRenderer): против «теневых угрей».
			rs.DepthBias = 40000;
			rs.SlopeScaledDepthBias = 1.0f;
		}
		s.Rasterizer.Data = rs;
		s.Blend.Data = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
		CD3DX12_DEPTH_STENCIL_DESC ds(D3D12_DEFAULT);
		ds.DepthFunc = depthFunc;
		s.DepthStencil.Data = ds;
		s.DsvFormat.Data = shadow ? DXGI_FORMAT_D32_FLOAT : dsvFormat;
		s.RtvFormats.Data.NumRenderTargets = shadow ? 0u : rtvCount;
		for (UINT i = 0; i < s.RtvFormats.Data.NumRenderTargets; ++i)
			s.RtvFormats.Data.RTFormats[i] = rtvFormats[i];
		s.SampleDesc.Data = {1u, 0u};
		s.SampleMask.Data = UINT_MAX;

		D3D12_PIPELINE_STATE_STREAM_DESC desc{sizeof(s), &s};
		ThrowIfFailed(device2->CreatePipelineState(&desc, IID_PPV_ARGS(&out)));
	};

	create(psNormal.View(), D3D12_COMPARISON_FUNC_LESS, false, m_psoMesh);
	create(psColor.View(), D3D12_COMPARISON_FUNC_LESS, false, m_psoMeshColor);
	// Выбранный meshlet рисуется ПОВЕРХ той же модели (обычный конвейер) → равная глубина проходит.
	create(psColor.View(), D3D12_COMPARISON_FUNC_LESS_EQUAL, false, m_psoMeshHighlight);
}

void MeshletModelRenderer::BuildShadowPso(ID3D12Device* device)
{
	// Карта теней CSM — обычным конвейером, как у куба и боксов (VS_CubeShadow, только глубина).
	// Mesh Shader без pixel shader на WARP приводил к удалению устройства.
	const auto vs = CompileOrThrow(kCubeShaderFile, L"VS_CubeShadow", L"vs_6_5");

	D3D12_INPUT_ELEMENT_DESC layout[] = {
		{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
		{"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
		{"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
		{"TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
	};

	D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
	pso.InputLayout = {layout, _countof(layout)};
	pso.pRootSignature = m_rootSig.Get();
	pso.VS = vs.View();
	CD3DX12_RASTERIZER_DESC rs(D3D12_DEFAULT);
	rs.CullMode = D3D12_CULL_MODE_NONE;
	rs.DepthBias = 40000;          // как у MovingCubeRenderer — против «теневых угрей»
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

void MeshletModelRenderer::DrawShadow(ID3D12GraphicsCommandList* cmd, CXMMATRIX lightViewProj, UINT cascadeIndex)
{
	if (!m_ready || !m_psoShadow || cascadeIndex >= 4u)
		return;

	// VS_CubeShadow: позиция в клип-пространстве = pos · gWorldViewProj → кладём туда матрицу света.
	const XMMATRIX world = World();
	CubeGBufferConstants cb{};
	XMStoreFloat4x4(&cb.World, XMMatrixTranspose(world));
	XMStoreFloat4x4(&cb.WorldInvTranspose, XMMatrixTranspose(MathUtils::InverseTranspose(world)));
	XMStoreFloat4x4(&cb.WorldViewProj, XMMatrixTranspose(world * lightViewProj));
	cb.PrevWorldViewProj = cb.WorldViewProj;
	m_shadowCb->CopyData(static_cast<int>(cascadeIndex), cb);

	cmd->SetGraphicsRootSignature(m_rootSig.Get());
	cmd->SetGraphicsRootConstantBufferView(
		kRootCb,
		m_shadowCb->Resource()->GetGPUVirtualAddress() + static_cast<UINT64>(cascadeIndex) * m_cbElementSize);
	cmd->SetPipelineState(m_psoShadow.Get());

	D3D12_VERTEX_BUFFER_VIEW vbv{};
	vbv.BufferLocation = m_vertexBuffer->GetGPUVirtualAddress();
	vbv.SizeInBytes = static_cast<UINT>(m_mesh.Vertices.size() * sizeof(MeshletVertex));
	vbv.StrideInBytes = sizeof(MeshletVertex);
	D3D12_INDEX_BUFFER_VIEW ibv{};
	ibv.BufferLocation = m_indexBuffer->GetGPUVirtualAddress();
	ibv.SizeInBytes = static_cast<UINT>(m_mesh.Indices.size() * sizeof(uint32_t));
	ibv.Format = DXGI_FORMAT_R32_UINT;
	cmd->IASetVertexBuffers(0u, 1u, &vbv);
	cmd->IASetIndexBuffer(&ibv);
	cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	cmd->DrawIndexedInstanced(static_cast<UINT>(m_mesh.Indices.size()), 1u, 0u, 0, 0u);
}

void MeshletModelRenderer::DispatchMeshlets(ID3D12GraphicsCommandList6* cmd6, UINT first, UINT count)
{
	for (UINT done = 0u; done < count; done += kMaxGroupsPerDispatch)
	{
		const UINT n = (std::min)(kMaxGroupsPerDispatch, count - done);
		const UINT consts[4] = {first + done, n, 0u, 0u};
		cmd6->SetGraphicsRoot32BitConstants(kRootDrawConstants, 4u, consts, 0u);
		cmd6->DispatchMesh(n, 1u, 1u); // n групп = n meshlets
	}
}

void MeshletModelRenderer::DrawGBuffer(
	ID3D12GraphicsCommandList* cmd,
	CXMMATRIX view,
	CXMMATRIX proj,
	const XMFLOAT3& eyePosW,
	ViewMode mode,
	bool useMeshPipeline,
	UINT selectedMeshlet)
{
	if (!m_ready)
		return;
	if (!m_meshSupported)
		useMeshPipeline = false;

	const XMMATRIX world = World();
	const XMMATRIX wvp = world * view * proj;

	CubeGBufferConstants cb{};
	XMStoreFloat4x4(&cb.World, XMMatrixTranspose(world));
	XMStoreFloat4x4(&cb.WorldInvTranspose, XMMatrixTranspose(MathUtils::InverseTranspose(world)));
	XMStoreFloat4x4(&cb.WorldViewProj, XMMatrixTranspose(wvp));
	cb.PrevWorldViewProj = m_prevValid ? m_prevWorldViewProj : cb.WorldViewProj;
	cb.EyePosW = eyePosW;
	cb.Emissive = 0.f;
	cb.Albedo = {0.55f, 0.50f, 0.45f}; // серо-коричневый камень
	cb.Roughness = 0.9f;
	m_cb->CopyData(0, cb);
	m_prevWorldViewProj = cb.WorldViewProj;
	m_prevValid = true;

	cmd->SetGraphicsRootSignature(m_rootSig.Get());
	cmd->SetGraphicsRootConstantBufferView(kRootCb, m_cb->Resource()->GetGPUVirtualAddress());
	cmd->SetGraphicsRootShaderResourceView(kRootVertices, m_vertexBuffer->GetGPUVirtualAddress());
	cmd->SetGraphicsRootShaderResourceView(kRootUniqueVertexIndices, m_uniqueVertBuffer->GetGPUVirtualAddress());
	cmd->SetGraphicsRootShaderResourceView(kRootPrimitiveIndices, m_primBuffer->GetGPUVirtualAddress());
	cmd->SetGraphicsRootShaderResourceView(kRootMeshlets, m_meshletBuffer->GetGPUVirtualAddress());

	const bool classic = !useMeshPipeline || mode == ViewMode::SingleMeshlet;
	if (classic)
	{
		// Обычный конвейер: Input Assembler + VS_Cube + PS_Cube, те же вершины.
		D3D12_VERTEX_BUFFER_VIEW vbv{};
		vbv.BufferLocation = m_vertexBuffer->GetGPUVirtualAddress();
		vbv.SizeInBytes = static_cast<UINT>(m_mesh.Vertices.size() * sizeof(MeshletVertex));
		vbv.StrideInBytes = sizeof(MeshletVertex);
		D3D12_INDEX_BUFFER_VIEW ibv{};
		ibv.BufferLocation = m_indexBuffer->GetGPUVirtualAddress();
		ibv.SizeInBytes = static_cast<UINT>(m_mesh.Indices.size() * sizeof(uint32_t));
		ibv.Format = DXGI_FORMAT_R32_UINT;

		cmd->SetPipelineState(m_psoClassic.Get());
		cmd->IASetVertexBuffers(0u, 1u, &vbv);
		cmd->IASetIndexBuffer(&ibv);
		cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		cmd->DrawIndexedInstanced(static_cast<UINT>(m_mesh.Indices.size()), 1u, 0u, 0, 0u);
	}

	if (!m_meshSupported || m_mesh.Meshlets.empty())
		return;

	ComPtr<ID3D12GraphicsCommandList6> cmd6;
	if (FAILED(cmd->QueryInterface(IID_PPV_ARGS(&cmd6))))
		return;

	if (mode == ViewMode::SingleMeshlet)
	{
		const UINT idx = (std::min)(selectedMeshlet, MeshletCount() - 1u);
		cmd6->SetPipelineState(m_psoMeshHighlight.Get());
		DispatchMeshlets(cmd6.Get(), idx, 1u);
	}
	else if (useMeshPipeline)
	{
		cmd6->SetPipelineState(mode == ViewMode::MeshletColors ? m_psoMeshColor.Get() : m_psoMesh.Get());
		DispatchMeshlets(cmd6.Get(), 0u, MeshletCount());
	}
}
