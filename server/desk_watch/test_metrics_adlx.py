"""Test the optional ADLX path with a simulated Windows runtime."""
import ctypes as c
import math
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import desk_metrics as metrics
finally:
    sys.path.pop(0)


class Driver:
    def __init__(self, version=metrics.Adlx.VERSION):
        self.ADLXQueryFullVersion = Mock(side_effect=lambda p: self.fill(p, version))
        self.ADLXInitialize = Mock(side_effect=lambda v, p: self.fill(p, 1))
        self.ADLXTerminate = Mock(return_value=0)

    @staticmethod
    def fill(p, value):
        p._obj.value = value
        return 0


class AdlxTests(unittest.TestCase):
    def test_ranges(self):
        for value in (math.nan, math.inf, -math.inf, 0, 190, -1):
            self.assertEqual(metrics.bounded(value, 1, 180), -1)
        self.assertEqual(metrics.bounded(61.9, 1, 180), 62)
        self.assertEqual(metrics.bounded(0, 0, 100), 0)

    def test_missing_runtime_does_not_hold_lock(self):
        with patch.object(c, "CDLL", side_effect=OSError()):
            with self.assertRaises(OSError):
                metrics.Adlx()
        self.assertFalse(metrics.Adlx._exclusive.locked())

    def test_reject_unknown_abi(self):
        for version in (0, metrics.Adlx.VERSION-1, 3 << 48):
            driver = Driver(version)
            with patch.object(c, "CDLL", return_value=driver):
                with self.assertRaises(OSError):
                    metrics.Adlx()
            driver.ADLXInitialize.assert_not_called()
            self.assertFalse(metrics.Adlx._exclusive.locked())

    def test_incomplete_service_releases_driver(self):
        driver = Driver()
        with patch.object(c, "CDLL", return_value=driver), patch.object(metrics.Adlx, "_object", return_value=None):
            with self.assertRaises(OSError):
                metrics.Adlx()
        driver.ADLXTerminate.assert_called_once()
        self.assertFalse(metrics.Adlx._exclusive.locked())

    def test_independent_capabilities_and_fps(self):
        a = object.__new__(metrics.Adlx)
        a.ready, a.gpu, a.service = True, 43, 46
        a.supported = {"gpu", "temp", "watts"}
        a._release = Mock()
        a._object = Mock(side_effect=[89, 90, 91, 92])
        def read(obj, slot, kind, lo, hi):
            val = {(89, 7): 66, (89, 9): 21.6, (89, 4): 45, (90, 4): 96, (92, 4): 0}
            return metrics.bounded(val.get((obj, slot), -1), lo, hi)
        a._read = read
        values = metrics.BLANK.copy()
        values["gpu"] = 34
        a.update(values)
        self.assertEqual([values[k] for k in ("temp", "watts", "gpu", "fps")], [66, 22, 34, 96])
        a.supported = set()
        values = metrics.BLANK.copy()
        a.update(values)
        self.assertEqual(values, metrics.BLANK)
        self.assertEqual(a._release.call_count, 4)

    def test_metrics_never_uses_refresh_rate_as_fps(self):
        self.assertEqual(metrics.Adlx._read(None, 4, c.c_int, 1, 10000), -1)
        with patch.object(metrics.Adlx, "_call", return_value=7):
            self.assertEqual(metrics.Adlx._read(7, 4, c.c_int, 1, 10000), -1)

    def test_cleanup_even_after_read_failure(self):
        a = object.__new__(metrics.Adlx)
        a.ready, a.gpu, a.service = True, 20, 23
        a.supported = {"temp"}
        a._object = Mock(return_value=34)
        a._read = Mock(side_effect=OSError())
        a._release = Mock()
        with self.assertRaises(OSError):
            a.update(metrics.BLANK.copy())
        a._release.assert_called_once_with(34)


if __name__ == "__main__":
    unittest.main()
