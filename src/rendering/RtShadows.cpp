#include "RtShadows.h"

#include "d3d12/D3d12_RenderHelpers.h"

#include <algorithm>
#include <cmath>

using Microsoft::WRL::ComPtr;
using namespace DirectX;

namespace
{
constexpr D3D12_RESOURCE_STATES kSrvState =
	D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

constexpr DXGI_FORMAT kTexFormats[] = {
	DXGI_FORMAT_R16G16_FLOAT,       // raw
	DXGI_FORMAT_R16G16_FLOAT,       // hist0
	DXGI_FORMAT_R16G16_FLOAT,       // hist1
	DXGI_FORMAT_R32G32B32A32_FLOAT, // posHist0
	DXGI_FORMAT_R32G32B32A32_FLOAT, // posHist1
	DXGI_FORMAT_R16G16_FLOAT,       // temp
	DXGI_FORMAT_R16G16_FLOAT,       // final
};
} // namespace

bool RtShadows::Initialize(ID3D12Device* device)
{
	m_supported = false;
	if (!device)
		return false;

	// RT временно выключен ради скорости (на WARP он тяжёлый): без --rt не создаём
	// ни PSO, ни BLAS/TLAS, режимы 2/3 откатываются на CSM.
	if (wcsstr(GetCommandLineW(), L"--rt") == nullptr)
	{
		m_status = L"RT off (run with --rt)";
		return false;
	}

	if (FAILED(device->QueryInterface(IID_PPV_ARGS(&m_device))))
	{
		m_status = L"RT: ID3D12Device5 unavailable";
		return false;
	}

	D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5{};
	if (FAILED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o5, sizeof(o5))) ||
		o5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1)
	{
		m_status = L"RT: GPU/driver without DXR 1.1 (inline ray tracing)";
		return false;
	}

	D3D12_FEATURE_DATA_SHADER_MODEL sm{D3D_SHADER_MODEL_6_5};
	if (FAILED(m_device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm))) ||
		sm.HighestShaderModel < D3D_SHADER_MODEL_6_5)
	{
		m_status = L"RT: Shader Model 6.5 not supported";
		return false;
	}

	std::wstring err;
	if (!DxcShaderCompiler::IsAvailable(&err))
	{
		m_status = L"RT: " + err;
		return false;
	}

	try
	{
		BuildPipelines();
	}
	catch (DxException& e)
	{
		m_status = L"RT: pipeline creation failed: " + e.ToString();
		return false;
	}
	catch (std::wstring& msg)
	{
		m_status = msg;
		MessageBoxW(nullptr, msg.c_str(), L"RT shadows: shader compile error", MB_OK);
		return false;
	}

	m_cb = std::make_unique<GpuUploadBuffer<RtShadowConstants>>(m_device.Get(), 1u, true);

	CD3DX12_HEAP_PROPERTIES upload(D3D12_HEAP_TYPE_UPLOAD);
	CD3DX12_RESOURCE_DESC instDesc = CD3DX12_RESOURCE_DESC::Buffer(
		static_cast<UINT64>(kMaxInstances) * sizeof(D3D12_RAYTRACING_INSTANCE_DESC));
	ThrowIfFailed(m_device->CreateCommittedResource(
		&upload,
		D3D12_HEAP_FLAG_NONE,
		&instDesc,
		D3D12_RESOURCE_STATE_GENERIC_READ,
		nullptr,
		IID_PPV_ARGS(&m_instanceUpload)));
	ThrowIfFailed(m_instanceUpload->Map(0, nullptr, reinterpret_cast<void**>(&m_instanceMapped)));

	m_supported = true;
	m_status = L"RT: DXR 1.1 inline";
	return true;
}

void RtShadows::BuildPipelines()
{
	// Root signature: b0 CBV | t0..t5 table | u0..u1 table | t6 root SRV (TLAS)
	CD3DX12_DESCRIPTOR_RANGE srvRange{};
	srvRange.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 6u, 0u);
	CD3DX12_DESCRIPTOR_RANGE uavRange{};
	uavRange.Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2u, 0u);

	CD3DX12_ROOT_PARAMETER rp[4]{};
	rp[0].InitAsConstantBufferView(0u);
	rp[1].InitAsDescriptorTable(1u, &srvRange);
	rp[2].InitAsDescriptorTable(1u, &uavRange);
	rp[3].InitAsShaderResourceView(6u);

	CD3DX12_STATIC_SAMPLER_DESC samplers[2]{};
	samplers[0].Init(0u, D3D12_FILTER_MIN_MAG_MIP_POINT,
		D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
	samplers[1].Init(1u, D3D12_FILTER_MIN_MAG_MIP_LINEAR,
		D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);

	CD3DX12_ROOT_SIGNATURE_DESC rsd(4u, rp, 2u, samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE);
	ComPtr<ID3DBlob> serialized;
	ComPtr<ID3DBlob> errors;
	ThrowIfFailed(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors));
	ThrowIfFailed(m_device->CreateRootSignature(
		0u, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&m_rootSig)));
	// pso

	auto build = [&](const wchar_t* entry, ComPtr<ID3D12PipelineState>& pso) {
		DxcShaderCompiler::Bytecode bc;
		std::wstring err;
		if (!DxcShaderCompiler::CompileFromFile(L"content/shaders/rt_shadows.hlsl", entry, L"cs_6_5", bc, &err))
			throw err;
		D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
		d.pRootSignature = m_rootSig.Get();
		d.CS = bc.View();
		ThrowIfFailed(m_device->CreateComputePipelineState(&d, IID_PPV_ARGS(&pso)));
	};
	build(L"CS_Trace", m_psoTrace);
	build(L"CS_Temporal", m_psoTemporal);
	build(L"CS_SpatialH", m_psoSpatialH);
	build(L"CS_SpatialV", m_psoSpatialV);
}

ComPtr<ID3D12Resource> RtShadows::CreateUavBuffer(UINT64 size, D3D12_RESOURCE_STATES state)
{
	ComPtr<ID3D12Resource> res;
	CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
	CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(
		(std::max)(size, static_cast<UINT64>(256u)),
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	ThrowIfFailed(m_device->CreateCommittedResource(
		&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&res)));
	return res;
}

UINT RtShadows::AddBlas(
	ID3D12GraphicsCommandList* cmd,
	const XMFLOAT3* positions,
	UINT vertexCount,
	const uint32_t* indices,
	UINT indexCount)
{
	if (!m_supported || !cmd || !positions || !indices || vertexCount == 0u || indexCount < 3u)
		return 0u;

	ComPtr<ID3D12GraphicsCommandList4> cmd4;
	ThrowIfFailed(cmd->QueryInterface(IID_PPV_ARGS(&cmd4)));

	Blas b{};
	const UINT64 vbBytes = static_cast<UINT64>(vertexCount) * sizeof(XMFLOAT3);
	const UINT64 ibBytes = static_cast<UINT64>(indexCount) * sizeof(uint32_t);
	// CreateDefaultBuffer оставляет буфер в GENERIC_READ — подходит для входа построения AS.
	b.Vb = Dx12Utils::CreateDefaultBuffer(m_device.Get(), cmd, positions, vbBytes, b.VbUpload);
	b.Ib = Dx12Utils::CreateDefaultBuffer(m_device.Get(), cmd, indices, ibBytes, b.IbUpload);

	D3D12_RAYTRACING_GEOMETRY_DESC geo{};
	geo.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
	geo.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE; // непрозрачная геометрия → без any-hit
	geo.Triangles.VertexBuffer.StartAddress = b.Vb->GetGPUVirtualAddress();
	geo.Triangles.VertexBuffer.StrideInBytes = sizeof(XMFLOAT3);
	geo.Triangles.VertexCount = vertexCount;
	geo.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
	geo.Triangles.IndexBuffer = b.Ib->GetGPUVirtualAddress();
	geo.Triangles.IndexCount = indexCount;
	geo.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;

	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
	inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
	inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
	inputs.NumDescs = 1u;
	inputs.pGeometryDescs = &geo;
	inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;

	D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
	m_device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);

	b.Result = CreateUavBuffer(info.ResultDataMaxSizeInBytes, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
	b.Scratch = CreateUavBuffer(info.ScratchDataSizeInBytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
	build.Inputs = inputs;
	build.DestAccelerationStructureData = b.Result->GetGPUVirtualAddress();
	build.ScratchAccelerationStructureData = b.Scratch->GetGPUVirtualAddress();
	cmd4->BuildRaytracingAccelerationStructure(&build, 0u, nullptr);

	auto uav = CD3DX12_RESOURCE_BARRIER::UAV(b.Result.Get());
	cmd->ResourceBarrier(1u, &uav);

	m_blas.push_back(std::move(b));
	return static_cast<UINT>(m_blas.size() - 1u);
}

void RtShadows::BuildTlas(ID3D12GraphicsCommandList4* cmd)
{
	const UINT n = (std::min)(static_cast<UINT>(m_instances.size()), kMaxInstances);

	for (UINT i = 0; i < n; ++i)
	{
		const Instance& src = m_instances[i];
		D3D12_RAYTRACING_INSTANCE_DESC d{};
		// DirectXMath: p' = p·M (строки). DXR: p' = T·p, T — 3x4 → T[r][c] = M[c][r].
		for (int r = 0; r < 3; ++r)
			for (int c = 0; c < 4; ++c)
				d.Transform[r][c] = src.World.m[c][r];
		d.InstanceID = i;
		d.InstanceMask = 0xFFu;
		d.InstanceContributionToHitGroupIndex = 0u;
		d.Flags = src.CullDisable ? D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE
								  : D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
		const UINT blas = (std::min)(src.Blas, static_cast<UINT>(m_blas.size() - 1u));
		d.AccelerationStructure = m_blas[blas].Result->GetGPUVirtualAddress();
		m_instanceMapped[i] = d;
	}

	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
	inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
	inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
	inputs.NumDescs = n;
	inputs.InstanceDescs = m_instanceUpload->GetGPUVirtualAddress();
	inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE |
		D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;

	if (!m_tlas)
	{
		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS maxInputs = inputs;
		maxInputs.NumDescs = kMaxInstances;
		D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
		m_device->GetRaytracingAccelerationStructurePrebuildInfo(&maxInputs, &info);
		m_tlas = CreateUavBuffer(info.ResultDataMaxSizeInBytes, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
		m_tlasScratch = CreateUavBuffer(
			(std::max)(info.ScratchDataSizeInBytes, info.UpdateScratchDataSizeInBytes),
			D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		m_tlasBuiltCount = 0u;
	}

	// Те же экземпляры, новые матрицы → refit (быстрое обновление) вместо полной сборки.
	const bool update = m_tlasBuiltCount == n && n > 0u;
	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
	if (update)
	{
		inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
		build.SourceAccelerationStructureData = m_tlas->GetGPUVirtualAddress();
	}
	build.Inputs = inputs;
	build.DestAccelerationStructureData = m_tlas->GetGPUVirtualAddress();
	build.ScratchAccelerationStructureData = m_tlasScratch->GetGPUVirtualAddress();
	cmd->BuildRaytracingAccelerationStructure(&build, 0u, nullptr);
	m_tlasBuiltCount = n;

	auto uav = CD3DX12_RESOURCE_BARRIER::UAV(m_tlas.Get());
	cmd->ResourceBarrier(1u, &uav);
}

void RtShadows::Resize(ID3D12Device* device, UINT width, UINT height)
{
	(void)device;
	if (!m_supported || width == 0u || height == 0u)
		return;
	if (width == m_width && height == m_height && m_tex[0].Res)
		return;
	m_width = width;
	m_height = height;

	CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
	for (UINT i = 0; i < kTexCount; ++i)
	{
		CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Tex2D(
			kTexFormats[i], width, height, 1u, 1u, 1u, 0u, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		m_tex[i].Res.Reset();
		ThrowIfFailed(m_device->CreateCommittedResource(
			&heap, D3D12_HEAP_FLAG_NONE, &desc, kSrvState, nullptr, IID_PPV_ARGS(&m_tex[i].Res)));
		m_tex[i].State = kSrvState;
		m_tex[i].Format = kTexFormats[i];
	}
	m_historyValid = false;
}

void RtShadows::CreateDescriptors(
	ID3D12Device* device,
	ID3D12DescriptorHeap* heap,
	UINT heapOffset,
	UINT increment,
	ID3D12Resource* gbufPos,
	DXGI_FORMAT gbufPosFormat,
	ID3D12Resource* gbufNormal,
	DXGI_FORMAT gbufNormalFormat,
	ID3D12Resource* gbufMatExtra,
	DXGI_FORMAT gbufMatExtraFormat)
{
	m_heap = heap;
	m_heapOffset = heapOffset;
	m_incr = increment;
	if (!device || !heap)
		return;

	const D3D12_CPU_DESCRIPTOR_HANDLE base = heap->GetCPUDescriptorHandleForHeapStart();
	auto cpu = [&](UINT idx) {
		D3D12_CPU_DESCRIPTOR_HANDLE h = base;
		h.ptr += static_cast<SIZE_T>(heapOffset + idx) * increment;
		return h;
	};

	auto srv = [&](UINT idx, ID3D12Resource* res, DXGI_FORMAT fmt) {
		D3D12_SHADER_RESOURCE_VIEW_DESC d{};
		d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		d.Format = fmt == DXGI_FORMAT_UNKNOWN ? DXGI_FORMAT_R16G16_FLOAT : fmt;
		d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		d.Texture2D.MipLevels = 1u;
		device->CreateShaderResourceView(res, &d, cpu(idx));
	};
	auto uav = [&](UINT idx, ID3D12Resource* res, DXGI_FORMAT fmt) {
		D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
		d.Format = fmt;
		d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
		device->CreateUnorderedAccessView(res, nullptr, &d, cpu(idx));
	};
	auto texSrv = [&](UINT idx, int id) {
		if (id < 0 || !m_tex[id].Res)
			srv(idx, nullptr, DXGI_FORMAT_R16G16_FLOAT);
		else
			srv(idx, m_tex[id].Res.Get(), m_tex[id].Format);
	};
	auto texUav = [&](UINT idx, int id, DXGI_FORMAT nullFmt) {
		if (id < 0 || !m_tex[id].Res)
			uav(idx, nullptr, nullFmt);
		else
			uav(idx, m_tex[id].Res.Get(), m_tex[id].Format);
	};

	// [0] — результат для deferred_lighting (t9). Без RT — null SRV (читается как 0).
	texSrv(0u, m_supported ? static_cast<int>(kFinal) : -1);

	struct SetDesc
	{
		int Srv[3];
		int Uav[2];
	};
	const SetDesc sets[kSetCount] = {
		{{-1, -1, -1}, {kRaw, -1}},                  // 0 Trace
		{{kRaw, kHist1, kPosHist1}, {kHist0, kPosHist0}}, // 1 Temporal → 0
		{{kRaw, kHist0, kPosHist0}, {kHist1, kPosHist1}}, // 2 Temporal → 1
		{{kRaw, kRaw, -1}, {kTemp, -1}},             // 3 SpatialH (src raw)
		{{kHist0, kRaw, -1}, {kTemp, -1}},           // 4 SpatialH (src hist0)
		{{kHist1, kRaw, -1}, {kTemp, -1}},           // 5 SpatialH (src hist1)
		{{kTemp, kRaw, -1}, {kFinal, -1}},           // 6 SpatialV
	};

	for (UINT s = 0; s < kSetCount; ++s)
	{
		const UINT b = 1u + s * kSetSize;
		const bool ok = m_supported;
		for (UINT k = 0; k < 3u; ++k)
			texSrv(b + k, ok ? sets[s].Srv[k] : -1);
		srv(b + 3u, ok ? gbufPos : nullptr, gbufPosFormat);
		srv(b + 4u, ok ? gbufNormal : nullptr, gbufNormalFormat);
		srv(b + 5u, ok ? gbufMatExtra : nullptr, gbufMatExtraFormat);
		texUav(b + 6u, ok ? sets[s].Uav[0] : -1, DXGI_FORMAT_R16G16_FLOAT);
		texUav(b + 7u, ok ? sets[s].Uav[1] : -1, DXGI_FORMAT_R32G32B32A32_FLOAT);
	}
	m_historyValid = false;
}

D3D12_GPU_DESCRIPTOR_HANDLE RtShadows::SetGpu(UINT set, UINT slot) const
{
	D3D12_GPU_DESCRIPTOR_HANDLE h = m_heap->GetGPUDescriptorHandleForHeapStart();
	h.ptr += static_cast<UINT64>(m_heapOffset + 1u + set * kSetSize + slot) * m_incr;
	return h;
}

D3D12_GPU_DESCRIPTOR_HANDLE RtShadows::LightingSrvGpu() const
{
	D3D12_GPU_DESCRIPTOR_HANDLE h = m_heap->GetGPUDescriptorHandleForHeapStart();
	h.ptr += static_cast<UINT64>(m_heapOffset) * m_incr;
	return h;
}

void RtShadows::ToState(
	ID3D12GraphicsCommandList* cmd,
	TexId id,
	D3D12_RESOURCE_STATES s,
	std::vector<D3D12_RESOURCE_BARRIER>& out)
{
	(void)cmd;
	Tex& t = m_tex[id];
	if (t.State == s)
		return;
	out.push_back(CD3DX12_RESOURCE_BARRIER::Transition(t.Res.Get(), t.State, s));
	t.State = s;
}

void RtShadows::Flush(ID3D12GraphicsCommandList* cmd, std::vector<D3D12_RESOURCE_BARRIER>& b)
{
	if (!b.empty())
		cmd->ResourceBarrier(static_cast<UINT>(b.size()), b.data());
	b.clear();
}

void RtShadows::Execute(ID3D12GraphicsCommandList* cmd, const FrameParams& p)
{
	if (!m_supported || !cmd || m_blas.empty() || m_instances.empty() || !m_tex[0].Res || !m_heap)
		return;

	ComPtr<ID3D12GraphicsCommandList4> cmd4;
	if (FAILED(cmd->QueryInterface(IID_PPV_ARGS(&cmd4))))
		return;

	// 1) Актуализация сцены: TLAS с текущими трансформациями экземпляров.
	BuildTlas(cmd4.Get());

	const bool soft = p.Soft;
	const bool temporal = soft && p.Temporal;
	const bool spatial = soft && p.Spatial;

	RtShadowConstants cb{};
	XMStoreFloat4x4(&cb.PrevViewProj, XMMatrixTranspose(XMLoadFloat4x4(&p.PrevViewProj)));
	if (p.LightType == RtLightType::Sun)
	{
		XMFLOAT3 d{};
		XMStoreFloat3(&d, XMVector3Normalize(XMLoadFloat3(&p.SunDirToLight)));
		cb.Light = {d.x, d.y, d.z, 0.f};
		cb.LightParams.x = std::tan((std::max)(p.SunAngularRadiusRad, 0.f));
	}
	else
	{
		cb.Light = {p.SpherePos.x, p.SpherePos.y, p.SpherePos.z, 1.f};
		cb.LightParams.x = (std::max)(p.SphereRadius, 0.f);
	}
	cb.LightParams.y = static_cast<float>((std::max)(p.RaysPerPixel, 1u));
	cb.LightParams.z = static_cast<float>(p.FrameIndex % 65536u);
	cb.LightParams.w = soft ? 2.f : 1.f;
	cb.Eye = {p.EyePos.x, p.EyePos.y, p.EyePos.z, p.TanHalfFovY};
	cb.Screen = {
		static_cast<float>(m_width),
		static_cast<float>(m_height),
		1.f / static_cast<float>(m_width),
		1.f / static_cast<float>(m_height)};
	cb.Denoise = {temporal ? 1.f : 0.f, spatial ? 1.f : 0.f, m_historyValid ? 0.f : 1.f, p.MaxHistory};
	cb.Misc = {p.MaxFilterRadiusPx, p.RayBias, p.ClampK, 0.f};
	m_cb->CopyData(0, cb);

	cmd->SetComputeRootSignature(m_rootSig.Get());
	cmd->SetComputeRootConstantBufferView(0u, m_cb->Resource()->GetGPUVirtualAddress());
	cmd->SetComputeRootShaderResourceView(3u, m_tlas->GetGPUVirtualAddress());

	const UINT gx = (m_width + 7u) / 8u;
	const UINT gy = (m_height + 7u) / 8u;
	std::vector<D3D12_RESOURCE_BARRIER> bars;
	bars.reserve(8u);

	auto dispatch = [&](ID3D12PipelineState* pso, UINT set) {
		cmd->SetPipelineState(pso);
		cmd->SetComputeRootDescriptorTable(1u, SetGpu(set, 0u));
		cmd->SetComputeRootDescriptorTable(2u, SetGpu(set, 6u));
		cmd->Dispatch(gx, gy, 1u);
	};

	// 2) Трассировка лучей к источнику.
	ToState(cmd, kRaw, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, bars);
	Flush(cmd, bars);
	dispatch(m_psoTrace.Get(), 0u);
	ToState(cmd, kRaw, kSrvState, bars);

	// 3) Временное накопление.
	UINT spatialSet = 3u;
	if (temporal)
	{
		const UINT k = m_historyIndex;
		const TexId histW = k == 0u ? kHist0 : kHist1;
		const TexId posW = k == 0u ? kPosHist0 : kPosHist1;
		const TexId histR = k == 0u ? kHist1 : kHist0;
		const TexId posR = k == 0u ? kPosHist1 : kPosHist0;
		ToState(cmd, histW, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, bars);
		ToState(cmd, posW, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, bars);
		ToState(cmd, histR, kSrvState, bars);
		ToState(cmd, posR, kSrvState, bars);
		Flush(cmd, bars);
		dispatch(m_psoTemporal.Get(), 1u + k);
		ToState(cmd, histW, kSrvState, bars);
		ToState(cmd, posW, kSrvState, bars);
		spatialSet = 4u + k;
		m_historyIndex = 1u - k;
		m_historyValid = true;
	}
	else
	{
		m_historyValid = false;
	}

	// 4) Пространственный фильтр с переменным радиусом (H, затем V).
	ToState(cmd, kTemp, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, bars);
	Flush(cmd, bars);
	dispatch(m_psoSpatialH.Get(), spatialSet);
	ToState(cmd, kTemp, kSrvState, bars);
	ToState(cmd, kFinal, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, bars);
	Flush(cmd, bars);
	dispatch(m_psoSpatialV.Get(), 6u);
	ToState(cmd, kFinal, kSrvState, bars);
	Flush(cmd, bars);
}
