#!/usr/bin/python3
# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Assembles the GSI1 shaders of gpu-scene into a C header.

Regenerate with:

    /usr/bin/python3 external/linux/tests/gen-gpu-scene-shaders.py \
        --ghci-source /path/to/lumiere-gpu
"""

import argparse
import importlib.util
import os
import sys


def load_assembler(ghci_source):
    """Loads mk/gsi1asm.py from the given lumiere-gpu tree."""
    asm_path = os.path.join(ghci_source, "mk", "gsi1asm.py")
    if not os.path.isfile(asm_path):
        raise SystemExit("gen-gpu-scene-shaders: missing %s" % asm_path)
    spec = importlib.util.spec_from_file_location("gsi1asm", asm_path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def encode_dwords(gsi1asm, src_path):
    """Encodes a GSI1 source file into little-endian 32-bit instruction words."""
    with open(src_path, "r", encoding="utf-8") as stream:
        words64 = gsi1asm.encode(stream.read())
    dwords = []
    for word in words64:
        dwords.append(word & 0xFFFFFFFF)
        dwords.append((word >> 32) & 0xFFFFFFFF)
    return dwords


def format_array(name, dwords):
    """Formats a static const uint32_t C array initializer."""
    lines = ["static const uint32_t %s[%d] = {" % (name, len(dwords))]
    for i in range(0, len(dwords), 4):
        chunk = ", ".join("0x%08XU" % w for w in dwords[i:i + 4])
        suffix = "," if i + 4 < len(dwords) else ""
        lines.append("\t%s%s" % (chunk, suffix))
    lines.append("};")
    return "\n".join(lines)


def main():
    """Assembles the vertex and fragment shaders and writes gpu-scene-shaders.h."""
    here = os.path.dirname(os.path.abspath(__file__))
    parser = argparse.ArgumentParser(
        description="Assemble gpu-scene GSI1 shaders into gpu-scene-shaders.h")
    parser.add_argument(
        "--ghci-source",
        required=True,
        help="Path to the lumiere-gpu source tree containing mk/gsi1asm.py")
    parser.add_argument(
        "--vs",
        default=os.path.join(here, "gpu-scene-vs.gsi1"),
        help="Vertex shader GSI1 source file")
    parser.add_argument(
        "--fs",
        default=os.path.join(here, "gpu-scene-fs.gsi1"),
        help="Fragment shader GSI1 source file")
    parser.add_argument(
        "--tex-vs",
        default=os.path.join(here, "gpu-scene-tex-vs.gsi1"),
        help="Textured vertex shader GSI1 source file")
    parser.add_argument(
        "--tex-fs",
        default=os.path.join(here, "gpu-scene-tex-fs.gsi1"),
        help="Nearest textured fragment shader GSI1 source file")
    parser.add_argument(
        "--tex-smooth-fs",
        default=os.path.join(here, "gpu-scene-tex-smooth-fs.gsi1"),
        help="Four-texel shader interpolation fragment shader GSI1 source file")
    parser.add_argument(
        "--out",
        default=os.path.join(here, "gpu-scene-shaders.h"),
        help="Output C header path")
    args = parser.parse_args()

    gsi1asm = load_assembler(args.ghci_source)
    vs_dwords = encode_dwords(gsi1asm, args.vs)
    fs_dwords = encode_dwords(gsi1asm, args.fs)
    tex_vs_dwords = encode_dwords(gsi1asm, args.tex_vs)
    tex_fs_dwords = encode_dwords(gsi1asm, args.tex_fs)
    tex_smooth_fs_dwords = encode_dwords(gsi1asm, args.tex_smooth_fs)

    header = """/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pre-assembled GSI1 shader binaries for gpu-scene.
 *
 * Generated from external/linux/tests/gpu-scene-vs.gsi1,
 * gpu-scene-fs.gsi1, gpu-scene-tex-vs.gsi1, gpu-scene-tex-fs.gsi1,
 * and gpu-scene-tex-smooth-fs.gsi1.
 *
 * Regenerate with:
 *     /usr/bin/python3 external/linux/tests/gen-gpu-scene-shaders.py \\
 *         --ghci-source /path/to/lumiere-gpu
 */

#ifndef GPU_SCENE_SHADERS_H
#define GPU_SCENE_SHADERS_H

#include <stdint.h>

#define GPU_SCENE_VS_REGS\t\t20U
#define GPU_SCENE_FS_REGS\t\t16U
#define GPU_SCENE_VARYING_VEC4\t\t1U
#define GPU_SCENE_TEX_VS_REGS\t\t20U
#define GPU_SCENE_TEX_FS_REGS\t\t24U
#define GPU_SCENE_TEX_SMOOTH_FS_REGS\t24U
#define GPU_SCENE_TEX_VARYING_VEC4\t1U

%s

%s

%s

%s

%s

#endif /* GPU_SCENE_SHADERS_H */
""" % (format_array("gpu_scene_vs_words", vs_dwords),
       format_array("gpu_scene_fs_words", fs_dwords),
       format_array("gpu_scene_tex_vs_words", tex_vs_dwords),
       format_array("gpu_scene_tex_fs_words", tex_fs_dwords),
       format_array("gpu_scene_tex_smooth_fs_words", tex_smooth_fs_dwords))

    with open(args.out, "w", encoding="utf-8") as stream:
        stream.write(header)

    print("gen-gpu-scene-shaders: VS %d, FS %d, TEX_VS %d, TEX_FS %d, TEX_SMOOTH_FS %d insns -> %s" % (
        len(vs_dwords) // 2, len(fs_dwords) // 2,
        len(tex_vs_dwords) // 2, len(tex_fs_dwords) // 2,
        len(tex_smooth_fs_dwords) // 2,
        args.out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
