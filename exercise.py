from machine import I2C, Pin
import struct
import time

# HW-611 wiring: SDA -> GP0, SCL -> GP1, VCC -> 3V3, GND -> GND.


class BMP280:
    """Read temperature and air pressure from the HW-611 over I2C."""

    def __init__(self, i2c):
        self.i2c = i2c
        time.sleep(0.01)
        addresses = [address for address in i2c.scan() if address in (0x76, 0x77)]
        if not addresses:
            raise OSError("HW-611 not found. Check power and SDA/GP0, SCL/GP1 wiring.")
        self.address = addresses[0]

        chip_id = i2c.readfrom_mem(self.address, 0xD0, 1)[0]
        if chip_id not in (0x58, 0x60):  # BMP280 or compatible BME280.
            raise OSError("Unexpected sensor chip ID: 0x%02X" % chip_id)

        i2c.writeto_mem(self.address, 0xE0, b"\xB6")  # Reset sensor.
        time.sleep(0.01)
        # Each sensor stores its own factory calibration coefficients.
        self.calibration = struct.unpack(
            "<HhhHhhhhhhhh", i2c.readfrom_mem(self.address, 0x88, 24)
        )
        if self.calibration[3] == 0:
            raise OSError("Invalid pressure calibration")

    def read(self):
        """Take one measurement and return (temperature in C, pressure in hPa)."""
        self.i2c.writeto_mem(self.address, 0xF4, b"\x25")  # One measurement, x1 sampling.
        time.sleep(0.01)
        data = self.i2c.readfrom_mem(self.address, 0xF7, 6)
        raw_pressure = (data[0] << 12) | (data[1] << 4) | (data[2] >> 4)
        raw_temperature = (data[3] << 12) | (data[4] << 4) | (data[5] >> 4)
        t1, t2, t3, p1, p2, p3, p4, p5, p6, p7, p8, p9 = self.calibration

        # Bosch's calibration formula converts the raw temperature to Celsius.
        v1 = (raw_temperature / 16384.0 - t1 / 1024.0) * t2
        v2 = (raw_temperature / 131072.0 - t1 / 8192.0) ** 2 * t3
        t_fine = v1 + v2
        temperature = t_fine / 5120.0

        # Pressure compensation also uses the temperature calculated above.
        v1 = t_fine / 2.0 - 64000.0
        v2 = v1 * v1 * p6 / 32768.0 + v1 * p5 * 2.0
        v2 = v2 / 4.0 + p4 * 65536.0
        v1 = (p3 * v1 * v1 / 524288.0 + p2 * v1) / 524288.0
        v1 = (1.0 + v1 / 32768.0) * p1
        if v1 == 0:
            raise OSError("Invalid pressure calibration")
        pressure = (1048576.0 - raw_pressure - v2 / 4096.0) * 6250.0 / v1
        v1 = p9 * pressure * pressure / 2147483648.0
        v2 = pressure * p8 / 32768.0
        pressure = (pressure + (v1 + v2 + p7) / 16.0) / 100.0
        return temperature, pressure


def main():
    i2c = I2C(0, sda=Pin(0), scl=Pin(1), freq=100000)
    sensor = BMP280(i2c)
    print("HW-611 connected at 0x%02X. Press Ctrl+C to stop." % sensor.address)

    while True:
        try:
            temperature, pressure = sensor.read()
            print("Temperature: %.2f C | Pressure: %.2f hPa" % (temperature, pressure))
        except OSError as error:
            print("Sensor read failed:", error)
        time.sleep(1)


if __name__ == "__main__":
    main()
