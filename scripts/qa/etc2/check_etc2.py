"""Quality and correctness check for gles_etc2.h, against independent code.

Decodes the encoder's output with texture2ddecoder (an independent ETC2/EAC decoder) and
compares it with etcpak's encoder on the same input. Also runs the chain the game actually
uses: source -> DXT (what the asset ships as) -> decoded -> ETC2, and compares that with the
DXT-decoded image the player sees today.

Usage:
    clang++ -O2 -std=c++17 -o /tmp/test_etc2 scripts/qa/etc2/test_etc2.cpp
    python -m venv /tmp/venv && /tmp/venv/bin/pip install texture2ddecoder etcpak numpy scikit-image
    /tmp/venv/bin/python scripts/qa/etc2/check_etc2.py /tmp/test_etc2 /tmp/etc2tmp

etcpak and texture2ddecoder are test-only references; nothing from them ships in the game.
"""
import os, subprocess, sys
import numpy as np
import texture2ddecoder as t2d
import etcpak
from skimage import data

BIN, TMP = sys.argv[1], sys.argv[2]
os.makedirs(TMP, exist_ok=True)


def psnr(a, b):
    mse = np.mean((a.astype(np.float64) - b.astype(np.float64)) ** 2)
    return 99.0 if mse == 0 else 10 * np.log10(255.0 ** 2 / mse)


def bgra_to_rgba(buf, w, h):
    a = np.frombuffer(buf, np.uint8).reshape(h, w, 4)
    return a[..., [2, 1, 0, 3]]


def ours(img, alpha):
    h, w = img.shape[:2]
    src = os.path.join(TMP, "in.rgba"); dst = os.path.join(TMP, "out.bin")
    np.ascontiguousarray(img).tofile(src)
    out = subprocess.run([BIN, src, str(w), str(h), "rgba" if alpha else "rgb", dst],
                         check=True, capture_output=True, text=True).stdout.strip()
    blocks = open(dst, "rb").read()
    dec = (t2d.decode_etc2a8 if alpha else t2d.decode_etc2)(blocks, w, h)
    return bgra_to_rgba(dec, w, h), out


def pad4(img):
    h, w = img.shape[:2]
    return np.pad(img, ((0, (-h) % 4), (0, (-w) % 4), (0, 0)), mode="edge")


def etcpak_rgb(img):
    p = pad4(img); h, w = p.shape[:2]
    # etcpak takes RGBA input; texture2ddecoder returns BGRA.
    blocks = etcpak.compress_etc2_rgb(np.ascontiguousarray(p).tobytes(), w, h)
    return bgra_to_rgba(t2d.decode_etc2(blocks, w, h), w, h)[: img.shape[0], : img.shape[1]]


def dxt1(img):
    p = pad4(img); h, w = p.shape[:2]
    blocks = etcpak.compress_bc1(np.ascontiguousarray(p).tobytes(), w, h)
    return bgra_to_rgba(t2d.decode_bc1(blocks, w, h), w, h)[: img.shape[0], : img.shape[1]]


def rgba(img3, a=None):
    h, w = img3.shape[:2]
    alpha = np.full((h, w, 1), 255, np.uint8) if a is None else a.reshape(h, w, 1).astype(np.uint8)
    return np.concatenate([img3.astype(np.uint8), alpha], axis=2)


rng = np.random.default_rng(1)
yy, xx = np.mgrid[0:256, 0:256]
images = {
    "astronaut": rgba(data.astronaut()),
    "coffee": rgba(data.coffee()),
    "chelsea": rgba(data.chelsea()),
    "gradient": rgba(np.stack([xx, yy, (xx + yy) // 2], axis=2)),
    "noise": rgba(rng.integers(0, 256, (128, 128, 3))),
    "flat": rgba(np.full((64, 64, 3), 77)),
    "odd_6x10": rgba(rng.integers(0, 256, (10, 6, 3))),
    "mip_2x2": rgba(rng.integers(0, 256, (2, 2, 3))),
    "mip_1x1": rgba(rng.integers(0, 256, (1, 1, 3))),
}

fail = False
print(f"{'image':12} {'size':>9} {'ours dB':>8} {'etcpak':>8} {'dxt1':>8} {'dxt1->ours vs dxt1':>20}  speed")
for name, img in images.items():
    h, w = img.shape[:2]
    dec, speed = ours(img, False)
    p_ours = psnr(dec[..., :3], img[..., :3])
    p_ref = psnr(etcpak_rgb(img)[..., :3], img[..., :3])
    d1 = dxt1(img)
    p_dxt = psnr(d1[..., :3], img[..., :3])
    chain, _ = ours(d1, False)
    p_chain = psnr(chain[..., :3], d1[..., :3])
    ok = (dec[..., 3] == 255).all() and p_ours >= p_ref - 1.0
    fail |= not ok
    print(f"{name:12} {w:4}x{h:<4} {p_ours:8.2f} {p_ref:8.2f} {p_dxt:8.2f} {p_chain:20.2f}  {speed}{'' if ok else '  <-- FAIL'}")

# Alpha: smooth ramp, hard cutout (DXT1 punch-through foliage), random, constant.
alphas = {
    "ramp": (xx * 255 // 255).astype(np.uint8),
    "cutout": np.where((xx // 16 + yy // 16) % 2 == 0, 255, 0).astype(np.uint8),
    "noise": rng.integers(0, 256, (256, 256)).astype(np.uint8),
    "const128": np.full((256, 256), 128, np.uint8),
}
base = images["astronaut"][:256, :256, :3]
print(f"\n{'alpha':12} {'alpha dB':>9} {'rgb dB':>8} {'max err':>8}")
for name, a in alphas.items():
    img = rgba(base, a)
    dec, _ = ours(img, True)
    pa = psnr(dec[..., 3], img[..., 3])
    pc = psnr(dec[..., :3], img[..., :3])
    maxerr = int(np.abs(dec[..., 3].astype(int) - img[..., 3].astype(int)).max())
    ok = (name != "cutout" or maxerr == 0) and pa > 30
    fail |= not ok
    print(f"{name:12} {pa:9.2f} {pc:8.2f} {maxerr:8}{'' if ok else '  <-- FAIL'}")

print("\nRESULT:", "FAIL" if fail else "PASS")
sys.exit(1 if fail else 0)
