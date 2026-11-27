#pragma once

#include <DirectXMath.h>
#include <cstdint>

// Matches content/shaders/taa.hlsl cbuffer TaaCB (b0).
struct TemporalAAConstants
{
	DirectX::XMFLOAT4X4 PrevViewProj = {};
	DirectX::XMFLOAT4X4 CurrViewProj = {};
	DirectX::XMFLOAT4 InvScreen_Blend_Reset = {1.f, 1.f, 0.1f, 1.f};
	DirectX::XMFLOAT4 Jitter_Debug_Scale = {0.f, 0.f, 0.f, 25.f};
};
static_assert(sizeof(TemporalAAConstants) == 160u, "TemporalAAConstants size");
