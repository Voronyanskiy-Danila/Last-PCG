// =============================================================================
// ObjTexturesDemoApp_Meshlets.cpp — Лабораторная 5: Mesh Pipeline в сцене
// =============================================================================
//   Загрузка модели (камень rock_07, ~15 тыс. треугольников), разбиение на
//   meshlets, размещение на террейне, клавиши, заголовок окна, отрисовка в G-buffer.
// =============================================================================

#include "ObjTexturesDemoApp.h"

#include "../rendering/GBuffer.h"

#include <cmath>

namespace
{
constexpr float kMeshletModelSize = 360.f; // ширина модели в мире (террейн — 8000)
} // namespace

void ObjTexturesDemoApp::LoadMeshletModel()
{
	const std::wstring path = (ContentRoot() / L"content" / L"models" / L"rock_07" / L"rock_07.obj").wstring();

	// 1) Чтение OBJ (по вершине на угол треугольника, без индексации).
	ObjMeshData obj;
	std::wstring err;
	if (!LoadWavefrontObj(path, obj, err))
	{
		mMeshletLoadError = L"Lab 5: cannot load " + path + L": " + err;
		OutputDebugStringW((mMeshletLoadError + L"\n").c_str());
		return;
	}

	// 2) Склейка одинаковых вершин → индексированный меш; 3) разбиение на meshlets.
	MeshletMesh mesh;
	WeldVertices(obj, mesh);
	BuildMeshlets(mesh);

	const XMFLOAT3 mn = mesh.BoundsMin;
	const XMFLOAT3 mx = mesh.BoundsMax;
	mMeshletLocalBounds.Min = mn;
	mMeshletLocalBounds.Max = mx;

	DXGI_FORMAT rtFormats[GBuffer::kRtCount]{};
	for (UINT i = 0; i < GBuffer::kRtCount; ++i)
		rtFormats[i] = GBuffer::RtFormat(i);

	// 4) GPU-буферы + PSO. Внутри — ValidateMeshlets (проверка из ТЗ).
	mMeshletModel.Initialize(
		md3dDevice.Get(),
		mCommandList.Get(),
		rtFormats,
		GBuffer::kRtCount,
		DXGI_FORMAT_D32_FLOAT,
		std::move(mesh));

	const MeshletMesh& m = mMeshletModel.Mesh();
	wchar_t head[256];
	swprintf_s(head, L"Lab 5: %s — OBJ corners %u → welded verts %u, triangles %u\n",
		path.c_str(), m.SourceCornerCount, static_cast<UINT>(m.Vertices.size()),
		static_cast<UINT>(m.Indices.size() / 3u));
	OutputDebugStringW(head);
	OutputDebugStringW((FormatMeshletStats(mMeshletModel.Stats()) + L"\n").c_str());
	OutputDebugStringW((L"Lab 5: " + mMeshletModel.Status() + L"\n").c_str());

	PlaceMeshletModel();
}

void ObjTexturesDemoApp::PlaceMeshletModel()
{
	if (!mTerrain.Ready() || !mMeshletModel.Ready())
		return;

	const Aabb& lb = mMeshletLocalBounds;
	const float extX = lb.Max.x - lb.Min.x;
	const float extZ = lb.Max.z - lb.Min.z;
	mMeshletScale = kMeshletModelSize / (std::max)(extX, extZ);
	const float half = 0.5f * (std::max)(extX, extZ) * mMeshletScale;

	// Ищем ровное место рядом с площадкой Лаб. 4: перебор точек на кольце вокруг неё.
	const Aabb& tb = mTerrain.WorldBounds();
	float bestScore = 1e30f;
	XMFLOAT3 best = mRtAreaCenter;
	for (float dist : {1300.f, 1600.f, 2000.f})
	{
		for (int k = 0; k < 12; ++k)
		{
			const float a = k * XM_2PI / 12.f;
			const float cx = mRtAreaCenter.x + dist * std::cos(a);
			const float cz = mRtAreaCenter.z + dist * std::sin(a);
			if (cx - half < tb.Min.x + 100.f || cx + half > tb.Max.x - 100.f ||
				cz - half < tb.Min.z + 100.f || cz + half > tb.Max.z - 100.f)
				continue;
			float hMin = 1e30f, hMax = -1e30f;
			for (int j = -4; j <= 4; ++j)
				for (int i = -4; i <= 4; ++i)
				{
					const float h = mTerrain.HeightAtWorld(cx + i * half / 4.f, cz + j * half / 4.f);
					hMin = (std::min)(hMin, h);
					hMax = (std::max)(hMax, h);
				}
			const float score = (hMax - hMin) + dist * 0.02f; // ровнее и ближе — лучше
			if (score < bestScore)
			{
				bestScore = score;
				// Низ камня — чуть ниже земли под центром: не висит в воздухе, тень у основания.
				const float rockH = (mMeshletLocalBounds.Max.y - mMeshletLocalBounds.Min.y) * mMeshletScale;
				best = {cx, mTerrain.HeightAtWorld(cx, cz) - 0.12f * rockH, cz};
			}
		}
	}
	mMeshletModelPos = best;
	UpdateMeshletModelTransform();

	// Каскады теней строятся по границам сцены → добавляем туда камень.
	if (mShadowSceneBounds.IsValid())
		mShadowSceneBounds.Merge(mMeshletWorldBounds);
}

void ObjTexturesDemoApp::UpdateMeshletModelTransform()
{
	// Мир = (центр модели в 0) · масштаб · поворот Y · перенос на место.
	const Aabb& lb = mMeshletLocalBounds;
	const XMMATRIX toOrigin = XMMatrixTranslation(
		-0.5f * (lb.Min.x + lb.Max.x), -lb.Min.y, -0.5f * (lb.Min.z + lb.Max.z));
	const XMMATRIX world = toOrigin *
		XMMatrixScaling(mMeshletScale, mMeshletScale, mMeshletScale) *
		XMMatrixRotationY(mMeshletSpinAngle) *
		XMMatrixTranslation(mMeshletModelPos.x, mMeshletModelPos.y, mMeshletModelPos.z);
	mMeshletModel.SetWorld(world);

	// AABB в мире: 8 углов локального AABB (для отсечения всей модели по фрустуму).
	Aabb wb{};
	wb.Min = {1e30f, 1e30f, 1e30f};
	wb.Max = {-1e30f, -1e30f, -1e30f};
	for (int c = 0; c < 8; ++c)
	{
		const XMVECTOR p = XMVector3TransformCoord(
			XMVectorSet(c & 1 ? lb.Max.x : lb.Min.x, c & 2 ? lb.Max.y : lb.Min.y, c & 4 ? lb.Max.z : lb.Min.z, 1.f),
			world);
		XMFLOAT3 f{};
		XMStoreFloat3(&f, p);
		wb.Min = {(std::min)(wb.Min.x, f.x), (std::min)(wb.Min.y, f.y), (std::min)(wb.Min.z, f.z)};
		wb.Max = {(std::max)(wb.Max.x, f.x), (std::max)(wb.Max.y, f.y), (std::max)(wb.Max.z, f.z)};
	}
	mMeshletWorldBounds = wb;
}

void ObjTexturesDemoApp::UpdateMeshletModel(float dt)
{
	if (!mMeshletModel.Ready())
		return;
	if (mMeshletSpin)
		mMeshletSpinAngle += dt * 0.35f;
	UpdateMeshletModelTransform();
}

void ObjTexturesDemoApp::DrawMeshletModel(ID3D12GraphicsCommandList* cmd, CXMMATRIX view, CXMMATRIX proj)
{
	mMeshletDrawnThisFrame = false;
	if (!mMeshletModel.Ready() || !mMeshletEnabled)
		return;
	// Модель вне кадра не рисуем (на WARP это заметно экономит время в сцене Лаб. 4).
	if (!mFrustum.IntersectsAabb(mMeshletWorldBounds))
	{
		mMeshletModel.InvalidateTemporal();
		return;
	}
	mMeshletModel.DrawGBuffer(
		cmd,
		view,
		proj,
		mCameraPos,
		static_cast<MeshletModelRenderer::ViewMode>(mMeshletMode),
		mMeshletUseMeshPipeline,
		mMeshletSelected);
	mMeshletDrawnThisFrame = true;
}

void ObjTexturesDemoApp::MoveCameraToMeshletModel()
{
	if (!mMeshletModel.Ready())
		return;
	// Камень целиком в кадре: сверху-сбоку относительно солнца, чтобы видеть и
	// освещённую сторону, и тень на земле.
	const Aabb& b = mMeshletWorldBounds;
	const XMFLOAT3 target = {0.5f * (b.Min.x + b.Max.x), b.Min.y + 0.3f * (b.Max.y - b.Min.y), 0.5f * (b.Min.z + b.Max.z)};
	const float r = 0.5f * (std::max)({b.Max.x - b.Min.x, b.Max.y - b.Min.y, b.Max.z - b.Min.z});
	// Горизонтальное направление НА солнце, повернутое на 70° вокруг Y.
	float sx = -mDirLightW.x, sz = -mDirLightW.z;
	const float sl = std::sqrt(sx * sx + sz * sz);
	if (sl > 1e-4f) { sx /= sl; sz /= sl; } else { sx = 0.f; sz = -1.f; }
	const float a = XMConvertToRadians(70.f);
	const float dx = sx * std::cos(a) - sz * std::sin(a);
	const float dz = sx * std::sin(a) + sz * std::cos(a);
	const XMFLOAT3 eye = {target.x + dx * 2.4f * r, target.y + 1.4f * r, target.z + dz * 2.4f * r};
	LookAtFrom(eye, target);

	// В Лаб. 5 хватает каскадных теней; RT (если включён) — тяжёлый → CSM (G вернёт прежний режим).
	if (mShadowMode >= 2)
	{
		mShadowModeBeforeLab5 = mShadowMode;
		mShadowMode = 1;
	}
	mCaptionLab = 5;
}

void ObjTexturesDemoApp::LookAtFrom(const XMFLOAT3& eye, const XMFLOAT3& target)
{
	mCameraPos = eye;
	const XMVECTOR dir = XMVector3Normalize(
		XMVectorSet(target.x - eye.x, target.y - eye.y, target.z - eye.z, 0.f));
	XMFLOAT3 d{};
	XMStoreFloat3(&d, dir);
	mYaw = atan2f(d.x, d.z);
	mPitch = asinf((std::max)(-1.f, (std::min)(1.f, d.y)));
	mSkipNextMouseLook = true;
	mMeshletModel.InvalidateTemporal();
	mRenderer.Rt().InvalidateHistory();
}

void ObjTexturesDemoApp::FocusCameraOnSelectedMeshlet()
{
	const UINT count = mMeshletModel.MeshletCount();
	if (!count)
		return;
	const MeshletMesh& mesh = mMeshletModel.Mesh();
	const Meshlet& m = mesh.Meshlets[(std::min)(mMeshletSelected, count - 1u)];
	const XMMATRIX world = mMeshletModel.World();

	// Центр, размер и средняя нормаль блока в мире — из его вершин.
	XMVECTOR mn = XMVectorReplicate(1e30f), mx = XMVectorReplicate(-1e30f), nSum = XMVectorZero();
	for (UINT i = 0; i < m.VertCount; ++i)
	{
		const MeshletVertex& v = mesh.Vertices[mesh.UniqueVertexIndices[m.VertOffset + i]];
		const XMVECTOR p = XMVector3TransformCoord(XMLoadFloat3(&v.Pos), world);
		mn = XMVectorMin(mn, p);
		mx = XMVectorMax(mx, p);
		nSum += XMVector3TransformNormal(XMLoadFloat3(&v.Normal), world);
	}
	const XMVECTOR center = 0.5f * (mn + mx);
	const float radius = (std::max)(0.5f * XMVectorGetX(XMVector3Length(mx - mn)), 5.f);
	XMVECTOR n = XMVector3Normalize(nSum);
	if (XMVectorGetX(XMVector3LengthSq(nSum)) < 1e-6f)
		n = XMVectorSet(0.f, 1.f, 0.f, 0.f);
	// Камера — со стороны лицевой нормали блока, чуть сверху.
	const XMVECTOR eyeV = center + XMVector3Normalize(n + XMVectorSet(0.f, 0.35f, 0.f, 0.f)) * (radius * 2.6f + 25.f);

	XMFLOAT3 eye{}, target{};
	XMStoreFloat3(&eye, eyeV);
	XMStoreFloat3(&target, center);
	LookAtFrom(eye, target);
	mCaptionLab = 5;
}

bool ObjTexturesDemoApp::HandleMeshletKey(WPARAM key, bool firstPress)
{
	const UINT count = mMeshletModel.MeshletCount();
	const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
	const UINT step = shift ? 50u : 1u;

	// С автоповтором: выбор meshlet'а для режима «один meshlet».
	switch (key)
	{
	case VK_OEM_COMMA: // ,
		if (count)
			mMeshletSelected = (mMeshletSelected + count - (step % count)) % count;
		mCaptionLab = 5;
		return true;
	case VK_OEM_PERIOD: // .
		if (count)
			mMeshletSelected = (mMeshletSelected + step) % count;
		mCaptionLab = 5;
		return true;
	default:
		break;
	}

	if (!firstPress)
		return false;

	switch (key)
	{
	case 'M': // обычный вид → цвета meshlets → один meshlet
		mMeshletMode = (mMeshletMode + 1) % static_cast<int>(MeshletModelRenderer::ViewMode::Count);
		mCaptionLab = 5;
		return true;
	case 'U': // Mesh Pipeline ↔ обычный VS-конвейер (сравнение)
		mMeshletUseMeshPipeline = !mMeshletUseMeshPipeline;
		mCaptionLab = 5;
		return true;
	case 'I': // вращение модели (проверка реакции на преобразование объекта)
		mMeshletSpin = !mMeshletSpin;
		mCaptionLab = 5;
		return true;
	case 'H': // камера к модели Лаб. 5
		MoveCameraToMeshletModel();
		return true;
	case 'F': // камера к выбранному meshlet'у (и режим «один meshlet»)
		mMeshletMode = static_cast<int>(MeshletModelRenderer::ViewMode::SingleMeshlet);
		FocusCameraOnSelectedMeshlet();
		return true;
	case 'X': // скрыть/показать модель
		mMeshletEnabled = !mMeshletEnabled;
		mCaptionLab = 5;
		return true;
	default:
		return false;
	}
}

void ObjTexturesDemoApp::UpdateMeshletCaption()
{
	static const wchar_t* kModeNames[] = {L"normal", L"meshlet colors", L"single meshlet"};
	const MeshletStats& s = mMeshletModel.Stats();

	wchar_t sel[64] = L"";
	if (mMeshletMode == static_cast<int>(MeshletModelRenderer::ViewMode::SingleMeshlet) && mMeshletModel.MeshletCount())
	{
		const Meshlet& m = mMeshletModel.Mesh().Meshlets[(std::min)(mMeshletSelected, mMeshletModel.MeshletCount() - 1u)];
		swprintf_s(sel, L" #%u (%u v, %u t) (, .)", mMeshletSelected, m.VertCount, m.PrimCount);
	}

	const bool meshPipe = mMeshletUseMeshPipeline && mMeshletModel.MeshShadersSupported();
	wchar_t cap[512];
	swprintf_s(
		cap,
		L"Lab5 %s | %s (U) | view: %s%s (M) | tris %u, verts %u, meshlets %u, check %s | spin %s (I) | %s%s | %.0f FPS",
		mMeshletModel.Ready() ? L"Mesh Pipeline" : mMeshletLoadError.c_str(),
		meshPipe ? L"MS+PS, DispatchMesh" : L"VS+PS, DrawIndexed",
		kModeNames[mMeshletMode],
		sel,
		s.SourceTriangles,
		s.Vertices,
		s.MeshletCount,
		s.Ok ? L"OK" : L"FAILED",
		mMeshletSpin ? L"on" : L"off",
		mMeshletModel.Status().c_str(),
		mUsingWarp ? L" (WARP, CPU)" : L"",
		mDisplayFps);
	SetWindowText(mhMainWnd, cap);
}
