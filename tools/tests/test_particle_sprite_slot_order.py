"""A recycled slot draws before the surviving translucent sprite."""
import json
import os
from pathlib import Path
import tempfile
import unittest

from scene_render import render_scene


def write_sprite_probe(root):
    for directory in ('particles', 'materials'):
        (root / directory).mkdir(parents=True, exist_ok=True)
    material = dict(passes=[dict(shader='genericparticle', textures=['util/white'],
        blending='translucent', depthtest='disabled', depthwrite='disabled', cullmode='nocull')])
    particle = dict(flags=0, maxcount=2, material='materials/probe.json',
        emitter=[dict(name='sphererandom', rate=0, distancemin=0, distancemax=0, speedmin=0, speedmax=0)],
        initializer=[dict(name='lifetimerandom', min=1, max=1),
                     dict(name='sizerandom', min=96, max=96),
                     dict(name='alpharandom', min=.5, max=.5),
                     dict(name='velocityrandom', min='32 0 0', max='32 0 0')],
        operator=[dict(name='movement', drag=0, gravity='0 0 0'),
                  dict(name='colorchange', starttime=.3, endtime=.6,
                       startvalue='0 0 1', endvalue='1 0 0')],
        renderer=[dict(name='sprite')])
    (root / 'materials/probe.json').write_text(json.dumps(material))
    (root / 'particles/probe.json').write_text(json.dumps(particle))
    # At step 19 the first birth has expired, leaving the second birth in slot 1.
    # Hold after step 22 with the replacement blue and the older survivor red.
    script = '''let ticks=0, steps=0;
export function update(value) {
    let p=thisLayer.instance;
    p.rate=0;
    if (++ticks>=8 && steps<22 && engine.frametime>.0001 && engine.frametime<.08) {
        p.rate=.0625/engine.frametime;
        if (steps===0 || steps===8 || steps===19) thisLayer.emitParticles(1);
        steps++;
    }
    return value;
}'''
    layer = dict(id=1, name='Translucent sprite slots', origin='160 90 0',
        particle='particles/probe.json', visible=dict(value=True, script=script),
        instanceoverride=dict(rate=0, size=1, alpha=1, lifetime=1, speed=1, count=1))
    return dict(camera=dict(eye='160 90 100', center='160 90 0', up='0 1 0'),
                general=dict(orthogonalprojection=dict(width=320, height=180), clearcolor='0 0 0',
                             bloom=False, hdr=False, camerapreview=True, camerafade=False),
                objects=[layer])


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics integration tests')
class ParticleSpriteSlotOrder(unittest.TestCase):
    def test_recycled_slot_draws_before_older_translucent_sprite(self):
        with tempfile.TemporaryDirectory(prefix='lwe-sprite-slot-order-') as directory:
            root = Path(directory)
            frame, _ = render_scene(self, root, write_sprite_probe(root), frames=90, fps=60,
                                    extra_args=('--msaa', 'off', '--post-processing', 'disabled'))

        # Motion leaves a pure-color witness on either side of the overlap.
        blue, overlap, red = [frame.getpixel((x, 90)) for x in (152, 176, 200)]
        samples = (blue, overlap, red)
        self.assertGreater(min(blue[2], red[0], overlap[2]), 24, samples)
        self.assertLessEqual(max(*blue[:2], *red[1:]), 4, samples)
        self.assertAlmostEqual(overlap[0], red[0], delta=3, msg=str(samples))
        self.assertLess(overlap[2], blue[2] - 12, samples)


if __name__ == '__main__':
    unittest.main()
