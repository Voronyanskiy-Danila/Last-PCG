// =============================================================================
// DxcShaderCompiler.cpp — runtime DXC (dxcompiler.dll) для SM 6.5 compute
// =============================================================================

#include "DxcShaderCompiler.h"

#include <Windows.h>
#include <dxcapi.h>

#include <algorithm>
#include <filesystem>

using Microsoft::WRL::ComPtr;

namespace
{
HMODULE g_dxcModule = nullptr;
DxcCreateInstanceProc g_dxcCreate = nullptr;
bool g_triedLoad = false;
std::wstring g_loadError;

std::filesystem::path ExeDir()
{
	wchar_t buf[MAX_PATH] = {};
	GetModuleFileNameW(nullptr, buf, MAX_PATH);
	return std::filesystem::path(buf).parent_path();
}

// Windows Kits\10\bin\<ver>\x64 — от новой версии к старой.
std::vector<std::filesystem::path> SdkBinDirs()
{
	namespace fs = std::filesystem;
	std::vector<fs::path> out;
	const fs::path roots[] = {
		L"C:\\Program Files (x86)\\Windows Kits\\10\\bin",
		L"C:\\Program Files\\Windows Kits\\10\\bin"};
	for (const fs::path& root : roots)
	{
		std::error_code ec;
		if (!fs::exists(root, ec))
			continue;
		for (const auto& e : fs::directory_iterator(root, ec))
		{
			if (e.is_directory(ec) && fs::exists(e.path() / L"x64" / L"dxcompiler.dll", ec))
				out.push_back(e.path() / L"x64");
		}
	}
	std::sort(out.begin(), out.end(), [](const fs::path& a, const fs::path& b) { return a.wstring() > b.wstring(); });
	return out;
}

void TryPreloadDxil()
{
	namespace fs = std::filesystem;
	if (GetModuleHandleW(L"dxil.dll"))
		return;
	const fs::path local = ExeDir() / L"dxil.dll";
	std::error_code ec;
	if (fs::exists(local, ec) && LoadLibraryW(local.c_str()))
		return;
	const fs::path candidates[] = {
		L"C:\\Program Files (x86)\\Windows Kits\\10\\Redist\\D3D\\x64\\dxil.dll"};
	for (const fs::path& p : candidates)
	{
		if (fs::exists(p, ec) && LoadLibraryW(p.c_str()))
			return;
	}
	for (const fs::path& dir : SdkBinDirs())
	{
		const fs::path p = dir / L"dxil.dll";
		if (fs::exists(p, ec) && LoadLibraryW(p.c_str()))
			return;
	}
	// Без dxil.dll DXIL не подписан; новые рантаймы D3D12 всё равно могут его принять.
}

bool EnsureLoaded()
{
	if (g_triedLoad)
		return g_dxcCreate != nullptr;
	g_triedLoad = true;

	TryPreloadDxil();

	const std::filesystem::path local = ExeDir() / L"dxcompiler.dll";
	std::error_code ec;
	if (std::filesystem::exists(local, ec))
		g_dxcModule = LoadLibraryExW(local.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
	if (!g_dxcModule)
		g_dxcModule = LoadLibraryW(L"dxcompiler.dll");
	if (!g_dxcModule)
	{
		for (const auto& dir : SdkBinDirs())
		{
			const auto p = dir / L"dxcompiler.dll";
			g_dxcModule = LoadLibraryExW(p.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
			if (g_dxcModule)
				break;
		}
	}
	if (!g_dxcModule)
	{
		g_loadError = L"dxcompiler.dll not found (copy it next to the exe or install Windows SDK).";
		return false;
	}
	g_dxcCreate = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(g_dxcModule, "DxcCreateInstance"));
	if (!g_dxcCreate)
	{
		g_loadError = L"DxcCreateInstance not exported by dxcompiler.dll.";
		return false;
	}
	return true;
}

std::wstring Utf8ToWide(const char* s, size_t n)
{
	if (!s || n == 0)
		return {};
	const int len = MultiByteToWideChar(CP_UTF8, 0, s, static_cast<int>(n), nullptr, 0);
	std::wstring w(static_cast<size_t>(len), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s, static_cast<int>(n), w.data(), len);
	return w;
}
} // namespace

bool DxcShaderCompiler::IsAvailable(std::wstring* outError)
{
	const bool ok = EnsureLoaded();
	if (!ok && outError)
		*outError = g_loadError;
	return ok;
}

bool DxcShaderCompiler::CompileFromFile(
	const std::wstring& filename,
	const wchar_t* entryPoint,
	const wchar_t* target,
	Bytecode& out,
	std::wstring* outError)
{
	out.Data.clear();
	if (!EnsureLoaded())
	{
		if (outError)
			*outError = g_loadError;
		return false;
	}

	ComPtr<IDxcUtils> utils;
	ComPtr<IDxcCompiler3> compiler;
	if (FAILED(g_dxcCreate(CLSID_DxcUtils, IID_PPV_ARGS(&utils))) ||
		FAILED(g_dxcCreate(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler))))
	{
		if (outError)
			*outError = L"DxcCreateInstance failed.";
		return false;
	}

	ComPtr<IDxcBlobEncoding> source;
	if (FAILED(utils->LoadFile(filename.c_str(), nullptr, &source)))
	{
		if (outError)
			*outError = L"Cannot read shader file: " + filename;
		return false;
	}

	ComPtr<IDxcIncludeHandler> includeHandler;
	utils->CreateDefaultIncludeHandler(&includeHandler);

	std::vector<LPCWSTR> args = {
		filename.c_str(),
		L"-E", entryPoint,
		L"-T", target,
		L"-HV", L"2021",
#if defined(DEBUG) || defined(_DEBUG)
		L"-Zi", L"-Qembed_debug", L"-Od",
#else
		L"-O3",
#endif
	};

	DxcBuffer buf{};
	buf.Ptr = source->GetBufferPointer();
	buf.Size = source->GetBufferSize();
	buf.Encoding = DXC_CP_ACP;

	ComPtr<IDxcResult> result;
	if (FAILED(compiler->Compile(
			&buf,
			args.data(),
			static_cast<UINT32>(args.size()),
			includeHandler.Get(),
			IID_PPV_ARGS(&result))))
	{
		if (outError)
			*outError = L"IDxcCompiler3::Compile failed.";
		return false;
	}

	ComPtr<IDxcBlobUtf8> errors;
	result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr);
	if (errors && errors->GetStringLength() > 0)
		OutputDebugStringA(errors->GetStringPointer());

	HRESULT status = E_FAIL;
	result->GetStatus(&status);
	if (FAILED(status))
	{
		if (outError)
		{
			*outError = L"DXC error in " + filename + L" (" + entryPoint + L"):\n";
			if (errors)
				*outError += Utf8ToWide(errors->GetStringPointer(), errors->GetStringLength());
		}
		return false;
	}

	ComPtr<IDxcBlob> obj;
	result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&obj), nullptr);
	if (!obj || obj->GetBufferSize() == 0)
	{
		if (outError)
			*outError = L"DXC returned empty bytecode.";
		return false;
	}
	const auto* p = static_cast<const unsigned char*>(obj->GetBufferPointer());
	out.Data.assign(p, p + obj->GetBufferSize());
	return true;
}
