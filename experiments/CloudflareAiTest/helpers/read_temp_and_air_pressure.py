from machine import I2C, Pin
from bmp280 import BMP280
import time


i2c = I2C(0, sda=Pin(0), scl=Pin(1), freq=100000)
sensor = BMP280(i2c, addr=0x76)
time.sleep(0.1)


def get_values():
    """Return (temperature in Celsius, pressure in hPa)."""
    return sensor.temperature, sensor.pressure / 100


def to_string():
    """Return the current readings as a formatted string."""
    return "Temperature: %.2f C | Pressure: %.2f hPa" % get_values()
