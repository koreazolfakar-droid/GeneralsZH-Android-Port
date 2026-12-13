// GeneralsX @perf Android port 13/12/2026 ETC2 / EAC block encoder for the GLES backend.
//
// Why: most Android GPUs have no S3TC, so every DXT texture (terrain, units, buildings, and
// nearly everything an HD mod ships) is decoded on the CPU into RGBA8: 32 bits per texel
// where the asset had 4 (DXT1) or 8 (DXT3/5). On a phone, GPU memory *is* system memory, so
// that is 4-8x the RAM -- the reason big mods get the app killed -- and 4-8x the memory
// bandwidth every time a unit is drawn, which is the resource a mobile GPU runs out of first.
// ETC2 is part of core OpenGL ES 3.0: every device this backend can run on samples it in
// hardware, at the same 4/8 bits per texel as the DXT original.
//
// What: a self-contained encoder (no third-party code, no allocation, no globals) for
//   - ETC2 RGB  (GL_COMPRESSED_RGB8_ETC2,          8 bytes per 4x4 block), and
//   - ETC2 RGBA (GL_COMPRESSED_RGBA8_ETC2_EAC,    16 bytes per 4x4 block: EAC alpha + RGB).
// The RGB half writes ETC2's planar mode (smooth gradients) and the ETC1-compatible individual
// and differential modes; differential blocks are always kept inside the 5-bit range, since an
// overflow there would select ETC2's T/H/planar modes instead. For each block it tries the
// plane, both orientations (2x4 / 4x2), both modes and all 8 intensity tables, and keeps the
// lowest squared error. EAC alpha tries all 16 tables and a small window of multipliers per block.
//
// Correctness is checked on the host against an independent decoder; see
// scripts/qa/etc2/ (test_etc2.cpp + check_etc2.py).

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace gx_etc2 {

static const int kEtcModifiers[8][2] = {
	{ 2, 8 }, { 5, 17 }, { 9, 29 }, { 13, 42 }, { 18, 60 }, { 24, 80 }, { 33, 106 }, { 47, 183 },
};

static const int kEacModifiers[16][8] = {
	{ -3, -6, -9, -15, 2, 5, 8, 14 },
	{ -3, -7, -10, -13, 2, 6, 9, 12 },
	{ -2, -5, -8, -13, 1, 4, 7, 12 },
	{ -2, -4, -6, -13, 1, 3, 5, 12 },
	{ -3, -6, -8, -12, 2, 5, 7, 11 },
	{ -3, -7, -9, -11, 2, 6, 8, 10 },
	{ -4, -7, -8, -11, 3, 6, 7, 10 },
	{ -3, -5, -8, -11, 2, 4, 7, 10 },
	{ -2, -6, -8, -10, 1, 5, 7, 9 },
	{ -2, -5, -8, -10, 1, 4, 7, 9 },
	{ -2, -4, -8, -10, 1, 3, 7, 9 },
	{ -2, -5, -7, -10, 1, 4, 6, 9 },
	{ -3, -4, -7, -10, 2, 3, 6, 9 },
	{ -1, -2, -3, -10, 0, 1, 2, 9 },
	{ -4, -6, -8, -9, 3, 5, 7, 8 },
	{ -3, -5, -7, -9, 2, 4, 6, 8 },
};

static inline int Clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

// Pixel (x, y) of a block, column-major as ETC orders its index bits.
static inline int PixelBit(int x, int y) { return x * 4 + y; }

struct SubblockFit
{
	uint32_t error;
	int table;
	uint8_t indices[8]; // 2-bit ETC index per pixel of the subblock, in subblock pixel order
};

// Best table + per-pixel modifiers for 8 pixels against one expanded base color.
static inline SubblockFit FitSubblock(const uint8_t *px[8], int br, int bg, int bb)
{
	SubblockFit best;
	best.error = 0xFFFFFFFFu;
	best.table = 0;
	for (int t = 0; t < 8; ++t)
	{
		const int a = kEtcModifiers[t][0], b = kEtcModifiers[t][1];
		// Index encoding: 0 = +a, 1 = +b, 2 = -a, 3 = -b.
		const int mods[4] = { a, b, -a, -b };
		uint32_t err = 0;
		uint8_t idx[8];
		for (int i = 0; i < 8 && err < best.error; ++i)
		{
			const int pr = px[i][0], pg = px[i][1], pb = px[i][2];
			uint32_t bestE = 0xFFFFFFFFu;
			int bestM = 0;
			for (int m = 0; m < 4; ++m)
			{
				const int dr = Clamp255(br + mods[m]) - pr;
				const int dg = Clamp255(bg + mods[m]) - pg;
				const int db = Clamp255(bb + mods[m]) - pb;
				const uint32_t e = (uint32_t)(dr * dr + dg * dg + db * db);
				if (e < bestE) { bestE = e; bestM = m; }
			}
			err += bestE;
			idx[i] = (uint8_t)bestM;
		}
		if (err < best.error)
		{
			best.error = err;
			best.table = t;
			memcpy(best.indices, idx, sizeof(idx));
		}
	}
	return best;
}

static inline int Quant4(float v) { int q = (int)(v * 15.0f / 255.0f + 0.5f); return q < 0 ? 0 : (q > 15 ? 15 : q); }
static inline int Quant5(float v) { int q = (int)(v * 31.0f / 255.0f + 0.5f); return q < 0 ? 0 : (q > 31 ? 31 : q); }
static inline int Expand4(int c) { return (c << 4) | c; }
static inline int Expand5(int c) { return (c << 3) | (c >> 2); }

static inline void WriteBE64(uint8_t *out, uint64_t v)
{
	for (int i = 0; i < 8; ++i)
		out[i] = (uint8_t)(v >> (56 - 8 * i));
}

static inline int Expand6(int c) { return (c << 2) | (c >> 4); }
static inline int Expand7(int c) { return (c << 1) | (c >> 6); }

// ETC2 planar mode: the block is a plane through three colors -- O at (0,0), H at (4,0) and
// V at (0,4) -- stored as RGB 6:7:6. This is what keeps skies, terrain blends and other smooth
// gradients from banding, which ETC1's two flat sub-blocks cannot do. Returns the squared error.
static inline uint32_t EncodePlanar(const uint8_t *rgba, uint64_t *blockOut)
{
	int q[3][3]; // [O,H,V][r,g,b] quantized
	static const int kBits[3] = { 6, 7, 6 };
	for (int c = 0; c < 3; ++c)
	{
		// Least-squares fit of c(x,y) = o + a*x + b*y over the 16 texels; x,y in 0..3.
		float mean = 0, sx = 0, sy = 0;
		for (int y = 0; y < 4; ++y)
			for (int x = 0; x < 4; ++x)
			{
				const float v = rgba[(y * 4 + x) * 4 + c];
				mean += v;
				sx += (x - 1.5f) * v;
				sy += (y - 1.5f) * v;
			}
		mean /= 16.0f;
		const float a = sx / 20.0f, b = sy / 20.0f;
		const float o = mean - 1.5f * a - 1.5f * b;
		const float vals[3] = { o, o + 4.0f * a, o + 4.0f * b };
		const int maxq = (1 << kBits[c]) - 1;
		for (int k = 0; k < 3; ++k)
		{
			int v = (int)(vals[k] * (float)maxq / 255.0f + 0.5f);
			q[k][c] = v < 0 ? 0 : (v > maxq ? maxq : v);
		}
	}

	int e[3][3];
	for (int k = 0; k < 3; ++k)
	{
		e[k][0] = Expand6(q[k][0]);
		e[k][1] = Expand7(q[k][1]);
		e[k][2] = Expand6(q[k][2]);
	}
	uint32_t err = 0;
	for (int y = 0; y < 4; ++y)
		for (int x = 0; x < 4; ++x)
			for (int c = 0; c < 3; ++c)
			{
				const int v = Clamp255((x * (e[1][c] - e[0][c]) + y * (e[2][c] - e[0][c]) + 4 * e[0][c] + 2) >> 2);
				const int d = v - rgba[(y * 4 + x) * 4 + c];
				err += (uint32_t)(d * d);
			}

	const uint64_t RO = q[0][0], GO = q[0][1], BO = q[0][2];
	const uint64_t RH = q[1][0], GH = q[1][1], BH = q[1][2];
	const uint64_t RV = q[2][0], GV = q[2][1], BV = q[2][2];
	uint64_t b = 0;
	b |= RO << 57;                    // 62..57
	b |= (GO >> 6) << 56;             // GO1: 56
	b |= (GO & 63) << 49;             // GO2: 54..49
	b |= (BO >> 5) << 48;             // BO1: 48
	b |= ((BO >> 3) & 3) << 43;       // BO2: 44..43
	b |= (BO & 7) << 39;              // BO3: 41..39
	b |= (RH >> 1) << 34;             // RH1: 38..34
	b |= (uint64_t)1 << 33;           // the "differential" bit
	b |= (RH & 1) << 32;              // RH2: 32
	b |= GH << 25;                    // 31..25
	b |= BH << 19;                    // 24..19
	b |= RV << 13;                    // 18..13
	b |= GV << 6;                     // 12..6
	b |= BV;                          // 5..0

	// Planar is selected by a differential block whose red and green stay in range while blue
	// overflows. Bits 63, 55, 47..45 and 42 carry no planar data: set them to make it so.
	auto field = [&](int hi, int n) { return (int)((b >> (hi - n + 1)) & ((1u << n) - 1)); };
	auto signed3 = [](int v) { return v >= 4 ? v - 8 : v; };
	if (field(62, 4) + signed3(field(58, 3)) < 0)   // red base with bit 63 = 0 would underflow
		b |= (uint64_t)1 << 63;
	if (field(54, 4) + signed3(field(50, 3)) < 0)   // green, bit 55
		b |= (uint64_t)1 << 55;
	const int bo2 = field(44, 2), d3 = field(41, 2);
	if (bo2 + d3 >= 4)
		b |= (uint64_t)7 << 45;                     // blue base 28+bo2, delta 0..3: overflows
	else
		b |= (uint64_t)1 << 42;                     // blue base bo2, delta d3-4: underflows

	*blockOut = b;
	return err;
}

// rgba: 16 pixels, row-major (pixel (x, y) at rgba[(y * 4 + x) * 4]). Writes 8 bytes.
static inline void EncodeRGBBlock(const uint8_t *rgba, uint8_t *out)
{
	uint64_t bestBlock = 0;
	uint32_t bestError = EncodePlanar(rgba, &bestBlock);

	for (int flip = 0; flip < 2 && bestError > 0; ++flip)
	{
		// Subblock membership: flip 0 = left/right 2x4 halves, flip 1 = top/bottom 4x2 halves.
		const uint8_t *px[2][8];
		int sx[2][8], sy[2][8];
		int n[2] = { 0, 0 };
		float sum[2][3] = { { 0, 0, 0 }, { 0, 0, 0 } };
		for (int y = 0; y < 4; ++y)
		{
			for (int x = 0; x < 4; ++x)
			{
				const int s = flip ? (y >= 2) : (x >= 2);
				const uint8_t *p = rgba + (y * 4 + x) * 4;
				px[s][n[s]] = p;
				sx[s][n[s]] = x;
				sy[s][n[s]] = y;
				++n[s];
				sum[s][0] += p[0]; sum[s][1] += p[1]; sum[s][2] += p[2];
			}
		}
		const float avg[2][3] = {
			{ sum[0][0] / 8.0f, sum[0][1] / 8.0f, sum[0][2] / 8.0f },
			{ sum[1][0] / 8.0f, sum[1][1] / 8.0f, sum[1][2] / 8.0f },
		};

		for (int diff = 0; diff < 2; ++diff)
		{
			int q[2][3];   // quantized base colors
			int e[2][3];   // expanded to 8 bits
			if (diff)
			{
				for (int c = 0; c < 3; ++c)
				{
					q[0][c] = Quant5(avg[0][c]);
					int d = Quant5(avg[1][c]) - q[0][c];
					d = d < -4 ? -4 : (d > 3 ? 3 : d);
					q[1][c] = q[0][c] + d;   // always within 0..31 since q0 is
					if (q[1][c] < 0) q[1][c] = 0;
					if (q[1][c] > 31) q[1][c] = 31;
					e[0][c] = Expand5(q[0][c]);
					e[1][c] = Expand5(q[1][c]);
				}
			}
			else
			{
				for (int s = 0; s < 2; ++s)
					for (int c = 0; c < 3; ++c)
					{
						q[s][c] = Quant4(avg[s][c]);
						e[s][c] = Expand4(q[s][c]);
					}
			}

			const SubblockFit f0 = FitSubblock(px[0], e[0][0], e[0][1], e[0][2]);
			if (f0.error >= bestError)
				continue;
			const SubblockFit f1 = FitSubblock(px[1], e[1][0], e[1][1], e[1][2]);
			const uint32_t total = f0.error + f1.error;
			if (total >= bestError)
				continue;

			uint64_t block = 0;
			if (diff)
			{
				for (int c = 0; c < 3; ++c)
				{
					const int d = (q[1][c] - q[0][c]) & 7;
					block |= (uint64_t)q[0][c] << (59 - 8 * c);
					block |= (uint64_t)d << (56 - 8 * c);
				}
			}
			else
			{
				for (int c = 0; c < 3; ++c)
				{
					block |= (uint64_t)q[0][c] << (60 - 8 * c);
					block |= (uint64_t)q[1][c] << (56 - 8 * c);
				}
			}
			block |= (uint64_t)f0.table << 37;
			block |= (uint64_t)f1.table << 34;
			block |= (uint64_t)diff << 33;
			block |= (uint64_t)flip << 32;

			const SubblockFit *fits[2] = { &f0, &f1 };
			for (int s = 0; s < 2; ++s)
			{
				for (int i = 0; i < 8; ++i)
				{
					const int bit = PixelBit(sx[s][i], sy[s][i]);
					const int idx = fits[s]->indices[i];
					block |= (uint64_t)((idx >> 1) & 1) << (16 + bit);
					block |= (uint64_t)(idx & 1) << bit;
				}
			}

			bestError = total;
			bestBlock = block;
		}
	}

	WriteBE64(out, bestBlock);
}

// alpha: 16 values, row-major. Writes 8 bytes of EAC.
static inline void EncodeAlphaBlock(const uint8_t *alpha, uint8_t *out)
{
	int lo = 255, hi = 0;
	for (int i = 0; i < 16; ++i)
	{
		if (alpha[i] < lo) lo = alpha[i];
		if (alpha[i] > hi) hi = alpha[i];
	}

	uint64_t bestBlock = 0;
	uint32_t bestError = 0xFFFFFFFFu;

	if (lo == hi)
	{
		// Constant block: base = value, multiplier 1, table 13 holds a 0 modifier (index 4).
		uint64_t block = (uint64_t)lo << 56 | (uint64_t)1 << 52 | (uint64_t)13 << 48;
		for (int p = 0; p < 16; ++p)
			block |= (uint64_t)4 << (45 - 3 * p);
		WriteBE64(out, block);
		return;
	}

	const int range = hi - lo;
	for (int t = 0; t < 16; ++t)
	{
		const int *mods = kEacModifiers[t];
		int mmin = 0, mmax = 0;
		for (int k = 0; k < 8; ++k)
		{
			if (mods[k] < mmin) mmin = mods[k];
			if (mods[k] > mmax) mmax = mods[k];
		}
		const int span = mmax - mmin;
		int mulCenter = (range + span / 2) / span;
		if (mulCenter < 1) mulCenter = 1;
		for (int mul = mulCenter - 1; mul <= mulCenter + 1; ++mul)
		{
			if (mul < 1 || mul > 15)
				continue;
			// Base that centers the table's span on the block's range.
			const int baseCenter = ((lo + hi) - (mmin + mmax) * mul) / 2;
			for (int base = baseCenter - 1; base <= baseCenter + 1; ++base)
			{
				if (base < 0 || base > 255)
					continue;
				uint32_t err = 0;
				uint64_t idxBits = 0;
				for (int y = 0; y < 4 && err < bestError; ++y)
				{
					for (int x = 0; x < 4; ++x)
					{
						const int a = alpha[y * 4 + x];
						uint32_t bestE = 0xFFFFFFFFu;
						int bestK = 0;
						for (int k = 0; k < 8; ++k)
						{
							const int d = Clamp255(base + mods[k] * mul) - a;
							const uint32_t e = (uint32_t)(d * d);
							if (e < bestE) { bestE = e; bestK = k; }
						}
						err += bestE;
						idxBits |= (uint64_t)bestK << (45 - 3 * PixelBit(x, y));
					}
				}
				if (err < bestError)
				{
					bestError = err;
					bestBlock = (uint64_t)base << 56 | (uint64_t)mul << 52 | (uint64_t)t << 48 | idxBits;
				}
			}
		}
	}
	WriteBE64(out, bestBlock);
}

// Encodes a whole RGBA8 image (row-major, tightly packed). Sizes that are not a multiple of 4
// (the smallest mips) are padded by repeating the edge texels. withAlpha selects
// RGBA8_ETC2_EAC (16 B/block) over RGB8_ETC2 (8 B/block). Returns the byte count written to
// out, which must hold EncodedSize(w, h, withAlpha).
static inline size_t EncodedSize(unsigned w, unsigned h, bool withAlpha)
{
	return (size_t)((w + 3) / 4) * ((h + 3) / 4) * (withAlpha ? 16 : 8);
}

static inline size_t EncodeImage(const uint8_t *rgba, unsigned w, unsigned h, bool withAlpha, uint8_t *out)
{
	const unsigned bw = (w + 3) / 4, bh = (h + 3) / 4;
	uint8_t *dst = out;
	uint8_t block[64];
	uint8_t alpha[16];
	for (unsigned by = 0; by < bh; ++by)
	{
		for (unsigned bx = 0; bx < bw; ++bx)
		{
			for (unsigned y = 0; y < 4; ++y)
			{
				unsigned sy = by * 4 + y; if (sy >= h) sy = h - 1;
				for (unsigned x = 0; x < 4; ++x)
				{
					unsigned sx = bx * 4 + x; if (sx >= w) sx = w - 1;
					const uint8_t *p = rgba + ((size_t)sy * w + sx) * 4;
					uint8_t *q = block + (y * 4 + x) * 4;
					q[0] = p[0]; q[1] = p[1]; q[2] = p[2]; q[3] = p[3];
					alpha[y * 4 + x] = p[3];
				}
			}
			if (withAlpha)
			{
				EncodeAlphaBlock(alpha, dst);
				EncodeRGBBlock(block, dst + 8);
				dst += 16;
			}
			else
			{
				EncodeRGBBlock(block, dst);
				dst += 8;
			}
		}
	}
	return (size_t)(dst - out);
}

} // namespace gx_etc2
