"""Offline-only tests. No sockets, live screenshots or native input events."""
from __future__ import annotations

import ctypes as ct
from io import BytesIO
from pathlib import Path
import random
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import Mock, patch
from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import desktop
    import windows_source as ws
finally:
    sys.path.pop(0)


class FakeDesktop:
    def __init__(self, width=1920, height=1080):
        self.current = ws.Screen(width, height)
        self.frame = Image.new("RGB", (width, height), "#1a3050")
        draw = ImageDraw.Draw(self.frame)
        draw.rectangle((0, 0, width // 3, height // 3), fill="#fad17c")
        draw.rectangle((width // 2, height // 2, width - 1, height - 1), fill="#f0505b")
        self.grabs = 0
        self.clicks = []

    def screen(self):
        return self.current

    def grab(self):
        self.grabs += 1
        return self.frame

    def cursor(self):
        return (15, 19)

    def click(self, x, y, right, screen):
        self.clicks.append((x, y, right, screen))
        return True


class Geometry(unittest.TestCase):
    def test_full_frame_and_letterboxing(self):
        m = ws.viewport(ws.Screen(1920, 1080), 100, 0, 10000)
        self.assertEqual(m.source, (0, 0, 1920, 1080))
        self.assertEqual(m.display, (0, 1, 480, 270))
        self.assertEqual(m.desktop_point(0, 1), (0, 0))
        self.assertEqual(m.desktop_point(479, 270), (1919, 1079))
        self.assertIsNone(m.desktop_point(0, 0))
        self.assertIsNone(m.desktop_point(20, 271))
        self.assertIsNone(m.desktop_point(480, 20))
        self.assertIsNone(m.desktop_point(True, 35))
        self.assertIsNone(m.desktop_point(-1, 35))
        self.assertIsNone(m.desktop_point(15.0, 8))

    def test_portrait_and_ultrawide(self):
        a = ws.viewport(ws.Screen(1080, 1920), 100, 5000, 5000)
        self.assertEqual(a.display, (163, 0, 153, 272))
        self.assertIsNone(a.desktop_point(150, 50))
        self.assertEqual(a.desktop_point(315, 271), (1079, 1919))
        b = ws.viewport(ws.Screen(3840, 1080), 100, 5000, 5000)
        self.assertEqual(b.display, (0, 68, 480, 135))
        self.assertIsNone(b.desktop_point(280, 203))

    def test_clamp_pan(self):
        a = ws.viewport(ws.Screen(1920, 1080), 400, 0, 0)
        b = ws.viewport(ws.Screen(1920, 1080), 400, 10000, 10000)
        self.assertEqual(a.source, (0, 0, 480, 272))
        self.assertEqual(b.source, (1440, 808, 480, 272))
        self.assertEqual(a.desktop_point(150, 160), (150, 160))
        self.assertEqual(b.desktop_point(150, 160), (1590, 968))
        self.assertIsNone(b.cursor_point(32, 10))

    def test_round_trip_and_image_bounds(self):
        gen = random.Random(42)
        for sw, sh in ((3840, 1080), (1920, 1080), (1280, 720), (1080, 1920), (2048, 1536)):
            for _ in range(50):
                m = ws.viewport(ws.Screen(sw, sh), gen.randint(100, 400), gen.randint(0, 10000), gen.randint(0, 10000))
                x, y, w, h = m.display
                for px, py in ((x, y), (x+w-1, y+h-1), (x+w//2, y+h//2)):
                    dx, dy = m.desktop_point(px, py)
                    self.assertTrue(0 <= dx < sw and 0 <= dy < sh)
                    rx, ry = m.cursor_point(dx, dy)
                    self.assertLessEqual(max(abs(rx-px), abs(ry-py)), 1)

    def test_invalid_viewport(self):
        for args in ((99, 5000, 5000), (401, 5000, 5000), (100, -1, 0),
                     (100, 0, 10001), (110, True, 30), (125.5, 20, 40)):
            with self.assertRaises(ValueError):
                ws.viewport(ws.Screen(1920, 1080), *args)
        with self.assertRaises(ws.CaptureUnavailable):
            ws.viewport(ws.Screen(0, 0), 100, 5000, 5000)

    def test_raster_and_cursor_are_clipped(self):
        d = FakeDesktop(1000, 1000)
        m = ws.viewport(d.current, 100, 5000, 5000)
        out = ws.render(d.frame, m, (997, 997))
        self.assertEqual(out.getpixel((50, 180)), (0, 0, 0))
        self.assertEqual(out.getpixel((380, 270)), (0, 0, 0))
        self.assertEqual(out.getpixel((105, 1)), (250, 209, 124))
        before = ws.render(d.frame, m)
        after = ws.render(d.frame, m, (500, 500))
        self.assertNotEqual(before.tobytes(), after.tobytes())
        self.assertEqual(before.tobytes(), ws.render(d.frame, m, (-1, 99)).tobytes())
        with self.assertRaises(ws.CaptureUnavailable):
            ws.render(Image.new("RGB", (999, 1000)), m)

    def test_baseline_noise_and_limit(self):
        rng = random.Random(137)
        image = Image.frombytes("RGB", (480, 272), rng.randbytes(480 * 272 * 3))
        data = ws.encode_jpeg(image)
        self.assertLessEqual(len(data), 96 * 1024 - 12)
        with Image.open(BytesIO(data)) as jpg:
            self.assertEqual(jpg.size, (480, 272))
            self.assertEqual(jpg.format, "JPEG")
            self.assertFalse(jpg.info.get("progressive"))
            self.assertEqual(jpg.mode, "RGB")
            jpg.load()
        with self.assertRaises(ValueError):
            ws.encode_jpeg(image.crop((0, 0, 3, 3)))


class Source(unittest.TestCase):
    def test_default_read_only_and_stop(self):
        d = FakeDesktop()
        src = ws.WindowsSource(desktop=d)
        self.assertFalse(d.grabs)
        jpeg, mapping = src.capture(100, 5000, 5000)
        self.assertTrue(jpeg.startswith(b"\xff\xd8"))
        self.assertFalse(src.click(mapping, 240, 136, False))
        self.assertFalse(d.clicks)
        src.stop()
        src.stop()
        with self.assertRaises(ws.CaptureUnavailable):
            src.capture(100, 5000, 5000)
        self.assertEqual(d.grabs, 1)

    def test_source_lifetime_and_mapping(self):
        d = FakeDesktop()
        src = ws.WindowsSource(desktop=d, allow_control=True)
        _, m = src.capture(400, 10000, 10000)
        self.assertTrue(src.click(m, 479, 271, True))
        self.assertEqual(d.clicks[-1], (1919, 1079, True, d.current))
        self.assertFalse(src.click(m, 479, 271, 1))
        self.assertFalse(src.click(m, 480, 1, False))
        self.assertFalse(src.click(None, 10, 15, False))
        d.current = ws.Screen(1920, 1080, identity="new-screen")
        self.assertFalse(src.click(m, 50, 50, False))
        d.current = m.screen
        src.stop()
        self.assertFalse(src.click(m, 150, 210, False))
        new_session = ws.WindowsSource(desktop=d, allow_control=True)
        self.assertFalse(new_session.click(m, 150, 210, False))
        self.assertEqual(len(d.clicks), 1)

    def test_changed_dpi_and_failed_capture(self):
        d = FakeDesktop()
        src = ws.WindowsSource(desktop=d, allow_control=True)
        _, m = src.capture(100, 5000, 5000)
        d.current = ws.Screen(1920, 1080, dpi=144)
        self.assertFalse(src.click(m, 248, 177, False))
        d.grab = Mock(side_effect=OSError())
        with self.assertRaises(ws.CaptureUnavailable):
            src.capture(100, 5000, 5000)

    def test_expiry(self):
        d = FakeDesktop()
        now = [112.0]
        src = ws.WindowsSource(desktop=d, allow_control=True, clock=lambda: now[0])
        _, m = src.capture(100, 5000, 5000)
        now[0] += 1800
        self.assertFalse(src.click(m, 80, 80, True))
        with self.assertRaises(ws.CaptureUnavailable):
            src.capture(100, 5000, 5000)
        self.assertEqual(d.grabs, 1)

    def test_stop_during_inflight_grab_discards_frame(self):
        d = FakeDesktop()
        src = ws.WindowsSource(desktop=d)
        def grab():
            src.stop()
            return d.frame
        d.grab = grab
        with self.assertRaises(ws.CaptureUnavailable):
            src.capture(100, 5000, 5000)

    @unittest.skipUnless(sys.platform == "win32", "Win32 input ABI")
    def test_synthetic_win32_click_and_consent_window_guard(self):
        fake = object.__new__(ws._Desktop)
        fake._dpi = None
        fake.user = Mock()
        fake.user.WindowFromPoint.return_value = 42
        screen = ws.Screen(1920, 1080)
        fake.screen = lambda: screen
        delivered = []
        def pretend(n, events, size):
            delivered.append([(event.mouse.dx, event.mouse.dy, event.mouse.dwFlags) for event in events])
            self.assertEqual(size, 40 if ct.sizeof(ct.c_void_p) == 8 else 28)
            return n
        fake.user.SendInput.side_effect = pretend
        def process(pid):
            def write(_, pointer):
                pointer._obj.value = pid
                return 1
            return write
        fake.user.GetWindowThreadProcessId.side_effect = process(ws.os.getpid())
        self.assertFalse(fake.click(960, 540, False, screen))
        self.assertFalse(delivered)
        fake.user.GetWindowThreadProcessId.side_effect = process(99)
        self.assertTrue(fake.click(1919, 1079, False, screen))
        self.assertEqual([d[2] for d in delivered[-1]], [0x8001, 2, 4])
        self.assertTrue(fake.click(0, 0, True, screen))
        self.assertEqual([d[2] for d in delivered[-1]], [0x8001, 8, 16])


class FakeServer:
    def __init__(self, address, directory, source, allow_control):
        self.address, self.folder = address, directory
        self.source, self.control = source, allow_control
        self.started = self.stopped = False

    def start(self):
        self.started = True

    def stats(self):
        return dict(active=self.started and not self.stopped, frames=37, clicks=1, seconds=5, error="")

    def stop(self):
        self.stopped = True
        self.source.stop()


def fake_pair(address, folder):
    folder.mkdir()
    for name in desktop._FILES:
        (folder / name).write_bytes(b"synthetic file, no credentials")
    return folder / "desk-watch.json"


class Companion(unittest.TestCase):
    def test_addresses_and_reject_external(self):
        for ip in ("192.168.1.2", "10.0.0.6", "172.16.64.1", "172.31.255.1"):
            self.assertTrue(desktop.is_lan(ip))
        for ip in ("", "1.1.1.1", "127.0.0.1", "::1", "239.0.0.1", "172.33.64.7", "0.0.0.0"):
            self.assertFalse(desktop.is_lan(ip))
        with patch.object(desktop.socket, "getaddrinfo", return_value=[
                (0, 0, 0, "", (ip, 0)) for ip in ("192.168.1.1", "10.0.0.4", "10.0.0.4", "127.0.0.1")]):
            self.assertEqual(desktop.addresses(), ["10.0.0.4", "192.168.1.1"])

    def test_pairing_and_rotation(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            ip = "192.168.1.3"
            self.assertIsNone(desktop.newest_pair(root, ip))
            first = desktop.new_pair(root, ip, fake_pair)
            time.sleep(.005)
            second = desktop.new_pair(root, ip, fake_pair)
            self.assertNotEqual(first, second)
            self.assertTrue(first.is_dir())
            self.assertEqual(desktop.newest_pair(root, ip), second)
            self.assertIsNone(desktop.newest_pair(root, "10.0.0.3"))
            with self.assertRaises(ValueError):
                desktop.new_pair(root, "1.1.1.1", fake_pair)

    def test_session_control_expiration_and_shutdown(self):
        now = [1]
        session = desktop.Session(FakeServer, lambda **kw: ws.WindowsSource(desktop=FakeDesktop(), **kw), lambda: now[0])
        session.start("10.2.0.3", Path("testing"))
        self.assertFalse(session.control)
        self.assertEqual(session.snapshot()["frames"], 37)
        with self.assertRaises(ValueError):
            session.start("10.2.0.3", Path("testing"))
        now[0] += 1800
        self.assertFalse(session.snapshot()["active"])
        server = session.revoke()
        self.assertFalse(server.source._live())
        self.assertFalse(server.stopped)
        server.stop()
        self.assertIsNone(session.revoke())
        self.assertEqual(desktop.remaining(0), "30:00")
        self.assertEqual(desktop.remaining(1801), "00:00")

    def test_start_failure_revokes_source(self):
        source = Mock()
        def fail(*args, **kwargs):
            raise OSError("synthetic failure")
        session = desktop.Session(fail, lambda **kwargs: source)
        with self.assertRaises(OSError):
            session.start("10.1.2.3", Path("unused"))
        self.assertIsNone(session.server)
        source.stop.assert_called_once()

    @unittest.skipUnless(sys.platform == "win32", "hidden Tk layout test")
    def test_hidden_window_offline_pair_start_confirm_and_stop(self):
        root = desktop.tk.Tk()
        root.withdraw()
        self.addCleanup(root.destroy)
        with tempfile.TemporaryDirectory() as folder:
            d = FakeDesktop()
            app = desktop.Desktop(root, Path(folder), fake_pair, FakeServer,
                                  source_factory=lambda **kw: ws.WindowsSource(desktop=d, **kw),
                                  address_fn=lambda: ["192.168.1.3"])
            root.update_idletasks()
            self.assertLessEqual(root.winfo_reqwidth(), app.n(650))
            self.assertLessEqual(root.winfo_reqheight(), app.n(680))
            self.assertIsNone(app.session.server)
            self.assertFalse(app.address.get())
            self.assertFalse(app.allow.get())
            app.address.set("192.168.1.3")
            app.select()
            app.pair()
            app.check.invoke()
            with patch.object(desktop.messagebox, "askokcancel", return_value=False):
                app.start()
                self.assertIsNone(app.session.server)
            with patch.object(desktop.messagebox, "askokcancel", return_value=True):
                app.start()
                srv = app.session.server
                self.assertTrue(srv.control and srv.started)
                self.assertEqual(app.main_button.cget("text"), "停止投屏")
            with patch.object(desktop, "open_keyboard") as keyboard:
                self.assertFalse(keyboard.called)
                app.keyboard.invoke()
                keyboard.assert_called_once()
            app.stop()
            until = time.monotonic() + 2
            while app.stopping and time.monotonic() < until:
                root.update()
                time.sleep(.01)
            self.assertFalse(app.stopping or app.allow.get())
            self.assertTrue(srv.stopped)
            self.assertEqual(d.grabs, 0)
            self.assertEqual(d.clicks, [])
            root.after_cancel(app.timer)


if __name__ == "__main__":
    unittest.main()
