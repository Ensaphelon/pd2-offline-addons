"""An ncnn model (.param + .bin) run with PyTorch on the CPU.

realesrgan-ncnn-vulkan runs on the GPU through Vulkan. On a computer whose only GPU is the integrated
one that also draws the desktop, a long run hung the whole machine twice (2026-12-05: the screen froze,
then a reboot). This runs the same models, from the same files, on the CPU instead, slowly and at idle
priority, so the desktop stays usable.

Only what the ESRGAN-family models in the upscale lab use is supported: Input, Convolution (with
LeakyReLU folded in), Split, Concat, Eltwise (sum with coefficients), BinaryOp (add) and Interp (nearest).
"""
from __future__ import annotations

import ctypes
import struct
import sys
from pathlib import Path

import numpy as np
import torch
import torch.nn.functional as F

FP16_TAG = 0x01306B47


def idle_priority(threads: int) -> None:
    """The process at idle priority, with few threads, so the desktop and the game keep the CPU."""
    torch.set_num_threads(max(1, threads))
    torch.set_num_interop_threads(1)
    if sys.platform == "win32":
        IDLE_PRIORITY_CLASS = 0x40
        k32 = ctypes.WinDLL("kernel32", use_last_error=True)
        k32.GetCurrentProcess.restype = ctypes.c_void_p      # the pseudo-handle -1, whole on 64-bit
        k32.SetPriorityClass.argtypes = (ctypes.c_void_p, ctypes.c_uint32)
        k32.SetPriorityClass.restype = ctypes.c_int
        if not k32.SetPriorityClass(k32.GetCurrentProcess(), IDLE_PRIORITY_CLASS):
            print(f"idle priority not set (error {ctypes.get_last_error()})", flush=True)


def _params(fields: list[str]) -> dict[int, object]:
    out: dict[int, object] = {}
    for f in fields:
        k, v = f.split("=", 1)
        k = int(k)
        if k <= -23300:                       # an array: count, then values
            vals = v.split(",")
            out[-k - 23300] = [float(x) for x in vals[1:]]
        else:
            out[k] = float(v) if ("." in v or "e" in v) else int(v)
    return out


class NcnnModel:
    def __init__(self, param: Path, weights: Path):
        lines = param.read_text().split("\n")
        if lines[0].strip() != "7767517":
            raise ValueError(f"{param}: not an ncnn param file")
        blob = weights.read_bytes()
        pos = 0
        self.layers = []
        for line in lines[2:]:
            parts = line.split()
            if not parts:
                continue
            kind, name, n_in, n_out = parts[0], parts[1], int(parts[2]), int(parts[3])
            ins = parts[4:4 + n_in]
            outs = parts[4 + n_in:4 + n_in + n_out]
            p = _params(parts[4 + n_in + n_out:])
            layer = {"kind": kind, "name": name, "in": ins, "out": outs, "p": p}
            if kind == "Convolution":
                n_w = int(p[6])
                out_ch, k = int(p[0]), int(p[1])
                tag = struct.unpack_from("<I", blob, pos)[0]
                pos += 4
                if tag == FP16_TAG:
                    w = np.frombuffer(blob, np.float16, n_w, pos).astype(np.float32)
                    pos += (n_w * 2 + 3) & ~3
                elif tag == 0:
                    w = np.frombuffer(blob, np.float32, n_w, pos).copy()
                    pos += n_w * 4
                else:
                    raise ValueError(f"{name}: weights stored as 0x{tag:08X}, not supported")
                in_ch = n_w // (out_ch * k * k)
                layer["w"] = torch.from_numpy(w.reshape(out_ch, in_ch, k, k).copy())
                if int(p.get(5, 0)):
                    layer["b"] = torch.from_numpy(np.frombuffer(blob, np.float32, out_ch, pos).copy())
                    pos += out_ch * 4
                else:
                    layer["b"] = None
            elif kind not in ("Input", "Split", "Concat", "Eltwise", "BinaryOp", "Interp"):
                raise ValueError(f"{name}: layer {kind} not supported")
            self.layers.append(layer)
        if pos != len(blob):
            raise ValueError(f"{weights}: {len(blob) - pos} bytes left over -- not read as this file was written")

    @torch.inference_mode()
    def __call__(self, x: torch.Tensor) -> torch.Tensor:
        """x: 1x3xHxW, RGB in 0..1. Returns the model's output, 1x3x(4H)x(4W)."""
        blobs: dict[str, torch.Tensor] = {}
        uses: dict[str, int] = {}
        for layer in self.layers:
            for i in layer["in"]:
                uses[i] = uses.get(i, 0) + 1
        last = None
        for layer in self.layers:
            kind, p = layer["kind"], layer["p"]
            ins = [blobs[i] for i in layer["in"]]
            if kind == "Input":
                outs = [x]
            elif kind == "Convolution":
                y = F.conv2d(ins[0], layer["w"], layer["b"], stride=int(p.get(3, 1)), padding=int(p.get(4, 0)),
                             dilation=int(p.get(2, 1)))
                act = int(p.get(9, 0))
                if act == 1:
                    y = F.relu(y)
                elif act == 2:
                    y = F.leaky_relu(y, float(p.get(10, [0.0])[0]))
                elif act:
                    raise ValueError(f"{layer['name']}: activation {act} not supported")
                outs = [y]
            elif kind == "Split":
                outs = [ins[0]] * len(layer["out"])
            elif kind == "Concat":
                outs = [torch.cat(ins, 1)]
            elif kind == "Eltwise":
                if int(p.get(0, 1)) != 1:
                    raise ValueError(f"{layer['name']}: Eltwise op {p.get(0)} not supported")
                coeffs = p.get(1) or [1.0] * len(ins)
                y = ins[0] * coeffs[0]
                for t, c in zip(ins[1:], coeffs[1:]):
                    y = y + t * c
                outs = [y]
            elif kind == "BinaryOp":
                if int(p.get(0, 0)) != 0:
                    raise ValueError(f"{layer['name']}: BinaryOp {p.get(0)} not supported")
                outs = [ins[0] + ins[1]]
            elif kind == "Interp":
                if int(p.get(0, 1)) != 1:
                    raise ValueError(f"{layer['name']}: Interp {p.get(0)} not supported")
                outs = [F.interpolate(ins[0], scale_factor=(float(p[1]), float(p[2])), mode="nearest")]
            for i in layer["in"]:                  # let go of what nothing uses any more
                uses[i] -= 1
                if not uses[i]:
                    blobs.pop(i, None)
            for name, t in zip(layer["out"], outs):
                blobs[name] = t
            last = outs[0]
        return last


def upscale_rgba(model: NcnnModel, rgba: np.ndarray, pad: int = 10) -> np.ndarray:
    """An RGBA picture (HxWx4, uint8) upscaled 4x the way realesrgan-ncnn-vulkan does it: the colour
    through the model, with `pad` pixels mirrored round it first; the alpha by bicubic interpolation
    (ncnn's Interp, a = -0.75). Checked against its output on 2026-12-05: alpha the same, colour
    within 0.2 of 255 on average (fp16 rounding); edge-repeated or zero padding were 2 to 7 off."""
    h, w = rgba.shape[:2]
    pad = min(pad, h - 1, w - 1)
    rgb = torch.from_numpy(rgba[..., :3].astype(np.float32) / 255.0).permute(2, 0, 1)[None]
    if pad > 0:
        rgb = F.pad(rgb, (pad, pad, pad, pad), mode="reflect")
    out = model(rgb)[0, :, pad * 4:pad * 4 + h * 4, pad * 4:pad * 4 + w * 4]
    out = (out.clamp(0, 1) * 255.0 + 0.5).permute(1, 2, 0).numpy().astype(np.uint8)
    alpha = torch.from_numpy(rgba[..., 3].astype(np.float32))[None, None]
    alpha = F.interpolate(alpha, scale_factor=4, mode="bicubic", align_corners=False)
    alpha = (alpha[0, 0].clamp(0, 255) + 0.5).numpy().astype(np.uint8)
    return np.dstack([out, alpha])
