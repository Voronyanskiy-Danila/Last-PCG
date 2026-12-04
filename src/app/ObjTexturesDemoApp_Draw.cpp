// =============================================================================
// ObjTexturesDemoApp_Draw.cpp — кадр: G-buffer → lighting → TAA → backbuffer
// =============================================================================

#include "ObjTexturesDemoApp.h"

#include "../rendering/GBuffer.h"
#include "../rendering/ShadowStructures.h"

#include <DirectXColors.h>
#include <cmath>

void ObjTexturesDemoApp::Draw(const FrameTimer& gt)
{
	(void)gt;
	StartDeferredFrameRecording();
	RunShadowPass();
	BindAndClearGBuffer();
	ID3D12DescriptorHeap* heaps[] = {mSrvHeap.Get()};
	mCommandList->SetDescriptorHeaps(static_cast<UINT>(_countof(heaps)), heaps);
	RunDeferredGeometryPass();
	// Lab 4: G-buffer → SRV, затем compute RT теней (TLAS + трассировка + шумодав).
	mRenderer.TransitionGbufferToPixelShader(mCommandList.Get());
	RunRtShadowPass();
	RunDeferredLightingPass();

	const bool post =
		mRenderer.PostVignetteEnabled() ||
		mRenderer.PostChromaticEnabled() ||
		mRenderer.PostGrayscaleEnabled();

	D3D12_RESOURCE_STATES backState = D3D12_RESOURCE_STATE_PRESENT;

	const XMMATRIX view = XMLoadFloat4x4(&mView);
	// TAA matrices must match the projection used in the geometry pass (jitter on when accum).
	const XMMATRIX projTaa = mRenderer.TaaAccumulate()
		? XMLoadFloat4x4(&mProjJittered)
		: XMLoadFloat4x4(&mProj);
	const XMMATRIX currVp = view * projTaa;
	const XMMATRIX prevVp = XMLoadFloat4x4(&mPrevViewProj);

	mCommandList->SetDescriptorHeaps(1u, heaps);
	mRenderer.RunTemporalAA(
		mCommandList.Get(),
		CurrentBackBuffer(),
		backState,
		CurrentBackBufferView(),
		mSrvHeap.Get(),
		mDeferredSrvHeapBase,
		mCbvSrvUavDescriptorSize,
		mScreenViewport,
		mScissorRect,
		prevVp,
		currVp,
		mTaaJitterNDC,
		!post);

	if (post)
	{
		mCommandList->SetDescriptorHeaps(1u, heaps);
		mRenderer.RunPostProcess(
			mCommandList.Get(),
			CurrentBackBuffer(),
			backState,
			mSrvHeap.Get(),
			mDeferredSrvHeapBase,
			mCbvSrvUavDescriptorSize,
			CurrentBackBufferView(),
			mScreenViewport,
			mScissorRect);
	}

	XMStoreFloat4x4(&mPrevViewProj, currVp);
	++mTaaFrameIndex;

	UpdateWindowCaption();
	SubmitCommandListPresentAndFlush();
}

void ObjTexturesDemoApp::StartDeferredFrameRecording()
{
	ThrowIfFailed(mDirectCmdListAlloc->Reset());
	ThrowIfFailed(mCommandList->Reset(mDirectCmdListAlloc.Get(), nullptr));

	ID3D12GraphicsCommandList* const cmd = mCommandList.Get();
	cmd->RSSetViewports(1, &mScreenViewport);
	cmd->RSSetScissorRects(1, &mScissorRect);

	ID3D12DescriptorHeap* heaps[] = {mSrvHeap.Get()};
	cmd->SetDescriptorHeaps(static_cast<UINT>(_countof(heaps)), heaps);
}

void ObjTexturesDemoApp::BindAndClearGBuffer()
{
	ID3D12GraphicsCommandList* const cmd = mCommandList.Get();
	cmd->RSSetViewports(1, &mScreenViewport);
	cmd->RSSetScissorRects(1, &mScissorRect);

	mRenderer.TransitionGbufferToRenderTarget(cmd);

	GBuffer* const gb = mRenderer.GetGBuffer();
	const D3D12_CPU_DESCRIPTOR_HANDLE dsvGb = gb->DsvCpu();
	D3D12_CPU_DESCRIPTOR_HANDLE rtvMrt[GBuffer::kRtCount]{};
	for (UINT i = 0u; i < GBuffer::kRtCount; ++i)
		rtvMrt[i] = gb->RtvCpu(i);

	cmd->OMSetRenderTargets(GBuffer::kRtCount, rtvMrt, false, &dsvGb);

	static const float kClearRt[4] = {0.f, 0.f, 0.f, 0.f};
	for (UINT i = 0u; i < GBuffer::kRtCount; ++i)
		cmd->ClearRenderTargetView(rtvMrt[i], kClearRt, 0, nullptr);

	cmd->ClearDepthStencilView(dsvGb, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0u, 0, nullptr);
}

void ObjTexturesDemoApp::RunShadowPass()
{
	ID3D12GraphicsCommandList* const cmd = mCommandList.Get();

	const XMMATRIX view = XMLoadFloat4x4(&mView);
	const XMMATRIX proj = XMLoadFloat4x4(&mProj);

	XMFLOAT3 camForward{};
	XMStoreFloat3(&camForward, CameraForwardNormalized());

	const Aabb& shadowBounds =
		mShadowSceneBounds.IsValid() ? mShadowSceneBounds : mSponzaWorldBounds;
	mRenderer.UpdateShadowCascades(
		view,
		proj,
		mDirLightW,
		mCameraPos,
		camForward,
		shadowBounds,
		kCameraNearZ,
		kShadowCascadeFarZ,
		kCameraFovYRad,
		AspectRatio());

	const UINT shadowDrawsNeeded = CountShadowDrawCalls();
	mShadowDrawCallsNeeded = shadowDrawsNeeded;
	mShadowDrawOverflow = shadowDrawsNeeded > kMaxShadowDrawCalls;
	mShadowDrawSlotsUsed = 0u;

	if (mShadowDrawOverflow)
	{
		for (UINT cascade = 0u; cascade < kShadowCascadeCount; ++cascade)
			mRenderer.BeginShadowPass(cmd, cascade);
		mRenderer.EndShadowPass(cmd);
		cmd->RSSetViewports(1, &mScreenViewport);
		cmd->RSSetScissorRects(1, &mScissorRect);
		return;
	}

	const ShadowLightingConstants& shadowLit = mRenderer.Shadows().GetLightingConstants();
	const UINT srvIncr = mCbvSrvUavDescriptorSize;
	ID3D12DescriptorHeap* shadowHeaps[] = {mSrvHeap.Get()};
	UINT shadowCbSlot = 0u;

	for (UINT cascade = 0u; cascade < kShadowCascadeCount; ++cascade)
	{
		mRenderer.BeginShadowPass(cmd, cascade);
		cmd->SetDescriptorHeaps(1u, shadowHeaps);

		if (mTerrain.ShadowReady())
		{
			const XMMATRIX lightViewProj =
				XMMatrixTranspose(XMLoadFloat4x4(&shadowLit.LightViewProj[cascade]));
			mTerrain.DrawShadow(
				cmd,
				lightViewProj,
				mSrvHeap.Get(),
				mTerrainHeightSrvIndex,
				srvIncr,
				cascade);
		}

		if (mTaaDemoCube.Ready())
		{
			const XMMATRIX lightViewProj =
				XMMatrixTranspose(XMLoadFloat4x4(&shadowLit.LightViewProj[cascade]));
			mTaaDemoCube.DrawShadow(cmd, lightViewProj, cascade);
		}

		if (mRtBoxes.Ready())
		{
			const XMMATRIX lightViewProj =
				XMMatrixTranspose(XMLoadFloat4x4(&shadowLit.LightViewProj[cascade]));
			mRtBoxes.DrawShadow(cmd, lightViewProj, cascade);
		}

		// Lab 5: камень отбрасывает каскадную тень (Mesh Shader, только глубина).
		if (mMeshletModel.Ready() && mMeshletEnabled)
		{
			const XMMATRIX lightViewProj =
				XMMatrixTranspose(XMLoadFloat4x4(&shadowLit.LightViewProj[cascade]));
			mMeshletModel.DrawShadow(cmd, lightViewProj, cascade);
		}
	}

	mShadowDrawSlotsUsed = shadowCbSlot;

	mRenderer.EndShadowPass(cmd);

	cmd->RSSetViewports(1, &mScreenViewport);
	cmd->RSSetScissorRects(1, &mScissorRect);
}

void ObjTexturesDemoApp::RunDeferredGeometryPass()
{
	ID3D12GraphicsCommandList* const cmd = mCommandList.Get();
	const UINT srvIncr = mCbvSrvUavDescriptorSize;
	const XMMATRIX view = XMLoadFloat4x4(&mView);
	const XMMATRIX proj = XMLoadFloat4x4(&mProjJittered);
	mGeometryDrawOverflow = false;

	if (mTerrain.Ready())
	{
		mTerrain.DrawGBuffer(
			cmd,
			view,
			proj,
			mCameraPos,
			mSrvHeap.Get(),
			mTerrainHeightSrvIndex,
			srvIncr);
	}

	if (mTaaDemoCube.Ready())
	{
		mTaaDemoCube.DrawGBuffer(cmd, view, proj, mCameraPos);
		mTaaDemoCube.EndFrame(view, proj);
	}

	if (mRtBoxes.Ready())
	{
		mRtBoxes.DrawGBuffer(cmd, view, proj, mCameraPos);
		mRtBoxes.EndFrame(view, proj);
	}

	// Lab 5: тяжёлая модель через Mesh Pipeline (DispatchMesh) в тот же G-buffer.
	DrawMeshletModel(cmd, view, proj);
}

void ObjTexturesDemoApp::RunDeferredLightingPass()
{
	ID3D12GraphicsCommandList* const cmd = mCommandList.Get();

	mRenderer.TransitionGbufferToPixelShader(cmd);

	const bool useSceneRt = mRenderer.UsesSceneColorTarget();
	D3D12_CPU_DESCRIPTOR_HANDLE litRtv = CurrentBackBufferView();
	if (useSceneRt)
	{
		litRtv = mRenderer.SceneColorRtv();
	}
	else
	{
		CD3DX12_RESOURCE_BARRIER toRt = CD3DX12_RESOURCE_BARRIER::Transition(
			CurrentBackBuffer(),
			D3D12_RESOURCE_STATE_PRESENT,
			D3D12_RESOURCE_STATE_RENDER_TARGET);
		cmd->ResourceBarrier(1u, &toRt);
	}

	cmd->OMSetRenderTargets(1u, &litRtv, false, nullptr);
	cmd->ClearRenderTargetView(litRtv, Colors::Black, 0, nullptr);

	{
		XMVECTOR fwd, right, up;
		CameraOrthonormalBasis(fwd, right, up);
		XMFLOAT3 camRight{}, camUp{}, camFwd{};
		XMStoreFloat3(&camRight, right);
		XMStoreFloat3(&camUp, up);
		XMStoreFloat3(&camFwd, fwd);
		const float tanHalfFovY = tanf(0.5f * kCameraFovYRad);

		mRenderer.UpdateLightingFrameConstants(
			md3dDevice.Get(),
			mCameraPos,
			mDirLightW,
			XMFLOAT3(1.f, 0.98f, 0.92f),
			kDirLightIntensity,
			camRight,
			camUp,
			camFwd,
			tanHalfFovY,
			AspectRatio(),
			mAtmEnabled ? 1.f : 0.f,
			mAtmRayleigh,
			mAtmMie,
			mAtmMieG,
			mAtmAerial ? 1.f : 0.f);
	}

	mRenderer.SetLightingPipeline(cmd);
	ID3D12DescriptorHeap* heaps[] = {mSrvHeap.Get()};
	cmd->SetDescriptorHeaps(1u, heaps);
	cmd->SetGraphicsRootConstantBufferView(0u, mRenderer.LightingCb().Resource()->GetGPUVirtualAddress());
	cmd->SetGraphicsRootConstantBufferView(
		1u,
		mRenderer.ShadowLightingCb().Resource()->GetGPUVirtualAddress());

	const UINT srvIncr = mCbvSrvUavDescriptorSize;
	const CD3DX12_GPU_DESCRIPTOR_HANDLE lightSrv =
		mRenderer.LightingSrvGpuStart(mSrvHeap.Get(), mDeferredSrvHeapBase, srvIncr);
	cmd->SetGraphicsRootDescriptorTable(2u, lightSrv);
	UploadRtLightingConstants();
	mRenderer.BindRtLighting(cmd);

	cmd->IASetVertexBuffers(0u, 0u, nullptr);
	cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	cmd->DrawInstanced(3u, 1u, 0u, 0u);
}

void ObjTexturesDemoApp::SubmitCommandListPresentAndFlush()
{
	CD3DX12_RESOURCE_BARRIER toPresent = CD3DX12_RESOURCE_BARRIER::Transition(
		CurrentBackBuffer(),
		D3D12_RESOURCE_STATE_RENDER_TARGET,
		D3D12_RESOURCE_STATE_PRESENT);
	mCommandList->ResourceBarrier(1u, &toPresent);

	ThrowIfFailed(mCommandList->Close());

	ID3D12CommandList* cmdsLists[] = {mCommandList.Get()};
	mCommandQueue->ExecuteCommandLists(_countof(cmdsLists), cmdsLists);
	CaptureBackBufferIfRequested();

	ThrowIfFailed(mSwapChain->Present(0, 0));
	mCurrBackBuffer = (mCurrBackBuffer + 1) % SwapChainBufferCount;

	FlushCommandQueue();
}