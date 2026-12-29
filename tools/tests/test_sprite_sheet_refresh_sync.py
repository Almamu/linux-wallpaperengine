"""The authored sprite-sheet refresh switch paces scene frames on the first image."""
import json
import os
from pathlib import Path
from statistics import mean, median
import struct
import tempfile
import unittest

from scene_render import render_scene


PROBE = """
export function update(value) {
    console.log('SPRITE_REFRESH ' + JSON.stringify({dt: engine.frametime,
        time: engine.runtime, wall: Date.now()}));
    return value;
}
"""


def make_scene(root, flag, static_first, durations, paused):
    (root / 'models').mkdir()
    (root / 'materials').mkdir()
    colors = ((255, 0, 0, 255), (0, 255, 0, 255), (0, 0, 255, 255))
    pixels = b''.join(bytes(color) * 8 for color in colors) * 8
    texture = b'TEXV0005\0TEXI0001\0' + struct.pack('<7I', 0, 7, 24, 8, 8, 8, 0)
    texture += b'TEXB0001\0' + struct.pack('<5I', 1, 1, 24, 8, len(pixels)) + pixels
    texture += b'TEXS0003\0' + struct.pack('<3I', 3, 8, 8)
    for index, seconds in enumerate(durations):
        texture += struct.pack('<I7f', 0, seconds, index * 8, 0, 8, 0, 0, 8)
    (root / 'materials/sprite.tex').write_bytes(texture)
    (root / 'models/sprite.json').write_text(json.dumps({'material': 'materials/sprite.json'}))
    (root / 'materials/sprite.json').write_text(json.dumps({'passes': [{
        'shader': 'genericimage2', 'textures': ['sprite'], 'combos': {'spritesheet': 1},
        'blending': 'normal', 'depthtest': 'disabled', 'depthwrite': 'disabled', 'cullmode': 'nocull',
    }]}))
    script = PROBE
    if paused:
        script += """
export function init(value) {
    const animation = thisLayer.getTextureAnimation();
    animation.setFrame(1);
    animation.pause();
    return value;
}
"""
    first_image = {'id': 4, 'name': 'Synthetic animation', 'image': 'models/sprite.json',
                   'origin': '160 90 0', 'size': '64 64',
                   'visible': {'value': True, 'script': script}}
    objects = [first_image]
    if static_first:
        # Deliberately use a larger ID to distinguish authored order from ID order.
        objects.insert(0, {'id': 8, 'name': 'Static solid', 'image': 'models/util/solidlayer.json',
                           'size': '64 64', 'origin': '160 90 0'})
    return {
        'camera': {'eye': '160 90 1', 'center': '160 90 0', 'up': '0 1 0'},
        'general': {'orthogonalprojection': {'width': 320, 'height': 180},
                    'bloom': False, 'spritesheetrefreshsync': flag},
        'objects': objects,
    }


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics tests')
class SpriteSheetRefreshSync(unittest.TestCase):
    def test_playing_seek_draws_selected_slot_before_advancing(self):
        with tempfile.TemporaryDirectory(prefix='lwe-sprite-seek-') as directory:
            root = Path(directory)
            scene = make_scene(root, False, False, (.2, 0, .2), False)
            scene['objects'][0]['visible']['script'] = """
let started = false;
export function update(value) {
    const animation = thisLayer.getTextureAnimation();
    if (started && engine.frametime > 0) console.log('BEFORE_SEEK ' + animation.getFrame());
    animation.setFrame(1);
    started = true;
    return value;
}
"""
            frame, output = render_scene(self, root, scene, frames=8, fps=50)
        # The green slot lasts zero seconds. A seek displays it for this draw.
        # On the next tick the script reads the blue slot before seeking again.
        reads = [int(line.split('BEFORE_SEEK ', 1)[1])
                 for line in output.splitlines() if 'BEFORE_SEEK ' in line]
        self.assertGreaterEqual(len(reads), 2, output)
        self.assertEqual(set(reads), {2})
        self.assertEqual(frame.getpixel((160, 90)), (0, 255, 0))

    def test_joined_image_uses_the_shared_rate(self):
        with tempfile.TemporaryDirectory(prefix='lwe-sprite-join-') as directory:
            root = Path(directory)
            scene = make_scene(root, False, False, (.05, .05, .05), False)
            layer = scene['objects'][0]
            scene['objects'].append(dict(layer, id=5, name='Peer', origin='240 90 0', visible=True))
            layer['visible']['script'] = """
export function update(value) {
    const a = thisLayer.getTextureAnimation();
    const b = thisScene.getLayer('Peer').getTextureAnimation();
    a.rate = 0;
    a.join();
    b.join();
    const joined = a.getFrame();
    a.rate = 1;
    console.log('JOINED_SLOTS ' + JSON.stringify([joined, a.getFrame(), b.getFrame()]));
    return value;
}
"""
            _, output = render_scene(self, root, scene, frames=16, fps=50)
        samples = [json.loads(line.split('JOINED_SLOTS ', 1)[1])
                   for line in output.splitlines() if 'JOINED_SLOTS ' in line]
        self.assertTrue(any(peer for _, _, peer in samples), output)
        for joined, unit_rate, peer in samples:
            self.assertEqual((joined, unit_rate), (peer, peer))

    def run_scene(self, flag, *, static_first=False, fps=60, durations=(.081, .12, .156), paused=False):
        with tempfile.TemporaryDirectory(prefix='lwe-sprite-sync-') as directory:
            root = Path(directory)
            scene = make_scene(root, flag, static_first, durations, paused)
            frame, output = render_scene(self, root, scene, frames=20, fps=fps)
        samples = [json.loads(line.split('SPRITE_REFRESH ', 1)[1])
                   for line in output.splitlines() if 'SPRITE_REFRESH ' in line]
        self.assertGreaterEqual(len(samples), 17, output)
        return samples[3:17], frame

    def test_flag_paces_updates_without_rescaling_scene_time(self):
        ordinary, _ = self.run_scene(False)
        synchronized, _ = self.run_scene(True)
        ordinary_period = median(sample['dt'] for sample in ordinary)
        synchronized_period = mean(sample['dt'] for sample in synchronized)
        self.assertLess(ordinary_period, .045, ordinary)
        self.assertGreater(synchronized_period, ordinary_period * 3, synchronized)
        self.assertLess(synchronized_period, .14, synchronized)
        self.assertTrue(any(.070 < sample['dt'] < .100 for sample in synchronized), synchronized)
        self.assertTrue(any(.138 < sample['dt'] < .180 for sample in synchronized), synchronized)
        elapsed = synchronized[-1]['time'] - synchronized[0]['time']
        wall = (synchronized[-1]['wall'] - synchronized[0]['wall']) / 1000.0
        self.assertAlmostEqual(elapsed, wall, delta=.035)

    def test_static_first_image_does_not_pace_to_later_animation(self):
        samples, _ = self.run_scene(True, static_first=True)
        self.assertLess(median(sample['dt'] for sample in samples), .045, samples)

    def test_zero_duration_texture_keeps_normal_cadence(self):
        samples, _ = self.run_scene(True, durations=(0, 0, 0))
        self.assertLess(median(sample['dt'] for sample in samples), .045, samples)

    def test_detached_displayed_slot_keeps_automatic_refresh_delay(self):
        samples, frame = self.run_scene(True, fps=30, durations=(.15, .235, .156), paused=True)
        self.assertEqual(frame.getpixel((160, 90)), (0, 255, 0))
        self.assertAlmostEqual(median(sample['dt'] for sample in samples), .15, delta=.020)

    def test_fps_budget_limits_a_fast_texture(self):
        samples, _ = self.run_scene(True, fps=8, durations=(.008, .008, .008))
        self.assertAlmostEqual(mean(sample['dt'] for sample in samples), .125, delta=.025)


if __name__ == '__main__':
    unittest.main()
