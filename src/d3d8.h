#pragma once
// Minimal Direct3D 8 access for drawing on top of the game: the toolchain has
// no d3d8.h, so the device's COM vtable is called by index. Indices are from
// d3d8.h and match the game's own calls (e.g. SetRenderState = +0xC8).
#include "common.h"
#include <d3d8types.h>

DataPointer(void*, Direct3D_Device, 0x03D128B0);

template <typename R, typename... A>
inline R VCall(void* obj, int idx, A... a)
{
	using Fn = R(__stdcall*)(void*, A...);
	return (*reinterpret_cast<Fn**>(obj))[idx](obj, a...);
}
namespace dev
{
	enum
	{
		CreateTexture = 20, SetTransform = 37, GetTransform = 38, SetViewport = 40, GetViewport = 41,
		SetRenderState = 50, GetRenderState = 51, GetTexture = 60, SetTexture = 61,
		GetTextureStageState = 62, SetTextureStageState = 63, DrawPrimitiveUP = 72,
		SetVertexShader = 76, GetVertexShader = 77,
	};
}
inline void ReleaseCom(void* p) { if (p) VCall<ULONG>(p, 2); }


// Saves every device state the mod's draws touch, so the game's own renderer
// (and Ninja's state caches) never see a difference.
struct SavedState
{
	static constexpr D3DRENDERSTATETYPE rs[] = {
		D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ZFUNC, D3DRS_CULLMODE, D3DRS_LIGHTING, D3DRS_ALPHABLENDENABLE,
		D3DRS_ALPHATESTENABLE, D3DRS_ALPHAREF, D3DRS_ALPHAFUNC, D3DRS_FOGENABLE, D3DRS_SPECULARENABLE, D3DRS_FILLMODE, D3DRS_SRCBLEND, D3DRS_DESTBLEND,
	};
	static constexpr D3DTEXTURESTAGESTATETYPE ts[] = {
		D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP, D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2,
		D3DTSS_ADDRESSU, D3DTSS_ADDRESSV, D3DTSS_MAGFILTER, D3DTSS_MINFILTER, D3DTSS_MIPFILTER, D3DTSS_TEXCOORDINDEX,
		D3DTSS_TEXTURETRANSFORMFLAGS,
	};
	DWORD rsv[sizeof(rs) / sizeof(rs[0])], tsv[sizeof(ts) / sizeof(ts[0])], ts1Color, ts1Alpha, shader;
	D3DMATRIX world, view, proj;
	D3DVIEWPORT8 vp;
	void* tex0 = nullptr;

	void Save(void* d)
	{
		for (size_t i = 0; i < sizeof(rs) / sizeof(rs[0]); i++) VCall<HRESULT>(d, dev::GetRenderState, rs[i], &rsv[i]);
		for (size_t i = 0; i < sizeof(ts) / sizeof(ts[0]); i++) VCall<HRESULT>(d, dev::GetTextureStageState, (DWORD)0, ts[i], &tsv[i]);
		VCall<HRESULT>(d, dev::GetTextureStageState, (DWORD)1, D3DTSS_COLOROP, &ts1Color);
		VCall<HRESULT>(d, dev::GetTextureStageState, (DWORD)1, D3DTSS_ALPHAOP, &ts1Alpha);
		VCall<HRESULT>(d, dev::GetVertexShader, &shader);
		VCall<HRESULT>(d, dev::GetTransform, D3DTS_WORLD, &world);
		VCall<HRESULT>(d, dev::GetTransform, D3DTS_VIEW, &view);
		VCall<HRESULT>(d, dev::GetTransform, D3DTS_PROJECTION, &proj);
		VCall<HRESULT>(d, dev::GetViewport, &vp);
		VCall<HRESULT>(d, dev::GetTexture, (DWORD)0, &tex0); // AddRefs
	}
	void Restore(void* d)
	{
		for (size_t i = 0; i < sizeof(rs) / sizeof(rs[0]); i++) VCall<HRESULT>(d, dev::SetRenderState, rs[i], rsv[i]);
		for (size_t i = 0; i < sizeof(ts) / sizeof(ts[0]); i++) VCall<HRESULT>(d, dev::SetTextureStageState, (DWORD)0, ts[i], tsv[i]);
		VCall<HRESULT>(d, dev::SetTextureStageState, (DWORD)1, D3DTSS_COLOROP, ts1Color);
		VCall<HRESULT>(d, dev::SetTextureStageState, (DWORD)1, D3DTSS_ALPHAOP, ts1Alpha);
		VCall<HRESULT>(d, dev::SetVertexShader, shader);
		VCall<HRESULT>(d, dev::SetTransform, D3DTS_WORLD, &world);
		VCall<HRESULT>(d, dev::SetTransform, D3DTS_VIEW, &view);
		VCall<HRESULT>(d, dev::SetTransform, D3DTS_PROJECTION, &proj);
		VCall<HRESULT>(d, dev::SetViewport, &vp);
		VCall<HRESULT>(d, dev::SetTexture, (DWORD)0, tex0);
		ReleaseCom(tex0);
		tex0 = nullptr;
	}
};

