"""HD copies of item pictures for src/hd_items.c.

Each picture is read from the game's archives, keyed the way the DLL keys it, upscaled with
realesrgan-ncnn-vulkan's models, and written to <game>/ProjectD2/hd-items/<key>.rgba. See
docs/hd-items.md.

The models run on the CPU (tools/ncnn_torch.py, PyTorch), at idle priority and on --threads
threads. --gpu runs realesrgan-ncnn-vulkan.exe instead: on an RTX 5080 a long run of it raised
GPU exceptions (NVIDIA Xid 13) and hung the whole machine (2026-12-05, twice).

The key is an FNV-1a 64 hash of the DC6 frame (width, height and length as little-endian DWORDs,
then the encoded bytes as they are in the file). For a recoloured item it goes on over the 256-byte
colour remap: one block of a colormap in data\\global\\items\\palette\\, the way the game passes it
with the draw.

Pictures are named the way pd2-holy-inventory names them: an invfile ("invgsye"), or an invfile
with a tint ("invcap__t8-12": InvTrans 8, Colors.txt row 12). A name with a backslash is a path in
the archives ("data\\global\\ui\\PANEL\\gemsocket.dc6").

    python tools/hd_items.py build --game "<...>/ProjectD2" --names names.txt \
        --esrgan "<...>/realesrgan-ncnn-vulkan.exe" [--model ultrasharp-4x+realesrgan-x4plus]

`seen` turns the DLL's dumps (hd-items/seen/*.dc6f, written with `hd_items = dump`) into HD copies
the same way, without needing to know the pictures' names.

The models come out darker than the picture they start from: 3 of 255 in luma on average, up to 10
on dark pictures (maps, jewels; measured 2026-12-09 on 792 copies, each scaled back down and set
against its original). match_tone() takes that out of every copy written, and `retone` takes it out
of the copies already there, without running the models again:

    python tools/hd_items.py retone --game "<...>/ProjectD2" [--names names.txt] [--out <folder>]

Needs numpy and Pillow, and PyTorch without --gpu.
"""
from __future__ import annotations

import argparse
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from pd2_offline_addons import mpq_asset  # noqa: E402

FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3
MASK64 = (1 << 64) - 1

# Armor/Weapons/Misc.txt's InvTrans -> the colormap it selects (as in pd2-holy-inventory).
INVTRANS_COLORMAP = {
    "1": "grey.dat", "2": "grey2.dat", "5": "greybrown.dat",
    "6": "invgrey.dat", "7": "invgrey2.dat", "8": "invgreybrown.dat",
}

# The archives a picture is looked for in, first match wins: PD2's own before the game's.
ARCHIVES = [
    "ProjectD2/pd2assets.mpq", "ProjectD2/pd2data.mpq", "ProjectD2/pd2maps.mpq",
    "ProjectD2/patch_d2.mpq", "d2exp.mpq", "d2data.mpq",
]

MAX_W, MAX_H = 128, 160          # as in hd_items.c


def fnv(h: int, data: bytes) -> int:
    for b in data:
        h ^= b
        h = (h * FNV_PRIME) & MASK64
    return h


class Archives:
    def __init__(self, game: Path):
        root = game.parent if (game / "pd2data.mpq").exists() else game
        self.paths = [root / a for a in ARCHIVES if (root / a).exists()]
        if not self.paths:
            raise SystemExit(f"no MPQ archives found under {root}")

    def read(self, name: str) -> bytes | None:
        for path in self.paths:
            try:
                blob = mpq_asset.read(path, name)
            except Exception:  # noqa: BLE001 - one archive's problem is not the picture's
                blob = None
            if blob:
                return blob
        return None


def frames(blob: bytes):
    """Each frame of a DC6: (width, height, encoded bytes)."""
    _v, _f, _e, _t, directions, per_dir = struct.unpack_from("<6I", blob, 0)
    for i in range(directions * per_dir):
        at = struct.unpack_from("<I", blob, 24 + i * 4)[0]
        _flip, w, h, _ox, _oy, _u, _next, length = struct.unpack_from("<8i", blob, at)
        yield w, h, blob[at + 32: at + 32 + length]


def decode(w: int, h: int, data: bytes) -> np.ndarray:
    """Palette indices, -1 where transparent; row 0 at the top (DC6 stores the bottom row first)."""
    out = np.full((h, w), -1, dtype=np.int16)
    x, y, pos = 0, h - 1, 0
    while pos < len(data) and y >= 0:
        code = data[pos]
        pos += 1
        if code == 0x80:
            x, y = 0, y - 1
        elif code & 0x80:
            x += code & 0x7F
        else:
            for i in range(min(code, len(data) - pos)):
                if x < w:
                    index = data[pos + i]
                    if index:
                        out[y, x] = index
                x += 1
            pos += code
    return out


def frame_key(w: int, h: int, data: bytes, remap: bytes | None) -> int:
    k = fnv(FNV_OFFSET, struct.pack("<3I", w, h, len(data)) + data)
    if remap is not None and remap != bytes(range(256)):
        k = fnv(k, remap)
    return k


def to_rgba(indices: np.ndarray, palette: np.ndarray, remap: bytes | None) -> np.ndarray:
    table = np.arange(256) if remap is None else np.frombuffer(remap, dtype=np.uint8).astype(np.int64)
    h, w = indices.shape
    rgba = np.zeros((h, w, 4), dtype=np.uint8)
    opaque = indices >= 0
    rgba[opaque, :3] = palette[table[indices[opaque]]]
    rgba[opaque, 3] = 255
    return rgba


def bleed(rgba: np.ndarray, rounds: int = 16) -> np.ndarray:
    """Colour carried out into the transparent pixels around the picture, so filtering at the
    edge blends towards the picture's own colour instead of black."""
    out = rgba.astype(np.float32)
    have = out[..., 3] > 8
    color = out[..., :3] * have[..., None]
    weight = have.astype(np.float32)
    for _ in range(rounds):
        if have.all():
            break
        c = np.zeros_like(color)
        n = np.zeros_like(weight)
        for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1), (-1, -1), (-1, 1), (1, -1), (1, 1)):
            c += np.roll(np.roll(color, dy, 0), dx, 1)
            n += np.roll(np.roll(weight, dy, 0), dx, 1)
        fill = (~have) & (n > 0)
        color[fill] = c[fill] / n[fill][:, None]
        weight[fill] = 1.0
        have = have | fill
    out[..., :3] = np.where(out[..., 3:4] > 8, out[..., :3], color)
    return np.clip(out, 0, 255).astype(np.uint8)


def write_rgba(path: Path, src_w: int, src_h: int, rgba: np.ndarray) -> None:
    h, w = rgba.shape[:2]
    path.write_bytes(b"HDI1" + struct.pack("<4I", src_w, src_h, w, h) + rgba.tobytes())


def esrgan_run(esrgan: Path, src: Path, dst: Path, model: str) -> None:
    """realesrgan-ncnn-vulkan over a folder. It has crashed on a large folder (2026-12-05: exit
    0xC0000409 with realesrgan-x4plus on 973 pictures, cause not known), so a failed run is
    retried a file at a time, then with small tiles; a file that still fails is left out."""
    def run(i: Path, o: Path, tile: int = 0) -> bool:
        cmd = [str(esrgan), "-i", str(i), "-o", str(o), "-n", model, "-s", "4", "-f", "png"]
        if tile:
            cmd += ["-t", str(tile)]
        r = subprocess.run(cmd, cwd=esrgan.parent, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        if r.returncode:
            tail = r.stderr.decode("utf-8", "replace").strip().splitlines()[-1:] if r.stderr else []
            print(f"  {model} on {i.name}: exit 0x{r.returncode & 0xFFFFFFFF:08X} {tail[0] if tail else ''}")
        return r.returncode == 0
    if run(src, dst):
        return
    for f in sorted(src.glob("*.png")):
        out = dst / f.name
        if out.exists():
            continue
        if not run(f, out) and not run(f, out, 64):
            print(f"  left out: {f.name}")


_cpu_models: dict[str, object] = {}


def run_models_cpu(bases: dict[int, np.ndarray], esrgan: Path, models: list[str]) -> dict[int, np.ndarray]:
    """As run_models, on the CPU, from the same model files (the models folder beside esrgan). Matches the
    GPU's results to within fp16 rounding (checked 2026-12-05: 0.2 of 255 on average)."""
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import ncnn_torch
    results: dict[int, np.ndarray] = {}
    for m in models:
        if m not in _cpu_models:
            folder = esrgan.parent / "models"
            _cpu_models[m] = ncnn_torch.NcnnModel(folder / f"{m}.param", folder / f"{m}.bin")
        for key, rgba in bases.items():
            hd = ncnn_torch.upscale_rgba(_cpu_models[m], bleed(rgba)).astype(np.float32)
            results[key] = results.get(key, 0) + hd / len(models)
    return {k: np.clip(v + 0.5, 0, 255).astype(np.uint8) for k, v in results.items()}


GPU = False                      # --gpu


def run_models(bases: dict[int, np.ndarray], esrgan: Path, model: str) -> dict[int, np.ndarray]:
    """Each 1x RGBA upscaled 4x. `model` may name several joined by '+': their results are averaged
    (ultrasharp-4x keeps the most detail; averaging it with realesrgan-x4plus takes out the noise
    ultrasharp makes of D2's dithering)."""
    models = model.split("+")
    if not GPU:
        return run_models_cpu(bases, esrgan, models)
    results: dict[int, np.ndarray] = {}
    with tempfile.TemporaryDirectory(prefix="hd-items-") as work:
        src = Path(work) / "in"
        src.mkdir()
        for key, rgba in bases.items():
            Image.fromarray(bleed(rgba), "RGBA").save(src / f"{key:016x}.png")
        for m in models:
            dst = Path(work) / f"out-{m}"
            dst.mkdir()
            esrgan_run(esrgan, src, dst, m)
            for key in bases:
                result = dst / f"{key:016x}.png"
                if not result.exists():
                    continue
                hd = np.array(Image.open(result).convert("RGBA")).astype(np.float32)
                results[key] = results.get(key, 0) + hd / len(models)
    return {k: np.clip(v + 0.5, 0, 255).astype(np.uint8) for k, v in results.items()
            if isinstance(v, np.ndarray)}


def _blur(x: np.ndarray, sigma: float) -> np.ndarray:
    """Gaussian blur over the first two axes, zero outside."""
    r = max(1, int(np.ceil(3 * sigma)))
    k = np.exp(-0.5 * (np.arange(-r, r + 1) / sigma) ** 2).astype(np.float32)
    k /= k.sum()
    for axis in (0, 1):
        pad = [(0, 0)] * x.ndim
        pad[axis] = (r, r)
        xp = np.pad(x, pad)
        n = x.shape[axis]
        x = sum(k[i] * np.take(xp, np.arange(i, i + n), axis=axis) for i in range(2 * r + 1))
    return x


def match_tone(hd: np.ndarray, orig: np.ndarray, sigma: float = 1.0) -> np.ndarray:
    """The upscale's drift in tone taken out of an HD copy: each original pixel set against the HD
    pixels over it (their average, weighted by alpha), the difference blurred (`sigma` in original
    pixels, so a shade is matched and the model's detail is not), scaled up smoothly and added.
    Pixels the copy leaves transparent keep their colour; bleed() is to be run after."""
    h, w = orig.shape[:2]
    H, W = hd.shape[:2]
    s = W // w
    if s < 1 or W != w * s or H != h * s:
        return hd
    a = hd[..., 3].astype(np.float32) / 255.0
    cover = a.reshape(h, s, w, s).sum((1, 3))
    down = (hd[..., :3].astype(np.float32) * a[..., None]).reshape(h, s, w, s, 3).sum((1, 3))
    down /= np.maximum(cover, 1e-6)[..., None]
    m = ((orig[..., 3] > 0) & (cover > s * s * 0.5)).astype(np.float32)
    weight = _blur(m, sigma)
    diff = _blur((orig[..., :3].astype(np.float32) - down) * m[..., None], sigma)
    diff = diff / np.maximum(weight, 1e-6)[..., None] * np.clip(weight / 0.3, 0.0, 1.0)[..., None]
    up = np.stack([np.asarray(Image.fromarray(np.ascontiguousarray(diff[..., c]), "F").resize((W, H), Image.BILINEAR))
                   for c in range(3)], -1)
    out = hd.copy()
    shown = hd[..., 3] > 0
    out[..., :3] = np.where(shown[..., None], np.clip(hd[..., :3] + up + 0.5, 0, 255), hd[..., :3]).astype(np.uint8)
    return out


def recolor(hd: np.ndarray, indices: np.ndarray, palette: np.ndarray, remap: bytes, k: int = 4) -> np.ndarray:
    """The game's recolouring carried over to an HD copy of the plain picture. Upscaling the
    recoloured picture itself works badly: a colour remap squeezes the picture into a few shades,
    and the upscaler sharpens the steps. Here each HD pixel is matched to the nearest colours of
    the plain picture's palette, takes what the remap turns those into, and keeps its own
    difference from them, so its detail stays."""
    used = np.unique(indices[indices >= 0])
    table = np.frombuffer(remap, dtype=np.uint8)
    src = palette[used].astype(np.float32)
    dst = palette[table[used]].astype(np.float32)
    k = min(k, len(used))
    h, w = hd.shape[:2]
    colors = hd[..., :3].reshape(-1, 3).astype(np.float32)
    out = np.empty_like(colors)
    for s in range(0, len(colors), 65536):
        c = colors[s:s + 65536]
        d2 = ((c[:, None, :] - src[None]) ** 2).sum(-1)
        near = np.argpartition(d2, k - 1, axis=1)[:, :k] if k < len(used) else np.tile(np.arange(len(used)), (len(c), 1))
        dn = np.take_along_axis(d2, near, 1)
        wt = 1.0 / (dn + 25.0)
        wt /= wt.sum(1, keepdims=True)
        out[s:s + 65536] = (wt[..., None] * (dst[near] + (c[:, None, :] - src[near]))).sum(1)
    result = hd.copy()
    result[..., :3] = np.clip(out + 0.5, 0, 255).reshape(h, w, 3).astype(np.uint8)
    return result


def upscale(pictures: dict[int, tuple[str, np.ndarray, bytes | None]], palette: np.ndarray, out_dir: Path,
            esrgan: Path, model: str) -> int:
    """pictures: key -> (name, palette indices, remap or None). Writes <key>.rgba for each."""
    out_dir.mkdir(parents=True, exist_ok=True)
    bases: dict[int, np.ndarray] = {}
    base_of: dict[int, int] = {}
    for key, (_name, indices, _remap) in pictures.items():
        b = fnv(FNV_OFFSET, indices.tobytes() + struct.pack("<2I", *indices.shape))
        bases.setdefault(b, to_rgba(indices, palette, None))
        base_of[key] = b
    # In chunks, each written as it is done: a crash or a stop loses one chunk, not the set.
    order = list(bases)
    users: dict[int, list[int]] = {}
    for key, b in base_of.items():
        users.setdefault(b, []).append(key)
    written = 0
    for start in range(0, len(order), CHUNK):
        chunk = order[start:start + CHUNK]
        hd_bases = run_models({b: bases[b] for b in chunk}, esrgan, model)
        for b in chunk:
            for key in users[b]:
                written += write_one(key, pictures[key], hd_bases.get(b), palette, out_dir)
        print(f"  {min(start + CHUNK, len(order))} of {len(order)} base pictures done, {written} written", flush=True)
    return written


CHUNK = 64


def write_one(key: int, picture: tuple[str, np.ndarray, bytes | None], hd: np.ndarray | None, palette: np.ndarray,
              out_dir: Path) -> int:
    name, indices, remap = picture
    if hd is None:
        print(f"  not upscaled: {name}")
        return 0
    hd = match_tone(hd, to_rgba(indices, palette, None))
    if remap is not None:
        hd = recolor(hd, indices, palette, remap)
    hd = hd.copy()
    hd[..., 3] = np.where(hd[..., 3] < 6, 0, hd[..., 3])
    write_rgba(out_dir / f"{key:016x}.rgba", indices.shape[1], indices.shape[0], bleed(hd))
    return 1


def load_palette(archives: Archives) -> np.ndarray:
    blob = archives.read(r"data\global\palette\ACT1\pal.dat")
    if not blob or len(blob) < 768:
        raise SystemExit("ACT1 palette not found")
    return np.frombuffer(blob[:768], dtype=np.uint8).reshape(256, 3)[:, ::-1].copy()   # BGR -> RGB


# UniqueItems.txt / SetItems.txt's invtransform codes, in Colors.txt's order: the colormap block.
TINT_COLOR_ORDER = [
    "whit", "lgry", "dgry", "blac", "lblu", "dblu", "cblu", "lred", "dred", "cred",
    "lgrn", "dgrn", "cgrn", "lyel", "dyel", "lgld", "dgld", "lpur", "dpur", "oran", "bwht",
]


def read_table(archives: Archives, name: str) -> list[dict[str, str]]:
    blob = archives.read(fr"data\global\excel\{name}.txt")
    if not blob:
        raise SystemExit(f"{name}.txt not found in the archives")
    lines = blob.decode("latin-1").splitlines()
    head = lines[0].split("\t")
    return [dict(zip(head, line.split("\t"))) for line in lines[1:] if line.strip()]


def all_names(args) -> None:
    """Every item picture the game can draw: each inv*.dc6 under data/global/items in the archives'
    listfiles, and each unique's and set item's recoloured picture."""
    archives = Archives(Path(args.game))
    names: set[str] = set()
    for path in archives.paths:
        try:
            listfile = mpq_asset.read(path, "(listfile)") or b""
        except Exception as error:  # noqa: BLE001 - the game's own archives encrypt theirs
            print(f"  {path.name}: no listfile read ({error})")
            continue
        for line in listfile.decode("latin-1").splitlines():
            low = line.strip().lower().replace("/", "\\")
            if low.startswith(r"data\global\items\inv") and low.endswith(".dc6"):
                names.add(low.rsplit("\\", 1)[1][:-4])
    bases: dict[str, dict[str, str]] = {}
    for table in ("Armor", "Weapons", "Misc"):
        for row in read_table(archives, table):
            code = row.get("code", "").strip()
            if code:
                bases[code] = row
            for column in ("invfile", "uniqueinvfile", "setinvfile"):
                if row.get(column, "").strip():
                    names.add(row[column].strip().lower())
    for row in read_table(archives, "ItemTypes"):
        for n in range(1, 7):
            if row.get(f"InvGfx{n}", "").strip():
                names.add(row[f"InvGfx{n}"].strip().lower())
    tints = 0
    for table, code_column, extra in (("UniqueItems", "code", "uniqueinvfile"), ("SetItems", "item", "setinvfile")):
        for row in read_table(archives, table):
            base = bases.get(row.get(code_column, "").strip())
            transform = row.get("invtransform", "").strip()
            if not base or transform not in TINT_COLOR_ORDER:
                continue
            invtrans = base.get("InvTrans", "").strip()
            if invtrans not in INVTRANS_COLORMAP:
                continue
            block = TINT_COLOR_ORDER.index(transform)
            icons = {row.get("invfile", "").strip(), base.get(extra, "").strip(), base.get("invfile", "").strip()}
            for icon in icons - {""}:
                names.add(f"{icon.lower()}__t{invtrans}-{block}")
                tints += 1
    Path(args.out).write_text("\n".join(sorted(names)) + "\n", encoding="utf-8")
    print(f"{len(names)} picture name(s), {tints} of them recoloured, written to {args.out}")


def pictures_by_name(archives: Archives, names: list[str], quiet: bool = False
                     ) -> tuple[dict[int, tuple[str, np.ndarray, bytes | None]], dict[int, str]]:
    """Every frame of each named picture: key -> (label, palette indices, remap or None), and
    key -> its line for index.txt."""
    colormaps: dict[str, bytes] = {}
    pictures: dict[int, tuple[str, np.ndarray, bytes | None]] = {}
    lines: dict[int, str] = {}
    for name in sorted(set(names)):
        base, tint = name, None
        if "__t" in name:
            base, _, t = name.partition("__t")
            inv, _, row = t.partition("-")
            tint = (inv, int(row))
        path = base if "\\" in base else fr"data\global\items\{base}.dc6"
        blob = archives.read(path)
        if not blob:
            if not quiet:
                print(f"  not in the archives: {name}")
            continue
        remap = None
        if tint:
            cm_name = INVTRANS_COLORMAP.get(tint[0])
            if cm_name not in colormaps:
                colormaps[cm_name] = archives.read(fr"data\global\items\palette\{cm_name}") or b""
            cm = colormaps[cm_name]
            remap = cm[tint[1] * 256: tint[1] * 256 + 256]
            if len(remap) != 256:
                if not quiet:
                    print(f"  no colormap block for {name}")
                continue
        for n, (w, h, data) in enumerate(frames(blob)):
            if w <= 0 or h <= 0 or w > MAX_W or h > MAX_H:
                continue
            key = frame_key(w, h, data, remap)
            label = name if n == 0 else f"{name}#{n}"
            pictures[key] = (label, decode(w, h, data), remap)
            lines[key] = f"{key:016x} {label} {w}x{h}"
    return pictures, lines


def read_index(out: Path) -> dict[int, str]:
    """index.txt: key -> picture name (with #frame)."""
    index = out / "index.txt"
    listed: dict[int, str] = {}
    for line in index.read_text(encoding="utf-8").splitlines() if index.exists() else []:
        parts = line.split()
        if len(parts) >= 2:
            listed.setdefault(int(parts[0], 16), parts[1])
    return listed


def add_to_index(out: Path, lines: dict[int, str], index_dir: Path | None = None) -> int:
    """The lines of the copies there are in `out` and index.txt does not list yet, added to it
    (or to `index_dir`'s index.txt)."""
    listed = read_index(out)
    new = [line for key, line in sorted(lines.items(), key=lambda kv: kv[1])
           if key not in listed and (out / f"{key:016x}.rgba").exists()]
    if new:
        with open((index_dir or out) / "index.txt", "a", encoding="utf-8") as f:
            f.write("\n".join(new) + "\n")
    return len(new)


def build(args) -> None:
    archives = Archives(Path(args.game))
    palette = load_palette(archives)
    names = [line.strip() for line in Path(args.names).read_text().splitlines() if line.strip() and not line.startswith("#")]
    pictures, lines = pictures_by_name(archives, names)
    out = Path(args.game) / "hd-items"
    have = [k for k in pictures if (out / f"{k:016x}.rgba").exists()]
    for k in have:
        del pictures[k]
    print(f"{len(pictures)} picture(s) to upscale with {args.model} ({len(have)} already there)")
    written = upscale(pictures, palette, out, Path(args.esrgan), args.model)
    # Every copy there is, the ones already there too: a run cut short (on 2026-12-05 one was,
    # by a GPU fault) used to leave the copies it had written out of the index.
    added = add_to_index(out, lines)
    print(f"{written} written to {out}, {added} line(s) added to index.txt")


def seen(args) -> None:
    archives = Archives(Path(args.game))
    palette = load_palette(archives)
    out = Path(args.game) / "hd-items"
    pictures = {}
    for dump in sorted((out / "seen").glob("*.dc6f")):
        blob = dump.read_bytes()
        magic, w, h, length, has_remap, _mode = struct.unpack_from("<6I", blob, 0)
        head, shift = 24, 0
        if magic == 0x32534448:                      # "HDS2": the D2Gfx function and its extra argument
            _how, shift = struct.unpack_from("<2I", blob, 24)   # palette shift (10019) or index (10046)
            head = 32
        elif magic != 0x31534448:
            continue
        if w > MAX_W or h > MAX_H:
            continue
        if shift:
            print(f"  {dump.name}: drawn with palette shift or index {shift}, which this tool cannot apply yet"
                  " -- skipped")
            continue
        data = blob[head: head + length]
        remap = blob[head + length: head + length + 256] if has_remap else None
        key = int(dump.stem, 16)
        if args.keys and dump.stem.lower() not in {k.lower() for k in args.keys}:
            continue
        if frame_key(w, h, data, remap) != key:
            print(f"  {dump.name}: its key does not match its bytes -- skipped")
            continue
        if (out / f"{key:016x}.rgba").exists():
            continue
        pictures[key] = (dump.stem, decode(w, h, data), remap)
    print(f"{len(pictures)} dumped picture(s) to upscale with {args.model}")
    if pictures:
        print(f"{upscale(pictures, palette, out, Path(args.esrgan), args.model)} written to {out}")


def read_rgba(path: Path) -> tuple[int, int, np.ndarray] | None:
    blob = path.read_bytes()
    if len(blob) < 20 or blob[:4] != b"HDI1":
        return None
    src_w, src_h, w, h = struct.unpack_from("<4I", blob, 4)
    if len(blob) != 20 + w * h * 4:
        return None
    return src_w, src_h, np.frombuffer(blob, np.uint8, offset=20).reshape(h, w, 4)


def originals(archives: Archives, palette: np.ndarray, out: Path, names: list[str]
              ) -> tuple[dict[int, np.ndarray], dict[int, str]]:
    """key -> the original picture (RGBA, as the game's palette has it), for every copy whose
    picture can be found: by its name in index.txt or in `names`, else in its dump in seen/. And
    the index lines of the pictures found by name."""
    listed = read_index(out)
    pictures, lines = pictures_by_name(archives, [n.partition("#")[0] for n in listed.values()] + names, quiet=True)
    found = {key: to_rgba(indices, palette, remap) for key, (_label, indices, remap) in pictures.items()}
    for dump in sorted((out / "seen").glob("*.dc6f")):
        key = int(dump.stem, 16)
        if key in found:
            continue
        blob = dump.read_bytes()
        magic, w, h, length, has_remap, _mode = struct.unpack_from("<6I", blob, 0)
        head = 32 if magic == 0x32534448 else 24
        if magic not in (0x31534448, 0x32534448) or (magic == 0x32534448 and struct.unpack_from("<2I", blob, 24)[1]):
            continue
        data = blob[head: head + length]
        remap = blob[head + length: head + length + 256] if has_remap else None
        if frame_key(w, h, data, remap) == key:
            found[key] = to_rgba(decode(w, h, data), palette, remap)
    return found, lines


def retone(args) -> None:
    archives = Archives(Path(args.game))
    palette = load_palette(archives)
    out = Path(args.game) / "hd-items"
    dest = Path(args.out) if args.out else out
    dest.mkdir(parents=True, exist_ok=True)
    names = []
    if args.names:
        names = [line.strip() for line in Path(args.names).read_text().splitlines()
                 if line.strip() and not line.startswith("#")]
    found, lines = originals(archives, palette, out, names)
    done = skipped = 0
    for path in sorted(out.glob("*.rgba")):
        key = int(path.stem, 16)
        copy = read_rgba(path)
        if key not in found or copy is None:
            skipped += 1
            continue
        src_w, src_h, hd = copy
        orig = found[key]
        if orig.shape[:2] != (src_h, src_w):
            skipped += 1
            continue
        hd = bleed(match_tone(hd, orig))
        target = dest / path.name
        temp = target.with_suffix(".rgba.new")
        write_rgba(temp, src_w, src_h, hd)
        temp.replace(target)
        done += 1
    added = add_to_index(out, lines, dest)
    print(f"{done} copies retoned into {dest}, {skipped} left as they were (no original found);"
          f" {added} line(s) added to {dest / 'index.txt'}")


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("names", help="list every item picture the game can draw")
    s.add_argument("--game", required=True, help="the ProjectD2 folder")
    s.add_argument("--out", required=True, help="the name list to write, for build --names")
    s = sub.add_parser("retone", help="take the upscale's drift in tone out of the copies already made")
    s.add_argument("--game", required=True, help="the ProjectD2 folder")
    s.add_argument("--out", help="write the copies here instead of over hd-items\\")
    s.add_argument("--names", help="a names list (as for build) to find the pictures of copies index.txt"
                   " does not list")
    for name in ("build", "seen"):
        s = sub.add_parser(name)
        s.add_argument("--game", required=True, help="the ProjectD2 folder")
        s.add_argument("--esrgan", required=True, help="realesrgan-ncnn-vulkan.exe (the models folder beside it is"
                       " used without --gpu)")
        s.add_argument("--model", default="ultrasharp-4x+realesrgan-x4plus")
        s.add_argument("--gpu", action="store_true", help="run realesrgan-ncnn-vulkan.exe on the GPU (on an RTX"
                       " 5080 it raised Xid 13 GPU exceptions and hung the computer)")
        s.add_argument("--threads", type=int, default=4, help="CPU threads without --gpu (default 4)")
        if name == "build":
            s.add_argument("--names", required=True, help="a text file, one picture name a line")
        else:
            s.add_argument("--keys", nargs="*", help="only these dumps (16 hex digits each), e.g. the item"
                           " pictures among the log's misses; default: every dump")
    args = p.parse_args()
    if args.cmd in ("build", "seen"):
        global GPU
        GPU = args.gpu
        if not GPU:
            sys.path.insert(0, str(Path(__file__).resolve().parent))
            import ncnn_torch
            ncnn_torch.idle_priority(args.threads)
    {"build": build, "seen": seen, "names": all_names, "retone": retone}[args.cmd](args)


if __name__ == "__main__":
    main()
