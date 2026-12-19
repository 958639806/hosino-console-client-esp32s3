"""Read-only Windows counters. Work runs only for an explicitly shared panel."""
from __future__ import annotations

import ctypes as c
from ctypes import wintypes as w
import math
import os
from pathlib import Path
import re
import socket
import struct
import threading
import time

FIELDS = "cpu ram gpu temp down up used total freq watts fps".split()
BLANK = dict.fromkeys(FIELDS, -1)
DWORD, U64, PTR = w.DWORD, c.c_uint64, c.c_void_p


class Memory(c.Structure):
    _fields_ = [("length", DWORD), ("load", DWORD)] + [
        (key, U64) for key in "total avail page avail_page virtual avirtual extended".split()]


class IpRow(c.Structure):
    _fields_ = [("ip", DWORD), ("index", DWORD), ("other", DWORD * 4)]


class IfRow(c.Structure):
    # netioapi.h MIB_IF_ROW2. Keep all fields, including those we never return.
    _fields_ = [("luid", U64), ("index", DWORD), ("guid", c.c_byte * 16),
                ("alias", w.WCHAR * 257), ("description", w.WCHAR * 257),
                ("mac_length", DWORD), ("macs", c.c_byte * 64),
                ("properties", DWORD * 7), ("flags", c.c_byte),
                ("status", DWORD * 3), ("network_guid", c.c_byte * 16),
                ("connection", DWORD), ("tx_speed", U64), ("rx_speed", U64),
                ("inbound", U64), ("rx_counts", U64 * 8),
                ("outbound", U64), ("tx_counts", U64 * 8)]


class Number(c.Structure):
    _fields_ = [("status", DWORD), ("value", c.c_double)]


class Item(c.Structure):
    _fields_ = [("name", w.LPWSTR), ("number", Number)]


def finite(number):
    return number.status in (0, 1) and math.isfinite(number.value) and number.value >= 0


def gpu_busy(rows):
    # Each process owns one counter per hardware engine. Report the busiest
    # physical engine across adapters, never a sum across parallel engines.
    engines = {}
    for label, percent in rows:
        matched = re.search(r"_luid_(.+?_phys_\d+_eng_\d+)_engtype_", label, re.I)
        if matched and math.isfinite(percent) and percent >= 0:
            k = matched[1]
            engines[k] = engines.get(k, 0) + percent
    return min(100, round(max(engines.values(), default=-1)))


class Counters:
    """English PDH paths work across localized Windows installations."""
    def __init__(self):
        self.dll = p = c.WinDLL("pdh.dll", winmode=0x800)
        self.q, self.gpu, self.freq = PTR(), PTR(), PTR()
        if p.PdhOpenQueryW(None, 0, c.byref(self.q)):
            raise OSError()
        for counter, path in ((self.gpu, r"\GPU Engine(*)\Utilization Percentage"),
                              (self.freq, r"\Processor Information(_Total)\Processor Frequency")):
            if p.PdhAddEnglishCounterW(self.q, path, 0, c.byref(counter)):
                counter.value = None

    def update(self, values):
        p = self.dll
        if p.PdhCollectQueryData(self.q):
            return
        if self.freq:
            number = Number()
            if not p.PdhGetFormattedCounterValue(self.freq, 0x200, None, c.byref(number)) and finite(number):
                values["freq"] = round(number.value)
        if not self.gpu:
            return
        needed, count = DWORD(), DWORD()
        p.PdhGetFormattedCounterArrayW(self.gpu, 0x200, c.byref(needed), c.byref(count), None)
        if not 0 < needed.value < 8 * 1024 * 1024:
            return
        buf = c.create_string_buffer(needed.value)
        if p.PdhGetFormattedCounterArrayW(self.gpu, 0x200, c.byref(needed), c.byref(count), buf):
            return
        if count.value * c.sizeof(Item) > len(buf):
            return
        items = c.cast(buf, c.POINTER(Item))
        values["gpu"] = gpu_busy((row.name or "", row.number.value) for row in items[:count.value]
                                  if finite(row.number))

    def close(self):
        self.dll.PdhCloseQuery(self.q)


def bounded(value, low, high):
    if math.isfinite(value) and low <= value <= high:
        return round(value)
    return -1


class Adlx:
    """Read-only ADLX 1.0 C interfaces. No driver setup, tuning or overlays.

    ABI checked against GPUOpen-LibrariesAndSDKs/ADLX at b98ec6c3, under
    SDK/Include/{ISystem,IPerformanceMonitoring}.h. Use the base interfaces
    only. IADLXSystem belongs to the runtime, other references are released.
    """
    _exclusive = threading.Lock()
    VERSION = (1 << 48) | (5 << 16) | 30

    @staticmethod
    def _call(handle, index, types=(), *args, returns=c.c_int):
        if not handle:
            raise OSError("ADLX interface unavailable")
        table = c.cast(handle, c.POINTER(c.POINTER(PTR)))[0]
        address = table[index]
        if not address:
            raise OSError("ADLX method unavailable")
        fn = c.WINFUNCTYPE(returns, PTR, *types)(address)
        return fn(handle, *args)

    @classmethod
    def _object(cls, source, index, *args):
        out = PTR()
        types = tuple(type(x) for x in args) + (c.POINTER(PTR),)
        if cls._call(source, index, types, *args, c.byref(out)) == 0 and out:
            return out
        return None

    @classmethod
    def _read(cls, obj, index, dtype, low, high):
        if not obj:
            return -1
        v = dtype()
        if cls._call(obj, index, (c.POINTER(dtype),), c.byref(v)) != 0:
            return -1
        return bounded(v.value, low, high)

    @classmethod
    def _release(cls, obj):
        if obj:
            cls._call(obj, 1, returns=c.c_long)

    def __init__(self):
        self.service = self.gpu = None
        self.ready = False
        self.dll = d = c.CDLL("amdadlx64.dll", winmode=0x800)
        d.ADLXQueryFullVersion.argtypes = (c.POINTER(U64),)
        d.ADLXInitialize.argtypes = (U64, c.POINTER(PTR))
        d.ADLXTerminate.argtypes = ()
        version = U64()
        if (d.ADLXQueryFullVersion(c.byref(version)) != 0 or version.value < self.VERSION or
                version.value >> 48 not in (1, 2) or not self._exclusive.acquire(blocking=False)):
            raise OSError("No compatible ADLX runtime")
        self.version = version.value
        self._owns_lock = True
        self.system = PTR()
        try:
            if d.ADLXInitialize(self.VERSION, c.byref(self.system)) != 0:
                raise OSError("ADLX not initialized")
            self.ready = True
            self.service = self._object(self.system, 9)  # GetPerformanceMonitoringServices
            if not self.service:
                raise OSError("No performance monitoring service")
            devices = self._object(self.system, 1)
            try:
                if devices and self._call(devices, 3, returns=c.c_uint):
                    first = self._call(devices, 5, returns=c.c_uint)
                    self.gpu = self._object(devices, 11, c.c_uint(first))
            finally:
                self._release(devices)
            if not self.gpu:
                raise OSError("No Radeon GPU")
            support = self._object(self.service, 21, self.gpu)
            try:
                self.supported = {k for k, index in (("gpu", 3), ("temp", 6), ("watts", 8))
                                  if self._read(support, index, c.c_uint8, 0, 1) == 1}
            finally:
                self._release(support)
        except Exception:
            self.close()
            raise

    def update(self, values):
        if not self.ready:
            return
        sample = self._object(self.service, 18, self.gpu)  # GetCurrentGPUMetrics
        try:
            for key, index, low, high in (("temp", 7, 1, 180), ("watts", 9, .5, 5000),
                                          ("gpu", 4, 0, 100)):
                if key in self.supported and values[key] < 0:
                    values[key] = self._read(sample, index, c.c_double, low, high)
        finally:
            self._release(sample)
        sample = self._object(self.service, 20)  # GetCurrentFPS, never use a display refresh rate
        try:
            values["fps"] = self._read(sample, 4, c.c_int, 1, 10000)
        finally:
            self._release(sample)

    def close(self):
        if not self._owns_lock:
            return
        try:
            self._release(self.gpu)
            self._release(self.service)
            self.gpu = self.service = None
        finally:
            try:
                if self.ready:
                    self.ready = False
                    self.dll.ADLXTerminate()
            finally:
                self._owns_lock = False
                self._exclusive.release()


class Nvml:
    """Optional installed NVIDIA management library, no drivers installed here."""
    def __init__(self):
        self.handle = PTR()
        try:
            api = c.WinDLL("nvml.dll", winmode=0x800)
        except OSError:
            base = os.environ.get("ProgramW6432")
            if not base or not Path(base).is_absolute():
                raise
            api = c.WinDLL(str(Path(base) / "NVIDIA Corporation/NVSMI/nvml.dll"), winmode=0x900)
        if api.nvmlInit_v2():
            raise OSError()
        try:
            if api.nvmlDeviceGetHandleByIndex_v2(0, c.byref(self.handle)):
                raise OSError()
        except Exception:
            api.nvmlShutdown()
            raise
        self.api = api

    def update(self, values):
        value = DWORD()
        if not self.api.nvmlDeviceGetTemperature(self.handle, 0, c.byref(value)):
            values["temp"] = value.value
        if not self.api.nvmlDeviceGetPowerUsage(self.handle, c.byref(value)):
            values["watts"] = round(value.value / 1000)
        if values["gpu"] < 0:
            usage = (DWORD * 2)()
            if not self.api.nvmlDeviceGetUtilizationRates(self.handle, c.byref(usage)):
                values["gpu"] = min(100, usage[0])

    def close(self):
        self.api.nvmlShutdown()


def interface_bytes(helper, address):
    target = struct.unpack("<I", socket.inet_aton(address))[0]
    size = DWORD()
    helper.GetIpAddrTable(None, c.byref(size), 0)
    if not 4 < size.value <= 1024 * 1024:
        return None
    buf = c.create_string_buffer(size.value)
    if helper.GetIpAddrTable(buf, c.byref(size), 0):
        return None
    count, = struct.unpack_from("<I", buf)
    if count * c.sizeof(IpRow) + 4 > len(buf):
        return None
    for i in range(count):
        ip = IpRow.from_buffer(buf, 4 + i * c.sizeof(IpRow))
        if ip.ip != target:
            continue
        row = IfRow()
        row.index = ip.index
        if not helper.GetIfEntry2(c.byref(row)):
            return row.luid, row.inbound, row.outbound
    return None


def change(old, current, seconds):
    if old is None or current is None or seconds <= 0 or current[0] != old[0]:
        return -1, -1
    return tuple(round((new - last) / seconds / 1024) if new >= last else -1
                 for new, last in zip(current[1:], old[1:]))


class Metrics:
    def __init__(self, address):
        self.ip = address
        self.api = c.WinDLL("kernel32", winmode=0x800)
        self.helper = c.WinDLL("iphlpapi.dll", winmode=0x800)
        self.t = 0
        self.times = self.network = None
        self.optional = []
        for driver in (Counters, Nvml, Adlx):
            try:
                self.optional.append(driver())
            except (AttributeError, OSError, ValueError, c.ArgumentError):
                pass

    def read(self):
        now = time.monotonic()
        data = BLANK.copy()
        idle, kernel, user = U64(), U64(), U64()
        if self.api.GetSystemTimes(c.byref(idle), c.byref(kernel), c.byref(user)):
            total = kernel.value + user.value
            if self.times and total > self.times[0] and idle.value >= self.times[1]:
                busy = 1 - (idle.value-self.times[1]) / (total-self.times[0])
                data["cpu"] = max(0, min(100, round(100*busy)))
            self.times = (total, idle.value)
        mem = Memory()
        mem.length = c.sizeof(Memory)
        if self.api.GlobalMemoryStatusEx(c.byref(mem)) and mem.total:
            data["used"] = (mem.total - mem.avail) >> 20
            data["total"] = mem.total >> 20
            data["ram"] = round(100 * (mem.total - mem.avail) / mem.total)
        network = interface_bytes(self.helper, self.ip)
        data["down"], data["up"] = change(self.network, network, now-self.t)
        self.network, self.t = network, now
        for driver in self.optional:
            try:
                driver.update(data)
            except (OSError, AttributeError, ValueError, c.ArgumentError):
                continue
        return data

    def close(self):
        for driver in self.optional:
            try:
                driver.close()
            except (AttributeError, OSError, ValueError, c.ArgumentError):
                continue
        self.optional.clear()


class Monitor:
    """Keep sampling off the GUI and network threads. Never serve stale readings."""
    def __init__(self, address, factory=Metrics):
        self.address, self.factory = address, factory
        self.halt = threading.Event()
        self.sample = None

    def start(self):
        threading.Thread(target=self._run, name="desk-metrics", daemon=True).start()

    def _run(self):
        try:
            reader = self.factory(self.address)
        except (OSError, AttributeError):
            return
        try:
            while not self.halt.is_set():
                start = time.monotonic()
                try:
                    data = reader.read()
                    self.sample = (time.monotonic(), data)
                except (OSError, ValueError):
                    self.sample = None
                self.halt.wait(max(.1, 1 - (time.monotonic()-start)))
        finally:
            reader.close()

    def snapshot(self):
        sample = self.sample
        if self.halt.is_set() or sample is None or time.monotonic()-sample[0] > 4:
            return BLANK.copy()
        return dict(sample[1])

    def stop(self):
        self.halt.set()
