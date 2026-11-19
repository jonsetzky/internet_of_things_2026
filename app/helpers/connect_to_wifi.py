"""Simple Wi-Fi connection helper for a Pico W or Pico 2 W."""

import network
import time


WIFI_NAME = "YOUR_WIFI_NAME"
WIFI_PASSWORD = "YOUR_WIFI_PASSWORD"

wlan = network.WLAN(network.STA_IF)


def is_connected():
    """Return True when Wi-Fi is connected and has an IP address."""
    return wlan.isconnected()


def get_status():
    """Return connection state, the MicroPython status code, and IP address."""
    connected = is_connected()
    return {
        "connected": connected,
        "status": wlan.status(),
        "ip": wlan.ifconfig()[0] if connected else None,
    }


def connect(ssid=WIFI_NAME, password=WIFI_PASSWORD, timeout=15):
    """Connect within timeout seconds and return the WLAN interface."""
    wlan.active(True)
    if is_connected():
        return wlan

    print(f"Connecting to Wi-Fi: {ssid} with password {password}")
    wlan.connect(ssid, password)
    started = time.ticks_ms()
    while not is_connected():
        status = wlan.status()
        if status < 0:
            wlan.disconnect()
            raise OSError("Wi-Fi connection failed (status %s)" % status)
        if time.ticks_diff(time.ticks_ms(), started) >= timeout * 1000:
            wlan.disconnect()
            raise OSError("Wi-Fi connection timed out. Check credentials and signal.")
        time.sleep(0.1)

    return wlan


def main():
    connect(WIFI_NAME, WIFI_PASSWORD)
    print("Wi-Fi status:", get_status())


if __name__ == "__main__":
    main()
