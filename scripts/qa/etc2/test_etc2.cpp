// Host harness for Core/Libraries/Source/d3d8gles/src/gles_etc2.h.
// Usage: test_etc2 <in.rgba> <width> <height> <rgb|rgba> <out.bin>
// Reads tightly packed RGBA8, writes the ETC2 (or ETC2+EAC) blocks, prints the encode time.
#include "../../../Core/Libraries/Source/d3d8gles/src/gles_etc2.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

int main(int argc, char **argv)
{
	if (argc != 6) { fprintf(stderr, "usage: %s in.rgba w h rgb|rgba out.bin\n", argv[0]); return 2; }
	const unsigned w = (unsigned)atoi(argv[2]), h = (unsigned)atoi(argv[3]);
	const bool alpha = strcmp(argv[4], "rgba") == 0;
	std::vector<uint8_t> in((size_t)w * h * 4);
	FILE *f = fopen(argv[1], "rb");
	if (!f || fread(in.data(), 1, in.size(), f) != in.size()) { fprintf(stderr, "read failed\n"); return 1; }
	fclose(f);
	std::vector<uint8_t> out(gx_etc2::EncodedSize(w, h, alpha));
	const auto t0 = std::chrono::steady_clock::now();
	const size_t n = gx_etc2::EncodeImage(in.data(), w, h, alpha, out.data());
	const auto t1 = std::chrono::steady_clock::now();
	const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
	printf("%.2f ms, %.1f Mpx/s\n", ms, (double)w * h / 1e3 / ms);
	f = fopen(argv[5], "wb");
	fwrite(out.data(), 1, n, f);
	fclose(f);
	return n == out.size() ? 0 : 1;
}
