"""A standalone linear-dodge image samples authored mips at scene scale."""
import io
import json
import os
from pathlib import Path
import struct
import tempfile
import unittest

from PIL import Image
from scene_render import render_scene


def write_texture(path, levels, *, encoded=False, fog=False):
    size = 1 << (levels - 1)
    data = bytearray(b"TEXV0005\0TEXI0001\0")
    data.extend(struct.pack("<7I", 0, 2, size, size, size, size, 0))
    if encoded:
        data.extend(b"TEXB0003\0" + struct.pack("<3I", 1, 13, levels))
    else:
        data.extend(b"TEXB0001\0" + struct.pack("<2I", 1, levels))
    for level in range(levels):
        color = (64, 0, 0, 255) if level == 0 else (0, 64, 0, 255)
        width = size >> level
        if encoded:
            output = io.BytesIO()
            Image.new("RGBA", (width, width), color).save(output, format="PNG")
            pixels = output.getvalue()
            data.extend(struct.pack("<5I", width, width, 0, 0, len(pixels)))
        else:
            pixels = bytes(color) * (width * width)
            if fog:
                pixels = b"".join(bytes((255, 255, 255, n % 256)) for n in range(width * width))
            data.extend(struct.pack("<3I", width, width, len(pixels)))
        data.extend(pixels)
    path.write_bytes(data)


@unittest.skipUnless(os.environ.get("LWE_TEST_BINARY"), "Set LWE_TEST_BINARY for graphics tests")
class ImageLinearDodgeMips(unittest.TestCase):
    def test_linear_dodge_uses_projected_mip_and_applies_opacity_once(self):
        with tempfile.TemporaryDirectory(prefix="lwe-linear-dodge-mips-") as directory:
            root = Path(directory)
            (root / "models").mkdir()
            (root / "materials").mkdir()
            write_texture(root / "materials/large.tex", levels=8, encoded=True)
            write_texture(root / "materials/small.tex", levels=5)
            write_texture(root / "materials/fog.tex", levels=6, fog=True)
            objects = []
            for index, (center, size, texture, blend, mode, opacity) in enumerate((
                (60, 40, "large", "translucent", 31, .5),
                (160, 40, "large", "additive", 0, .5),
                (260, 32, "small", "translucent", 31, 1.25),
            ), start=1):
                material = f"materials/{index}.json"
                (root / material).write_text(json.dumps({"passes": [{
                    "shader": "genericimage4", "textures": [texture], "blending": blend,
                    "cullmode": "nocull", "depthtest": "disabled", "depthwrite": "disabled",
                }]}))
                (root / f"models/{index}.json").write_text(json.dumps({"autosize": True, "material": material}))
                objects.append({
                    "name": f"Control {index}", "id": index, "image": f"models/{index}.json", "origin": f"{center} 90 0",
                    "size": f"{size} {size}", "colorBlendMode": mode, "alpha": opacity,
                })
            # A separate consumer still sees the original layer-local composite.
            (root / "materials/consumer.json").write_text(json.dumps({"passes": [{
                "shader": "genericimage4", "textures": ["_rt_imageLayerComposite_1_a"],
                "blending": "normal", "cullmode": "nocull",
                "depthtest": "disabled", "depthwrite": "disabled",
            }]}))
            (root / "models/consumer.json").write_text(json.dumps({
                "material": "materials/consumer.json",
            }))
            objects.append({
                "name": "Retained source consumer", "id": 4, "image": "models/consumer.json", "origin": "60 35 0",
                "size": "40 40", "dependencies": [1],
            })
            # A fractional fog tint exposes the difference between applying opacity
            # in the shader and passing straight alpha to the fixed-function blend.
            for index, mode in enumerate((31, 0), start=5):
                material = f"materials/{index}.json"
                (root / material).write_text(json.dumps({"passes": [{
                    "shader": "genericimage4", "textures": ["fog"],
                    "blending": "translucent" if mode else "additive",
                    "cullmode": "nocull", "depthtest": "disabled", "depthwrite": "disabled",
                }]}))
                (root / f"models/{index}.json").write_text(json.dumps({"autosize": True, "material": material}))
                objects.append({
                    "name": f"Fog {index}", "id": index, "image": f"models/{index}.json",
                    "origin": f"{160 + 100 * (index - 5)} 35 0", "size": "32 32",
                    "colorBlendMode": mode, "alpha": .23999999, "color": "1 .77255 .63529",
                })
            scene = {
                "version": 5,
                "camera": {"eye": "0 0 0", "center": "0 0 -1", "up": "0 1 0"},
                "general": {"orthogonalprojection": {"width": 320, "height": 180},
                            "clearcolor": "0.0627451 0.1254902 0.1882353",
                            "clearenabled": True, "bloom": False, "camerafade": False},
                "objects": objects,
            }
            frame, _ = render_scene(self, root, scene, extra_args=("--msaa", "off"))
            counters = json.loads((root / "health.json").read_text())["counters"]
            self.assertGreaterEqual(counters.get("texture.stream_temporary", 0), 1)
            self.assertGreaterEqual(counters.get("texture.stream_complete", 0), 1)
            self.assertEqual(frame.getpixel((160, 90)), (16, 64, 48))
            self.assertEqual(frame.getpixel((60, 90)), (16, 64, 48))
            self.assertEqual(frame.getpixel((260, 90)), (96, 32, 48))
            self.assertEqual(frame.getpixel((60, 145)), (64, 0, 0))
            self.assertEqual(frame.crop((145, 130, 175, 160)), frame.crop((245, 130, 275, 160)))
            self.assertEqual(frame.getpixel((10, 10)), (16, 32, 48))


if __name__ == "__main__":
    unittest.main()
