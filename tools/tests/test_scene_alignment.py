"""Orthographic Fit and Center honor scene scheme colors in the margins."""
import os
from pathlib import Path
import tempfile
import unittest

from scene_render import render_scene


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics tests')
class SceneAlignment(unittest.TestCase):
    def capture(self, mode, scheme=None, *, authored_scheme=True, full_canvas=True):
        scene = {
            'camera': {'eye': '240 150 1', 'center': '240 150 0', 'up': '0 1 0'},
            'general': {'orthogonalprojection': {'width': 480, 'height': 300},
                        'clearcolor': '1 0 0', 'bloom': False},
            'objects': [{'id': 4, 'name': 'Opaque image', 'image': 'models/util/solidlayer.json',
                         'origin': '240 150 0', 'size': '480 300', 'color': '0 0 1'}],
        }
        project = {'type': 'scene', 'file': 'scene.json', 'title': 'Scene alignment regression',
                   'general': {'properties': {'schemecolor': {'type': 'color', 'value': '0.796 0.416 0.557'}}}}
        if not authored_scheme:
            project['general']['properties'].pop('schemecolor')
        if not full_canvas:
            scene['objects'][0]['size'] = '64 64'
        args = ['--scaling', mode]
        if scheme is not None:
            args.extend(['--set-property', f'schemecolor={scheme}'])
        with tempfile.TemporaryDirectory(prefix='lwe-alignment-') as folder:
            frame, _ = render_scene(self, Path(folder), scene, frames=4, project=project,
                                    extra_args=args, window_geometry='0x0x640x360')
        self.assertEqual(frame.size, (640, 360))
        return frame

    def test_fit_uses_current_scheme_color_for_margins(self):
        for scheme, color in ((None, (203, 106, 142)), ('0.1 0.8 0.2', (25, 204, 51)),
                              ('0.5 0.3 0.9', (127, 76, 229)), ('0.1 0.05 0.15', (25, 13, 38))):
            with self.subTest(scheme=scheme):
                frame = self.capture('fit', scheme)
                self.assertEqual(frame.getpixel((31, 180)), color)
                self.assertEqual(frame.getpixel((32, 180)), (0, 0, 255))
                self.assertEqual(frame.getpixel((607, 180)), (0, 0, 255))
                self.assertEqual(frame.getpixel((608, 180)), color)

    def test_fit_without_an_authored_scheme_defaults_to_gray(self):
        frame = self.capture('fit', authored_scheme=False)
        self.assertEqual(frame.getpixel((31, 180)), (127, 127, 127))
        self.assertEqual(frame.getpixel((32, 180)), (0, 0, 255))

    def test_center_draws_an_unscaled_canvas(self):
        frame = self.capture('center')
        self.assertEqual(frame.getpixel((79, 180)), (203, 106, 142))
        self.assertEqual(frame.getpixel((80, 180)), (0, 0, 255))
        self.assertEqual(frame.getpixel((559, 180)), (0, 0, 255))
        self.assertEqual(frame.getpixel((560, 180)), (203, 106, 142))
        self.assertEqual(frame.getpixel((320, 29)), (203, 106, 142))
        self.assertEqual(frame.getpixel((320, 30)), (0, 0, 255))
        self.assertEqual(frame.getpixel((320, 329)), (0, 0, 255))
        self.assertEqual(frame.getpixel((320, 330)), (203, 106, 142))

    def test_unpainted_canvas_uses_the_mode_clear_color(self):
        for mode, background in (('fit', (25, 204, 51)), ('fill', (255, 0, 0)),
                                 ('stretch', (255, 0, 0))):
            with self.subTest(mode=mode):
                frame = self.capture(mode, '0.1 0.8 0.2', full_canvas=False)
                self.assertEqual(frame.getpixel((8, 180)), background)
                self.assertEqual(frame.getpixel((110, 180)), background)
                self.assertEqual(frame.getpixel((320, 180)), (0, 0, 255))


if __name__ == '__main__':
    unittest.main()
