"""Opt-in regressions for omitted velocity bounds in perspective particle systems."""
import json
import os
from pathlib import Path
import tempfile
import unittest

from scene_render import render_scene


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics integration tests')
class ParticleVelocityDefaults(unittest.TestCase):
    def test_omitted_3d_velocity_moves_particles_but_explicit_zero_does_not(self):
        with tempfile.TemporaryDirectory(prefix='lwe-particle-defaults-') as directory:
            root = Path(directory)
            (root / 'particles').mkdir()
            (root / 'materials').mkdir()
            velocity = {'name': 'velocityrandom'}
            definition = {
                'maxcount': 50, 'material': 'materials/probe.json',
                'emitter': [{'name': 'sphererandom', 'rate': 50,
                             'distancemin': 0, 'distancemax': 0}],
                'initializer': [{'name': 'lifetimerandom', 'min': 10, 'max': 10},
                                {'name': 'sizerandom', 'min': .25, 'max': .25}, velocity],
                'operator': [{'name': 'movement', 'gravity': '0 0 0', 'drag': 0}],
                'renderer': [{'name': 'sprite'}]}
            (root / 'materials/probe.json').write_text(json.dumps({'passes': [{
                'shader': 'genericparticle', 'textures': ['util/white'],
                'blending': 'normal', 'cullmode': 'nocull',
                'depthtest': 'enabled', 'depthwrite': 'disabled'}]}))
            scene = {
                'camera': {'eye': '0 0 10', 'center': '0 0 0', 'up': '0 1 0'},
                'general': {'orthogonalprojection': None, 'fov': 50, 'nearz': .1,
                            'clearcolor': '0 0 0', 'bloom': False},
                'objects': [{'id': 1, 'name': 'Bubbles', 'particle': 'particles/probe.json'}]}
            # Windows supplies (-1,-1,-1) to (1,1,1) only for missing bounds.
            for moving in (True, False):
                if not moving:
                    velocity.update(min='0 0 0', max='0 0 0')
                (root / 'particles/probe.json').write_text(json.dumps(definition))
                frame, _ = render_scene(self, root, scene, frames=15)
                box = frame.getbbox()
                self.assertIsNotNone(box)
                for span in (box[2] - box[0], box[3] - box[1]):
                    if moving:
                        self.assertGreater(span, 12)
                        self.assertLess(span, 96)
                    else:
                        self.assertLess(span, 8)
                (root / 'frame.png').unlink()


if __name__ == '__main__':
    unittest.main()
