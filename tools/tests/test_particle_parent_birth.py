"""A scripted scene parent supplies different poses to automatic births and draws."""
import json
import os
from pathlib import Path
import tempfile
import unittest

from scene_render import render_scene


def write_probe(root, manual):
    (root / 'particles').mkdir()
    (root / 'materials').mkdir()
    (root / 'materials/white.json').write_text(json.dumps({'passes': [{
        'shader': 'genericparticle', 'textures': ['util/white'], 'blending': 'normal',
        'cullmode': 'nocull', 'depthtest': 'disabled', 'depthwrite': 'disabled',
    }]}))
    (root / 'particles/birth.json').write_text(json.dumps({
        'flags': 1, 'maxcount': 1, 'material': 'materials/white.json',
        'emitter': [{'name': 'sphererandom', 'instantaneous': int(not manual), 'rate': 0,
                     'distancemin': 0, 'distancemax': 0, 'speedmin': 0, 'speedmax': 0}],
        'initializer': [{'name': 'lifetimerandom', 'min': 10, 'max': 10},
                        {'name': 'sizerandom', 'min': 20, 'max': 20}],
        'renderer': [{'name': 'sprite'}],
    }))
    action = ('thisLayer.origin = value; thisScene.getLayer("Birth").emitParticles(1);' if manual else
              'thisScene.getLayer("Birth").visible = true;')
    script = '''
let ticks = 0;
export function update(value) {
    // Publish the first pose on a real simulation tick before enabling the birth.
    if (ticks < 2 && engine.frametime < .001) return value;
    ++ticks;
    value.x = ticks === 1 ? 104 : ticks % 2 === 0 ? 184 : 232;
    thisScene.getLayer("Reference").origin = new Vec3(value.x + 16, 150, 0);
    if (ticks === 2) { BIRTH_ACTION }
    return value;
}
'''.replace('BIRTH_ACTION', action)
    marker = {'image': 'models/util/solidlayer.json', 'size': '12 12', 'color': '1 1 1'}
    return {
        'camera': {'eye': '160 90 100', 'center': '160 90 0', 'up': '0 1 0'},
        'general': {'orthogonalprojection': {'width': 320, 'height': 180},
                    'clearcolor': '0 0 0', 'bloom': False},
        'objects': [
            {'id': 1, 'name': 'Parent', 'origin': {'value': '40 0 0', 'script': script}},
            {'id': 2, 'name': 'Birth', 'particle': 'particles/birth.json',
             'parent': 1, 'origin': '16 90 0', 'visible': manual},
            dict(marker, id=3, name='Child marker', parent=1, origin='16 30 0'),
            dict(marker, id=4, name='Reference', origin='56 150 0'),
        ],
    }


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics tests')
class ParticleParentBirth(unittest.TestCase):
    def check_birth(self, *, manual):
        with tempfile.TemporaryDirectory(prefix='lwe-parent-birth-') as directory:
            root = Path(directory)
            frame, _ = render_scene(self, root, write_probe(root, manual), frames=8, fps=30)
        centers = []
        for top, bottom in ((0, 60), (60, 120), (120, 180)):
            bounds = frame.crop((0, top, 320, bottom)).getbbox()
            self.assertIsNotNone(bounds, f'Missing marker in rows {top}–{bottom - 1}')
            centers.append((bounds[0] + bounds[2]) / 2)
        reference, birth, child = centers
        # The parent alternates between the two positions after the birth. The
        # unparented reference and the child must draw at the same current pose.
        self.assertIn(round(reference), (200, 248))
        self.assertAlmostEqual(child, reference, delta=1, msg='Drawing must use the current parent pose')
        self.assertAlmostEqual(birth, 120, delta=1, msg='Birth must use the pre-script parent pose')

    def test_automatic_birth_uses_pre_script_parent_pose(self):
        self.check_birth(manual=False)

    def test_manual_birth_keeps_its_saved_pose(self):
        self.check_birth(manual=True)


if __name__ == '__main__':
    unittest.main()
