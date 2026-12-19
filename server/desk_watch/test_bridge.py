"""Exercise a temporary TLS server on loopback with a synthetic desktop only."""
from __future__ import annotations
from concurrent.futures import ThreadPoolExecutor
import hashlib
import http.client
from io import BytesIO
import json
from pathlib import Path
import socket
import ssl
import struct
import sys
import tempfile
import time
import unittest
from unittest.mock import patch
from PIL import Image

sys.path.insert(0,str(Path(__file__).resolve().parent))
try:
    import bridge
    from windows_source import WindowsSource,Screen
finally:
    sys.path.pop(0)

ADDRESS="192.168.90.51"
DEFAULT=dict(z=100,cx=5000,cy=5000,fps=20,action="none",x=0,y=0,frame=0)


class Drawing:
    def __init__(self):
        self.clicks=[]
        self.captures=0
        self.res=Screen(1440,900)
        self.image=Image.new("RGB",(1440,900),"#193355")
        self.image.paste("#fabc50",(720,450,1440,900))
        self.error=False

    def screen(self):
        return self.res

    def cursor(self):
        return (80,60)

    def grab(self):
        if self.error:
            raise OSError("generated failure")
        self.captures+=1
        return self.image

    def click(self,x,y,right,screen):
        self.clicks.append((x,y,right))
        return True


class Local(bridge._Server):
    def __init__(self, addr, owner):
        super().__init__(("127.0.0.1",0),owner)
    def verify_request(self,request,client):
        return client[0]=="127.0.0.1" and self.owner.live()


class TransportTests(unittest.TestCase):
    def setUp(self):
        tmp=tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder=Path(tmp.name)/"new"
        f=bridge.create_pairing(ADDRESS,self.folder)
        self.pair=json.loads(f.read_bytes())
        self.token="Bearer "+self.pair["token"]
        self.desk=Drawing()

    def open(self,control=False):
        source=WindowsSource(desktop=self.desk,allow_control=control)
        self.session=bridge.Serve(ADDRESS,self.folder,source,allow_control=control)
        self.addCleanup(self.session.stop)
        with patch.object(bridge,"_Server",Local):
            self.session.start()
        self.port=self.session._server.server_address[1]
        self.conn=self.client()

    def client(self):
        ctx=ssl.create_default_context(cadata=self.pair["caPem"])
        ctx.maximum_version=ssl.TLSVersion.TLSv1_2
        conn=http.client.HTTPSConnection(ADDRESS,bridge.PORT,timeout=3,context=ctx)
        self.addCleanup(conn.close)
        conn._create_connection=lambda *args,**kw: socket.create_connection(("127.0.0.1",self.port),timeout=3)
        return conn

    def req(self, *, conn=None, token=None, custom=None, target="/v1/frame", **fields):
        conn=conn or self.conn
        body=custom if custom is not None else json.dumps(dict(DEFAULT,**fields),separators=(",",":"))
        conn.request("POST",target,body,headers={"Content-Type":"application/json","Authorization":self.token if token is None else token})
        r=conn.getresponse()
        packet=r.read()
        if r.status!=200:
            self.assertFalse(packet)
            return r.status,None,None,None
        self.assertEqual(len(packet),int(r.headers["Content-Length"]))
        self.assertLessEqual(len(packet),96*1024)
        magic,seq,flags=struct.unpack(">4sII",packet[:12])
        self.assertEqual(magic,b"DSK1")
        self.assertTrue(0<seq<=0xffffffff)
        with Image.open(BytesIO(packet[12:])) as frame:
            self.assertEqual(frame.size,(480,272))
            self.assertEqual(frame.format,"JPEG")
            self.assertFalse(frame.info.get("progressive"))
            frame.load()
            pixels=frame.copy()
        return r.status,seq,flags,pixels

    def test_private_only_and_unique_pair(self):
        self.assertLess((self.folder/"desk-watch.json").stat().st_size,4096)
        self.assertEqual(set(self.pair),{"url","token","caPem"})
        self.assertEqual(self.pair["url"],"https://"+ADDRESS+":8756")
        self.assertEqual(len(self.pair["token"]),64)
        self.assertNotIn("PRIVATE",str(self.pair))
        with self.assertRaises(FileExistsError):
            bridge.create_pairing(ADDRESS,self.folder)
        for entry in ["0.0.0.0","127.0.0.1","8.8.8.8","169.254.1.37","::1","172.32.0.1","10.0.0.1:443"]:
            with self.assertRaises(ValueError):
                bridge.create_pairing(entry,self.folder/"another")
        for ip in ("10.0.0.2","172.16.111.82","192.168.1.23"):
            self.assertTrue(bridge._private(ip))
        with self.assertRaises(ValueError):
            bridge.Serve("192.168.90.52",self.folder,None)
        self.assertEqual(self.desk.captures,0)

    def test_required_auth_and_bad_requests(self):
        self.open()
        self.assertEqual(self.req(token="Bearer incorrect")[0],401)
        self.assertEqual(self.req(target="/v1/other")[0],404)
        for case in (dict(fps=45),dict(z=401),dict(cy=-1),dict(x=480),dict(action="type"),
                     dict(frame=-4),dict(custom='{"z":100,"z":110}'),dict(extra="unexpected"),dict(y=True)):
            self.assertEqual(self.req(**case)[0],400)
        self.assertEqual(self.desk.captures,0)
        self.assertEqual(self.desk.clicks,[])

    def test_tls_view_only(self):
        self.open()
        _,seq,flags,frame=self.req()
        self.assertEqual(flags,0)
        self.assertLess(sum(frame.getpixel((0,1))),24)
        self.assertGreater(frame.getpixel((390,247))[0],160)
        code,new,flags,_=self.req(action="left",x=122,y=34,frame=seq)
        self.assertEqual((code,flags),(200,2))
        self.assertGreater(new,seq)
        self.assertFalse(self.desk.clicks)
        self.assertEqual(self.conn.sock.version(),"TLSv1.2")

    def test_split_request_rejection(self):
        self.open(True)
        for _ in range(12):
            client=self.client()
            client.putrequest("POST","/v1/frame")
            client.putheader("Content-Type","application/json")
            client.putheader("Authorization","Bearer wrong")
            packet=json.dumps(DEFAULT).encode("ascii")
            client.putheader("Content-Length",str(len(packet)))
            client.endheaders()
            time.sleep(.012)
            client.send(packet)
            response=client.getresponse()
            self.assertEqual(response.status,401)
            self.assertEqual(response.read(),b"")
            client.close()
        self.assertEqual(self.desk.captures,0)
        self.assertFalse(self.desk.clicks)
        self.assertFalse(self.session.stats()["connected"])

    def test_matching_frame_deduplication_and_padding(self):
        self.open(True)
        _,seq,flags,_=self.req()
        self.assertEqual(flags,1)
        _,b,flags,_=self.req(action="left",frame=seq,x=240,y=136)
        self.assertEqual(flags,1)
        self.assertEqual(len(self.desk.clicks),1)
        x,y,right=self.desk.clicks[0]
        self.assertFalse(right)
        self.assertLess(abs(x-720)+abs(y-450),8)
        self.assertEqual(self.req(action="left",frame=seq,x=240,y=136)[2],3)
        _,c,flags,_=self.req(action="right",frame=b,x=0,y=12)
        self.assertEqual(flags,3)
        self.assertEqual(self.req(action="right",frame=c,x=410,y=252)[2],1)
        self.assertEqual([p[-1] for p in self.desk.clicks],[False,True])
        self.assertEqual(self.session.stats()["clicks"],2)

    def test_viewport_and_stale_frames(self):
        self.open(True)
        _,seq,_,_=self.req()
        _,nextid,flags,_=self.req(z=200,cx=7000,cy=7000,action="left",frame=seq,x=200,y=100)
        self.assertEqual(flags,3)
        self.assertEqual(self.req(z=200,cx=7000,cy=7000,action="left",frame=nextid,x=240,y=136)[2],1)
        x,y,_=self.desk.clicks[-1]
        self.assertTrue(abs(x-1008)<8 and abs(y-630)<8)
        _,old,_,_=self.req()
        time.sleep(.83)
        self.assertEqual(self.req(action="left",frame=old,x=332,y=141)[2],3)
        self.assertEqual(len(self.desk.clicks),1)

    def test_exclusive_viewer_and_stop(self):
        self.open(True)
        self.req()
        self.assertEqual(self.req(conn=self.client())[0],409)
        self.session.stop()
        self.assertFalse(self.session.stats()["active"])
        with self.assertRaises((ConnectionError,OSError,http.client.HTTPException)):
            self.req()
        self.assertEqual(self.desk.captures,1)
        self.assertFalse(self.desk.clicks)
        with self.assertRaises(RuntimeError):
            self.session.start()

    def test_short_expiry(self):
        with patch.object(bridge,"SESSION",.35):
            self.open()
            self.req()
            time.sleep(.53)
            self.assertFalse(self.session.live())
            with self.assertRaises((ConnectionError,OSError,http.client.HTTPException)):
                self.req()

    def test_capture_failure_has_no_private_text(self):
        self.open()
        self.desk.error=True
        self.assertEqual(self.req()[0],503)
        self.assertNotIn("generated",self.session.stats()["error"])

    def test_untrusted_certificate(self):
        self.open()
        other=bridge.create_pairing(ADDRESS,self.folder.parent/"other")
        self.pair=json.loads(other.read_bytes())
        with self.assertRaises(ssl.SSLCertVerificationError):
            self.req(conn=self.client())
        self.assertEqual(self.desk.captures,0)

if __name__=="__main__":
    unittest.main()
