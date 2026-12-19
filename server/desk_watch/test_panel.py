"""Synthetic station tests. No external sockets, screenshots or input injection."""
import json
import hashlib
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest.mock import patch, Mock
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import bridge
    import desktop
    import desk_metrics as metrics
    import desk_panel as deck
    import desk_voice as voice
    import test_bridge as tls
    from test_windows_source import fake_pair
finally:
    sys.path.pop(0)


class FakeMonitor:
    def __init__(self, address):
        self.active = False

    def start(self):
        self.active = True

    def stop(self):
        self.active = False

    def snapshot(self):
        assert self.active
        return dict(metrics.BLANK, cpu=34, ram=45, gpu=61, up=101, down=508, total=32768, used=14746)


def press(panel, **overrides):
    return dict({"op": "press", "rev": panel.revision, "page": 0, "slot": 1,
                 "id": "00000000000000ab"}, **overrides)


class Protocol(unittest.TestCase):
    setUp = tls.TransportTests.setUp
    client = tls.TransportTests.client

    def start(self, *, screen=False, allowed=False, stats=True, layout=True):
        self.clicks = []
        self.now = 19
        config = deck.defaults() if layout else None
        if config:
            config[-1] = deck.preset("empty")
        self.panel = deck.Panel(tls.ADDRESS, metrics=stats, allow_keys=allowed, layout=config,
                                sender=lambda command: self.clicks.append(command) is None,
                                monitor_factory=FakeMonitor, clock=lambda: self.now)
        source = tls.WindowsSource(desktop=self.desk) if screen else None
        self.session = bridge.Serve(tls.ADDRESS, self.folder, source, panel=self.panel)
        self.addCleanup(self.session.stop)
        with patch.object(bridge, "_Server", tls.Local):
            self.session.start()
        self.port = self.session._server.server_address[1]
        self.conn = self.client()

    def request(self, doc, code=200, endpoint="/v1/panel", token=None):
        encoded = json.dumps(doc, separators=(",", ":")).encode() if isinstance(doc, dict) else doc
        self.conn.request("POST", endpoint, encoded, headers={
            "Authorization": self.token if token is None else token, "Content-Type": "application/json"})
        reply = self.conn.getresponse()
        data = reply.read()
        self.assertEqual(reply.status, code)
        self.assertIsNone(reply.headers.get("Transfer-Encoding"))
        self.assertEqual(len(data), int(reply.headers["Content-Length"]))
        self.assertLessEqual(len(data), 4096)
        if code != 200:
            self.assertFalse(data)
            return
        self.assertEqual(reply.headers.get_content_type(), "application/json")
        return json.loads(data.decode("utf8"))

    def test_layout_and_samples(self):
        self.start()
        stats = self.request({"op": "stats"})
        self.assertEqual(set(metrics.FIELDS), set(stats))
        self.assertEqual((stats["cpu"], stats["fps"], stats["temp"]), (34, -1, -1))
        body = self.request({"op": "layout"})
        self.assertFalse(body["enabled"])
        self.assertEqual(len(body["keys"]), 27)
        self.assertEqual(body["keys"][1], {"name": "播放暂停", "icon": "play", "tag": deck.action_tag("play")})
        self.assertEqual(body["keys"][-1], {"name": "", "icon": "empty", "tag": deck.action_tag("empty")})
        self.request(press(self.panel), 403)
        self.request(tls.DEFAULT, 403, endpoint="/v1/frame")
        self.assertFalse(self.clicks)
        self.assertFalse(self.desk.captures)
        self.assertFalse(self.session.stats()["connected"])

    def test_only_monitor(self):
        self.start(allowed=True, layout=False)
        self.request({"op": "stats"})
        self.request({"op": "layout"}, 403)
        self.request(press(self.panel), 403)
        self.assertEqual(self.panel.presses, 0)

    def test_only_actions_and_replay(self):
        self.start(allowed=True, stats=False)
        self.request({"op": "stats"}, 403)
        layout = self.request({"op": "layout"})
        self.assertTrue(layout["enabled"])
        self.request(press(self.panel, rev=1 if layout["rev"] != 1 else 2), 409)
        self.request(press(self.panel, page=2, slot=8), 422)
        self.assertEqual(self.request(press(self.panel)), {"ok": True})
        self.assertEqual(self.request(press(self.panel)), {"ok": True})
        self.request(press(self.panel, slot=7), 409)
        self.request(press(self.panel, id="1"*16), 429)
        self.now += .24
        self.request(press(self.panel, id="2"*16, page=1, slot=2))
        self.assertEqual(self.clicks, ["play", "page_down"])
        self.assertEqual(self.session.stats()["presses"], 2)

    def test_untrusted_and_invalid(self):
        self.start(allowed=True)
        self.request({"op": "layout"}, 401, token="Bearer incorrect")
        for invalid in (b'{"op":"stats","op":"stats"}', b'{"op":true}', b'["stats"]', b'x'*385,
                        {"op":"stats", "extra":True}, {"op":"write","text":"hello"},
                        press(self.panel, page=3), press(self.panel, slot=9),
                        press(self.panel, rev=True), press(self.panel, id=2),
                        press(self.panel, id="x"*16), press(self.panel, key=123)):
            self.request(invalid, 400)
        self.assertFalse(self.clicks)
        self.assertFalse(self.session.stats()["reads"])

    def test_same_tls_connection_as_frame(self):
        self.start(screen=True, allowed=False)
        stats = self.request({"op":"stats"})
        self.assertEqual(stats["gpu"], 61)
        sock = self.conn.sock
        self.assertEqual(tls.TransportTests.req(self)[0], 200)
        self.request({"op":"layout"})
        self.assertIs(self.conn.sock, sock)
        self.assertEqual(self.desk.captures, 1)
        self.assertFalse(self.clicks)

    def test_revoke(self):
        self.start(allowed=True)
        self.panel.stop()
        self.request(press(self.panel), 403)
        self.request({"op":"stats"},403)
        self.request({"op":"layout"},403)
        self.assertFalse(self.panel.monitor.active)
        self.assertFalse(self.clicks)


class Controls(unittest.TestCase):
    def test_custom_layout_roundtrip(self):
        with tempfile.TemporaryDirectory() as path:
            base = Path(path)
            config = deck.load_layout(base)
            self.assertEqual(len(config), 27)
            config[14] = {"name":"播放我的音乐", "action":"play", "icon":"music"}
            deck.save_layout(base, config)
            self.assertEqual(deck.load_layout(base), config)
            self.assertEqual([f.name for f in base.iterdir()], ["panel-layout.json"])
            self.assertNotIn("allow_keys", deck.layout_file(base).read_text("utf8"))

    def test_no_freeform_commands_or_unbounded_names(self):
        for field, bad in (("action","custom"), ("icon","upload"), ("name","abcd1234"),
                           ("name","   "),("name","x\n"),("name","\u200d"),("name","🐍")):
            with self.subTest(field=field,bad=bad), self.assertRaises(ValueError):
                keys = deck.defaults()
                keys[0][field] = bad
                deck.check_layout(keys)
        with self.assertRaises(ValueError):
            deck.check_layout(deck.defaults()[:-1])

    def test_no_execution_after_expiry(self):
        send = Mock()
        panel = deck.Panel("synthetic", allow_keys=True, layout=deck.defaults(), sender=send)
        self.assertEqual(panel.handle(press(panel), lambda: False)[0], 403)
        panel.stop()
        self.assertEqual(panel.handle(press(panel), lambda: True)[0], 403)
        send.assert_not_called()

    def test_concurrent_no_repeat(self):
        send = Mock(return_value=True)
        panel = deck.Panel("synthetic", allow_keys=True, layout=deck.defaults(), sender=send)
        with ThreadPoolExecutor(6) as pool:
            values = list(pool.map(lambda _: panel.handle(press(panel), lambda: True)[0], range(18)))
        self.assertEqual(values, [200]*18)
        send.assert_called_once_with("play")

    def test_failed_action_not_retried(self):
        send = Mock(side_effect=OSError("synthetic"))
        panel = deck.Panel("synthetic", allow_keys=True, layout=deck.defaults(), sender=send)
        for _ in range(2):
            self.assertEqual(panel.handle(press(panel), lambda: True), (503, None))
        send.assert_called_once_with("play")

    def test_synthetic_windows_key_batches(self):
        api = Mock()
        api.GetForegroundWindow.return_value = 23
        api.GetWindowThreadProcessId.return_value = 123
        api.GetAsyncKeyState.return_value = 0
        events = []
        def submit(count, batch, size):
            self.assertEqual(size, deck.c.sizeof(deck.Input))
            events.append([(int(item.event.keyboard.key),int(item.event.keyboard.flags)) for item in batch])
            return count
        api.SendInput.side_effect = submit
        with patch.object(deck.c, "WinDLL", return_value=api, create=True):
            self.assertTrue(deck.send_key("folder"))
            self.assertEqual(events, [[(0x5b,1),(0x45,0),(0x45,2),(0x5b,3)]])
            api.GetAsyncKeyState.return_value = -32768
            self.assertFalse(deck.send_key("desktop"))
            self.assertEqual(len(events), 1)


class Profiles(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.base = Path(folder.name)

    def test_legacy_migration_preserves_slots(self):
        keys = deck.defaults()
        keys[9]["name"] = "文档上页"
        path = deck.layout_file(self.base)
        path.write_text(json.dumps(keys), "utf8")
        old = path.read_bytes()
        active, profiles = deck.load_profiles(self.base)
        self.assertEqual(profiles, {active: keys})
        self.assertEqual(path.read_bytes(), old)
        profiles["我的直播"] = deck.template("直播助手")
        deck.save_profiles(self.base,"我的直播",profiles)
        self.assertEqual(deck.load_profiles(self.base),("我的直播",profiles))
        self.assertEqual(deck.load_layout(self.base)[0]["action"], "obs_mic")
        self.assertNotIn("allow_keys",path.read_text("utf8"))
        self.assertNotIn("speech",path.read_text("utf8"))

    def test_template_order_and_independence(self):
        layouts=[deck.template(k) for k in deck.TEMPLATES]
        self.assertEqual(len(layouts),4)
        self.assertEqual(len({json.dumps(x) for x in layouts}),4)
        self.assertTrue(all(len(x)==27 for x in layouts))
        layouts[0][0]["name"]="改动"
        self.assertEqual(deck.template("经典九宫格"), deck.defaults())
        self.assertEqual(layouts[1][0]["name"],"上一首")

    def test_bounded_profiles(self):
        names = {f"面板{i}": deck.defaults() for i in range(16)}
        deck.save_profiles(self.base, "面板0",names)
        names["多一份"]=deck.defaults()
        with self.assertRaises(ValueError):
            deck.save_profiles(self.base,"面板0",names)
        self.assertEqual(len(deck.load_profiles(self.base)[1]),16)
        for bad in ("../不合法"," ", 1, "名称"*6,"xy\n",None):
            with self.subTest(name=bad),self.assertRaises(ValueError):
                deck.profile_name(bad)
        with self.assertRaises(ValueError):
            deck.validate_profiles({"version":2,"active":"A","profiles":{"A":deck.defaults()},"allow_keys":True})

    def test_invalid_profile_never_replaces_good_file(self):
        deck.save_layout(self.base,deck.defaults())
        path=deck.layout_file(self.base)
        prior=path.read_bytes()
        with patch.object(deck.os,"replace",side_effect=PermissionError("blocked")):
            with self.assertRaises(PermissionError):
                deck.save_profiles(self.base,"影院",{"影院":deck.template("影音优先")})
        self.assertEqual(path.read_bytes(),prior)
        self.assertEqual(list(self.base.iterdir()),[path])
        non_executable=deck.defaults()
        non_executable[0]["path"]="example.exe"
        with self.assertRaises(ValueError):
            deck.save_layout(self.base,non_executable)
        self.assertEqual(path.read_bytes(),prior)

    def test_tags_do_not_depend_on_layout_or_expose_application_path(self):
        seen=set()
        for key in deck.PRESETS:
            expected=(int.from_bytes(hashlib.sha256(key.encode("ascii")).digest()[:4],"big")&0x7fffffff)or 1
            self.assertEqual(deck.action_tag(key),expected)
            self.assertNotIn(expected,seen)
            seen.add(expected)
        a,b=deck.defaults(),deck.defaults()
        a[0]=deck.preset("app_notes")
        b[0]=dict(a[0],action="app_paint")
        replies=[]
        for slots in (a,b):
            p=deck.Panel("synthetic",layout=slots)
            status,body=p.handle({"op":"layout"},lambda:True)
            self.assertEqual(status,200)
            self.assertEqual(set(body["keys"][0]),{"icon","name","tag"})
            self.assertNotIn(".exe",json.dumps(body))
            self.assertLess(len(json.dumps(body).encode("utf8")),4096)
            replies.append(body["keys"][0]["tag"])
        self.assertNotEqual(*replies)

    def test_app_launch_only_from_constant_path_without_arguments(self):
        target=Path("C:/Windows/System32/notepad.exe")
        with patch.object(deck,"local_app",return_value=target),patch.object(deck.subprocess,"Popen") as popen:
            self.assertTrue(deck.send_key("app_notes"))
            self.assertEqual(popen.call_args.args[0],[str(target)])
            self.assertFalse(popen.call_args.kwargs["shell"])
            self.assertEqual(popen.call_args.kwargs["cwd"],str(target.parent))
        with patch.object(deck,"local_app",return_value=None),patch.object(deck.subprocess,"Popen") as popen:
            self.assertFalse(deck.send_key("app_notes"))
            popen.assert_not_called()
        self.assertIsNone(deck.local_app("xyz.exe"))
        with patch.object(deck.c,"WinDLL",create=True) as dll:
            dll.return_value.IsUserAnAdmin.return_value=1
            self.assertIsNone(deck.local_app("app_notes"))
            dll.return_value.SHGetFolderPathW.assert_not_called()

    def test_local_app_requires_explicit_permission_and_cannot_be_replayed(self):
        slots=deck.defaults()
        slots[1]=deck.preset("app_obs")
        with patch.object(deck,"open_local_app",return_value=True) as launch:
            panel=deck.Panel("synthetic",layout=slots)
            self.assertEqual(panel.handle(press(panel),lambda:True)[0],403)
            launch.assert_not_called()
            panel=deck.Panel("synthetic",layout=slots,allow_keys=True)
            slots[1]=deck.preset("app_paint")
            self.assertEqual(panel.handle(press(panel),lambda:True)[0],200)
            self.assertEqual(panel.handle(press(panel),lambda:True)[0],200)
            launch.assert_called_once_with("app_obs")
        with self.assertRaises(ValueError):
            deck.decode_panel(json.dumps(dict(press(panel),path="x.exe")).encode())


class Readings(unittest.TestCase):
    def test_interval_and_interface_change(self):
        self.assertEqual(metrics.change((2,1,1),(2,2049,4097),2), (1,2))
        self.assertEqual(metrics.change((2,1,1),(4,2049,4097),2), (-1,-1))
        self.assertEqual(metrics.change((2,5,9),(2,1,10249),1), (-1,10))
        self.assertEqual(metrics.change(None,(1,0,0),1), (-1,-1))

    def test_busiest_engine(self):
        pairs = [(f"pid_{p}_luid_0x112_0x01_phys_0_eng_{e}_engtype_3D", n)
                 for p,e,n in [(100,1,35),(123,1,48),(921,2,50)]]
        self.assertEqual(metrics.gpu_busy(pairs), 83)
        self.assertEqual(metrics.gpu_busy([]), -1)
        self.assertEqual(metrics.gpu_busy([("unrecognized", 0)]), -1)

    def test_never_show_stale_values(self):
        monitor = metrics.Monitor("fake")
        self.assertEqual(monitor.snapshot(), metrics.BLANK)
        monitor.sample = (time.monotonic()-8,dict(metrics.BLANK,cpu=90))
        self.assertEqual(monitor.snapshot(), metrics.BLANK)
        monitor.sample = (time.monotonic(),dict(metrics.BLANK,cpu=55))
        self.assertEqual(monitor.snapshot()["cpu"],55)
        monitor.stop()
        self.assertEqual(monitor.snapshot(), metrics.BLANK)


class SpeechTests(unittest.TestCase):
    setUp = tls.TransportTests.setUp
    client = tls.TransportTests.client

    def open(self, enabled=True):
        self.panel = deck.Panel(tls.ADDRESS, speech=enabled)
        self.session = bridge.Serve(tls.ADDRESS, self.folder, None, panel=self.panel)
        self.addCleanup(self.session.stop)
        with patch.object(bridge, "_Server", tls.Local):
            self.session.start()
        self.port = self.session._server.server_address[1]
        self.conn = self.client()

    def request(self, raw, code, *, kind="text/plain; charset=utf-8", token=None):
        self.conn.request("POST", "/v1/speak", raw, headers={
            "Authorization": self.token if token is None else token, "Content-Type": kind})
        reply = self.conn.getresponse()
        body = reply.read()
        self.assertEqual(reply.status, code)
        self.assertIsNone(reply.headers.get("Transfer-Encoding"))
        self.assertEqual(len(body), int(reply.headers["Content-Length"]))
        if code == 200:
            self.assertEqual(reply.headers.get("X-PCM-Format"), "s16le;rate=16000;channels=1")
        else:
            self.assertFalse(body)
        return body

    def test_voice_disabled(self):
        self.open(False)
        self.request(b"test", 403)
        self.assertIsNone(self.panel.voice)

    def test_voice_validation_and_auth(self):
        self.open()
        with patch.object(voice.subprocess, "Popen") as proc:
            self.request(b"test", 401, token="Bearer incorrect")
            self.request(b"bad type", 400, kind="application/json")
            self.request(b"bad charset", 400, kind="text/plain; charset=gbk")
            for invalid in (b"", b"\xff", b"\0", b" ", b"abc\x02", b"x"*513):
                self.request(invalid, 400)
            proc.assert_not_called()

    def test_voice_bytes_and_shutdown(self):
        self.open()
        sample = bytes.fromhex("0100feff")*100
        self.panel.voice.speak = Mock(return_value=(200, sample))
        self.assertEqual(self.request(b"x"*512, 200), sample)
        self.panel.stop()
        self.request(b"test", 403)
        self.assertEqual(self.panel.voice.speak.call_count,1)

    def test_voice_response_bounds(self):
        self.open()
        for data in (b"", b"x", b"ab"*480001):
            self.panel.voice.speak = Mock(return_value=(200, data))
            self.request(b"test", 503)

    def test_voice_unavailable_or_expired(self):
        self.open()
        self.panel.voice = voice.Speech(self.folder/"nosuch.exe")
        self.request(b"test", 503)
        self.assertEqual(self.panel.voice.speak(b"hello", lambda:False), (403,b""))
        self.assertEqual(voice.decode_text(b"<speak>plain</speak>"), b"<speak>plain</speak>")

    @unittest.skipUnless(sys.platform=="win32","Windows hidden Tk")
    def test_voice_only_requires_local_confirmation(self):
        root = desktop.tk.Tk()
        root.withdraw()
        self.addCleanup(root.destroy)
        with tempfile.TemporaryDirectory() as folder:
            app = desktop.Desktop(root, Path(folder), fake_pair, lambda *a, **kw: Mock(),
                                  address_fn=lambda:["10.1.2.3"], source_factory=Mock())
            root.update_idletasks()
            app.menu.invoke(0)
            app.pair_button.invoke()
            app.panel_button.invoke()
            editor = app.editor
            self.assertFalse(editor.speech)
            for key in ("metrics", "deck", "speech"):
                editor.buttons[key].invoke()
            with patch.object(desktop.messagebox, "askokcancel", return_value=False):
                editor.start()
            self.assertIsNone(app.session.server)
            with patch.object(desktop.messagebox, "askokcancel", return_value=True):
                editor.start()
            self.assertIsNotNone(app.session.panel.voice)
            self.assertIsNone(app.session.panel.keys)
            self.assertIsNone(app.session.panel.monitor)
            app.session.source_factory.assert_not_called()
            app.session.revoke().stop()
            root.after_cancel(app.timer)
            if app.render_job is not None:
                root.after_cancel(app.render_job)


@unittest.skipUnless(sys.platform=="win32","Windows hidden Tk")
class Editor(unittest.TestCase):
    def new_editor(self):
        root=desktop.tk.Tk()
        root.withdraw()
        self.addCleanup(root.destroy)
        temp=tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        app=desktop.Desktop(root,Path(temp.name),fake_pair,lambda *a,**kw:Mock(),
                            address_fn=lambda:["10.1.2.3"],source_factory=Mock())
        self.addCleanup(lambda:root.after_cancel(app.render_job) if app.render_job is not None else None)
        self.addCleanup(lambda:root.after_cancel(app.timer))
        app.menu.invoke(0)
        app.pair_button.invoke()
        app.panel_button.invoke()
        root.update_idletasks()
        return app.editor

    def test_profile_edits_reorder_undo_and_rename(self):
        editor=self.new_editor()
        pristine=deck.defaults()
        editor.swap()
        editor.turn(2)
        editor.tile(20)
        self.assertEqual(editor.layout[0],pristine[20])
        self.assertEqual(editor.layout[20],pristine[0])
        self.assertEqual(editor.index,20)
        editor.undo()
        self.assertEqual(editor.layout,pristine)
        editor.apply_template("会议演示")
        editor.save_named("我的会议")
        self.assertEqual(editor.layout[1]["action"],"slides")
        with self.assertRaises(ValueError):
            editor.save_named(deck.DEFAULT_PROFILE)
        editor.toggle("allow_keys")
        editor.switch(deck.DEFAULT_PROFILE)
        self.assertEqual(editor.layout,pristine)
        self.assertFalse(editor.allow_keys)
        editor.switch("我的会议")
        editor.save_named("教室",rename=True)
        self.assertNotIn("我的会议",editor.profiles)
        self.assertEqual(deck.load_profiles(editor.app.pair_root)[0],"教室")
        with patch.object(desktop.messagebox,"askokcancel",return_value=True):
            editor.delete()
        self.assertEqual(editor.profile,deck.DEFAULT_PROFILE)
        self.assertEqual(editor.layout,pristine)

    def test_discard_and_restore_are_reversible(self):
        editor=self.new_editor()
        editor.save_named("新方案")
        editor.turn(1)
        editor.restore_page(clear=True)
        self.assertTrue(all(i["action"]=="empty" for i in editor.layout[9:18]))
        editor.restore_page()
        self.assertEqual(editor.layout,deck.defaults())
        editor.undo()
        with patch.object(desktop.messagebox,"askokcancel",return_value=False):
            editor.switch(deck.DEFAULT_PROFILE)
            editor.back()
        self.assertIsNotNone(editor.app.editor)
        self.assertEqual(editor.profile,"新方案")
        editor.undo()
        self.assertEqual(editor.layout,deck.defaults())
        editor.save_as()
        editor.app.root.update_idletasks()
        editor.start()
        self.assertFalse(editor.app.session.server)
        editor.back()
        self.assertIsNone(editor.sheet)
        self.assertIsNotNone(editor.app.editor)

    def test_app_permission_notice_lists_programs_without_launching(self):
        editor=self.new_editor()
        editor.apps={"app_notes"}
        editor.replace("app_notes")
        editor.toggle("allow_keys")
        with patch.object(desktop.messagebox,"askokcancel",return_value=False) as confirm, \
                patch.object(deck,"open_local_app") as start:
            editor.start()
        self.assertIn("记事本",confirm.call_args.args[1])
        start.assert_not_called()
        self.assertIsNone(editor.app.session.server)

    def test_no_screen_or_actions_by_default(self):
        root = desktop.tk.Tk()
        root.withdraw()
        self.addCleanup(root.destroy)
        with tempfile.TemporaryDirectory() as folder:
            app = desktop.Desktop(root, Path(folder), fake_pair, lambda *a, **kw: Mock(),
                                  address_fn=lambda:["10.1.2.3"], source_factory=Mock())
            root.update_idletasks()
            app.menu.invoke(0)
            app.pair_button.invoke()
            app.panel_button.invoke()
            editor = app.editor
            self.assertFalse(editor.allow_keys or editor.screen)
            editor.replace("play")
            editor.name.set("我的音乐")
            editor.save()
            editor.toggle("allow_keys")
            with patch.object(desktop.messagebox, "askokcancel", return_value=False):
                editor.start()
            self.assertIsNone(app.session.server)
            editor.toggle("allow_keys")
            editor.start()
            self.assertTrue(app.session.server)
            app.session.source_factory.assert_not_called()
            self.assertFalse(app.session.panel.allow)
            self.assertEqual(app.session.panel.keys[0]["name"],"我的音乐")
            app.session.revoke().stop()
            root.after_cancel(app.timer)
            if app.render_job is not None:
                root.after_cancel(app.render_job)


if __name__=="__main__":
    unittest.main()
