from machine import I2C, Pin
from bmp280 import BMP280
import time

i2c = I2C(0, sda=Pin(0), scl=Pin(1), freq=100000)
sensor = BMP280(i2c, addr=0x76)
time.sleep(0.1)

while True:
    print("Temperature: %.2f C | Pressure: %.2f hPa" % (sensor.temperature, sensor.pressure/100))
    time.sleep(1)
