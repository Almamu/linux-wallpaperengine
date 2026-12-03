"""Opt-in regression for the property payload delivered to web wallpapers."""
import json
import os
from pathlib import Path
import re
import signal
import socket
import subprocess
import tempfile
import time
import unittest
from unittest.mock import patch

from scene_render import render_scene


@unittest.skipUnless(os.environ.get('LWE_TEST_BINARY'), 'Set LWE_TEST_BINARY for graphics integration tests')
class WebProperties(unittest.TestCase):
    def test_typed_values_reach_late_listener_on_startup_and_reload(self):
        project = {
            'type': 'web', 'file': 'index.html', 'title': 'Web property regression',
            'general': {'properties': {
                'saturation': {'type': 'slider', 'value': 90, 'min': 1, 'max': 100,
                               'order': 12, 'editable': False, 'condition': 'projection.value'},
                'projection': {'type': 'bool', 'value': True},
                'color': {'type': 'color', 'value': '0.25 0.5 1'},
                'mode': {'type': 'combo', 'value': False, 'text': 'Display mode', 'options': [
                    {'label': 'Off', 'value': False}, {'label': 'On', 'value': True}]},
                'texture': {'type': 'combo', 'value': 0, 'options': [
                    {'label': 'Default', 'value': 0}, {'label': 'Second', 'value': 2}]},
                'text_mode': {'type': 'combo', 'value': '2', 'options': [{'label': 'Second', 'value': '2'}]},
                'background': {'type': 'file'},
                'info': {'type': 'text', 'text': 'Choose a setting'},
                'group': {'type': 'group', 'text': 'Options'},
            }},
        }
        with tempfile.TemporaryDirectory(prefix='lwe-web-') as directory:
            root = Path(directory)
            (root / 'index.html').write_text('''<!doctype html>
<script>
setTimeout(() => {
    window.wallpaperPropertyListener = {
        applyUserProperties(properties) {
            console.log('WEB_PROPERTIES:' + JSON.stringify(properties));
            if (!sessionStorage.reloaded) {
                sessionStorage.reloaded = '1';
                location.reload();
            }
        }
    };
}, 250);
</script>
''')
            cef_flags = os.environ.get('WPE_CEF_EXTRA', '') + ' --enable-logging=stderr --log-level=0'
            with patch.dict(os.environ, {'WPE_CEF_EXTRA': cef_flags, 'TMPDIR': directory}):
                _, log = render_scene(self, root, {}, frames=30, project=project,
                                      extra_args=('--set-property', 'saturation=77',
                                                  '--set-property', 'texture=2'))

        callbacks = [json.loads(payload) for payload in re.findall(r'WEB_PROPERTIES:(\{.*\})', log)]
        self.assertEqual(len(callbacks), 2, log)
        for properties in callbacks:
            self.assertEqual({key: item.get('type') for key, item in properties.items()}, {
                'saturation': 'slider', 'projection': 'bool', 'color': 'color',
                'mode': 'combo', 'texture': 'combo', 'text_mode': 'combo',
                'background': 'file', 'info': 'text',
            })
            self.assertEqual(properties['saturation'], {
                'type': 'slider', 'value': 77, 'min': 1, 'max': 100,
                'order': 12, 'editable': False, 'condition': 'projection.value',
            })
            self.assertIs(properties['projection']['value'], True)
            self.assertEqual(properties['color']['value'], '0.25 0.5 1')
            self.assertIs(properties['mode']['value'], False)
            self.assertEqual(properties['mode']['text'], 'Display mode')
            self.assertEqual(properties['mode']['options'], [
                {'label': 'Off', 'value': False}, {'label': 'On', 'value': True}])
            self.assertEqual(properties['texture']['value'], 2)
            self.assertEqual(properties['text_mode']['value'], '2')
            self.assertEqual(properties['background'], {'type': 'file'})
            self.assertEqual(properties['info'], {'type': 'text', 'text': 'Choose a setting'})


    def test_live_updates_send_only_changed_typed_descriptors_and_survive_reload(self):
        properties = {
            'show_clock': {'type': 'bool', 'value': True},
            'day_cycle': {'type': 'combo', 'value': 0, 'options': [
                {'label': 'Cycle', 'value': 0}, {'label': 'Day', 'value': 2}]},
            'legacy': {'type': 'bool', 'value': 'true'},
            'label': {'type': 'textinput', 'value': 'initial'},
            'number': {'type': 'slider', 'value': 4, 'min': 0, 'max': 10},
        }
        project = {'type': 'web', 'file': 'index.html', 'title': 'Live web property regression',
                   'general': {'properties': properties}}
        page = """<!doctype html>
<script>
const page = Number(sessionStorage.documentCount || 0) + 1;
sessionStorage.documentCount = page;
console.log('LIVE_WEB_PAGE:' + page);
function installListener() {
    window.wallpaperPropertyListener = {
        applyUserProperties(properties) {
            console.log('LIVE_WEB_PROPERTIES:' + JSON.stringify({page, properties}));
            if (page === 1 && properties.label?.value === 'reload this page')
                location.reload();
        }
    };
}
setTimeout(installListener, page === 1 ? 1500 : 250);
</script>
"""
        with tempfile.TemporaryDirectory(prefix='lwe-web-live-') as directory:
            root = Path(directory)
            (root / 'project.json').write_text(json.dumps(project))
            (root / 'index.html').write_text(page)
            binary = Path(os.environ['LWE_TEST_BINARY']).resolve()
            assets = os.environ.get('LWE_TEST_ASSETS')
            ipc = root / 'control.sock'
            output = root / 'engine.log'
            cef_flags = os.environ.get('WPE_CEF_EXTRA', '') + ' --enable-logging=stderr --log-level=0'
            env = dict(os.environ, LD_LIBRARY_PATH=str(binary.parent), TMPDIR=str(root),
                       WPE_CONTROL_SOCKET=str(ipc), WPE_LOG_FILE='off', WPE_CEF_EXTRA=cef_flags)
            command = [str(binary), '--window', '0x0x320x180', '--silent', '--fps', '30',
                       '--no-full-screen-pause', '--no-audio-processing', '--noautomute']
            if assets:
                command += ['--assets-dir', assets]

            def send_request(key, value):
                with socket.socket(socket.AF_UNIX) as client:
                    client.settimeout(5)
                    client.connect(str(ipc))
                    client.sendall(f'prop default {key} {value}\n'.encode())
                    return client.recv(4096).decode().strip()

            def wait_for(predicate):
                deadline = time.monotonic() + 15
                while time.monotonic() < deadline and process.poll() is None:
                    log = output.read_text()
                    if result := predicate(log):
                        return result
                    time.sleep(.025)
                self.fail(output.read_text())

            def callbacks(log):
                return [json.loads(payload) for payload in
                        re.findall(r'LIVE_WEB_PROPERTIES:(\{.*?\})(?:", source:|$)', log, re.M)]

            def next_callback(index):
                return wait_for(lambda log: callbacks(log)[index:index + 1])[0]

            with output.open('w') as log:
                process = subprocess.Popen([*command, str(root)], env=env, stdout=log, stderr=subprocess.STDOUT)
                try:
                    wait_for(lambda log: ipc.exists() and 'LIVE_WEB_PAGE:1' in log)
                    self.assertEqual(send_request('show_clock', 'false'), 'ok')
                    first = next_callback(0)
                    self.assertEqual(first['page'], 1)
                    startup = first['properties']
                    self.assertEqual(set(startup), set(properties))
                    self.assertIs(startup['show_clock']['value'], False)
                    self.assertEqual(startup['legacy']['value'], 'true')
                    self.assertEqual(send_request('day_cycle', '2'), 'ok')
                    self.assertEqual(next_callback(1), {'page': 1, 'properties': {
                        'day_cycle': {**properties['day_cycle'], 'value': 2}}})
                    self.assertEqual(send_request('legacy', 'false'), 'ok')
                    self.assertEqual(next_callback(2), {'page': 1, 'properties': {
                        'legacy': {'type': 'bool', 'value': False}}})
                    self.assertTrue(send_request('number', 'nan').startswith('err '))
                    self.assertTrue(send_request('missing', '1').startswith('err '))
                    self.assertEqual(send_request('label', 'reload this page'), 'ok')
                    self.assertEqual(next_callback(3), {'page': 1, 'properties': {
                        'label': {'type': 'textinput', 'value': 'reload this page'}}})
                    reloaded = next_callback(4)
                    self.assertEqual(reloaded['page'], 2)
                    self.assertEqual(reloaded['properties'], {
                        **startup, 'day_cycle': {**properties['day_cycle'], 'value': 2},
                        'legacy': {'type': 'bool', 'value': False},
                        'label': {'type': 'textinput', 'value': 'reload this page'},
                    })
                finally:
                    if process.poll() is None:
                        process.send_signal(signal.SIGINT)
                    try:
                        process.wait(timeout=8)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()
                self.assertEqual(process.returncode, 0, output.read_text())


if __name__ == '__main__':
    unittest.main()
