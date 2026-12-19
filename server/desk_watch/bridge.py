"""Foreground Windows companion for the owner's paired ESP32 display.

The PC GUI supplies a short-lived frame source. No desktop API is called on
import, pairing, discovery, an unauthenticated connection, or idle timeout.
"""
from __future__ import annotations

from collections import OrderedDict
import datetime as dt
import hashlib
import hmac
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import ipaddress
import json
import os
from pathlib import Path
import re
import secrets
import socket
import ssl
import struct
import threading
import time

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID
from desk_panel import decode_panel
from desk_voice import MAX_PCM

PORT = 8756
SESSION = 1800
MAX_JPEG = 96 * 1024 - 12
PRIVATE = tuple(ipaddress.ip_network(s) for s in ("192.168.0.0/16", "172.16.0.0/12", "10.0.0.0/8"))


def _private(host):
    try:
        addr = ipaddress.IPv4Address(host)
    except (TypeError,ValueError):
        return False
    return str(addr) == host and any(addr in net and addr not in (net.network_address,net.broadcast_address)
                                     for net in PRIVATE)


def _exclusive(path, data):
    fd=os.open(path,os.O_WRONLY|os.O_CREAT|os.O_EXCL|getattr(os,"O_BINARY",0),0o600)
    with os.fdopen(fd,"wb") as out:
        out.write(data)
        out.flush()
        os.fsync(out.fileno())


def create_pairing(address: str, directory: Path) -> Path:
    """Generate a new pairing in an empty, app-specific user directory."""
    if not _private(address):
        raise ValueError("请选择本机的局域网 IPv4 地址")
    directory=Path(directory)
    if directory.is_symlink():
        raise ValueError("请使用独立配对目录")
    directory.mkdir(mode=0o700,parents=True,exist_ok=True)
    if any(directory.iterdir()):
        raise FileExistsError("配对目录已有文件，请另选空目录")
    key=ec.generate_private_key(ec.SECP256R1())
    now=dt.datetime.now(dt.timezone.utc)
    name=x509.Name([x509.NameAttribute(NameOID.COMMON_NAME,address)])
    cert=(x509.CertificateBuilder().subject_name(name).issuer_name(name)
          .public_key(key.public_key()).serial_number(x509.random_serial_number())
          .not_valid_before(now-dt.timedelta(minutes=10)).not_valid_after(now+dt.timedelta(days=365))
          .add_extension(x509.SubjectAlternativeName([x509.IPAddress(ipaddress.ip_address(address)),
                                                     x509.DNSName(address)]),critical=False)
          .add_extension(x509.BasicConstraints(ca=True,path_length=0),critical=True)
          .add_extension(x509.KeyUsage(True,False,False,False,False,True,False,False,False),critical=True)
          .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]),critical=False)
          .add_extension(x509.SubjectKeyIdentifier.from_public_key(key.public_key()),critical=False)
          .add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(key.public_key()),critical=False)
          .sign(key,hashes.SHA256()))
    pem=cert.public_bytes(serialization.Encoding.PEM)
    private=key.private_bytes(serialization.Encoding.PEM,serialization.PrivateFormat.PKCS8,
                              serialization.NoEncryption())
    pair=dict(url=f"https://{address}:{PORT}",token=secrets.token_hex(32),caPem=pem.decode("ascii"))
    blob=json.dumps(pair,separators=(",",":")).encode("ascii")
    if len(blob)>4096:
        raise ValueError("配对文件过大")
    _exclusive(directory/"server.key",private)
    _exclusive(directory/"server.crt",pem)
    result=directory/"desk-watch.json"
    _exclusive(result,blob)
    return result


def _read_pair(address, directory):
    directory=Path(directory)
    if directory.is_symlink() or any((directory/f).is_symlink() for f in ("server.crt","server.key","desk-watch.json")):
        raise ValueError("请重新配对")
    raw=(directory/"desk-watch.json").read_bytes()
    if not 0<len(raw)<=4096:
        raise ValueError("配对文件无效")
    pair=json.loads(raw)
    if (type(pair) is not dict or pair.get("url")!=f"https://{address}:{PORT}"
            or type(pair.get("token")) is not str or not re.fullmatch("[0-9a-f]{64}",pair["token"])
            or pair.get("caPem")!=(directory/"server.crt").read_text("ascii")):
        raise ValueError("电脑地址或配对信息已更改，请重新配对")
    cert=x509.load_pem_x509_certificate(pair["caPem"].encode("ascii"))
    now=dt.datetime.now(dt.timezone.utc)
    if not cert.not_valid_before_utc<=now<cert.not_valid_after_utc:
        raise ValueError("配对证书已过期或电脑时钟异常")
    if ipaddress.ip_address(address) not in cert.extensions.get_extension_for_class(
            x509.SubjectAlternativeName).value.get_values_for_type(x509.IPAddress):
        raise ValueError("电脑地址已更改，请重新配对")
    ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version=ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(directory/"server.crt",directory/"server.key")
    return ctx,hashlib.sha256(("Bearer "+pair["token"]).encode("ascii")).digest()


def _unique(rows):
    result=dict(rows)
    if len(rows)!=len(result):
        raise ValueError()
    return result


def decode(raw):
    doc=json.loads(raw.decode("utf8"),object_pairs_hook=_unique)
    if not isinstance(doc,dict) or set(doc)!={"z","cx","cy","action","frame","x","y","fps"}:
        raise ValueError()
    for n,lo,hi in (("z",100,400),("cx",0,10000),("cy",0,10000),("frame",0,0xffffffff),
                    ("x",0,479),("y",0,271)):
        if type(doc[n]) is not int or not lo<=doc[n]<=hi:
            raise ValueError()
    if (doc["action"] not in ("none","left","right") or type(doc["fps"]) is not int
            or doc["fps"] not in (10,15,20)):
        raise ValueError()
    return doc


class _Protocol:
    """Frame IDs have meaning only within this authenticated TLS connection."""
    def __init__(self, owner):
        self.owner=owner
        self.seq=secrets.randbelow(0x3fffffff)+1
        self.frames=OrderedDict()
        self.last=0.0
        self.used=0
        self.previous=None

    def sample(self, data):
        session=self.owner
        target=(data["z"],data["cx"],data["cy"])
        if target!=self.previous:
            self.frames.clear()
            self.previous=target
        delay=self.last+1/data["fps"]-time.monotonic()
        if delay>0 and session._halt.wait(delay):
            return None
        if not session.live():
            return None
        self.last=time.monotonic()
        flags=int(session.control)
        if data["action"]!="none":
            mapped=self.frames.get(data["frame"])
            accepted=False
            if (session.control and mapped is not None and data["frame"]>self.used and
                    self.last-mapped[0]<=.8 and session.live()):
                self.used=data["frame"]
                accepted=session.source.click(mapped[1],data["x"],data["y"],data["action"]=="right")
            if not accepted:
                flags|=2
            else:
                session.clicks+=1
        if not session.live():
            return None
        jpeg,mapping=session.source.capture(*target)
        if (not isinstance(jpeg,bytes) or not 4<=len(jpeg)<=MAX_JPEG
                or not jpeg.startswith(b"\xff\xd8") or not jpeg.endswith(b"\xff\xd9")):
            raise ValueError("无效画面")
        if not session.live():
            return None
        self.seq+=1
        self.frames[self.seq]=(self.last,mapping)
        while len(self.frames)>6:
            self.frames.popitem(last=False)
        return struct.pack(">4sII",b"DSK1",self.seq,flags)+jpeg


class _Handler(BaseHTTPRequestHandler):
    protocol_version="HTTP/1.1"
    server_version="DeskWatch"
    sys_version=""
    def log_message(self,*args):
        pass

    def finish(self):
        if getattr(self,"owned",False):
            self.server.owner._viewer.release()
        super().finish()

    def send_error(self,code,message=None,explain=None):
        self.reply(code)

    def handle_expect_100(self):
        self.reply(417)
        return False

    def reply(self,code,frame=b"",*,panel=False,voice=False):
        if code!=200:
            self.close_connection=True
        self.send_response(code)
        self.send_header("Cache-Control","no-store")
        self.send_header("Content-Type","application/json; charset=utf-8" if panel else "application/octet-stream")
        if voice:
            self.send_header("X-PCM-Format","s16le;rate=16000;channels=1")
        self.send_header("Content-Length",str(len(frame)))
        if self.close_connection:
            self.send_header("Connection","close")
        self.end_headers()
        if frame:
            self.wfile.write(frame)

    def do_POST(self):
        owner=self.server.owner
        lengths=self.headers.get_all("Content-Length",[])
        readable=(len(lengths)==1 and re.fullmatch(r"[1-9][0-9]{0,3}",lengths[0])
                 and int(lengths[0])<=4096
                 and not self.headers.get_all("Transfer-Encoding"))
        # The watch writes headers and body separately. Closing a Windows TLS
        # socket with unread request bytes can discard even a valid 401 reply.
        # Consume only a bounded body and never parse it before authentication.
        # Drain modest oversize requests too, but never pass them to a handler.
        body=self.rfile.read(int(lengths[0])) if readable else None
        if readable and int(lengths[0])>(512 if self.path=="/v1/speak" else 384):
            body=None
        if self.path not in ("/v1/frame","/v1/panel","/v1/speak"):
            return self.reply(404)
        auth=self.headers.get_all("Authorization",[])
        if len(auth)!=1 or not hmac.compare_digest(owner.auth,hashlib.sha256(auth[0].encode("latin-1")).digest()):
            return self.reply(401)
        if self.path=="/v1/speak":
            if (owner.panel is None or owner.panel.voice is None or owner.panel.stopped.is_set()
                    or not owner.live()):
                return self.reply(403)
            if (body is None or len(body)!=int(lengths[0]) or self.headers.get_content_type()!="text/plain"
                    or self.headers.get_content_charset("utf-8")!="utf-8"):
                return self.reply(400)
            try:
                status,pcm=owner.panel.voice.speak(body,owner.live)
            except (ValueError,TypeError):
                return self.reply(400)
            except Exception:
                return self.reply(503)
            if not owner.live() or owner.panel.stopped.is_set():
                return self.reply(403)
            if status!=200:
                return self.reply(status)
            if not 0<len(pcm)<=MAX_PCM or len(pcm)%2:
                return self.reply(503)
            return self.reply(200,pcm,voice=True)
        if (body is None or len(body)!=int(lengths[0])
                or self.headers.get_content_type()!="application/json"):
            return self.reply(400)
        if self.path=="/v1/panel":
            if owner.panel is None or not owner.live():
                return self.reply(403)
            try:
                request=decode_panel(body)
            except (ValueError,TypeError,RecursionError):
                return self.reply(400)
            try:
                status,result=owner.panel.handle(request,owner.live)
                if not owner.live():
                    return self.reply(403)
                if status!=200:
                    return self.reply(status)
                encoded=json.dumps(result,separators=(",",":"),ensure_ascii=False,allow_nan=False).encode("utf8")
                if len(encoded)>4096:
                    return self.reply(503)
            except Exception:
                return self.reply(503)
            return self.reply(200,encoded,panel=True)
        if owner.source is None:
            return self.reply(403)
        try:
            data=decode(body)
        except (ValueError,TypeError,RecursionError):
            return self.reply(400)
        if not owner.live():
            return self.reply(403)
        if not getattr(self,"owned",False):
            if not owner._viewer.acquire(blocking=False):
                return self.reply(409)
            self.owned=True
            self.protocol=_Protocol(owner)
        try:
            frame=self.protocol.sample(data)
        except Exception:
            owner.error="主屏幕暂不可用，请检查电脑状态"
            return self.reply(503)
        if frame is None or not owner.live():
            return self.reply(403)
        self.reply(200,frame)
        owner.frames+=1
        owner.error=""


class _Server(ThreadingHTTPServer):
    daemon_threads=True
    allow_reuse_address=False
    request_queue_size=4

    def __init__(self, address, owner):
        self.owner=owner
        self.limit=threading.BoundedSemaphore(4)
        self.sockets=set()
        self.lock=threading.Lock()
        super().__init__(address,_Handler)

    def server_bind(self):
        if hasattr(socket,"SO_EXCLUSIVEADDRUSE"):
            self.socket.setsockopt(socket.SOL_SOCKET,socket.SO_EXCLUSIVEADDRUSE,1)
        super().server_bind()

    def verify_request(self,request,client_address):
        return _private(client_address[0]) and self.owner.live()

    def process_request(self,request,client_address):
        if not self.limit.acquire(blocking=False):
            self.shutdown_request(request)
            return
        try:
            super().process_request(request,client_address)
        except Exception:
            self.limit.release()
            raise

    def process_request_thread(self,request,client_address):
        tls=None
        try:
            request.settimeout(4)
            request.setsockopt(socket.IPPROTO_TCP,socket.TCP_NODELAY,1)
            tls=self.owner.ctx.wrap_socket(request,server_side=True,do_handshake_on_connect=False)
            with self.lock:
                if not self.owner.live():
                    return
                self.sockets.add(tls)
            tls.do_handshake()
            tls.settimeout(6)
            self.finish_request(tls,client_address)
        except (ConnectionError,TimeoutError,ssl.SSLError,OSError):
            pass
        except Exception:
            self.owner.error="连接已中断，请在手表重新连接"
        finally:
            if tls:
                with self.lock:
                    self.sockets.discard(tls)
                tls.close()
            request.close()
            self.limit.release()

    def close_viewers(self):
        with self.lock:
            for sock in list(self.sockets):
                try:
                    sock.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass

    def handle_error(self,*args):
        self.owner.error="局域网连接暂不可用"


class Serve:
    """One explicit local sharing window. Never restarts, even after expiry."""
    def __init__(self,address:str,directory:Path,source,*,allow_control=False,panel=None):
        if not _private(address):
            raise ValueError("仅支持私有局域网 IPv4 地址")
        self.address=address
        self.ctx,self.auth=_read_pair(address,directory)
        self.source=source
        self.control=source is not None and allow_control is True
        self.panel=panel
        self._viewer=threading.Lock()
        self._halt=threading.Event()
        self._life=threading.Lock()
        self._started=None
        self._server=None
        self._thread=None
        self._deadline=0
        self.error=""
        self.frames=self.clicks=0

    def stats(self):
        seconds=0 if self._started is None else int(time.monotonic()-self._started)
        return dict(active=self.live(),frames=self.frames,clicks=self.clicks,error=self.error,
                    reads=self.panel.reads if self.panel else 0,presses=self.panel.presses if self.panel else 0,
                    seconds=max(0,min(SESSION,seconds)),connected=self.live() and self._viewer.locked())

    def live(self):
        return self._started is not None and not self._halt.is_set() and time.monotonic()<self._deadline

    def start(self):
        with self._life:
            if self._started is not None or self._halt.is_set():
                raise RuntimeError("请重新创建投屏会话")
            server=_Server((self.address,PORT),self)
            self._started=time.monotonic()
            self._deadline=self._started+SESSION
            self._server=server
            if self.panel:
                self.panel.start()
            self._thread=threading.Thread(target=server.serve_forever,args=(.1,),daemon=True,name="desk-watch")
            self._thread.start()
            threading.Thread(target=self._expire,daemon=True,name="desk-timeout").start()

    def _expire(self):
        if not self._halt.wait(max(0,self._deadline-time.monotonic())):
            self.stop()

    def stop(self):
        with self._life:
            self._halt.set()
            if self.panel:
                self.panel.stop()
            if self.source:
                self.source.stop()
            if self._server is not None:
                self._server.close_viewers()
                if self._thread is not None and self._thread.is_alive():
                    self._server.shutdown()
                self._server.server_close()
                self._server=None
            self.auth=b""
