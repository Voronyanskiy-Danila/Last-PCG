// =============================================================================
// ObjTexturesDemoApp.h — Lab 1 (vase anim) + Lab 2 (light rain) + Lab 3/5/7/8
// =============================================================================
//
// Lab 1:
//   Вертексная анимация squash/stretch ваз и цветов на Sponza (VS_GBuffer + shadow VS)
//
// Lab 2 доп:
//   Дождь из point lights: падают на пол двора и остаются светиться (deferred lighting)
//
// Lab 3 доп:
//   Displacement камней — 3D Perlin noise; сид меняется клавишей F6
//
// Lab 4 доп:
//   Далёкие инстансы камней — billboards в G-buffer вместо tess mesh (F7)
//
// Lab 5 доп:
//   Круглые партиклы — 2D SDF круга в PS (particles.hlsl), альфа-блендинг
//
// Lab 6 доп:
//   Тени с alpha test — cutout diffuse в shadow_depth.hlsl (забор во дворе)
//
// Homework terrain:
//   Квадродерево LOD + frustum culling + heightmap tiles (TerrainRenderer)
//
// Lab 3 (атмосфера):
//   Хоффман–Притам в deferred_lighting.hlsl — небо (Рэлей/Ми) + перспектива объектов
//   F2 чистая/грязная, F3 перспектива, F4 вкл/выкл, F5/F6 Рэлей, F7/F8 Ми,
//   F9/F11 азимут солнца, F12 / Shift+F12 высота солнца
//
// Лабораторная 4 (мягкие RT тени, Inline Ray Tracing / DXR 1.1):
//   BLAS: террейн + единичный куб; TLAS: террейн, боксы площадки, движущийся куб.
//   1 нет теней | 2 RT жёсткие | 3 RT мягкие | 4 CSM (shadow maps, для сравнения)
//   O солнце/сферический свет, [ ] размер источника, J/K лучей на пиксель,
//   N временное накопление, B пространственный фильтр, V вид (свет/маска/радиус),
//   PgUp/PgDn высота парящей плиты, P пауза куба, G камера к площадке,
//   стрелки/Home/End — сдвиг сферического источника, L фонарик камеры, Y TAA.
// =============================================================================

#pragma once

#include "../math/BoundingBox.h"
#include "../math/Frustum.h"
#include "../scene/Octree.h"
#include "../math/MathUtils.h"
#include "../rendering/d3d12/D3d12_GpuUploadBuffer.h"
#include "../rendering/RenderingSystem.h"
#include "../importers/Importer_Wavefront_ObjMtl.h"
#include "D3d12AppBase.h"
#include "LightRainSystem.h"
#include "LightRainCircleRenderer.h"
#include "DistantBillboardRenderer.h"
#include "TerrainRenderer.h"
#include "MovingCubeRenderer.h"
#include "RtDemoBoxes.h"
#include "MeshletModelRenderer.h"

#include <string>
#include <unordered_map>
#include <vector>
#include <filesystem>

using Microsoft::WRL::ComPtr;
using namespace DirectX;

inline constexpr float kDirLightIntensity = 18.0f;
inline constexpr float kLocalLightIntensity = 28000.0f;
inline constexpr float kCameraSpotIntensityMul = 5.0f;
inline constexpr float kCameraSpotRange = 320.0f;
inline constexpr float kCameraSpotInnerAngleDeg = 22.0f;
inline constexpr float kCameraSpotOuterAngleDeg = 42.0f;
inline constexpr float kBillboardLodDistanceMin = 80.0f;

// Вершина меша: совпадает с VSInput в deferred_tessellation.hlsl
struct Vertex
{
	XMFLOAT3 Pos;
	XMFLOAT3 Normal;
	XMFLOAT2 TexC;
	XMFLOAT4 Tangent = {0.0f, 0.0f, 0.0f, 1.0f}; // xyz=tangent, w=bitangent handedness
};

// Constant buffer b0 — байт-в-байт с cbuffer ObjectCB в deferred_tessellation.hlsl
struct ObjectConstants
{
	XMFLOAT4X4 World = MathUtils::Identity4x4();
	XMFLOAT4X4 WorldInvTranspose = MathUtils::Identity4x4();
	XMFLOAT4X4 WorldViewProj = MathUtils::Identity4x4();

	XMFLOAT3 EyePosW = {0.0f, 0.0f, 0.0f};
	float _pad0 = 0.0f;

	XMFLOAT3 MatKd = {0.8f, 0.8f, 0.8f};
	float HasDiffuseTexture = 0.0f;

	float MatRoughness = 0.5f;
	float MatMetallic = 0.0f;
	float HasRmTexture = 0.0f;
	float MatNsFallback = 32.0f;

	XMFLOAT2 UvScale = {1.0f, 1.0f};
	XMFLOAT2 _pad1 = {0.0f, 0.0f};

	// Lab 3 — параметры domain/hull (значения по умолчанию под масштаб Rock 07)
	float DispScale = 0.04f;   // амплитуда displacement
	float MinTess = 1.0f;      // tess factor вдали
	float MaxTess = 24.0f;     // tess factor вблизи
	float TessNear = 5.0f;     // дистанция «полного» tess

	float TessFar = 22.0f;     // дистанция «минимального» tess
	float HasNormalTexture = 0.0f;
	float DebugMode = 0.0f;    // 0..3, см. клавишу T
	float NormalFlipY = 0.0f;  // OpenGL normal maps (Sponza *_ddn*)

	// Lab 1 — squash/stretch ваз (cbuffer ObjectCB в deferred_tessellation.hlsl)
	float VertexAnimEnable = 0.0f;
	float VertexAnimPivotX = 0.0f;
	float VertexAnimPivotY = 0.0f;
	float VertexAnimPivotZ = 0.0f;
	float VertexAnimPhase = 0.0f;
	float VertexAnimTime = 0.0f;
	float VertexAnimAmp = 0.18f;
	float VertexAnimSpeed = 2.0f;

	// Lab 3 доп — Perlin displacement (deferred_tessellation.hlsl DomainDS)
	float PerlinSeed = 0.0f;
	float PerlinFrequency = 6.0f;
	// Lab 6 доп — alpha test (забор с cutout-текстурой)
	float AlphaTestEnable = 0.0f;
	float AlphaTestCutoff = 0.5f;
};

// Один draw call: диапазон индексов + материал (4 SRV подряд в heap)
struct DrawSubmesh
{
	UINT StartIndexLocation = 0;
	UINT IndexCount = 0;
	int MaterialSrvBase = 0;   // diffuse t0, +1 normal, +2 disp, +3 ARM
	bool HasDiffuseTexture = false;
	bool HasNormalTexture = false;
	bool HasRmTexture = false;
	bool NormalFlipY = false;
	bool SkipNormalMap = false;
	XMFLOAT2 UvScale = {1.0f, 1.0f};
	XMFLOAT3 Kd = {0.8f, 0.8f, 0.8f};
	float Roughness = 0.5f;
	float Metallic = 0.0f;
	float NsFallback = 32.0f;
	// Lab 1: вазы / цветы на Sponza
	bool VertexAnimEnabled = false;
	float VertexAnimPivotX = 0.0f;
	float VertexAnimPivotY = 0.0f;
	float VertexAnimPivotZ = 0.0f;
	float VertexAnimPhase = 0.0f;
	// Lab 6 доп — alpha test в shadow / G-buffer
	bool AlphaTest = false;
	float AlphaTestCutoff = 0.5f;
};

struct SceneInstance
{
	XMFLOAT4X4 World = MathUtils::Identity4x4();
	Aabb WorldBounds{};
};

class ObjTexturesDemoApp : public D3d12AppBase
{
public:
	static constexpr UINT kMaxObjectDrawCalls = 1024u;
	static constexpr float kCameraNearZ = 0.5f;
	static constexpr float kCameraFarZ = 25000.0f;
	// Keep CSM focused nearby so hill→Sponza shadows stay sharp.
	static constexpr float kShadowCascadeFarZ = 9000.0f;
	static constexpr float kCameraFovYRad = 0.25f * DirectX::XM_PI;
	static constexpr float kShadowCullFovScale = 1.5f;

	ObjTexturesDemoApp(HINSTANCE hInstance);
	ObjTexturesDemoApp(const ObjTexturesDemoApp& rhs) = delete;
	ObjTexturesDemoApp& operator=(const ObjTexturesDemoApp& rhs) = delete;
	~ObjTexturesDemoApp();

	static void SetContentRoot(const std::filesystem::path& root);
	static const std::filesystem::path& ContentRoot();
	static std::wstring ResolveContentPath(const wchar_t* relativePath);

	virtual bool Initialize() override;

private:
	virtual void OnResize() override;
	virtual void Update(const FrameTimer& gt) override;
	virtual void Draw(const FrameTimer& gt) override;

	virtual void OnMouseDown(WPARAM btnState, int x, int y) override;
	virtual void OnMouseUp(WPARAM btnState, int x, int y) override;
	virtual void OnMouseMove(WPARAM btnState, int x, int y) override;
	virtual LRESULT MsgProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) override;

	void BuildDescriptorHeaps(UINT srvCount);
	void BuildConstantBuffers();
	void BuildRootSignature();
	void BuildGeometryInputLayout();
	void LoadModelAndTextures();
	void EnsureCerberusAssets();
	void EnsureRockAssets();
	void BuildAlphaFenceScene(
		UINT fenceSrvBase,
		const Aabb& sponzaLocalBounds,
		float sponzaExtent,
		float courtyardFloorTopY);
	void LoadFenceAlphaTexture(UINT srvBase);
	std::unique_ptr<MeshGeometry> BuildFenceQuadGeometry();
	std::unique_ptr<MeshGeometry> BuildModelGeometry(const ObjMeshData& data, const char* name);
	void CreateSrvForTexture(int heapIndex, ID3D12Resource* tex);
	void LoadTextureToSrvSlot(UINT heapIndex, const wchar_t* path);
	std::unordered_map<std::string, int> LoadMaterialTextureSets(const ObjMeshData& data, UINT& nextSlot);
	void BuildDeferredGeometryPipeline();
	void UpdateWindowCaption();
	void RefreshDeferredSrvs();
	void ApplyAtmospherePreset(bool dirty);
	void SyncDirLightFromSunAngles();
	void SetupSceneLights();
	void BuildSceneInstances(
		const Aabb& localBounds,
		float rockScale,
		float floorY,
		const XMFLOAT3& gridCenter,
		float instanceSpacing);
	void BuildSceneOctree();
	void FitCameraToScene();
	void UpdateVisibility();
	void UpdateInstanceLod();
	void UpdateShadowCasters();
	void CullInstancesLinear();
	UINT CountShadowDrawCalls() const;

	XMVECTOR CameraForwardNormalized() const;
	void CameraOrthonormalBasis(XMVECTOR& outForward, XMVECTOR& outRight, XMVECTOR& outUp) const;
	void UpdateCameraAttachedSpotLight();
	void UploadSceneLights();

	// Два прохода deferred (Lab 2) + tess в геометрии (Lab 3)
	void StartDeferredFrameRecording();
	void BindAndClearGBuffer();
	void RunShadowPass();
	void RunDeferredGeometryPass();
	void RunDeferredLightingPass();
	void SubmitCommandListPresentAndFlush();

	// Lab 4 — мягкие RT тени
	void BuildRtShadowScene();
	void BuildRtAccelerationStructures();
	void UpdateRtShadowScene();
	void RunRtShadowPass();
	void UploadRtLightingConstants();
	void MoveCameraToRtArea();
	bool HandleRtShadowKey(WPARAM key, bool firstPress);
	int EffectiveShadowMode() const;

	// Лабораторная 5 — Mesh Pipeline (ObjTexturesDemoApp_Meshlets.cpp)
	void LoadMeshletModel();
	void PlaceMeshletModel();
	void UpdateMeshletModelTransform();
	void UpdateMeshletModel(float dt);
	void DrawMeshletModel(ID3D12GraphicsCommandList* cmd, CXMMATRIX view, CXMMATRIX proj);
	void MoveCameraToMeshletModel();
	void FocusCameraOnSelectedMeshlet();
	void LookAtFrom(const XMFLOAT3& eye, const XMFLOAT3& target);
	bool HandleMeshletKey(WPARAM key, bool firstPress);
	void UpdateMeshletCaption();
	// Скриптовые скриншоты для отчёта: запуск с флагом --lab4-shots
	void UpdateShotScript();
	void CaptureBackBufferIfRequested();

	ComPtr<ID3D12RootSignature> mRootSignature = nullptr;
	ComPtr<ID3D12DescriptorHeap> mSrvHeap = nullptr;

	std::unique_ptr<GpuUploadBuffer<ObjectConstants>> mObjectCB = nullptr;
	UINT mObjectCbElementSize = 0;

	std::unique_ptr<MeshGeometry> mRockGeo = nullptr;
	std::unique_ptr<MeshGeometry> mSceneGeo = nullptr;
	std::unique_ptr<MeshGeometry> mPropGeo = nullptr;
	std::unique_ptr<MeshGeometry> mFenceGeo = nullptr;
	std::vector<SceneInstance> mInstances;
	Aabb mMeshLocalBounds{};
	Aabb mSponzaWorldBounds{};
	XMFLOAT3 mCourtyardAnchor{};
	float mRockClusterCenterY = 0.f;
	Aabb mShadowSceneBounds{};
	Aabb mSceneWorldBounds{};
	std::vector<uint32_t> mVisibleInstances;
	std::vector<uint32_t> mMeshInstances;
	std::vector<BillboardGpu> mBillboardInstances;
	UINT mInstanceCount = 0;
	UINT mVisibleCount = 0;
	UINT mBillboardCount = 0;
	UINT mMeshLodCount = 0;
	UINT mShadowDrawSlotsUsed = 0;
	UINT mShadowDrawCallsNeeded = 0;
	bool mShadowDrawOverflow = false;
	bool mGeometryDrawOverflow = false;
	bool mShadowDrawSponza = true;
	bool mShadowDrawFence = true;

	bool mFrustumCullingEnabled = true;
	bool mOctreeFrustumEnabled = false;
	bool mBillboardLodEnabled = true;
	float mBillboardLodDistance = 130.0f;
	float mRockTessNear = 50.0f;
	float mRockTessFar = 320.0f;
	Frustum mFrustum{};
	Octree mOctree{};
	std::vector<OctreeItem> mOctreeItems;
	std::vector<DrawSubmesh> mRockSubmeshes;
	std::vector<DrawSubmesh> mSceneSubmeshes;
	std::vector<DrawSubmesh> mPropSubmeshes;
	DrawSubmesh mFenceSubmesh{};
	XMFLOAT4X4 mFenceWorld = MathUtils::Identity4x4();
	Aabb mFenceWorldBounds{};
	XMFLOAT4X4 mPropWorld = MathUtils::Identity4x4();
	Aabb mPropWorldBounds{};

	std::vector<ComPtr<ID3D12Resource>> mTextureGPU;
	std::vector<ComPtr<ID3D12Resource>> mTextureUploads;

	std::vector<D3D12_INPUT_ELEMENT_DESC> mInputLayout;

	// PSO: VS+HS+DS+PS PATCH (камни); solid TRIANGLE (Sponza/Cerberus)
	ComPtr<ID3D12PipelineState> mDeferredGeoPSO = nullptr;
	ComPtr<ID3D12PipelineState> mDeferredGeoRockPSO = nullptr;
	ComPtr<ID3D12PipelineState> mDeferredGeoWirePSO = nullptr;
	ComPtr<ID3D12PipelineState> mDeferredGeoSolidPSO = nullptr;
	ComPtr<ID3D12PipelineState> mDeferredGeoSolidNoCullPSO = nullptr;

	int mTessDebugMode = 0;
	float mPerlinSeed = 0.0f;

	DistantBillboardRenderer mDistantBillboards{};
	int mRockBillboardSrvBase = 0;
	DrawSubmesh mRockBillboardMaterial{};

	TerrainRenderer mTerrain{};
	MovingCubeRenderer mTaaDemoCube{};

	// Lab 4 — площадка и параметры RT теней
	RtDemoBoxes mRtBoxes{};
	UINT mBoxPlatform = 0, mBoxPillar = 0, mBoxContact = 0, mBoxPlate = 0, mBoxMarker = 0;
	XMFLOAT3 mRtAreaCenter{};
	float mRtAreaTop = 0.f;
	float mPlateHeight = 140.f;
	UINT mBlasTerrain = 0, mBlasCube = 0;
	bool mRtSceneReady = false;
	int mShadowMode = 3;        // 0 нет, 1 CSM, 2 RT hard, 3 RT soft
	int mShadowDebugView = 0;   // 0 освещение, 1 маска видимости, 2 радиус фильтра
	RtLightType mRtLightType = RtLightType::Sun;
	float mSunAngularRadiusDeg = 1.5f;
	float mSphereRadius = 40.f;
	XMFLOAT3 mSphereLightPos{};
	UINT mRtRaysPerPixel = 4u;
	bool mRtTemporal = true;
	bool mRtSpatial = true;
	bool mFlashlightEnabled = false;
	UINT mRtFrameIndex = 0u;
	// Лабораторная 5 — тяжёлая модель через Mesh Pipeline
	MeshletModelRenderer mMeshletModel{};
	std::wstring mMeshletLoadError;
	Aabb mMeshletLocalBounds{};
	Aabb mMeshletWorldBounds{};
	XMFLOAT3 mMeshletModelPos{};
	float mMeshletScale = 1.f;
	float mMeshletSpinAngle = 0.f;
	bool mMeshletSpin = false;
	bool mMeshletEnabled = true;
	bool mMeshletUseMeshPipeline = true; // false → та же модель обычным VS-конвейером
	int mMeshletMode = 0;                // MeshletModelRenderer::ViewMode
	UINT mMeshletSelected = 0u;
	bool mMeshletDrawnThisFrame = false;
	int mCaptionLab = 4;                 // какой заголовок окна показывать: Лаб. 4 или 5
	int mShadowModeBeforeLab5 = -1;      // режим теней до перехода к модели Лаб. 5 (H)

	bool mShotMode = false;
	int mShotStep = -1;
	int mShotFrame = 0;
	bool mCaptureThisFrame = false;
	std::wstring mCapturePath;
	UINT mTerrainHeightSrvIndex = 0;
	UINT mTerrainAlbedoSrvIndex = 0;
	UINT mTerrainVisiblePatches = 0;

	RenderingSystem mRenderer{};
	UINT mDeferredSrvHeapBase = 0; // смещение SRV G-buffer в общем heap
	UINT mBillboardInstanceSrvIndex = 0;
	std::vector<GpuLight> mSceneLights;
	LightRainSystem mLightRain{};
	LightRainCircleRenderer mLightRainCircles{};
	bool mLightRainEnabled = true;

	XMFLOAT4X4 mView = MathUtils::Identity4x4();
	XMFLOAT4X4 mProj = MathUtils::Identity4x4();
	XMFLOAT4X4 mProjJittered = MathUtils::Identity4x4();
	XMFLOAT4X4 mPrevViewProj = MathUtils::Identity4x4();
	XMFLOAT2 mTaaJitterNDC = {0.f, 0.f};
	UINT mTaaFrameIndex = 0;
	bool mTaaPrevViewProjInitialized = false;
	bool mTaaJitterEnabled = false; // Halton on _31/_32 causes 1/4 framing — keep off

	float mYaw = 0.0f;
	float mPitch = 0.0f;
	XMFLOAT3 mCameraPos{};
	// Low sun: long shadows from hills across terrain / onto Sponza.
	// Direction light travels (sun is opposite). Mild elevation so flat ground gets N·L.
	XMFLOAT3 mDirLightW{0.72f, -0.50f, 0.48f};
	// Lab 3 атмосфера (Хоффман–Притам): углы солнца в мире + параметры среды.
	float mSunYaw = 0.0f;
	float mSunPitch = 0.55f;
	bool mAtmEnabled = true;
	bool mAtmAerial = true;
	bool mAtmDirtyPreset = false;
	float mAtmRayleigh = 1.0f;
	float mAtmMie = 0.4f;
	float mAtmMieG = 0.76f;

	POINT mLastMousePos{};
	bool mSkipNextMouseLook = false;

	bool mKeyW = false;
	bool mKeyA = false;
	bool mKeyS = false;
	bool mKeyD = false;
	bool mKeyAscend = false;
	bool mKeyDescend = false;
	bool mKeyBoost = false;

	float mCameraSpeed = 280.0f;
	float mCameraBoostMultiplier = 2.5f;

	float mVertexAnimTime = 0.0f;
	bool mVaseVertexAnimEnabled = true;
	float mMouseSensitivity = 0.0022f;
	float mDisplayFps = 0.0f;

	ObjectConstants mSharedConstants{}; // заполняется в Update, дополняется per-submesh в Draw

	static std::filesystem::path s_contentRoot;
};
