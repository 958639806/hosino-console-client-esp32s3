"""Local-only codec checks. Set FFMPEG / FFPROBE for standard tools.

Set HOSINO_FLV_FFMPEG to also test the custom MJPEG-FLV encoder.
"""
import io
import os
import shutil
import subprocess
import tempfile
import threading
import unittest
from pathlib import Path
from unittest import mock

if __package__:
    from . import transcode as tc
else:
    import transcode as tc


def inspect_tags(data):
    # Independent wire check, including the trailing PreviousTagSize fields.
    assert data[:5] == b"FLV\1\5" and data[5:13] == b"\0\0\0\x09\0\0\0\0"
    video, audio = [], []
    pos = 13
    while pos < len(data):
        header = data[pos:pos + 11]
        n = int.from_bytes(header[1:4], "big")
        tick = int.from_bytes(header[7:8] + header[4:7], "big")
        pos += 11
        body = data[pos:pos+n]
        assert len(body) == n and int.from_bytes(data[pos+n:pos+n+4], "big") == n + 11
        pos += n + 4
        if header[0] == 9:
            assert body[:3] == b"\x11\xff\xd8" and body[-2:] == b"\xff\xd9"
            video.append((tick, body[1:]))
        elif header[0] == 8:
            assert body[0] == 0x3a and n % 2 == 1
            audio.append((tick, body[1:]))
        else:
            assert header[0] == 18
    assert pos == len(data) and video and audio
    return video, audio


class ProfileTest(unittest.TestCase):
    def test_low_delay_is_an_input_option_for_vvc_only(self):
        for codec,threads in (("hevc","2"),("h264","2"),("vvc","1")):
            for native in (True,False):
                with self.subTest(codec=codec,native=native):
                    info=tc.VideoInfo(70000,640,360,True,codec)
                    command=tc._command(__file__,info,"ffmpeg",35000,20,800,native)
                    split=command.index("-i")
                    self.assertEqual(command[command.index("-threads")+1],threads)
                    self.assertEqual(command[command.index("-ss")+1],"35.000")
                    self.assertEqual(command[command.index("-protocol_whitelist")+1],"file")
                    self.assertEqual("+low_delay" in command,codec=="vvc")
                    if codec=="vvc":
                        pos=command.index("-flags:v")
                        self.assertEqual(command[pos+1],"+low_delay")
                        self.assertLess(pos+1,split)
                    self.assertEqual(command[command.index("-threads:v")+1],"2")
                    self.assertNotIn("+low_delay",command[split:])

    def test_square_pixel_geometry(self):
        for w,h,rotation,sar,expected in (
            (1080,1920,0,1,(240,426)), (1920,1080,0,1,(384,216)),
            (1920,1080,90,1,(240,426)), (1080,1080,0,1,(256,256)),
            (720,576,0,64/45,(384,216)),
        ):
            self.assertEqual(tc.output_size(tc.VideoInfo(2000,w,h,True,"h264",rotation,sar)), expected)

    def test_invalid_profile_or_position_never_spawns(self):
        info = tc.VideoInfo(1000, 640, 360, True, "h264")
        with mock.patch.object(tc.subprocess, "Popen") as spawn:
            for options in [dict(fps=19), dict(video_kbps=0), dict(start_ms=-1), dict(start_ms=1000)]:
                with self.assertRaises(tc.TranscodeError):
                    next(tc.stream_flv(__file__, info, **options))
            spawn.assert_not_called()

    def test_incomplete_or_non_pcm_stream_does_not_publish(self):
        header = b"FLV\x01\x05\0\0\0\x09\0\0\0\0"
        def tag(kind, payload):
            return bytes([kind,0,0,len(payload)]) + bytes(7) + payload + (len(payload)+11).to_bytes(4,"big")
        frame = tag(9,b"\x11\xff\xd8\xff\xd9")
        sound = tag(8,b"\x3a\0\0")
        for broken in (header+frame, header+frame+sound[:-1], header+frame+tag(8,b"\xa0\x01\x01"),
                       header+frame+sound+frame[:-3]):
            with self.assertRaises(tc.TranscodeError):
                list(tc._mux(io.BytesIO(broken),True,20,100))


FF = os.environ.get("FFMPEG") or shutil.which("ffmpeg")
FP = os.environ.get("FFPROBE") or shutil.which("ffprobe")


@unittest.skipUnless(FF and FP,"standard FFmpeg and ffprobe required")
class EncodingTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)

    def source(self, size, sound=True):
        path = self.folder / "clip.mp4"
        tracks = ["-f","lavfi","-i","sine=frequency=440:sample_rate=48000","-c:a","aac"] if sound else []
        subprocess.run([FF,"-nostdin","-v","error","-y","-f","lavfi","-i",f"testsrc2=size={size}:rate=30",
                        *tracks,"-c:v","libx264","-preset","ultrafast","-threads:v","2",
                        "-t","2",str(path)], check=True, timeout=15)
        info = tc.probe_video(path, FP)
        self.assertEqual(info.has_audio,sound)
        return path,info

    def verify(self, size, sound, start, native=None):
        src,info = self.source(size,sound)
        options = dict(ffmpeg=native or FF, start_ms=start, native_flv=bool(native))
        chunks = tc.stream_flv(src,info,**options)
        first = next(chunks)
        inspect_tags(first)  # both tracks must be available to the ESP32 immediately
        self.assertLess(len(first),96*1024)
        data = first + b"".join(chunks)
        video,audio = inspect_tags(data)
        span = 2000-start
        self.assertEqual([tick for tick,_ in video],list(range(0,span,50)))
        samples = 0
        for tick,raw in audio:
            self.assertLessEqual(abs(tick-round(samples*1000/22050)),1)
            samples += len(raw)//2
        self.assertLessEqual(abs(samples - 22050*span/1000),2)
        self.assertEqual(any(b"".join(buf for _,buf in audio)),sound)
        self.assertGreater(len({frame for _,frame in video}),1)
        # Decode actual JPEGs, without relying on ffprobe supporting the FLV extension.
        pixels = subprocess.check_output([FF,"-v","error","-f","mjpeg","-i","pipe:0",
                                          "-pix_fmt","rgb565le","-f","rawvideo","pipe:1"],
                                         input=b"".join(frame for _,frame in video),timeout=15)
        w,h=tc.output_size(info)
        self.assertEqual(len(pixels),w*h*2*len(video))
        self.assertEqual(b"".join(tc._mux(io.BytesIO(data),True,20,span)),data)

    def test_portrait_audio_and_seek(self):
        self.verify("540x960", True, 500)

    def test_landscape_no_sound(self):
        self.verify("640x360", False, 0)

    @unittest.skipUnless(os.environ.get("HOSINO_FLV_FFMPEG"),"optional patched FFmpeg")
    def test_custom_native_flv(self):
        self.verify("540x960",True,0,os.environ["HOSINO_FLV_FFMPEG"])
        self.verify("640x360",False,0,os.environ["HOSINO_FLV_FFMPEG"])

    def test_cache_and_fast_cancel(self):
        src,info = self.source("256x256")
        dest = self.folder / "cache.flv"
        options = dict(ffmpeg=FF, native_flv=False)
        size = tc.cache_flv(src,info,dest,**options)
        original = dest.read_bytes()
        self.assertEqual(size,len(original))
        inspect_tags(original)
        with self.assertRaisesRegex(tc.TranscodeError,"cache size"):
            tc.cache_flv(src,info,dest,max_bytes=4096,**options)
        cancel = threading.Event()
        chunks = tc.stream_flv(src,info,cancel=cancel,**options)
        children = []
        launch = subprocess.Popen
        def record(*args, **kwargs):
            children.append(launch(*args, **kwargs))
            return children[-1]
        with mock.patch.object(tc.subprocess,"Popen",side_effect=record):
            next(chunks)
            cancel.set()
            with self.assertRaises(tc.TranscodeError):
                next(chunks)
            direct = tc.stream_flv(src,info,**options)
            next(direct)
            direct.close()
        self.assertEqual(len(children),2)
        self.assertTrue(all(child.returncode is not None and child.stdout.closed for child in children))
        self.assertFalse(list(self.folder.glob("*.part")))
        self.assertEqual(dest.read_bytes(),original)


if __name__ == "__main__":
    unittest.main()
