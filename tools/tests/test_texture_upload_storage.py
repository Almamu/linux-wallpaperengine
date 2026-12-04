"""Textures reserve all their levels once: growing them one level at a time stalls the drawing thread."""
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest
from unittest import mock

from scene_render import render_scene

NO_INTERPOLATION, CLAMP = 1, 2
RGBA, DXT1, RG, R = 0, 7, 8, 9
SIZE = 208

# Records every picture upload that also (re)sizes the texture.
OBSERVER = r'''
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
typedef void (*Upload) (unsigned, int, int, int, int, int, unsigned, unsigned, const void*);
void glTexImage2D (unsigned target, int level, int internal, int width, int height, int border, unsigned format,
                   unsigned type, const void* pixels) {
    static Upload real;
    if (!real) real = (Upload) dlsym (RTLD_NEXT, "glTexImage2D");
    FILE* log = pixels ? fopen (getenv ("LWE_UPLOAD_LOG"), "a") : NULL;
    if (log) { fprintf (log, "%d %d\n", width, height); fclose (log); }
    real (target, level, internal, width, height, border, format, type, pixels);
}
'''


def level_pixels(texture_format, level, width):
    """Level 0 is red, level 1 is green, the rest are dark."""
    if texture_format == RGBA:
        color = ((200, 0, 0, 255), (0, 200, 0, 255))[level] if level < 2 else (9, 9, 9, 255)
        return bytes(color) * (width * width)
    if texture_format == DXT1:
        color = (0xF800, 0x07E0)[level] if level < 2 else 0
        return struct.pack("<2HI", color, color, 0) * (((width + 3) // 4) ** 2)
    if texture_format == RG:
        color = ((200, 255), (40, 255))[level] if level < 2 else (9, 255)
        return bytes(color) * (width * width)
    return bytes([(200, 40)[level] if level < 2 else 9]) * (width * width)


def write_texture(path, texture_format, widths):
    data = bytearray(b"TEXV0005\0TEXI0001\0")
    data.extend(struct.pack("<7I", texture_format, CLAMP | NO_INTERPOLATION, widths[0], widths[0], widths[0], widths[0], 0))
    data.extend(b"TEXB0001\0" + struct.pack("<2I", 1, len(widths)))
    for level, width in enumerate(widths):
        pixels = level_pixels(texture_format, level, width)
        data.extend(struct.pack("<3I", width, width, len(pixels)) + pixels)
    path.write_bytes(data)


@unittest.skipUnless(os.environ.get("LWE_TEST_BINARY"), "Set LWE_TEST_BINARY for graphics tests")
@unittest.skipUnless(shutil.which("cc"), "a C compiler builds the upload observer")
class TextureUploadStorage(unittest.TestCase):
    def render(self, textures):
        """Draw each texture full size, then half size, and return the frame and the resizing uploads."""
        with tempfile.TemporaryDirectory(prefix="lwe-upload-storage-") as directory:
            root = Path(directory)
            (root / "models").mkdir()
            (root / "materials").mkdir()
            objects = []
            for column, (texture_format, widths) in enumerate(textures):
                for row, size in enumerate((widths[0], widths[0] / 2)):
                    name = f"{column}-{row}"
                    write_texture(root / f"materials/{name}.tex", texture_format, widths)
                    (root / f"materials/{name}.json").write_text(json.dumps({"passes": [{
                        "shader": "genericimage4", "textures": [name], "blending": "normal",
                        "cullmode": "nocull", "depthtest": "disabled", "depthwrite": "disabled",
                    }]}))
                    (root / f"models/{name}.json").write_text(json.dumps(
                        {"autosize": True, "material": f"materials/{name}.json"}))
                    objects.append({
                        "name": name, "id": len(objects) + 1, "image": f"models/{name}.json",
                        "origin": f"{120 + 240 * column} {480 - 240 * row} 0", "size": f"{size} {size}",
                    })
            scene = {
                "version": 5,
                "camera": {"eye": "0 0 0", "center": "0 0 -1", "up": "0 1 0"},
                "general": {"orthogonalprojection": {"width": 960, "height": 600}, "clearcolor": "0 0 0",
                            "clearenabled": True, "bloom": False, "camerafade": False},
                "objects": objects,
            }
            (root / "observer.c").write_text(OBSERVER)
            subprocess.run(["cc", "-shared", "-fPIC", "-o", root / "observer.so", root / "observer.c", "-ldl"], check=True)
            log = root / "uploads.txt"
            log.touch()
            with mock.patch.dict(os.environ, LD_PRELOAD=str(root / "observer.so"), LWE_UPLOAD_LOG=str(log)):
                frame, _ = render_scene(self, root, scene, extra_args=("--msaa", "off"),
                                        window_geometry="0x0x960x600")
            return frame, {tuple(map(int, line.split())) for line in log.read_text().splitlines()}

    def test_complete_chains_reserve_every_level_once_and_keep_every_level(self):
        widths = [SIZE >> level for level in range(8)]
        frame, resizing = self.render([(RGBA, widths), (DXT1, widths), (RG, widths), (R, widths)])
        for x, full, half in ((120, (200, 0, 0), (0, 200, 0)), (360, (255, 0, 0), (0, 255, 0)),
                              (600, (200, 255, 0), (40, 255, 0)), (840, (200, 0, 0), (40, 0, 0))):
            self.assertEqual((frame.getpixel((x, 120)), frame.getpixel((x, 360))), (full, half))
        self.assertFalse(resizing & {(width, width) for width in widths[:6]}, "levels still resize the texture")

    def test_a_chain_that_does_not_halve_keeps_its_authored_sizes(self):
        _, resizing = self.render([(RGBA, [SIZE, 100, 52])])
        self.assertLessEqual({(SIZE, SIZE), (100, 100), (52, 52)}, resizing)


if __name__ == "__main__":
    unittest.main()
