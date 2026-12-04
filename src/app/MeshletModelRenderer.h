// =============================================================================
// MeshletModelRenderer.h — Лабораторная 5: тяжёлая модель через Mesh Pipeline
// =============================================================================
//   GPU-буферы (вершины, meshlets, уникальные индексы вершин, локальные индексы
//   треугольников), Root Signature, PSO для Mesh Shader + Pixel Shader и
//   отрисовка через DispatchMesh в deferred G-buffer.
//   Для сравнения та же модель рисуется обычным VS-конвейером (DrawIndexed)
//   из тех же вершин.
// =============================================================================

#pragma once

#include "MovingCubeRenderer.h" // CubeGBufferConstants — те же константы, что у cube_gbuffer.hlsl
#include "../rendering/Meshlets.h"
#include "../rendering/d3d12/D3d12_GpuUploadBuffer.h"

#include <d3d12.h>
#include <wrl/client.h>
#include <memory>
#include <string>

class MeshletModelRenderer
{
public:
	enum class ViewMode : int
	{
		Normal = 0,       // обычный вид
		MeshletColors,    // каждый meshlet своим цветом
		SingleMeshlet,    // модель обычным конвейером + выбранный meshlet через Mesh Shader
		Count
	};

	// Возвращает false (и текст в Status()), если Mesh Shader не поддерживается.
	bool Initialize(
		ID3D12Device* device,
		ID3D12GraphicsCommandList* cmdList,
		const DXGI_FORMAT* rtvFormats,
		UINT rtvCount,
		DXGI_FORMAT dsvFormat,
		MeshletMesh&& mesh);

	void SetWorld(DirectX::CXMMATRIX world) { DirectX::XMStoreFloat4x4(&m_world, world); }
	DirectX::XMMATRIX World() const { return DirectX::XMLoadFloat4x4(&m_world); }

	void DrawGBuffer(
		ID3D12GraphicsCommandList* cmd,
		DirectX::CXMMATRIX view,
		DirectX::CXMMATRIX proj,
		const DirectX::XMFLOAT3& eyePosW,
		ViewMode mode,
		bool useMeshPipeline,
		UINT selectedMeshlet);

	// Тень в каскад CSM: обычный конвейер (VS_CubeShadow), только глубина.
	void DrawShadow(ID3D12GraphicsCommandList* cmd, DirectX::CXMMATRIX lightViewProj, UINT cascadeIndex);

	void InvalidateTemporal() { m_prevValid = false; }

	bool Ready() const { return m_ready; }
	bool MeshShadersSupported() const { return m_meshSupported; }
	const std::wstring& Status() const { return m_status; }
	const MeshletMesh& Mesh() const { return m_mesh; }
	const MeshletStats& Stats() const { return m_stats; }
	UINT MeshletCount() const { return static_cast<UINT>(m_mesh.Meshlets.size()); }

private:
	void CreateBuffers(ID3D12Device* device, ID3D12GraphicsCommandList* cmdList);
	void BuildRootSignature(ID3D12Device* device);
	void BuildClassicPso(ID3D12Device* device, const DXGI_FORMAT* rtvFormats, UINT rtvCount, DXGI_FORMAT dsvFormat);
	void BuildShadowPso(ID3D12Device* device);
	void BuildMeshPsos(ID3D12Device* device, const DXGI_FORMAT* rtvFormats, UINT rtvCount, DXGI_FORMAT dsvFormat);
	void DispatchMeshlets(ID3D12GraphicsCommandList6* cmd6, UINT first, UINT count);

	MeshletMesh m_mesh;
	MeshletStats m_stats{};
	std::wstring m_status;
	bool m_ready = false;
	bool m_meshSupported = false;

	// GPU-буферы (DEFAULT heap, состояние GENERIC_READ).
	Microsoft::WRL::ComPtr<ID3D12Resource> m_vertexBuffer, m_vertexUpload;     // t0 + VB обычного конвейера
	Microsoft::WRL::ComPtr<ID3D12Resource> m_uniqueVertBuffer, m_uniqueVertUpload; // t1
	Microsoft::WRL::ComPtr<ID3D12Resource> m_primBuffer, m_primUpload;         // t2
	Microsoft::WRL::ComPtr<ID3D12Resource> m_meshletBuffer, m_meshletUpload;   // t3
	Microsoft::WRL::ComPtr<ID3D12Resource> m_indexBuffer, m_indexUpload;       // IB обычного конвейера

	Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSig;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoClassic;      // VS_Cube + PS_Cube
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoMesh;         // MS_Meshlet + PS_Cube
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoMeshColor;    // MS_Meshlet + PS_MeshletColor
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoMeshHighlight; // как Color, depth LESS_EQUAL поверх модели
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoShadow;       // VS_CubeShadow → карта теней CSM

	std::unique_ptr<GpuUploadBuffer<CubeGBufferConstants>> m_cb;
	std::unique_ptr<GpuUploadBuffer<CubeGBufferConstants>> m_shadowCb; // по элементу на каскад
	UINT m_cbElementSize = 0;
	DirectX::XMFLOAT4X4 m_world = MathUtils::Identity4x4();
	DirectX::XMFLOAT4X4 m_prevWorldViewProj = MathUtils::Identity4x4();
	bool m_prevValid = false;
};
