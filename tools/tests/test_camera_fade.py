"""Scene-level legacy camera shots fade through the scheme color; camera layers cut."""
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import tempfile
import time
import unittest


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY') and shutil.which('import') and shutil.which('xdotool'),
                     'Set LWE_TEST_BINARY and install ImageMagick and xdotool for graphics tests')
class CameraFade(unittest.TestCase):
    def capture(self, shots, *, layer=False, fade=None, scheme='0.2 0.8 0.6', trace=False):
        general = {'clearcolor': '0 0 1', 'bloom': False}
        if fade is not None:
            general['camerafade'] = fade
        scene = {'camera': {'eye': '0 0 5', 'center': '0 0 0', 'up': '0 1 0'}, 'general': general, 'objects': []}
        if layer:
            scene['objects'].append({'id': 7, 'name': 'Camera', 'camera': 'default', 'origin': '0 0 5',
                                     'visible': True, 'path': 'scripts/camera.json'})
        else:
            scene['camera']['paths'] = ['scripts/camera.json']
        properties = {} if scheme is None else {'schemecolor': {'type': 'color', 'value': scheme}}
        project = {'type': 'scene', 'file': 'scene.json', 'title': 'Camera fade regression',
                   'general': {'properties': properties}}
        with tempfile.TemporaryDirectory(prefix='lwe-camera-fade-') as folder:
            root = Path(folder)
            (root / 'scripts').mkdir()
            (root / 'scripts/camera.json').write_text(json.dumps({'paths': shots}))
            (root / 'project.json').write_text(json.dumps(project))
            (root / 'scene.json').write_text(json.dumps(scene))
            return self.window_frame(root, trace)

    def window_frame(self, root, trace):
        """Read the window itself: --screenshot copies the scene before the fade is composited."""
        from PIL import Image

        binary = Path(os.environ['LWE_TEST_BINARY']).resolve()
        assets = os.environ.get('LWE_TEST_ASSETS')
        env = dict(os.environ, LD_LIBRARY_PATH=str(binary.parent), WPE_LOG_FILE='off',
                   WPE_CONTROL_SOCKET=str(root / 'control.sock'))
        if trace:
            env['WPE_CAMERA_TRACE'] = '1'
        log_path, picture = root / 'engine.log', root / 'window.png'
        with log_path.open('w') as log:
            process = subprocess.Popen([
                str(binary), '--window', '0x0x320x180', '--silent', '--noautomute', '--fps', '30',
                '--no-full-screen-pause', '--disable-mouse', '--disable-parallax', '--no-audio-processing',
                *(['--assets-dir', assets] if assets else []), str(root)],
                env=env, stdout=log, stderr=subprocess.STDOUT)
            try:
                search = ['xdotool', 'search', '--onlyvisible', '--pid', str(process.pid)]
                deadline = time.monotonic() + 15
                window = []
                while not window and process.poll() is None and time.monotonic() < deadline:
                    time.sleep(.1)
                    window = subprocess.run(search, capture_output=True, text=True).stdout.split()
                time.sleep(2)
                self.assertTrue(window, log_path.read_text())
                subprocess.run(['import', '-silent', '-window', window[-1], str(picture)], check=True, timeout=10)
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGINT)
                try:
                    process.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
        frame = Image.open(picture).convert('RGB')
        self.assertEqual(frame.size, (320, 180))
        return frame, log_path.read_text()

    # The duration has passed and the last transform is far away, so the fade stays fully closed.
    closed = [{'name': 'closed', 'duration': 0.05, 'transforms': [
        {'timestamp': 0, 'eye': '0 0 5', 'center': '0 0 0', 'up': '0 1 0', 'zoom': 1},
        {'timestamp': 60, 'eye': '0 0 5', 'center': '0 0 0', 'up': '0 1 0', 'zoom': 1}]}]

    def test_legacy_shots_fade_by_default_to_the_scheme_color(self):
        frame, _ = self.capture(self.closed)
        self.assertEqual(frame.getpixel((160, 90)), (36, 143, 107))

    def test_fade_follows_another_scheme_color(self):
        frame, _ = self.capture(self.closed, fade=True, scheme='0.9 0.3 0.1')
        self.assertEqual(frame.getpixel((160, 90)), (161, 54, 18))

    def test_camerafade_off_keeps_the_picture(self):
        frame, _ = self.capture(self.closed, fade=False)
        self.assertEqual(frame.getpixel((160, 90)), (0, 0, 255))

    def test_camera_layer_shots_never_fade(self):
        curve = {'c0': [{'frame': 0, 'value': 0}], 'c1': [{'frame': 0, 'value': 0}], 'c2': [{'frame': 0, 'value': 5}]}
        # Shorter than the fade, so every frame would be faded if layers used it.
        shots = [{'name': 'short', 'options': {'fps': 30, 'length': 6, 'mode': 'single'}, 'eye': curve}]
        for fade in (None, True):
            with self.subTest(fade=fade):
                frame, _ = self.capture(shots, layer=True, fade=fade)
                self.assertEqual(frame.getpixel((160, 90)), (0, 0, 255))

    def test_legacy_shots_show_the_pose_from_before_the_frame_step(self):
        shots = [{'name': 'move', 'duration': 10, 'transforms': [
            {'timestamp': 0, 'eye': '0 0 5', 'center': '0 0 0', 'up': '0 1 0', 'zoom': 1},
            {'timestamp': 10, 'eye': '100 0 5', 'center': '0 0 0', 'up': '0 1 0', 'zoom': 1}]}]
        _, log = self.capture(shots, trace=True)
        rows = [(float(t), float(x)) for t, x in re.findall(r"camera path 'move' t=([0-9.e+-]+)/\S+ flags=\d+ eye=([0-9.e+-]+),", log)]
        self.assertGreater(len(rows), 6, log)

        def position(time):
            a = time / 10
            return (a**3 - 2 * a**2 + a + a**3 - a**2) * 50 + (3 * a**2 - 2 * a**3) * 100
        for (before, _), (_, x) in zip(rows[2:], rows[3:]):
            self.assertAlmostEqual(x, position(before), delta=0.02)


if __name__ == '__main__':
    unittest.main()
