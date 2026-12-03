"""Filtered images pick the same mips as stock, which samples through Vulkan."""
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import unittest

from scene_render import render_scene

CLAMP, NO_INTERPOLATION = 2, 1


def write_texture(path, flags):
    data = bytearray(b"TEXV0005\0TEXI0001\0")
    data.extend(struct.pack("<7I", 0, flags, 128, 128, 128, 128, 0))
    data.extend(b"TEXB0001\0" + struct.pack("<2I", 1, 8))
    for level in range(8):
        width = 128 >> level
        pixels = bytes((200, 0, 0, 255) if level == 0 else (0, 200, 0, 255)) * (width * width)
        data.extend(struct.pack("<3I", width, width, len(pixels)) + pixels)
    path.write_bytes(data)


@unittest.skipUnless(os.environ.get("LWE_TEST_BINARY"), "Set LWE_TEST_BINARY for graphics tests")
@unittest.skipUnless(shutil.which("glxinfo"), "glxinfo identifies the driver")
class TextureMipSelection(unittest.TestCase):
    def test_filtered_images_match_stock_and_unfiltered_images_stay_on_the_nearest_mip(self):
        info = subprocess.run(["glxinfo", "-B"], capture_output=True, text=True, check=True).stdout
        nvidia = re.search(r"OpenGL vendor string: (.*)", info)[1] == "NVIDIA Corporation"
        with tempfile.TemporaryDirectory(prefix="lwe-mip-selection-") as directory:
            root = Path(directory)
            (root / "models").mkdir()
            (root / "materials").mkdir()
            objects = []
            # Drawn 2^0.25 and 2^0.4 times smaller than the image: the exact mips are 0.25 and 0.4.
            for index, (center, mip, flags) in enumerate((
                (80, .25, CLAMP), (240, .4, CLAMP | NO_INTERPOLATION),
            ), start=1):
                write_texture(root / f"materials/{index}.tex", flags)
                size = 128 / 2 ** mip
                (root / f"materials/{index}.json").write_text(json.dumps({"passes": [{
                    "shader": "genericimage4", "textures": [str(index)], "blending": "normal",
                    "cullmode": "nocull", "depthtest": "disabled", "depthwrite": "disabled",
                }]}))
                (root / f"models/{index}.json").write_text(json.dumps(
                    {"autosize": True, "material": f"materials/{index}.json"}))
                objects.append({
                    "name": f"Image {index}", "id": index, "image": f"models/{index}.json",
                    "origin": f"{center} 90 0", "size": f"{size} {size}",
                })
            scene = {
                "version": 5,
                "camera": {"eye": "0 0 0", "center": "0 0 -1", "up": "0 1 0"},
                "general": {"orthogonalprojection": {"width": 320, "height": 180}, "clearcolor": "0 0 0",
                            "clearenabled": True, "bloom": False, "camerafade": False},
                "objects": objects,
            }
            frame, _ = render_scene(self, root, scene, extra_args=("--msaa", "off"))
            red, green, _ = frame.getpixel((80, 90))
            if nvidia:  # Vulkan blends exactly half of mip 1 here.
                self.assertAlmostEqual(red, 100, delta=2)
                self.assertAlmostEqual(green, 100, delta=2)
            else:  # OpenGL and Vulkan agree on about a quarter, so nothing may be added.
                self.assertLess(green, 75)
            self.assertEqual(frame.getpixel((240, 90)), (200, 0, 0))


if __name__ == "__main__":
    unittest.main()
