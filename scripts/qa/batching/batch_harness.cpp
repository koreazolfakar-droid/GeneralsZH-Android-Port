/*
** Draw-batching regression harness: drives the real d3d8gles backend (compiled for the host,
** see run.sh) through a scene built to hit every case batching must not change, and writes
** each presented frame as a PPM. run.sh renders the same scene with GX_BATCHING=0, 1 and 2
** and compares the frames; any pixel that differs is a regression.
**
** Covered: many identical lit+fogged units with interleaved geometry (regroup), material and
** texture changes inside a run, alpha test, a texture rewritten between two draws of the same
** batch, a dynamic vertex buffer rewritten (DISCARD) between draws, back-to-front alpha blending
** with mixed geometry, additive particles, stencil marking plus a 2D (XYZRHW) stencil-masked
** quad, render-to-texture then sampling it, a texture released mid-frame, a viewport change
** (minimap) and a moving camera.
**
** Usage: batch_harness <out_dir> [frames]
*/
#include <d3d8.h>
#include "d3d8gles.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern int g_hostWidth, g_hostHeight;
extern uint64_t g_hostTicksMs;
extern std::vector<uint8_t> g_lastFrame;
extern std::string g_prefPath;
extern std::mutex g_frameMutex;
extern std::atomic<uint64_t> g_framesSwapped;

#define CHECK(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) { fprintf(stderr, "FAILED %s -> 0x%x (line %d)\n", #x, (unsigned)hr_, __LINE__); exit(2); } } while (0)

static D3DMATRIX Identity()
{
	D3DMATRIX m;
	memset(&m, 0, sizeof(m));
	m._11 = m._22 = m._33 = m._44 = 1.0f;
	return m;
}

static D3DMATRIX Mul(const D3DMATRIX &a, const D3DMATRIX &b)
{
	D3DMATRIX r;
	for (int i = 0; i < 4; i++)
		for (int j = 0; j < 4; j++) {
			float s = 0;
			for (int k = 0; k < 4; k++) s += a.m[i][k] * b.m[k][j];
			r.m[i][j] = s;
		}
	return r;
}

static D3DMATRIX Translate(float x, float y, float z) { D3DMATRIX m = Identity(); m._41 = x; m._42 = y; m._43 = z; return m; }
static D3DMATRIX Scale(float s) { D3DMATRIX m = Identity(); m._11 = m._22 = m._33 = s; return m; }
static D3DMATRIX RotY(float a)
{
	D3DMATRIX m = Identity();
	m._11 = cosf(a); m._13 = -sinf(a); m._31 = sinf(a); m._33 = cosf(a);
	return m;
}

static D3DMATRIX PerspectiveLH(float fovY, float aspect, float zn, float zf)
{
	const float ys = 1.0f / tanf(fovY * 0.5f), xs = ys / aspect;
	D3DMATRIX m;
	memset(&m, 0, sizeof(m));
	m._11 = xs; m._22 = ys; m._33 = zf / (zf - zn); m._34 = 1.0f; m._43 = -zn * zf / (zf - zn);
	return m;
}

static D3DMATRIX LookAtLH(const float eye[3], const float at[3])
{
	float z[3] = { at[0] - eye[0], at[1] - eye[1], at[2] - eye[2] };
	float l = sqrtf(z[0] * z[0] + z[1] * z[1] + z[2] * z[2]);
	for (float &v : z) v /= l;
	const float up[3] = { 0, 1, 0 };
	float x[3] = { up[1] * z[2] - up[2] * z[1], up[2] * z[0] - up[0] * z[2], up[0] * z[1] - up[1] * z[0] };
	l = sqrtf(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
	for (float &v : x) v /= l;
	const float y[3] = { z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0] };
	D3DMATRIX m = Identity();
	m._11 = x[0]; m._21 = x[1]; m._31 = x[2];
	m._12 = y[0]; m._22 = y[1]; m._32 = y[2];
	m._13 = z[0]; m._23 = z[1]; m._33 = z[2];
	m._41 = -(x[0] * eye[0] + x[1] * eye[1] + x[2] * eye[2]);
	m._42 = -(y[0] * eye[0] + y[1] * eye[1] + y[2] * eye[2]);
	m._43 = -(z[0] * eye[0] + z[1] * eye[1] + z[2] * eye[2]);
	return m;
}

static DWORD F2DW(float f) { DWORD d; memcpy(&d, &f, 4); return d; }

struct Vtx { float x, y, z, nx, ny, nz, u, v; };
static const DWORD kFVF = D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX1;
struct Vtx2D { float x, y, z, rhw; DWORD color; float u, v; };
static const DWORD kFVF2D = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1;

// Static VB: cube at vertex 0 (24 verts / 36 indices from index 0), pyramid at vertex 24
// (16 verts / 18 indices from index 36). Pyramid indices are cube-relative +0 and drawn with
// SetIndices(ib, 24) so the two meshes differ by base vertex AND start index.
static void BuildMeshes(std::vector<Vtx> &v, std::vector<uint16_t> &idx)
{
	const float n[6][3] = { {0,0,-1}, {0,0,1}, {-1,0,0}, {1,0,0}, {0,1,0}, {0,-1,0} };
	for (int f = 0; f < 6; f++) {
		const float *N = n[f];
		float a[3], b[3];
		if (fabsf(N[1]) > 0.5f) { a[0] = 1; a[1] = 0; a[2] = 0; } else { a[0] = 0; a[1] = 1; a[2] = 0; }
		b[0] = N[1] * a[2] - N[2] * a[1]; b[1] = N[2] * a[0] - N[0] * a[2]; b[2] = N[0] * a[1] - N[1] * a[0];
		const uint16_t base = (uint16_t)v.size();
		const float c[4][2] = { {-1,-1}, {1,-1}, {1,1}, {-1,1} };
		for (int k = 0; k < 4; k++) {
			Vtx t;
			t.x = 0.5f * (N[0] + c[k][0] * a[0] + c[k][1] * b[0]);
			t.y = 0.5f * (N[1] + c[k][0] * a[1] + c[k][1] * b[1]);
			t.z = 0.5f * (N[2] + c[k][0] * a[2] + c[k][1] * b[2]);
			t.nx = N[0]; t.ny = N[1]; t.nz = N[2];
			t.u = (c[k][0] + 1) * 0.5f; t.v = (c[k][1] + 1) * 0.5f;
			v.push_back(t);
		}
		const uint16_t q[6] = { 0, 1, 2, 0, 2, 3 };
		for (uint16_t k : q) idx.push_back((uint16_t)(base + k));
	}
	// pyramid: 4 side faces (3 verts each) + base (4 verts) = 16
	const float apex[3] = { 0, 0.6f, 0 };
	const float bc[4][3] = { {-0.5f,-0.5f,-0.5f}, {0.5f,-0.5f,-0.5f}, {0.5f,-0.5f,0.5f}, {-0.5f,-0.5f,0.5f} };
	for (int s = 0; s < 4; s++) {
		const float *p0 = bc[s], *p1 = bc[(s + 1) & 3];
		const float e1[3] = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] };
		const float e2[3] = { apex[0] - p0[0], apex[1] - p0[1], apex[2] - p0[2] };
		float nn[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
		const float l = sqrtf(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
		const float *pts[3] = { p0, p1, apex };
		const float uv[3][2] = { {0,1}, {1,1}, {0.5f,0} };
		for (int k = 0; k < 3; k++)
			v.push_back({ pts[k][0], pts[k][1], pts[k][2], nn[0] / l, nn[1] / l, nn[2] / l, uv[k][0], uv[k][1] });
	}
	for (int k = 0; k < 4; k++)
		v.push_back({ bc[k][0], bc[k][1], bc[k][2], 0, -1, 0, (float)(k == 1 || k == 2), (float)(k >= 2) });
	for (uint16_t k = 0; k < 4; k++) {
		idx.push_back((uint16_t)(3 * k)); idx.push_back((uint16_t)(3 * k + 2)); idx.push_back((uint16_t)(3 * k + 1));
	}
	const uint16_t b0 = 12;
	const uint16_t bq[6] = { 0, 1, 2, 0, 2, 3 };
	for (uint16_t k : bq) idx.push_back((uint16_t)(b0 + k));
}

static IDirect3DTexture8 *MakeTexture(IDirect3DDevice8 *dev, int w, int h, int pattern)
{
	IDirect3DTexture8 *t = nullptr;
	CHECK(dev->CreateTexture(w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t));
	D3DLOCKED_RECT lr;
	CHECK(t->LockRect(0, &lr, nullptr, 0));
	for (int y = 0; y < h; y++) {
		uint32_t *row = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
		for (int x = 0; x < w; x++) {
			uint32_t c;
			switch (pattern) {
			case 0: c = ((x / 8 + y / 8) & 1) ? 0xFFE0E0E0u : 0xFF404080u; break;               // checker
			case 1: c = ((uint32_t)(x * 255 / (w - 1)) << 24) | 0x00FF8020u; break;               // alpha ramp
			case 2: c = 0xFF20C020u; break;                                                       // green
			case 3: c = 0xFFC02020u; break;                                                       // red
			case 4: { int dx = x - w / 2, dy = y - h / 2; uint32_t a = (uint32_t)std::max(0, 255 - (dx * dx + dy * dy) * 255 / (w * w / 4));
				c = (a << 24) | 0x00FFD080u; break; }                                             // soft particle
			default: c = 0xFFFFFFFFu; break;
			}
			row[x] = c;
		}
	}
	CHECK(t->UnlockRect(0));
	return t;
}

static void FillTexture(IDirect3DTexture8 *t, uint32_t color)
{
	D3DLOCKED_RECT lr;
	D3DSURFACE_DESC d;
	t->GetLevelDesc(0, &d);
	CHECK(t->LockRect(0, &lr, nullptr, 0));
	for (UINT y = 0; y < d.Height; y++) {
		uint32_t *row = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
		for (UINT x = 0; x < d.Width; x++) row[x] = color;
	}
	CHECK(t->UnlockRect(0));
}

int main(int argc, char **argv)
{
	if (argc < 2) { fprintf(stderr, "usage: %s <out_dir> [frames]\n", argv[0]); return 1; }
	const std::string outDir = argv[1];
	const int frames = argc > 2 ? atoi(argv[2]) : 6;
	g_prefPath = outDir + "/pref/";
	const int W = g_hostWidth, H = g_hostHeight;

	IDirect3D8 *d3d = Direct3DCreate8_GLES(D3D_SDK_VERSION);
	D3DPRESENT_PARAMETERS pp;
	memset(&pp, 0, sizeof(pp));
	pp.BackBufferWidth = W; pp.BackBufferHeight = H; pp.BackBufferFormat = D3DFMT_A8R8G8B8;
	pp.BackBufferCount = 1; pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.Windowed = TRUE;
	pp.EnableAutoDepthStencil = TRUE; pp.AutoDepthStencilFormat = D3DFMT_D24S8;
	IDirect3DDevice8 *dev = nullptr;
	CHECK(d3d->CreateDevice(0, D3DDEVTYPE_HAL, (HWND)0x1, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev));

	std::vector<Vtx> verts;
	std::vector<uint16_t> idx;
	BuildMeshes(verts, idx);
	IDirect3DVertexBuffer8 *vb = nullptr;
	IDirect3DIndexBuffer8 *ib = nullptr;
	CHECK(dev->CreateVertexBuffer((UINT)(verts.size() * sizeof(Vtx)), D3DUSAGE_WRITEONLY, kFVF, D3DPOOL_MANAGED, &vb));
	CHECK(dev->CreateIndexBuffer((UINT)(idx.size() * 2), D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED, &ib));
	BYTE *p = nullptr;
	CHECK(vb->Lock(0, 0, &p, 0)); memcpy(p, verts.data(), verts.size() * sizeof(Vtx)); CHECK(vb->Unlock());
	CHECK(ib->Lock(0, 0, &p, 0)); memcpy(p, idx.data(), idx.size() * 2); CHECK(ib->Unlock());

	// Dynamic VB: one quad (4 verts), rewritten with DISCARD mid-batch.
	IDirect3DVertexBuffer8 *dynVB = nullptr;
	IDirect3DIndexBuffer8 *quadIB = nullptr;
	CHECK(dev->CreateVertexBuffer(4 * sizeof(Vtx), D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, kFVF, D3DPOOL_DEFAULT, &dynVB));
	CHECK(dev->CreateIndexBuffer(12, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED, &quadIB));
	{ const uint16_t q[6] = { 0, 1, 2, 0, 2, 3 }; CHECK(quadIB->Lock(0, 0, &p, 0)); memcpy(p, q, 12); CHECK(quadIB->Unlock()); }
	// Static VB: the same quad, rewritten with a plain lock mid-batch (static buffers are the
	// ones batching holds draws from, so their uploads must wait for the held draws).
	IDirect3DVertexBuffer8 *staticQuadVB = nullptr;
	CHECK(dev->CreateVertexBuffer(4 * sizeof(Vtx), D3DUSAGE_WRITEONLY, kFVF, D3DPOOL_MANAGED, &staticQuadVB));
	auto writeStaticQuad = [&](IDirect3DVertexBuffer8 *target, float size, float v0) {
		const Vtx q[4] = { {-size,-size,0, 0,0,-1, 0,v0}, {size,-size,0, 0,0,-1, 1,v0}, {size,size,0, 0,0,-1, 1,v0 + 1}, {-size,size,0, 0,0,-1, 0,v0 + 1} };
		BYTE *d = nullptr;
		CHECK(target->Lock(0, 0, &d, 0)); memcpy(d, q, sizeof(q)); CHECK(target->Unlock());
	};
	auto writeQuad = [&](float size, float v0) {
		const Vtx q[4] = { {-size,-size,0, 0,0,-1, 0,v0}, {size,-size,0, 0,0,-1, 1,v0}, {size,size,0, 0,0,-1, 1,v0 + 1}, {-size,size,0, 0,0,-1, 0,v0 + 1} };
		BYTE *d = nullptr;
		CHECK(dynVB->Lock(0, 0, &d, D3DLOCK_DISCARD)); memcpy(d, q, sizeof(q)); CHECK(dynVB->Unlock());
	};

	IDirect3DTexture8 *texChecker = MakeTexture(dev, 64, 64, 0);
	IDirect3DTexture8 *texRamp = MakeTexture(dev, 64, 64, 1);
	IDirect3DTexture8 *texMut = MakeTexture(dev, 16, 16, 2);
	IDirect3DTexture8 *texRed = MakeTexture(dev, 16, 16, 3);
	IDirect3DTexture8 *texSoft = MakeTexture(dev, 32, 32, 4);
	IDirect3DTexture8 *rtTex = nullptr;
	CHECK(dev->CreateTexture(128, 128, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &rtTex));
	IDirect3DSurface8 *rtSurf = nullptr, *backBuf = nullptr, *depth = nullptr;
	CHECK(rtTex->GetSurfaceLevel(0, &rtSurf));
	CHECK(dev->GetRenderTarget(&backBuf));
	dev->GetDepthStencilSurface(&depth);

	auto setIdx = [&](bool pyramid) { dev->SetIndices(ib, pyramid ? 24 : 0); };
	auto drawMesh = [&](bool pyramid, const D3DMATRIX &world) {
		dev->SetTransform(D3DTS_WORLD, &world);
		setIdx(pyramid);
		if (pyramid) dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 16, 36, 6);
		else dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 24, 0, 12);
	};

	D3DMATERIAL8 mat;
	memset(&mat, 0, sizeof(mat));
	mat.Diffuse = { 1, 1, 1, 1 }; mat.Ambient = { 1, 1, 1, 1 };
	D3DMATERIAL8 matTint = mat;
	matTint.Diffuse = { 1.0f, 0.4f, 0.4f, 1 };
	D3DLIGHT8 light;
	memset(&light, 0, sizeof(light));
	light.Type = D3DLIGHT_DIRECTIONAL;
	light.Diffuse = { 0.9f, 0.9f, 0.85f, 1 };
	light.Direction = { -0.4f, -0.8f, 0.45f };

	for (int frame = 0; frame < frames; frame++) {
		g_hostTicksMs += 700; // perf lines every few frames
		CHECK(dev->BeginScene());
		dev->SetRenderTarget(backBuf, depth);
		D3DVIEWPORT8 vp = { 0, 0, (DWORD)W, (DWORD)H, 0.0f, 1.0f };
		dev->SetViewport(&vp);
		CHECK(dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0xFF303848u, 1.0f, 0));

		// Camera moves every frame.
		const float t = frame * 0.35f;
		const float eye[3] = { 14.0f * sinf(t), 9.0f + 2.0f * frame, -18.0f * cosf(t) - 4.0f };
		const float at[3] = { 0, 0, 2 };
		D3DMATRIX view = LookAtLH(eye, at), proj = PerspectiveLH(0.9f, (float)W / H, 0.5f, 200.0f);
		dev->SetTransform(D3DTS_VIEW, &view);
		dev->SetTransform(D3DTS_PROJECTION, &proj);
		dev->SetVertexShader(kFVF);
		dev->SetStreamSource(0, vb, sizeof(Vtx));

		dev->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
		dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
		dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
		dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_CW);
		dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
		dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
		dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
		dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
		dev->SetRenderState(D3DRS_LIGHTING, TRUE);
		dev->SetRenderState(D3DRS_AMBIENT, 0xFF404040u);
		dev->SetRenderState(D3DRS_FOGENABLE, TRUE);
		dev->SetRenderState(D3DRS_FOGVERTEXMODE, D3DFOG_LINEAR);
		dev->SetRenderState(D3DRS_FOGCOLOR, 0xFF303848u);
		dev->SetRenderState(D3DRS_FOGSTART, F2DW(20.0f));
		dev->SetRenderState(D3DRS_FOGEND, F2DW(60.0f));
		dev->SetLight(0, &light);
		dev->LightEnable(0, TRUE);
		dev->SetMaterial(&mat);
		dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
		dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
		dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
		dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
		dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
		dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
		dev->SetTextureStageState(0, D3DTSS_MINFILTER, D3DTEXF_LINEAR);
		dev->SetTextureStageState(0, D3DTSS_MAGFILTER, D3DTEXF_LINEAR);
		dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
		dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);

		// 1. The army: 24 x 12 opaque units, cube/pyramid interleaved (level 2 regroups),
		//    every 17th one in a tinted material (breaks the run).
		dev->SetTexture(0, texChecker);
		for (int z = 0; z < 12; z++)
			for (int x = 0; x < 24; x++) {
				const int i = z * 24 + x;
				if (i % 17 == 0) dev->SetMaterial(&matTint);
				drawMesh(((x + z) % 3) == 0, Mul(Mul(RotY(0.1f * i + t), Scale(0.8f)), Translate(-12.0f + x, 0.5f, -4.0f + z * 1.3f)));
				if (i % 17 == 0) dev->SetMaterial(&mat);
			}

		// 2. Vehicles with alpha test.
		dev->SetTexture(0, texRamp);
		dev->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
		dev->SetRenderState(D3DRS_ALPHAREF, 0x80);
		dev->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
		for (int i = 0; i < 40; i++)
			drawMesh(false, Mul(Scale(1.2f), Translate(-14.0f + (i % 20) * 1.5f, 0.6f, 13.0f + (i / 20) * 2.0f)));
		dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);

		// 3. A texture rewritten between draws of the same run: the first five must show green,
		//    the next five red-orange, exactly as without batching.
		FillTexture(texMut, 0xFF20C020u);
		dev->SetTexture(0, texMut);
		for (int i = 0; i < 5; i++) drawMesh(false, Translate(-6.0f + i * 1.2f, 0.5f, 18.0f));
		FillTexture(texMut, 0xFFE06020u);
		for (int i = 0; i < 5; i++) drawMesh(false, Translate(0.5f + i * 1.2f, 0.5f, 18.0f));

		// 4. A dynamic vertex buffer rewritten (DISCARD) between draws.
		dev->SetStreamSource(0, dynVB, sizeof(Vtx));
		dev->SetIndices(quadIB, 0);
		dev->SetTexture(0, texChecker);
		writeQuad(0.5f, 0.0f);
		for (int i = 0; i < 4; i++) { D3DMATRIX w = Translate(-10.0f + i * 1.3f, 2.5f, 20.0f); dev->SetTransform(D3DTS_WORLD, &w); dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 4, 0, 2); }
		writeQuad(0.25f, 0.5f);
		for (int i = 0; i < 4; i++) { D3DMATRIX w = Translate(-4.0f + i * 1.3f, 2.5f, 20.0f); dev->SetTransform(D3DTS_WORLD, &w); dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 4, 0, 2); }

		// 4b. The same with a static vertex buffer and a plain lock: the first four quads must
		//     keep the large shape, the next four the small one.
		dev->SetStreamSource(0, staticQuadVB, sizeof(Vtx));
		writeStaticQuad(staticQuadVB, 0.5f, 0.0f);
		for (int i = 0; i < 4; i++) { D3DMATRIX w = Translate(-10.0f + i * 1.3f, 4.0f, 20.0f); dev->SetTransform(D3DTS_WORLD, &w); dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 4, 0, 2); }
		writeStaticQuad(staticQuadVB, 0.25f, 0.5f);
		for (int i = 0; i < 4; i++) { D3DMATRIX w = Translate(-4.0f + i * 1.3f, 4.0f, 20.0f); dev->SetTransform(D3DTS_WORLD, &w); dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 4, 0, 2); }

		// 4c. A static vertex buffer released right after being drawn with.
		{
			IDirect3DVertexBuffer8 *tempVB = nullptr;
			CHECK(dev->CreateVertexBuffer(4 * sizeof(Vtx), D3DUSAGE_WRITEONLY, kFVF, D3DPOOL_MANAGED, &tempVB));
			writeStaticQuad(tempVB, 0.4f, 0.25f);
			dev->SetStreamSource(0, tempVB, sizeof(Vtx));
			for (int i = 0; i < 4; i++) { D3DMATRIX w = Translate(2.0f + i * 1.3f, 4.0f, 20.0f); dev->SetTransform(D3DTS_WORLD, &w); dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 4, 0, 2); }
			dev->SetStreamSource(0, nullptr, 0);
			tempVB->Release();
		}
		dev->SetStreamSource(0, vb, sizeof(Vtx));

		// 5. A texture released mid-frame after being drawn with.
		{
			IDirect3DTexture8 *temp = MakeTexture(dev, 8, 8, 3);
			dev->SetTexture(0, temp);
			for (int i = 0; i < 4; i++) drawMesh(true, Translate(6.0f + i * 1.2f, 0.5f, 20.0f));
			dev->SetTexture(0, nullptr);
			temp->Release();
		}

		// 6. Render to texture, then sample it.
		dev->SetRenderTarget(rtSurf, nullptr);
		D3DVIEWPORT8 rvp = { 0, 0, 128, 128, 0.0f, 1.0f };
		dev->SetViewport(&rvp);
		dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF102040u, 1.0f, 0);
		dev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
		dev->SetTexture(0, texChecker);
		for (int i = 0; i < 10; i++)
			drawMesh(i & 1, Mul(Scale(1.5f), Translate(-4.0f + i, 0.0f, 3.0f)));
		dev->SetRenderTarget(backBuf, depth);
		dev->SetViewport(&vp);
		dev->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
		dev->SetTexture(0, rtTex);
		for (int i = 0; i < 3; i++) drawMesh(false, Mul(Scale(2.0f), Translate(10.0f + i * 2.5f, 1.0f, 8.0f)));

		// 7. Stencil marking (colour writes off), then a 2D quad masked to the marked area.
		dev->SetRenderState(D3DRS_STENCILENABLE, TRUE);
		dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
		dev->SetRenderState(D3DRS_STENCILREF, 1);
		dev->SetRenderState(D3DRS_STENCILMASK, 0xFFFFFFFFu);
		dev->SetRenderState(D3DRS_STENCILWRITEMASK, 0xFFFFFFFFu);
		dev->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
		dev->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
		dev->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
		dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
		dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
		for (int i = 0; i < 8; i++) drawMesh(false, Mul(Scale(1.6f), Translate(-8.0f + i * 2.0f, 0.2f, 6.0f)));
		dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);

		// 8. Back-to-front alpha-blended mixed geometry (order must survive), then additive particles.
		dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
		dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
		dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
		dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
		dev->SetTexture(0, texRamp);
		for (int i = 0; i < 30; i++)
			drawMesh(i % 2 == 1, Mul(Scale(2.2f), Translate(-6.0f + i * 0.4f, 1.5f, 10.0f - i * 0.25f)));
		dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
		dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
		dev->SetRenderState(D3DRS_LIGHTING, FALSE);
		dev->SetTexture(0, texSoft);
		for (int i = 0; i < 60; i++)
			drawMesh(false, Mul(Scale(0.6f), Translate(-9.0f + (i % 15) * 1.2f, 3.0f + (i / 15) * 0.7f, 2.0f + (i % 7) * 0.3f)));
		dev->SetRenderState(D3DRS_LIGHTING, TRUE);
		dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);

		// 9. 2D: a stencil-masked darkening quad and an overlay quad (XYZRHW, user pointer).
		dev->SetRenderState(D3DRS_STENCILENABLE, TRUE);
		dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_EQUAL);
		dev->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_KEEP);
		dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
		dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
		dev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
		dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
		dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
		dev->SetRenderState(D3DRS_LIGHTING, FALSE);
		dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
		dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
		dev->SetTexture(0, nullptr);
		dev->SetVertexShader(kFVF2D);
		const Vtx2D full[4] = { {0,0,0,1,0x80000000u,0,0}, {(float)W,0,0,1,0x80000000u,1,0}, {(float)W,(float)H,0,1,0x80000000u,1,1}, {0,(float)H,0,1,0x80000000u,0,1} };
		dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, full, sizeof(Vtx2D));
		dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
		dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
		dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
		dev->SetTexture(0, texChecker);
		const Vtx2D ov[4] = { {10,10,0,1,0xC0FFFFFFu,0,0}, {90,10,0,1,0xC0FFFFFFu,1,0}, {90,60,0,1,0xC0FFFFFFu,1,1}, {10,60,0,1,0xC0FFFFFFu,0,1} };
		dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, ov, sizeof(Vtx2D));
		dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);

		// 10. Minimap: same units again through a small viewport (viewport change closes runs).
		dev->SetVertexShader(kFVF);
		dev->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
		dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_CW);
		dev->SetRenderState(D3DRS_LIGHTING, TRUE);
		dev->Clear(0, nullptr, 0, 0, 1.0f, 0);
		D3DVIEWPORT8 mvp = { (DWORD)W - 170, 10, 160, 120, 0.0f, 1.0f };
		dev->SetViewport(&mvp);
		dev->SetTexture(0, texRed);
		for (int i = 0; i < 48; i++) drawMesh(i % 4 == 0, Translate(-12.0f + (i % 24), 0.5f, -4.0f + (i / 24) * 3.0f));
		dev->SetViewport(&vp);

		CHECK(dev->EndScene());
		CHECK(dev->Present(nullptr, nullptr, nullptr, nullptr));
		// With d3d8gles' render thread the swap (and the capture in it) runs later: wait for it.
		for (int waited = 0; g_framesSwapped.load() < (uint64_t)frame + 1; waited++) {
			if (waited > 20000) { fprintf(stderr, "frame %d was never presented\n", frame); return 4; }
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		std::lock_guard<std::mutex> frameLock(g_frameMutex);

		char path[512];
		snprintf(path, sizeof(path), "%s/frame%02d.ppm", outDir.c_str(), frame);
		FILE *f = fopen(path, "wb");
		if (!f) { fprintf(stderr, "cannot write %s\n", path); return 3; }
		fprintf(f, "P6\n%d %d\n255\n", W, H);
		for (int y = H - 1; y >= 0; y--)
			for (int x = 0; x < W; x++) fwrite(&g_lastFrame[((size_t)y * W + x) * 4], 1, 3, f);
		fclose(f);
	}
	fprintf(stderr, "harness: %d frames written to %s\n", frames, outDir.c_str());
	return 0;
}
