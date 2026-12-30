"""Check that an orthographic screen sprite stays camera-facing under layer yaw."""
import json
import os
from pathlib import Path
import tempfile
import unittest

from scene_render import render_scene


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics tests')
class ParticleScreenTilt(unittest.TestCase):
    def test_virtual_sprite_preserves_pitch_and_cropped_eye_distance(self):
        with tempfile.TemporaryDirectory(prefix='particle-screen-') as directory:
            root = Path(directory)
            (root / 'shaders').mkdir()
            # Encode pitch in red and an exact match to the captured virtual eye in green.
            (root / 'shaders/genericparticle.vert').write_text('''
attribute vec4 a_TexCoordVec4;
attribute vec2 a_TexCoordC2;
uniform mat4 g_ModelViewProjectionMatrix;
varying vec2 v_Check;
void main() {
    gl_Position = vec4(a_TexCoordVec4.xy - 0.5, 0.0, 1.0);
    // The visible span is 3000 / (16/9) = 1687.5. Compare before interpolation.
    float eye = g_ModelViewProjectionMatrix[3].w;
    v_Check = vec2(a_TexCoordC2.x, eye == 773.15447998046875 ? 1.0 : 0.0);
}''')
            (root / 'shaders/genericparticle.frag').write_text('''
varying vec2 v_Check;
void main() { gl_FragColor = vec4(0.5 + v_Check.x, v_Check.y, 0.0, 1.0); }''')
            (root / 'particles').mkdir()
            (root / 'materials').mkdir()
            (root / 'particles/probe.json').write_text(json.dumps({
                'flags': 4, 'maxcount': 1, 'material': 'materials/probe.json',
                'emitter': [{'name': 'sphererandom', 'rate': 10, 'distancemin': 0, 'distancemax': 0}],
                'initializer': [{'name': 'lifetimerandom', 'min': 10, 'max': 10},
                                {'name': 'sizerandom', 'min': 20, 'max': 20},
                                {'name': 'rotationrandom', 'min': '0.25 0 0', 'max': '0.25 0 0'},
                                {'name': 'velocityrandom', 'min': '0 0 0', 'max': '0 0 0'}],
                'renderer': [{'name': 'sprite'}],
            }))
            (root / 'materials/probe.json').write_text(json.dumps({'passes': [{
                'shader': 'genericparticle', 'textures': ['util/white'], 'blending': 'normal',
                'cullmode': 'nocull', 'depthtest': 'disabled', 'depthwrite': 'disabled',
            }]}))
            image, _ = render_scene(self, root, {
                'camera': {'eye': '0 0 1', 'center': '0 0 0', 'up': '0 1 0'},
                'general': {'orthogonalprojection': {'width': 3000, 'height': 1688},
                            'clearcolor': '0 0 0', 'bloom': False},
                'objects': [{'id': 1, 'name': 'Pitch', 'particle': 'particles/probe.json', 'origin': '1500 844 0'}],
            })
            self.assertAlmostEqual(image.getpixel((160, 90))[0], round(0.75 * 255), delta=1)
            self.assertEqual(image.getpixel((160, 90))[1], 255)

    def test_screen_sprite_keeps_its_width_when_yawed(self):
        with tempfile.TemporaryDirectory(prefix='particle-screen-') as directory:
            root = Path(directory)
            (root / 'particles').mkdir()
            (root / 'materials').mkdir()
            (root / 'particles/probe.json').write_text(json.dumps({
                'maxcount': 1, 'material': 'materials/probe.json',
                'emitter': [{'name': 'sphererandom', 'rate': 10, 'distancemin': 0, 'distancemax': 0}],
                'initializer': [{'name': 'lifetimerandom', 'min': 10, 'max': 10},
                                {'name': 'sizerandom', 'min': 20, 'max': 20},
                                {'name': 'velocityrandom', 'min': '0 0 0', 'max': '0 0 0'}],
                'renderer': [{'name': 'sprite'}],
            }))
            (root / 'materials/probe.json').write_text(json.dumps({'passes': [{
                'shader': 'genericparticle', 'textures': ['util/white'], 'blending': 'normal',
                'cullmode': 'nocull', 'depthtest': 'disabled', 'depthwrite': 'disabled',
            }]}))
            image, _ = render_scene(self, root, {
                'camera': {'eye': '0 0 1', 'center': '0 0 0', 'up': '0 1 0'},
                'general': {'orthogonalprojection': {'width': 320, 'height': 180},
                            'clearcolor': '0 0 0', 'bloom': False},
                'objects': [
                    {'id': 1, 'name': 'Flat', 'particle': 'particles/probe.json', 'origin': '80 90 0'},
                    {'id': 2, 'name': 'Tilted', 'particle': 'particles/probe.json',
                     'origin': '240 90 0', 'angles': '0 0.785398 0'},
                ],
            })
            flat = image.crop((0, 0, 160, 180)).getbbox()
            tilted = image.crop((160, 0, 320, 180)).getbbox()
            self.assertIsNotNone(flat)
            self.assertEqual(tilted, flat)


if __name__ == '__main__':
    unittest.main()
