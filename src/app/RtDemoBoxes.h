// =============================================================================
// RtDemoBoxes.h — Лабораторная 4: тестовая площадка для мягких RT теней
// =============================================================================
// Набор боксов (единичный куб [-1,1]^3 с масштабом/поворотом/переносом):
//   постамент-приёмник, высокая колонна (полутень растёт к концу тени),
//   куб на полу (контакт → резкая тень), парящая плита (высота меняется
//   PgUp/PgDn → видно расширение полутени с расстоянием), эмиссивный маркер
//   сферического источника (в TLAS не попадает).
// Рисуются в G-buffer (cube_gbuffer.hlsl) и в каскады CSM (для сравнения).
// Все «теневые» боксы — экземпляры одного BLAS единичного куба в TLAS.
// =============================================================================

#pragma once

#include "MovingCubeRenderer.h"

#include <DirectXMath.h>
#include <d3d12.h>
#include <memory>
#include <vector>
#include <wrl/client.h>

class RtDemoBoxes
{
public:
	static constexpr UINT kMaxBoxes = 16u;

	struct Box
	{
		DirectX::XMFLOAT3 Center{};
		DirectX::XMFLOAT3 HalfExtents{1.f, 1.f, 1.f};
		float Yaw = 0.f;
		DirectX::XMFLOAT3 Albedo{0.7f, 0.7f, 0.7f};
		float Roughness = 0.6f;
		float Emissive = 0.f;
		bool CastsShadow = true; // попадает в TLAS / CSM
		bool Visible = true;
	};

	void Initialize(
		ID3D12Device* device,
		ID3D12GraphicsCommandList* cmdList,
		const DXGI_FORMAT* rtvFormats,
		UINT rtvCount,
		DXGI_FORMAT dsvFormat);

	UINT Add(const Box& b);
	Box& Get(UINT i) { return m_boxes[i]; }
	const std::vector<Box>& Boxes() const { return m_boxes; }

	DirectX::XMMATRIX WorldMatrix(UINT i) const;

	void DrawGBuffer(
		ID3D12GraphicsCommandList* cmd,
		DirectX::CXMMATRIX view,
		DirectX::CXMMATRIX proj,
		const DirectX::XMFLOAT3& eyePosW);
	void EndFrame(DirectX::CXMMATRIX view, DirectX::CXMMATRIX proj);
	void InvalidateTemporal() { m_prevValid = false; }
	void DrawShadow(ID3D12GraphicsCommandList* cmd, DirectX::CXMMATRIX lightViewProj, UINT cascadeIndex);

	bool Ready() const { return m_pso != nullptr && m_geo != nullptr; }

	// Тот же единичный куб — для BLAS.
	static void UnitCubeMesh(std::vector<DirectX::XMFLOAT3>& positions, std::vector<uint32_t>& indices);

private:
	std::vector<Box> m_boxes;
	std::vector<DirectX::XMFLOAT4X4> m_prevWvp;
	bool m_prevValid = false;

	std::unique_ptr<MeshGeometry> m_geo;
	std::unique_ptr<GpuUploadBuffer<CubeGBufferConstants>> m_cb;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSig;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_pso;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_psoShadow;
	UINT m_cbElementSize = 0;
};
