"""Exercise the authored primary TEX cursor through SceneScript and rendering."""
import json
import os
from pathlib import Path
import re
import struct
import tempfile
import unittest

from scene_render import render_scene


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics tests')
class TextureAnimationStep(unittest.TestCase):
    def test_ragged_frames_keep_one_slot_per_update_after_a_stall(self):
        durations = [0, .09, .026, 0, 0, .115]
        durations = [struct.unpack("<f", struct.pack("<f", value))[0] for value in durations]
        with tempfile.TemporaryDirectory(prefix="tex-step-") as directory:
            root = Path(directory)
            (root / "models").mkdir()
            (root / "materials").mkdir()
            pixels = b"".join(bytes((32 * i, 224 - 32 * i, 160, 255)) * 8 for i in range(len(durations))) * 8
            width = 8 * len(durations)
            texture = b"TEXV0005\0TEXI0001\0" + struct.pack("<7I", 0, 7, width, 8, 8, 8, 0)
            texture += b"TEXB0001\0" + struct.pack("<5I", 1, 1, width, 8, len(pixels)) + pixels
            texture += b"TEXS0003\0" + struct.pack("<3I", len(durations), 8, 8)
            for index, duration in enumerate(durations):
                texture += struct.pack("<I7f", 0, duration, index * 8, 0, 8, 0, 0, 8)
            (root / "materials/sprite.tex").write_bytes(texture)
            (root / "models/sprite.json").write_text(json.dumps({"material": "materials/sprite.json"}))
            (root / "materials/sprite.json").write_text(json.dumps({"passes": [{
                "shader": "genericimage2", "textures": ["sprite"], "combos": {"spritesheet": 1},
                "blending": "normal", "depthtest": "disabled", "depthwrite": "disabled", "cullmode": "nocull",
            }]}))
            scene = {
                "camera": {"eye": "160 90 1", "center": "160 90 0", "up": "0 1 0"},
                "general": {"orthogonalprojection": {"width": 320, "height": 180}, "bloom": False},
                "objects": [{
                    "id": 1, "name": "Animated image", "image": "models/sprite.json",
                    "origin": "160 90 0", "size": "64 64",
                    "visible": {"value": True, "script": """
let n = 0;
export function update(value) {
    const animation = thisLayer.getTextureAnimation();
    if (n < 28) {
        console.log('TEX_STEP ' + JSON.stringify([n, engine.frametime, animation.getFrame()]));
        if (n === 1 || n === 4 || n === 13) {
            const end = Date.now() + 280;
            while (Date.now() < end) {}
        }
    } else if (n === 28) {
        animation.pause();
        console.log('TEX_MANUAL ' + JSON.stringify([animation.isPlaying(), animation.getFrame()]));
        animation.setFrame(3);
        console.log('TEX_MANUAL ' + JSON.stringify([animation.isPlaying(), animation.getFrame()]));
    }
    const visible = n < 8 || n >= 12;
    ++n;
    return visible;
}
"""},
                }],
            }
            frame, output = render_scene(self, root, scene, frames=38, fps=50)
            samples = [json.loads(match) for match in re.findall(r"TEX_STEP (\[[^\n]+?\])", output)]
            self.assertEqual([sample[0] for sample in samples], list(range(28)), output)
            self.assertGreaterEqual(sum(dt >= .24 for _, dt, _ in samples), 3, samples)
            # The first update initializes the property during construction. The first
            # rendered tick then sees slot zero and submits the next slot with zero dt.
            self.assertEqual([sample[2] for sample in samples[:3]], [0, 0, 1])
            expected_slot, elapsed = 0, 0.0
            repeated = False
            for index, dt, slot in samples[1:]:
                self.assertEqual(slot, expected_slot, f"frame {index}, dt {dt}, elapsed within slot {elapsed}")
                if 8 <= index < 12:
                    continue
                elapsed += 0.0 if index == 1 else dt
                if elapsed >= durations[slot]:
                    expected_slot = (slot + 1) % len(durations)
                    elapsed = min(elapsed - durations[slot], durations[expected_slot])
                    repeated |= expected_slot == 0
            self.assertTrue(repeated, samples)
            manual = [json.loads(match) for match in re.findall(r"TEX_MANUAL (\[[^\n]+?\])", output)]
            self.assertEqual(manual, [[False, expected_slot], [False, 3]])
            self.assertEqual(frame.getpixel((160, 90)), (96, 128, 160))


if __name__ == "__main__":
    unittest.main()
