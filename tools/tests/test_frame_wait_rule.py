"""Windowed scenes draw at the times Wallpaper Engine does, when drawing itself takes no time.

The expected times are Wallpaper Engine's own, measured on a clock that only its waits advance.
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock

from scene_render import render_scene
from test_sprite_sheet_refresh_sync import make_scene

# The clock stands still while the player works and moves only when its main thread waits.
CLOCK = r'''
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
static int64_t now_ns; static int drawn;
static int main_thread(void) { return syscall(SYS_gettid) == getpid(); }
static int64_t real_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec; }
double glfwGetTime(void) { return now_ns / 1e9; }
int64_t steady(void) __asm__("_ZNSt6chrono3_V212steady_clock3nowEv");
int64_t steady(void) { static int64_t base; if (!main_thread()) return real_ns(); if (!base) base = real_ns(); return base + now_ns; }
int usleep(useconds_t us) {
    if (drawn && main_thread()) { now_ns += (int64_t)us * 1000; return 0; }
    struct timespec t = {us / 1000000, (us % 1000000) * 1000L}; return nanosleep(&t, 0);
}
void glfwWaitEventsTimeout(double seconds) {
    if (drawn) { now_ns += (int64_t)(seconds * 1e9 + .5); ((void (*)(void))dlsym(RTLD_NEXT, "glfwPollEvents"))(); return; }
    ((void (*)(double))dlsym(RTLD_NEXT, "glfwWaitEventsTimeout"))(seconds);
}
/* The window gains focus after its first picture. Wallpaper Engine does not redraw for that. */
int glfwGetWindowAttrib(void *window, int attribute) {
    if (attribute == 0x00020001) return drawn > 0;
    return ((int (*)(void *, int))dlsym(RTLD_NEXT, "glfwGetWindowAttrib"))(window, attribute);
}
void glfwSwapBuffers(void *window) {
    ((void (*)(void *))dlsym(RTLD_NEXT, "glfwSwapBuffers"))(window); drawn++;
    FILE *log = fopen(getenv("LWE_FRAME_LOG"), "a"); fprintf(log, "%.6f\n", now_ns / 1e6); fclose(log);
}
'''


@unittest.skipUnless(os.environ.get("LWE_TEST_BINARY"), "Set LWE_TEST_BINARY for graphics tests")
@unittest.skipUnless(shutil.which("cc"), "a C compiler builds the test clock")
class FrameWaitRule(unittest.TestCase):
    def frame_times(self, scene, fps, frames):
        with tempfile.TemporaryDirectory(prefix="lwe-frame-wait-") as directory:
            root = Path(directory)
            (root / "clock.c").write_text(CLOCK)
            subprocess.run(["cc", "-shared", "-fPIC", "-o", root / "clock.so", root / "clock.c", "-ldl"], check=True)
            log = root / "frames.txt"
            with mock.patch.dict(os.environ, LD_PRELOAD=str(root / "clock.so"), LWE_FRAME_LOG=str(log)):
                render_scene(self, root, scene(root), frames=frames, fps=fps)
            times = [float(line) for line in log.read_text().split()]
        self.assertGreaterEqual(len(times), frames)
        return [time - times[0] for time in times[:frames]]

    @staticmethod
    def still(_root):
        return {
            "camera": {"eye": "0 0 1", "center": "0 0 0", "up": "0 1 0"},
            "general": {"orthogonalprojection": {"width": 320, "height": 180}, "bloom": False, "camerafade": False},
            "objects": [],
        }

    def test_a_one_second_budget_paces_every_frame(self):
        self.assertEqual(self.frame_times(self.still, 12, 17), [
            0, 90, 181, 272, 363, 454, 545, 636, 727, 818, 909, 1000, 1083, 1166, 1249, 1332, 1415])
        self.assertEqual(self.frame_times(self.still, 24, 16), [
            0, 43, 86, 129, 172, 215, 258, 301, 344, 387, 430, 473, 516, 560, 604, 648])

    def test_the_first_frame_advances_a_sprite_sheet_by_the_minimum_step(self):
        scene = lambda root: make_scene(root, True, False, (.1, .1, .1), False)
        self.assertEqual(self.frame_times(scene, 30, 19), [
            0, 99, 131, 199, 229, 299, 328, 399, 426, 499, 524, 599, 621, 699, 717, 799, 813, 899, 907])

    def test_frames_drawn_at_one_clock_time_still_advance_by_the_minimum_step(self):
        scene = lambda root: make_scene(root, True, False, (.1, .1, .1), False)
        self.assertEqual(self.frame_times(scene, 30, 33)[18:], [907] + [999] * 10 + [1099, 1199, 1299, 1399])


if __name__ == "__main__":
    unittest.main()
