// =============================================================================
// RtShadows.h — Лабораторная 4: мягкие тени через Inline Ray Tracing (DXR 1.1)
// =============================================================================
//
// Сцена:   BLAS на каждый уникальный меш (террейн, единичный куб),
//          TLAS на экземпляры (террейн + боксы + движущийся куб).
//          TLAS обновляется каждый кадр (PERFORM_UPDATE) — трансформации
//          движущихся объектов сразу попадают в тени, даже вне кадра.
// Проходы: Trace → Temporal (опц.) → SpatialH → SpatialV, результат в
//          текстуре R16G16 (x = видимость, y = радиус фильтра в px), которую
//          читает deferred_lighting.hlsl (t9) и умножает только прямой свет.
// =============================================================================

#pragma once

#include "d3d12/D3d12_GpuUploadBuffer.h"
#include "d3d12/DxcShaderCompiler.h"
#include "d3d12/d3dx12.h"

#include <DirectXMath.h>
#include <d3d12.h>
#include <memory>
#include <string>
#include <vector>
#include <wrl/client.h>

// Должно совпадать с cbuffer RtShadowCB в rt_shadows.hlsl
struct RtShadowConstants
{
	DirectX::XMFLOAT4X4 PrevViewProj{};
	DirectX::XMFLOAT4 Light{};
	DirectX::XMFLOAT4 LightParams{};
	DirectX::XMFLOAT4 Eye{};
	DirectX::XMFLOAT4 Screen{};
	DirectX::XMFLOAT4 Denoise{};
	DirectX::XMFLOAT4 Misc{};
};

// cbuffer RtLightingCB (b2) в deferred_lighting.hlsl
struct RtLightingConstants
{
	DirectX::XMFLOAT4 ShadowParams{};     // x = режим (0 нет, 1 CSM, 2 RT hard, 3 RT soft), y = debug view, z = тип света, w = RT доступен
	DirectX::XMFLOAT4 SpherePosRadius{};  // xyz = позиция сферического света, w = радиус
	DirectX::XMFLOAT4 SphereColorRange{}; // rgb = цвет·интенсивность, w = range
};

enum class RtLightType : int
{
	Sun = 0,    // направленный, угловой размер
	Sphere = 1, // локальный сферический, радиус
};

class RtShadows
{
public:
	// [0] = SRV результата для lighting; далее 7 наборов по 8 (6 SRV + 2 UAV).
	static constexpr UINT kSetCount = 7u;
	static constexpr UINT kSetSize = 8u;
	static constexpr UINT kDescriptorCount = 1u + kSetCount * kSetSize;
	static constexpr UINT kMaxInstances = 64u;

	struct Instance
	{
		UINT Blas = 0;
		DirectX::XMFLOAT4X4 World{};
		bool CullDisable = true; // боксы: без отсечения граней
	};

	struct FrameParams
	{
		DirectX::XMFLOAT4X4 PrevViewProj{}; // row-vector (как в DirectXMath), транспонируем сами
		DirectX::XMFLOAT3 EyePos{};
		float TanHalfFovY = 0.4142f;
		RtLightType LightType = RtLightType::Sun;
		DirectX::XMFLOAT3 SunDirToLight{0.f, 1.f, 0.f};
		DirectX::XMFLOAT3 SpherePos{};
		float SunAngularRadiusRad = 0.01f;
		float SphereRadius = 10.f;
		bool Soft = true;
		UINT RaysPerPixel = 4;
		bool Temporal = true;
		bool Spatial = true;
		float MaxHistory = 24.f;
		float MaxFilterRadiusPx = 32.f;
		float RayBias = 0.5f;
		float ClampK = 1.5f;
		UINT FrameIndex = 0;
	};

	bool Initialize(ID3D12Device* device);
	bool Supported() const { return m_supported; }
	const std::wstring& Status() const { return m_status; }

	// Собирает BLAS на cmd (позиции float3, индексы uint32). Возвращает индекс BLAS.
	UINT AddBlas(
		ID3D12GraphicsCommandList* cmd,
		const DirectX::XMFLOAT3* positions,
		UINT vertexCount,
		const uint32_t* indices,
		UINT indexCount);

	void Resize(ID3D12Device* device, UINT width, UINT height);
	void CreateDescriptors(
		ID3D12Device* device,
		ID3D12DescriptorHeap* heap,
		UINT heapOffset,
		UINT increment,
		ID3D12Resource* gbufPos,
		DXGI_FORMAT gbufPosFormat,
		ID3D12Resource* gbufNormal,
		DXGI_FORMAT gbufNormalFormat,
		ID3D12Resource* gbufMatExtra,
		DXGI_FORMAT gbufMatExtraFormat);

	void SetInstances(const std::vector<Instance>& instances) { m_instances = instances; }
	void InvalidateHistory() { m_historyValid = false; }

	// Перестраивает TLAS и выполняет все проходы. G-buffer должен быть в SRV-состоянии.
	void Execute(ID3D12GraphicsCommandList* cmd, const FrameParams& params);

	D3D12_GPU_DESCRIPTOR_HANDLE LightingSrvGpu() const;

private:
	struct Blas
	{
		Microsoft::WRL::ComPtr<ID3D12Resource> Vb;
		Microsoft::WRL::ComPtr<ID3D12Resource> VbUpload;
		Microsoft::WRL::ComPtr<ID3D12Resource> Ib;
		Microsoft::WRL::ComPtr<ID3D12Resource> IbUpload;
		Microsoft::WRL::ComPtr<ID3D12Resource> Result;
		Microsoft::WRL::ComPtr<ID3D12Resource> Scratch;
	};

	struct Tex
	{
		Microsoft::WRL::ComPtr<ID3D12Resource> Res;
		D3D12_RESOURCE_STATES State = D3D12_RESOURCE_STATE_COMMON;
		DXGI_FORMAT Format = DXGI_FORMAT_UNKNOWN;
	};

	enum TexId : UINT
	{
		kRaw = 0,
		kHist0,
		kHist1,
		kPosHist0,
		kPosHist1,
		kTemp,
		kFinal,
		kTexCount
	};

	void BuildPipelines();
	void BuildTlas(ID3D12GraphicsCommandList4* cmd);
	void ToState(ID3D12GraphicsCommandList* cmd, TexId id, D3D12_RESOURCE_STATES s, std::vector<D3D12_RESOURCE_BARRIER>& out);
	void Flush(ID3D12GraphicsCommandList* cmd, std::vector<D3D12_RESOURCE_BARRIER>& b);
	D3D12_GPU_DESCRIPTOR_HANDLE SetGpu(UINT set, UINT slot) const;
	Microsoft::WRL::ComPtr<ID3D12Resource> CreateUavBuffer(UINT64 size, D3D12_RESOURCE_STATES state);

	bool m_supported = false;
	std::wstring m_status = L"RT: not initialized";
	Microsoft::WRL::ComPtr<ID3D12Device5> m_device;

	Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSig;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoTrace;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoTemporal;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoSpatialH;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoSpatialV;
	std::unique_ptr<GpuUploadBuffer<RtShadowConstants>> m_cb;

	std::vector<Blas> m_blas;
	std::vector<Instance> m_instances;

	Microsoft::WRL::ComPtr<ID3D12Resource> m_instanceUpload;
	D3D12_RAYTRACING_INSTANCE_DESC* m_instanceMapped = nullptr;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_tlas;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_tlasScratch;
	UINT m_tlasBuiltCount = 0;

	Tex m_tex[kTexCount];
	UINT m_width = 0;
	UINT m_height = 0;

	ID3D12DescriptorHeap* m_heap = nullptr;
	UINT m_heapOffset = 0;
	UINT m_incr = 0;

	UINT m_historyIndex = 0;
	bool m_historyValid = false;
};
