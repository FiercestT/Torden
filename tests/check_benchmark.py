"""Check the rendering benchmark without capturing a desktop."""

from contextlib import contextmanager, nullcontext
from io import StringIO
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import benchmark
import frame_capture


def frame(index):
    top, bottom = frame_capture.colors(index)
    pixels = np.zeros((72, 120, 3), dtype=np.uint8)
    pixels[4:9, 92:110] = top[::-1]
    pixels[62:67, 92:110] = bottom[::-1]
    return pixels


class RenderTest(unittest.TestCase):
    def test_each_update_has_a_distinct_pair(self):
        markers = [benchmark.marker(120, 30, i) for i in range(23)]
        self.assertEqual(len(set(markers)), 23)
        for index, marker in enumerate(markers):
            self.assertTrue(marker.startswith(b"\033[1;111H"))
            self.assertIn(b"\033[30;111H", marker)
            pixels = frame(index)
            self.assertTrue(frame_capture.matches(pixels, index))
            self.assertFalse(frame_capture.matches(pixels, (index + 1) % len(markers)))

    def test_partial_frames_and_stale_pixels_do_not_stop_timer(self):
        complete = frame(12)
        top, bottom = complete.copy(), complete.copy()
        top[36:] = 0
        bottom[:36] = 0
        samples = iter([(9, complete), (11, top), (12, bottom), (13, frame(11)), (14, complete)])
        with patch.object(frame_capture.os, "name", "nt"), \
             patch.object(frame_capture, "windows", return_value=nullcontext(lambda timeout: next(samples))), \
             patch.object(frame_capture, "perf_counter", return_value=10), \
             frame_capture.capture() as wait:
            self.assertEqual(wait(12, 10), 14)

    def test_wrong_order_or_different_columns_do_not_match(self):
        pixels = frame(0)
        self.assertFalse(frame_capture.matches(pixels[::-1], 0))
        pixels[36:] = np.roll(pixels[36:], 45, axis=1)
        self.assertFalse(frame_capture.matches(pixels, 0))

    def test_no_rendered_update_produces_no_score(self):
        with patch.object(frame_capture.os, "name", "nt"), \
             patch.object(frame_capture, "windows", return_value=nullcontext(lambda timeout: (11, frame(0)))), \
             patch.object(frame_capture, "perf_counter", side_effect=[10, 16]), \
             frame_capture.capture() as wait:
            with self.assertRaises(TimeoutError):
                wait(1, 10)

    def test_wait_for_the_launched_window(self):
        with patch.object(frame_capture, "sleep"), \
             patch.object(frame_capture, "perf_counter", side_effect=[0, 1, 2, 3, 9]):
            self.assertEqual(frame_capture.wait_window(Mock(side_effect=[None, 42])), 42)
            with self.assertRaises(TimeoutError):
                frame_capture.wait_window(lambda: None)

    def test_interactive_run_never_requests_cursor_position(self):
        output = []
        indices = []

        def observed(index, start):
            self.assertEqual(output[-1], benchmark.marker(120, 30, index))
            indices.append(index)
            return start + .01

        with patch.object(benchmark, "terminal", return_value=nullcontext()), \
             patch.object(frame_capture, "capture", return_value=nullcontext(observed)), \
             patch.object(benchmark.os, "get_terminal_size", return_value=(120, 30)), \
             patch.object(benchmark, "write", side_effect=output.append), \
             patch.object(benchmark, "terminal_ram", return_value=None), \
             patch.object(benchmark, "sleep"), patch("builtins.print"), \
             patch.object(sys, "argv", ["benchmark.py"]), \
             patch.object(sys.stdin, "isatty", return_value=True), \
             patch.object(sys.stdout, "isatty", return_value=True):
            benchmark.main()
        self.assertEqual(indices, list(range(22)))
        self.assertNotIn(b"\033[6n", b"".join(output))
        self.assertIn(b"".join(line.encode() for line in benchmark.logs()), b"".join(output))


class SuiteTest(unittest.TestCase):
    def test_renamed_workload_keeps_byte_counts(self):
        output = "".join(benchmark.logs()).encode()
        self.assertEqual(output.count(b"\r\n"), 10000)
        self.assertEqual(len(output), 1410000)
        self.assertIn(b"/repos/torden/", output)
        for i in (0, 1):
            frame = benchmark.dashboard(120, 30, i)
            self.assertEqual(len(frame), 5836)
            self.assertIn(b"TORDEN", frame)

    def test_invalid_selection_stops_before_launch(self):
        for args in (["--rounds", "1"], ["--kitty", "--rounds", "0"], ["--torden", "--loaded", "--best"],
                     ["--xterm", "--backend", "wayland"]):
            with self.subTest(args=args), patch.object(sys, "argv", ["benchmark.py", *args]), \
                 patch.dict(sys.modules, benchmark_posix=Mock(), benchmark_windows=Mock()), \
                 patch("sys.stderr", StringIO()), self.assertRaises(SystemExit) as err:
                benchmark.main()
            self.assertEqual(err.exception.code, 2)

    def test_reporting_applies_same_rule_and_highlights_ties(self):
        def runs(*numbers):
            return [dict.fromkeys(benchmark.METRICS, n) for n in numbers]

        data = {"torden": runs(8, 5, 6), "kitty": runs(7, 5, 9)}
        with patch("sys.stdout", new_callable=StringIO) as output:
            benchmark.report(data, best=True)
        self.assertEqual(output.getvalue().count("**5.00**"), 6)
        with patch("sys.stdout", new_callable=StringIO) as output:
            benchmark.report(data, best=False)
        self.assertIn("**6.00**", output.getvalue())
        self.assertNotIn("**7.00**", output.getvalue())

    def test_latency_pairs_samples_before_pooling_and_excludes_warmups(self):
        # 24 keys: the 23rd ordered value is p95. The two slowest deliveries
        # belong to the two fastest frames, so subtracting p95s would be wrong.
        runs = []
        for i in range(3):
            end = list(range(10 + 8*i, 18 + 8*i))
            delivery = [9, 8] + [1]*6 if i == 0 else [1]*8
            runs.append(dict(delivery_ms=[100, 100] + delivery, keys_ms=[300, 300] + end))
        with patch("sys.stdout", new_callable=StringIO) as out:
            benchmark.report_latency({"torden": runs})
        self.assertIn("| Torden (Fjord) | 24 | 1.000 / 8.000 | 20.500 / 31.000 | 21.500 / 32.000 |",
                      out.getvalue())

    def test_flags_rotate_and_exclude_warmup(self):
        launches = []
        fake = SimpleNamespace(find=lambda name: Path(__file__))

        def run(platform, name, exe, backend, folder):
            self.assertIs(platform, fake)
            self.assertEqual(backend, "auto")
            self.assertTrue(folder.is_dir())
            launches.append(name)
            return dict.fromkeys(benchmark.METRICS, len(launches))

        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "results.json"
            args = ["benchmark.py", "--kitty", "--alacritty", "--torden", "--rounds", "2", "--json", str(path)]
            with patch.dict(sys.modules, benchmark_posix=fake, benchmark_windows=fake), \
                 patch.object(sys, "argv", args), patch.object(benchmark, "run_once", run), \
                 patch("sys.stdout", new_callable=StringIO) as out, patch("sys.stderr", StringIO()):
                benchmark.main()
            data = json.loads(path.read_text())
            self.assertTrue(all(len(runs) == 2 for runs in data.values()))
            self.assertEqual([s["first_ms"] for s in data["torden"]], [6, 8])
            self.assertIn("Input Latency (ms)", out.getvalue())
        self.assertEqual(launches, ["torden", "kitty", "alacritty", "kitty", "alacritty", "torden",
                                    "alacritty", "torden", "kitty"])

    def test_single_window_sequence(self):
        steps = []
        pressed = []
        child = Mock()
        child.parents.return_value = [SimpleNamespace(pid=41)]
        parent = SimpleNamespace(Process=lambda pid: child, STATUS_ZOMBIE="zombie")

        def send():
            pressed.append(True)
            return 1.0

        @contextmanager
        def launch(name, exe, folder, prompt, backend):
            self.assertIn(benchmark.marker(120, 30, 0).decode(), prompt)
            steps.append("launch")
            yield 41, 42, None, .5, lambda: nullcontext(send)
            self.assertTrue((folder / "23").exists())
            steps.append("close")

        def seen(i, start):
            steps.append(i)
            if i >= 12:
                self.assertTrue((folder / str(i)).exists())
            with (folder / "events").open("a") as f:
                if i == 0:
                    print(42, 120, 30, file=f)
                else:
                    print(i, start + .001, start + .002, file=f)
            return start + (.050 if i in (2, 3, 13, 14) else .006)

        def memory(pid, shell):
            self.assertEqual((pid, shell), (41, 42))
            steps.append("memory")
            return 8

        with TemporaryDirectory() as tmp, patch.dict(sys.modules, psutil=parent), \
             patch.object(benchmark.sys, "platform", "test"), \
             patch.object(frame_capture, "capture", return_value=nullcontext(seen)), \
             patch.object(benchmark, "perf_counter", return_value=1.0), \
             patch.object(benchmark, "sleep"), patch.object(benchmark, "private_ram", memory):
            folder = Path(tmp)
            child.cmdline.return_value = ["python", "benchmark.py", "--probe", str(folder)]
            result = benchmark.run_once(SimpleNamespace(launch=launch), "torden", None, "auto", folder)
        self.assertEqual(steps, ["launch", 0, "memory", *range(1, 23), "memory", "close"])
        self.assertEqual(len(pressed), 10)
        self.assertAlmostEqual(result["input_ms"], 6)
        self.assertEqual(len(result["delivery_ms"]), len(result["keys_ms"]))
        self.assertAlmostEqual(result["delivery_ms"][2], 1)
        self.assertAlmostEqual(result["print_ms"], 5)
        self.assertAlmostEqual(result["rewrite_ms"], 5)

    def test_input_requires_right_arrow(self):
        for data in (b"\033[C", b"\033OC", b"\033[I\033[C"):
            with patch.object(benchmark.os, "read", side_effect=[bytes([v]) for v in data]):
                benchmark.right_arrow()
        with patch.object(benchmark.os, "read", side_effect=[b"\033", b"[", b"O"]):
            with self.assertRaises(RuntimeError):
                benchmark.right_arrow()

    def test_loaded_keys_require_progress_and_exclude_warmups(self):
        child = Mock()
        child.parents.return_value = [SimpleNamespace(pid=11)]
        parent = SimpleNamespace(Process=lambda pid: child, STATUS_ZOMBIE="zombie")
        stall = False

        @contextmanager
        def launch(name, exe, folder, prompt, backend):
            stamps = iter(range(1, 15))
            yield 11, 12, None, .5, lambda: nullcontext(lambda: next(stamps))
            self.assertTrue((folder / "16").exists())

        def seen(i, start):
            with (folder / "events").open("a") as f:
                if i == 0:
                    print(12, 120, 30, file=f)
                elif i == 1:
                    print(i, start, start, file=f)  # Ready marker.
                else:
                    lines = 8 if stall else i * 8 + (0 if i < 4 else 8000)
                    print(i, start + .001, start + .002, lines, file=f)
            return start + (.25 if i < 4 else .005)

        with TemporaryDirectory() as tmp, patch.dict(sys.modules, psutil=parent), \
             patch.object(benchmark.sys, "platform", "test"), patch.object(benchmark, "sleep"), \
             patch.object(frame_capture, "capture", return_value=nullcontext(seen)), \
             patch.object(benchmark, "private_ram", side_effect=AssertionError("unexpected RAM sample")):
            folder = Path(tmp)
            (folder / "loaded").touch()
            child.cmdline.return_value = ["python", "benchmark.py", "--probe", str(folder)]
            result = benchmark.run_once(SimpleNamespace(launch=launch), "torden", None, "auto", folder)
            self.assertEqual(len(result["keys_ms"]), 14)
            self.assertAlmostEqual(result["seconds"], 11)
            self.assertEqual(result["lines"], 88)
            self.assertAlmostEqual(result["lines_per_second"], 8)
            with patch("sys.stdout", new_callable=StringIO) as out:
                benchmark.report_latency({"torden": [result]}, loaded=True)
            self.assertIn("| 12 | 1.000 / 1.000 | 4.000 / 4.000 | 5.000 / 5.000 | 8 |", out.getvalue())
            stall = True
            (folder / "events").unlink()
            (folder / "16").unlink()
            with self.assertRaisesRegex(RuntimeError, "No continuous output"):
                benchmark.run_once(SimpleNamespace(launch=launch), "torden", None, "auto", folder)

    def test_loaded_flag_runs_a_separate_comparison(self):
        def sample(platform, name, exe, backend, folder):
            self.assertTrue((folder / "loaded").exists())
            return dict(keys_ms=[2] * 14, delivery_ms=[1] * 14, lines_per_second=45000)

        fake = SimpleNamespace(find=lambda name: Path(__file__))
        with patch.dict(sys.modules, benchmark_posix=fake, benchmark_windows=fake), \
             patch.object(sys, "argv", ["benchmark.py", "--torden", "--loaded", "--rounds", "2"]), \
             patch.object(benchmark, "run_once", sample), patch("sys.stderr", StringIO()), \
             patch("sys.stdout", new_callable=StringIO) as out:
            benchmark.main()
        self.assertIn("Median lines/s", out.getvalue())
        self.assertIn("| 24 | 1.000 / 1.000 | 1.000 / 1.000 | 2.000 / 2.000 | 45,000 |", out.getvalue())
        self.assertNotIn("First Frame", out.getvalue())

    def test_continuous_writer_preserves_marker_rows_and_stops(self):
        from threading import Event
        import re

        marks = [benchmark.marker(*benchmark.GRID, i) for i in range(16)]
        ready = Event()
        events = StringIO()
        replies, batches = [], []

        def write(data):
            if data in marks:
                replies.append(marks.index(data))
                ready.clear()
            else:
                if len(batches) < 4:
                    batches.append(data)
                ready.set()

        def right():
            self.assertTrue(ready.wait(2))

        with patch.object(benchmark, "write", write), patch.object(benchmark, "right_arrow", right):
            benchmark.loaded_keys(marks, events)
        self.assertEqual(replies, list(benchmark.LOADED_FRAMES))
        self.assertTrue(batches)
        for batch in batches:
            rows = re.findall(rb"\033\[(\d+);1H", batch)
            self.assertEqual(len(rows), 8)
            self.assertTrue(all(3 <= int(row) <= 28 for row in rows))
            self.assertNotIn(b"\n", batch)
        samples = [row.split() for row in events.getvalue().splitlines()]
        self.assertEqual([int(row[0]) for row in samples], replies)
        counts = [int(row[3]) for row in samples]
        self.assertTrue(all(b > a and b % 8 == 0 for a, b in zip([0] + counts, counts)))

    def test_wrong_grid_releases_input_and_closes_only_the_test_window(self):
        closed = []

        @contextmanager
        def keyboard():
            try:
                yield Mock(side_effect=AssertionError("sent input to an invalid grid"))
            finally:
                closed.append("keys")

        @contextmanager
        def launch(name, exe, folder, prompt, backend):
            (folder / "events").write_text("42 120 27\n")
            try:
                yield 41, 42, None, .5, keyboard
            finally:
                closed.append("window")

        with TemporaryDirectory() as tmp, patch.dict(sys.modules, psutil=Mock()), \
             patch.object(benchmark.sys, "platform", "test"), \
             patch.object(frame_capture, "capture", return_value=nullcontext(lambda i, start: 1)), \
             patch.object(benchmark, "sleep"), patch.object(benchmark, "private_ram", return_value=8):
            with self.assertRaisesRegex(RuntimeError, "Expected 120x30, got 120x27"):
                benchmark.run_once(SimpleNamespace(launch=launch), "torden", None, "auto", Path(tmp))
        self.assertEqual(closed, ["keys", "window"])

    def test_private_ram_excludes_the_whole_shell_tree(self):
        def proc(pid, size, *children):
            return SimpleNamespace(pid=pid, memory_full_info=lambda: SimpleNamespace(uss=size * 2**20),
                                   children=lambda: list(children))
        terminal = proc(1, 8, proc(2, 40, proc(3, 20)), proc(4, 1))
        with patch.dict(sys.modules, psutil=SimpleNamespace(Process=lambda pid: terminal)):
            self.assertEqual(benchmark.private_ram(1, 2), 9)


if __name__ == "__main__":
    unittest.main()
