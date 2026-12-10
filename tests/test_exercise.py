"""Host-side checks; the physical I2C sensor is replaced by register fixtures."""

import runpy
import io
import struct
import sys
import types
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest.mock import patch


class FakeI2C:
    def __init__(self, address=0x76, chip_id=0x58, pressure_scale=36477):
        self.address = address
        self.chip_id = chip_id
        self.measuring = False
        self.calibration = struct.pack(
            "<HhhHhhhhhhhh", 27504, 26435, -1000,
            pressure_scale, -10685, 3024, 2855, 140, -7, 15500, -14600, 6000,
        )

    def scan(self):
        return [] if self.address is None else [self.address]

    def writeto_mem(self, address, register, data):
        assert address == self.address
        if register == 0xF4:
            self.measuring = data == b"\x25"

    def readfrom_mem(self, address, register, count):
        assert address == self.address
        if register == 0xD0:
            return bytes([self.chip_id])
        if register == 0x88:
            return self.calibration[:count]
        if register == 0xF7:
            assert self.measuring, "A measurement must be triggered before reading"
            # Bosch reference inputs: adc_P=415148, adc_T=519888.
            return bytes.fromhex("655ac07eed00")
        raise AssertionError("Unexpected register: %x" % register)


class SensorTests(unittest.TestCase):
    def test_reference_temperature_and_pressure_at_either_address(self):
        for address in (0x76, 0x77):
            with self.subTest(address=address):
                bus = FakeI2C(address)
                machine = types.SimpleNamespace(Pin=lambda number: number)

                def make_i2c(bus_id, *, sda, scl, freq):
                    self.assertEqual((bus_id, sda, scl), (0, 0, 1))
                    return bus

                def sleep(seconds):
                    if seconds == 1:
                        raise KeyboardInterrupt

                machine.I2C = make_i2c
                output = io.StringIO()
                with patch.dict(sys.modules, {"machine": machine}), \
                        patch("time.sleep", side_effect=sleep), redirect_stdout(output):
                    with self.assertRaises(KeyboardInterrupt):
                        runpy.run_path(
                            str(Path(__file__).parents[1] / "exercise" / "exercise1_legacy.py"),
                            run_name="__main__",
                        )
                self.assertIn("Temperature: 25.08 C | Pressure: 1006.53 hPa", output.getvalue())


if __name__ == "__main__":
    unittest.main()
