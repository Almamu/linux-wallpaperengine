"""Orthographic sprite trails must preserve the native texture basis."""
import json
import os
from pathlib import Path
import tempfile
import unittest

from scene_render import render_scene


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics integration tests')
class ParticleSpriteTrailUV(unittest.TestCase):
    def test_rightward_trail_u_increases_down_the_screen(self):
        with tempfile.TemporaryDirectory(prefix='lwe-sprite-trail-uv-') as directory:
            root = Path(directory)
            for folder in ('materials', 'particles', 'shaders'):
                (root / folder).mkdir()
            (root / 'materials/probe.json').write_text(json.dumps({'passes': [{
                'shader': 'genericparticle', 'textures': ['util/white'], 'blending': 'normal',
                'cullmode': 'normal', 'depthtest': 'disabled', 'depthwrite': 'disabled'}]}))
            # Keep the installed vertex shader. Blue marks coverage, red and green encode U and V.
            (root / 'shaders/genericparticle.frag').write_text("""varying vec2 v_TexCoord;
void main() { gl_FragColor = vec4(step(vec2(0.5), v_TexCoord), 1.0, 1.0); }
""")
            # Give the trail a direction without integrating movement between frames.
            (root / 'particles/probe.json').write_text(json.dumps({
                'maxcount': 1, 'flags': 0, 'material': 'materials/probe.json',
                'emitter': [{'name': 'sphererandom', 'rate': 100, 'distancemin': 0, 'distancemax': 0}],
                'initializer': [{'name': 'lifetimerandom', 'min': 100, 'max': 100},
                                {'name': 'sizerandom', 'min': 80, 'max': 80},
                                {'name': 'velocityrandom', 'min': '200 0 0', 'max': '200 0 0'}],
                'operator': [{'name': 'angularmovement', 'force': '0 0 0', 'drag': 0}],
                'renderer': [{'name': 'spritetrail', 'length': .01, 'minlength': 2, 'maxlength': 2}]}))
            frame, _ = render_scene(self, root, {
                'camera': {'eye': '0 0 1', 'center': '0 0 0', 'up': '0 1 0'},
                'general': {'orthogonalprojection': {'width': 320, 'height': 180},
                            'clearcolor': '0 0 0', 'bloom': False, 'camerafade': False, 'hdr': False},
                'objects': [{'id': 1, 'name': 'Rightward trail', 'origin': '160 90 0',
                             'particle': 'particles/probe.json'}]}, frames=15, fps=30)

            # Native +X motion places U=0 at the top and V=0 at the right (head).
            for y, red in ((80, 0), (100, 255)):
                for x, green in ((140, 255), (180, 0)):
                    with self.subTest(x=x, y=y):
                        self.assertEqual(frame.getpixel((x, y)), (red, green, 255))


if __name__ == '__main__':
    unittest.main()
