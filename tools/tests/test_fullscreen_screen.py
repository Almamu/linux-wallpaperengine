"""A stock empty fullscreen Screen layer blends the live scene with itself."""
import os
from pathlib import Path
import tempfile
import unittest

from scene_render import render_scene


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics tests')
class FullscreenScreen(unittest.TestCase):
    def test_empty_fullscreen_screen_blends_live_background(self):
        scene = {'camera': {'eye': '0 0 1', 'center': '0 0 0', 'up': '0 1 0'},
                 'general': {'orthogonalprojection': {'width': 320, 'height': 180},
                             'clearcolor': '.22 .36 .55', 'bloom': False},
                 'objects': [{'id': 1, 'name': 'Painted backdrop',
                              'image': 'models/util/solidlayer.json', 'origin': '80 90 0',
                              'size': '64 64', 'color': '.66 .18 .27'}]}
        with tempfile.TemporaryDirectory(prefix='lwe-fullscreen-screen-') as directory:
            root = Path(directory)
            options = ('--msaa', 'off', '--post-processing', 'disabled')
            backdrop, _ = render_scene(self, root / 'backdrop', scene, extra_args=options)
            scene['objects'].append({'id': 2, 'name': 'Fullscreen Screen',
                                     'image': 'models/util/fullscreenlayer.json', 'colorBlendMode': 7})
            blended, _ = render_scene(self, root / 'screen', scene, extra_args=options)
            for point, backdrop_rgb in (((20, 90), (56, 92, 140)), ((80, 90), (130, 61, 93))):
                with self.subTest(point=point):
                    rgb = backdrop.getpixel(point)
                    for actual, expected in zip(rgb, backdrop_rgb):
                        self.assertAlmostEqual(actual, expected, delta=2)
                    expected_rgb = tuple(round(255 - (255 - channel) ** 2 / 255) for channel in rgb)
                    for actual, expected in zip(blended.getpixel(point), expected_rgb):
                        self.assertAlmostEqual(actual, expected, delta=2)


if __name__ == '__main__':
    unittest.main()
