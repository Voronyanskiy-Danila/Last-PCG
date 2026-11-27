// =============================================================================
// DxcShaderCompiler.h — Lab 4: компиляция HLSL SM 6.5 (Inline Ray Tracing)
// =============================================================================
// FXC (D3DCompile) умеет только SM 5.x. RayQuery требует SM 6.5 → DXC.
// dxcompiler.dll (+ dxil.dll для подписи) кладутся рядом с exe post-build шагом
// (см. DirectX12CustomLib.vcxproj / CMakeLists.txt), либо ищутся в Windows SDK.
// =============================================================================

#pragma once

#include <d3d12.h>
#include <string>
#include <vector>
#include <wrl/client.h>

namespace DxcShaderCompiler
{
// Байткод DXIL (копия, чтобы не тянуть IDxcBlob наружу).
struct Bytecode
{
	std::vector<unsigned char> Data;
	D3D12_SHADER_BYTECODE View() const { return {Data.data(), Data.size()}; }
	bool Empty() const { return Data.empty(); }
};

// true, если dxcompiler.dll удалось загрузить.
bool IsAvailable(std::wstring* outError = nullptr);

// Компилирует entry из файла. При ошибке возвращает false и текст в outError.
bool CompileFromFile(
	const std::wstring& filename,
	const wchar_t* entryPoint,
	const wchar_t* target,
	Bytecode& out,
	std::wstring* outError = nullptr);
} // namespace DxcShaderCompiler
