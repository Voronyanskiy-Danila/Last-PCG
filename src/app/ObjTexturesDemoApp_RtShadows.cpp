// =============================================================================
// ObjTexturesDemoApp_RtShadows.cpp — Лабораторная 4: мягкие RT тени
// =============================================================================
//
// 1) Сцена: BLAS террейна (самый детальный LOD) и единичного куба; TLAS —
//    экземпляры: террейн, боксы площадки, движущийся куб. TLAS обновляется
//    каждый кадр → тень от объекта вне кадра и при его движении корректна.
// 2) Мягкость: N случайных лучей по диску источника (угловой радиус солнца
//    или радиус сферы), видимость = доля непрерванных лучей. Ширина полутени
//    оценивается по расстоянию до ближайшего перекрытия (и до источника).
// 3) Применение: видимость умножает только прямой свет источника. Шум —
//    временное накопление (репроекция как в TAA из Лаб. 2) + раздельный
//    фильтр с радиусом из оценки полутени и учётом границ геометрии.
// =============================================================================

#include "ObjTexturesDemoApp.h"

#include <algorithm>
#include <cmath>

namespace
{
constexpr float kSphereLightIntensity = kDirLightIntensity * 600.f * 600.f;
constexpr float kSphereLightRange = 8000.f;
constexpr float kPlatformHalf = 520.f;
} // namespace

int ObjTexturesDemoApp::EffectiveShadowMode() const
{
	if (mShadowMode >= 2 && !mRenderer.Rt().Supported())
		return 1; // без DXR 1.1 — откат на shadow maps
	if (mShadowMode == 1 && mRtLightType == RtLightType::Sphere)
		return 0; // CSM построены только для солнца
	return mShadowMode;
}

// Площадка на террейне: ищем наиболее ровное место около центра.
void ObjTexturesDemoApp::BuildRtShadowScene()
{
	if (!mTerrain.Ready())
		return;

	const Aabb& tb = mTerrain.WorldBounds();
	const float cx0 = 0.5f * (tb.Min.x + tb.Max.x);
	const float cz0 = 0.5f * (tb.Min.z + tb.Max.z);

	auto footprint = [&](float cx, float cz, float& hMin, float& hMax) {
		hMin = 1e30f;
		hMax = -1e30f;
		for (int j = -4; j <= 4; ++j)
			for (int i = -4; i <= 4; ++i)
			{
				const float h = mTerrain.HeightAtWorld(cx + i * kPlatformHalf / 4.f, cz + j * kPlatformHalf / 4.f);
				hMin = (std::min)(hMin, h);
				hMax = (std::max)(hMax, h);
			}
	};

	float bestScore = 1e30f;
	XMFLOAT3 best{cx0, 0.f, cz0};
	float bestMin = 0.f, bestMax = 0.f;
	for (int j = -7; j <= 7; ++j)
	{
		for (int i = -7; i <= 7; ++i)
		{
			const float cx = cx0 + i * 220.f;
			const float cz = cz0 + j * 220.f;
			float hMin, hMax;
			footprint(cx, cz, hMin, hMax);
			const float dist = std::sqrt(static_cast<float>(i * i + j * j)) * 220.f;
			const float score = (hMax - hMin) + dist * 0.05f;
			if (score < bestScore)
			{
				bestScore = score;
				best = {cx, 0.f, cz};
				bestMin = hMin;
				bestMax = hMax;
			}
		}
	}

	mRtAreaTop = bestMax + 4.f;
	mRtAreaCenter = {best.x, mRtAreaTop, best.z};
	const float bottom = bestMin - 40.f;
	const XMFLOAT3 C = mRtAreaCenter;
	const float T = mRtAreaTop;

	DXGI_FORMAT rtFormats[GBuffer::kRtCount]{};
	for (UINT i = 0; i < GBuffer::kRtCount; ++i)
		rtFormats[i] = GBuffer::RtFormat(i);
	mRtBoxes.Initialize(md3dDevice.Get(), mCommandList.Get(), rtFormats, GBuffer::kRtCount, DXGI_FORMAT_D32_FLOAT);

	RtDemoBoxes::Box b{};
	// Постамент — основной приёмник теней.
	b.Center = {C.x, 0.5f * (T + bottom), C.z};
	b.HalfExtents = {kPlatformHalf, 0.5f * (T - bottom), kPlatformHalf};
	b.Albedo = {0.62f, 0.62f, 0.60f};
	b.Roughness = 0.85f;
	mBoxPlatform = mRtBoxes.Add(b);

	// Высокая колонна: у основания тень резкая, к концу полутень широкая.
	b = {};
	b.Center = {C.x - 300.f, T + 260.f, C.z - 160.f};
	b.HalfExtents = {22.f, 260.f, 22.f};
	b.Albedo = {0.78f, 0.74f, 0.66f};
	b.Roughness = 0.7f;
	mBoxPillar = mRtBoxes.Add(b);

	// Куб, стоящий на полу: контакт → резкая тень.
	b = {};
	b.Center = {C.x - 60.f, T + 55.f, C.z - 300.f};
	b.HalfExtents = {55.f, 55.f, 55.f};
	b.Yaw = 0.5f;
	b.Albedo = {0.25f, 0.45f, 0.85f};
	b.Roughness = 0.5f;
	mBoxContact = mRtBoxes.Add(b);

	// Парящая плита: высота PgUp/PgDn → ширина полутени растёт с расстоянием.
	b = {};
	b.Center = {C.x + 40.f, T + mPlateHeight, C.z + 60.f};
	b.HalfExtents = {90.f, 8.f, 90.f};
	b.Albedo = {0.88f, 0.66f, 0.25f};
	b.Roughness = 0.6f;
	mBoxPlate = mRtBoxes.Add(b);

	// Эмиссивный маркер сферического источника (в TLAS не добавляется).
	b = {};
	b.HalfExtents = {10.f, 10.f, 10.f};
	b.Albedo = {1.f, 0.92f, 0.75f};
	b.Emissive = 1.f;
	b.CastsShadow = false;
	b.Visible = false;
	mBoxMarker = mRtBoxes.Add(b);

	mSphereLightPos = {C.x - 60.f, T + 480.f, C.z - 60.f};

	// Движущийся куб из Лаб. 2 (TAA) — переносим на площадку.
	mTaaDemoCube.SetHome({C.x + 330.f, T + 110.f, C.z}, 45.f, 380.f);

	mRtSceneReady = true;
}

void ObjTexturesDemoApp::BuildRtAccelerationStructures()
{
	RtShadows& rt = mRenderer.Rt();
	if (!rt.Supported() || !mRtSceneReady)
		return;

	std::vector<XMFLOAT3> pos;
	std::vector<uint32_t> idx;
	mTerrain.BuildRtMesh(pos, idx);
	mBlasTerrain = rt.AddBlas(
		mCommandList.Get(), pos.data(), static_cast<UINT>(pos.size()), idx.data(), static_cast<UINT>(idx.size()));

	RtDemoBoxes::UnitCubeMesh(pos, idx);
	mBlasCube = rt.AddBlas(
		mCommandList.Get(), pos.data(), static_cast<UINT>(pos.size()), idx.data(), static_cast<UINT>(idx.size()));

	UpdateRtShadowScene();
}

// Каждый кадр: трансформации объектов → экземпляры TLAS.
void ObjTexturesDemoApp::UpdateRtShadowScene()
{
	if (!mRtSceneReady)
		return;

	RtDemoBoxes::Box& plate = mRtBoxes.Get(mBoxPlate);
	plate.Center.y = mRtAreaTop + mPlateHeight;

	RtDemoBoxes::Box& marker = mRtBoxes.Get(mBoxMarker);
	marker.Visible = mRtLightType == RtLightType::Sphere;
	marker.Center = mSphereLightPos;
	const float m = (std::max)(mSphereRadius * 0.5f, 4.f);
	marker.HalfExtents = {m, m, m};

	std::vector<RtShadows::Instance> inst;
	RtShadows::Instance t{};
	t.Blas = mBlasTerrain;
	t.World = MathUtils::Identity4x4();
	t.CullDisable = false; // back-face culling у террейна → нет самотени из-за LOD
	inst.push_back(t);

	const auto& boxes = mRtBoxes.Boxes();
	for (UINT i = 0; i < static_cast<UINT>(boxes.size()); ++i)
	{
		if (!boxes[i].CastsShadow || !boxes[i].Visible)
			continue;
		RtShadows::Instance b{};
		b.Blas = mBlasCube;
		XMStoreFloat4x4(&b.World, mRtBoxes.WorldMatrix(i));
		b.CullDisable = true;
		inst.push_back(b);
	}

	if (mTaaDemoCube.Ready())
	{
		RtShadows::Instance c{};
		c.Blas = mBlasCube;
		XMStoreFloat4x4(&c.World, mTaaDemoCube.WorldMatrix());
		c.CullDisable = true;
		inst.push_back(c);
	}
	mRenderer.Rt().SetInstances(inst);
}

void ObjTexturesDemoApp::RunRtShadowPass()
{
	const int mode = EffectiveShadowMode();
	if (mode < 2 || !mRenderer.Rt().Supported())
		return;

	RtShadows::FrameParams p{};
	p.PrevViewProj = mPrevViewProj;
	p.EyePos = mCameraPos;
	p.TanHalfFovY = tanf(0.5f * kCameraFovYRad);
	p.LightType = mRtLightType;
	p.SunDirToLight = {-mDirLightW.x, -mDirLightW.y, -mDirLightW.z};
	p.SpherePos = mSphereLightPos;
	p.SunAngularRadiusRad = XMConvertToRadians(mSunAngularRadiusDeg);
	p.SphereRadius = mSphereRadius;
	p.Soft = mode == 3;
	p.RaysPerPixel = mRtRaysPerPixel;
	p.Temporal = mRtTemporal;
	p.Spatial = mRtSpatial;
	p.FrameIndex = mRtFrameIndex++;
	mRenderer.Rt().Execute(mCommandList.Get(), p);
}

void ObjTexturesDemoApp::UploadRtLightingConstants()
{
	RtLightingConstants c{};
	c.ShadowParams = {
		static_cast<float>(EffectiveShadowMode()),
		static_cast<float>(mShadowDebugView),
		mRtLightType == RtLightType::Sphere ? 1.f : 0.f,
		mRenderer.Rt().Supported() ? 1.f : 0.f};
	c.SpherePosRadius = {mSphereLightPos.x, mSphereLightPos.y, mSphereLightPos.z, mSphereRadius};
	c.SphereColorRange = {
		1.0f * kSphereLightIntensity,
		0.9f * kSphereLightIntensity,
		0.75f * kSphereLightIntensity,
		kSphereLightRange};
	mRenderer.UpdateRtLightingConstants(c);
}

void ObjTexturesDemoApp::MoveCameraToRtArea()
{
	if (!mRtSceneReady)
		return;
	if (mShadowModeBeforeLab5 >= 0) // возврат из Лаб. 5: включаем тени обратно
	{
		mShadowMode = mShadowModeBeforeLab5;
		mShadowModeBeforeLab5 = -1;
	}
	const XMFLOAT3 C = mRtAreaCenter;
	mCameraPos = {C.x - 260.f, C.y + 520.f, C.z - 1150.f};
	const XMVECTOR dir = XMVector3Normalize(
		XMVectorSet(C.x + 80.f - mCameraPos.x, C.y + 40.f - mCameraPos.y, C.z + 40.f - mCameraPos.z, 0.f));
	XMFLOAT3 d{};
	XMStoreFloat3(&d, dir);
	mYaw = atan2f(d.x, d.z);
	mPitch = asinf((std::max)(-1.f, (std::min)(1.f, d.y)));
	mSkipNextMouseLook = true;
	mRenderer.Rt().InvalidateHistory();
}

bool ObjTexturesDemoApp::HandleRtShadowKey(WPARAM key, bool firstPress)
{
	auto invalidate = [&]() { mRenderer.Rt().InvalidateHistory(); };

	// Клавиши с автоповтором.
	const float lightStep = 20.f;
	switch (key)
	{
	case VK_PRIOR:
		mPlateHeight = (std::min)(mPlateHeight + 10.f, 600.f);
		return true;
	case VK_NEXT:
		mPlateHeight = (std::max)(mPlateHeight - 10.f, 16.f);
		return true;
	case VK_LEFT:
		mSphereLightPos.x -= lightStep;
		return true;
	case VK_RIGHT:
		mSphereLightPos.x += lightStep;
		return true;
	case VK_UP:
		mSphereLightPos.z += lightStep;
		return true;
	case VK_DOWN:
		mSphereLightPos.z -= lightStep;
		return true;
	case VK_HOME:
		mSphereLightPos.y += lightStep;
		return true;
	case VK_END:
		mSphereLightPos.y = (std::max)(mSphereLightPos.y - lightStep, mRtAreaTop + 40.f);
		return true;
	case VK_OEM_4: // [
		if (mRtLightType == RtLightType::Sun)
			mSunAngularRadiusDeg = (std::max)(0.f, mSunAngularRadiusDeg - 0.25f);
		else
			mSphereRadius = (std::max)(0.f, mSphereRadius - 5.f);
		return true;
	case VK_OEM_6: // ]
		if (mRtLightType == RtLightType::Sun)
			mSunAngularRadiusDeg = (std::min)(10.f, mSunAngularRadiusDeg + 0.25f);
		else
			mSphereRadius = (std::min)(250.f, mSphereRadius + 5.f);
		return true;
	default:
		break;
	}

	if (!firstPress)
		return false;

	switch (key)
	{
	case '1':
	case '2':
	case '3':
	case '4':
	{
		static const int kModes[] = {0, 2, 3, 1}; // 1 нет, 2 hard, 3 soft, 4 CSM
		mShadowMode = kModes[key - '1'];
		invalidate();
		return true;
	}
	case 'O':
		mRtLightType = mRtLightType == RtLightType::Sun ? RtLightType::Sphere : RtLightType::Sun;
		invalidate();
		return true;
	case 'J':
		mRtRaysPerPixel = (std::max)(1u, mRtRaysPerPixel / 2u);
		return true;
	case 'K':
		mRtRaysPerPixel = (std::min)(32u, mRtRaysPerPixel * 2u);
		return true;
	case 'N':
		mRtTemporal = !mRtTemporal;
		invalidate();
		return true;
	case 'B':
		mRtSpatial = !mRtSpatial;
		return true;
	case 'V':
		mShadowDebugView = (mShadowDebugView + 1) % 3;
		return true;
	case 'P':
		mTaaDemoCube.SetPaused(!mTaaDemoCube.Paused());
		return true;
	case 'G':
		MoveCameraToRtArea();
		return true;
	case 'L':
		mFlashlightEnabled = !mFlashlightEnabled;
		return true;
	case 'Y':
		mRenderer.SetTaaAccumulate(!mRenderer.TaaAccumulate());
		return true;
	default:
		return false;
	}
}

// =============================================================================
// Скриптовые скриншоты (DirectX12CustomLib.exe --lab4-shots) → docs/lab4/*.png
// =============================================================================

#include <DirectXTex.h>
#include <filesystem>
#include <functional>
#include <wincodec.h>

namespace
{
struct ShotStep
{
	const wchar_t* Name;
	int Frames; // сколько кадров ждать перед снимком (накопление)
	std::function<void(ObjTexturesDemoApp&)> Setup;
};
} // namespace

void ObjTexturesDemoApp::UpdateShotScript()
{
	if (!mShotMode || !mRtSceneReady)
		return;

	auto defaults = [](ObjTexturesDemoApp& a) {
		a.mShadowMode = 3;
		a.mShadowDebugView = 0;
		a.mRtLightType = RtLightType::Sun;
		a.mSunAngularRadiusDeg = 1.5f;
		a.mSphereRadius = 40.f;
		a.mRtRaysPerPixel = 4u;
		a.mRtTemporal = true;
		a.mRtSpatial = true;
		a.mPlateHeight = 140.f;
		a.mTaaDemoCube.SetPaused(true);
		a.mRenderer.SetTaaAccumulate(true);
		a.MoveCameraToRtArea();
	};
	auto topView = [](ObjTexturesDemoApp& a) {
		const XMFLOAT3 C = a.mRtAreaCenter;
		a.mCameraPos = {C.x - 60.f, C.y + 380.f, C.z - 20.f};
		const XMVECTOR d = XMVector3Normalize(XMVectorSet(360.f, -380.f, 270.f, 0.f));
		a.mYaw = atan2f(XMVectorGetX(d), XMVectorGetZ(d));
		a.mPitch = asinf(XMVectorGetY(d));
		a.mRenderer.Rt().InvalidateHistory();
	};

	static const std::vector<ShotStep> steps = {
		{L"01_none", 20, [=](ObjTexturesDemoApp& a) { defaults(a); a.mShadowMode = 0; }},
		{L"02_rt_hard", 20, [=](ObjTexturesDemoApp& a) { defaults(a); a.mShadowMode = 2; }},
		{L"03_rt_soft", 60, [=](ObjTexturesDemoApp& a) { defaults(a); }},
		{L"04_soft_raw_no_denoise", 20, [=](ObjTexturesDemoApp& a) { defaults(a); a.mRtTemporal = false; a.mRtSpatial = false; a.mRenderer.SetTaaAccumulate(false); }},
		{L"05_soft_temporal_only", 60, [=](ObjTexturesDemoApp& a) { defaults(a); a.mRtSpatial = false; a.mRenderer.SetTaaAccumulate(false); }},
		{L"06_soft_spatial_only", 20, [=](ObjTexturesDemoApp& a) { defaults(a); a.mRtTemporal = false; a.mRenderer.SetTaaAccumulate(false); }},
		{L"07_mask", 60, [=](ObjTexturesDemoApp& a) { defaults(a); a.mShadowDebugView = 1; }},
		{L"08_filter_radius", 60, [=](ObjTexturesDemoApp& a) { defaults(a); a.mShadowDebugView = 2; }},
		{L"09_sun_0.25deg", 60, [=](ObjTexturesDemoApp& a) { defaults(a); a.mSunAngularRadiusDeg = 0.25f; }},
		{L"10_sun_5deg", 60, [=](ObjTexturesDemoApp& a) { defaults(a); a.mSunAngularRadiusDeg = 5.f; }},
		{L"11_plate_low", 60, [=](ObjTexturesDemoApp& a) { defaults(a); a.mPlateHeight = 30.f; a.mSunAngularRadiusDeg = 3.f; }},
		{L"12_plate_high", 60, [=](ObjTexturesDemoApp& a) { defaults(a); a.mPlateHeight = 420.f; a.mSunAngularRadiusDeg = 3.f; }},
		{L"13_sphere_R40", 60, [=](ObjTexturesDemoApp& a) { defaults(a); a.mRtLightType = RtLightType::Sphere; }},
		{L"14_sphere_R150", 60, [=](ObjTexturesDemoApp& a) { defaults(a); a.mRtLightType = RtLightType::Sphere; a.mSphereRadius = 150.f; }},
		{L"15_csm", 20, [=](ObjTexturesDemoApp& a) { defaults(a); a.mShadowMode = 1; }},
		{L"16_offscreen_pillar", 60, [=](ObjTexturesDemoApp& a) { defaults(a); topView(a); }},
		{L"17_moving_a", 10, [=](ObjTexturesDemoApp& a) { defaults(a); a.mTaaDemoCube.SetPaused(false); }},
		{L"18_moving_b", 45, [=](ObjTexturesDemoApp& a) { a.mTaaDemoCube.SetPaused(false); }},
		{L"19_mask_hard", 20, [=](ObjTexturesDemoApp& a) { defaults(a); a.mShadowMode = 2; a.mShadowDebugView = 1; }},
	};

	if (mShotStep < 0)
	{
		mShotStep = 0;
		mShotFrame = 0;
		steps[0].Setup(*this);
	}
	if (mShotStep >= static_cast<int>(steps.size()))
	{
		PostQuitMessage(0);
		return;
	}
	++mShotFrame;
	if (mShotFrame == steps[mShotStep].Frames)
	{
		namespace fs = std::filesystem;
		const fs::path dir = ContentRoot() / L"docs" / L"lab4";
		std::error_code ec;
		fs::create_directories(dir, ec);
		mCapturePath = (dir / (std::wstring(steps[mShotStep].Name) + L".png")).wstring();
		mCaptureThisFrame = true;
	}
	else if (mShotFrame > steps[mShotStep].Frames)
	{
		++mShotStep;
		mShotFrame = 0;
		if (mShotStep < static_cast<int>(steps.size()))
			steps[mShotStep].Setup(*this);
	}
	UpdateWindowCaption();
}

void ObjTexturesDemoApp::CaptureBackBufferIfRequested()
{
	if (!mCaptureThisFrame)
		return;
	mCaptureThisFrame = false;
	FlushCommandQueue();
	DirectX::ScratchImage img;
	if (SUCCEEDED(DirectX::CaptureTexture(
			mCommandQueue.Get(),
			CurrentBackBuffer(),
			false,
			img,
			D3D12_RESOURCE_STATE_PRESENT,
			D3D12_RESOURCE_STATE_PRESENT)))
	{
		DirectX::SaveToWICFile(
			*img.GetImage(0, 0, 0), DirectX::WIC_FLAGS_NONE, GUID_ContainerFormatPng, mCapturePath.c_str());
	}
}
