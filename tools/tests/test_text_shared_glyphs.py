"""Embedded font atlas sharing across text layers."""
import os
from pathlib import Path
import tempfile
import unittest

from scene_render import render_scene


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics integration tests')
class SharedGlyphs(unittest.TestCase):
    def test_matching_embedded_fonts_share_initial_and_scripted_glyphs(self):
        from PIL import ImageChops

        # With this face and size the ten digits end exactly at column 512.
        # The wrapped gutter must affect the same glyph in both layers.
        with tempfile.TemporaryDirectory(prefix='lwe-text-page-') as directory:
            scene = {
                'camera': {'eye': '0 0 0', 'center': '0 0 -1', 'up': '0 1 0'},
                'general': {'orthogonalprojection': {'width': 640, 'height': 360},
                            'clearcolor': '0 0 0', 'camerafade': False, 'bloom': False},
                'objects': [
                    {'id': i + 1, 'name': f'Digits {i}', 'origin': f'320 {90 + i * 180} 0',
                     'pointsize': 25.875, 'font': 'fonts/NotoSans-Regular.ttf',
                     'text': {'value': digit, 'script': "export function update() { return '0123456789'; }"},
                     'color': '1 1 1', 'alpha': 1}
                    for i, digit in enumerate(('0', '9'))
                ]}
            frame, _ = render_scene(self, Path(directory), scene, window_geometry='0x0x640x360',
                                    extra_args=('--msaa', 'off'))
            top, bottom = frame.crop((0, 0, 640, 180)), frame.crop((0, 180, 640, 360))
            self.assertIsNotNone(top.getbbox())
            self.assertIsNone(ImageChops.difference(top, bottom).getbbox())


if __name__ == '__main__':
    unittest.main()
