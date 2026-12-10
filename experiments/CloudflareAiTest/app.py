import time

from helpers import connect_to_wifi as wifi
from helpers import cloudflare_ai
from helpers import read_temp_and_air_pressure as sensor


def main():
    try:
        wifi.connect("Esi-isä", "***")
    except OSError as error:
        print("Wi-Fi connection failed:", error)

    if wifi.is_connected():
        print("Asking Cloudflare for a beginner Pico project idea...")
        try:
            output = cloudflare_ai.run(
                "@cf/zai-org/glm-4.7-flash",
                [{"role": "user", "content": "give one beginner pico project idea in 50 words"}],
            )
            if output.get("success"):
                print("Cloudflare answer:")
                print(output["result"]["choices"][0]["message"]["content"])
            else:
                print("Cloudflare API error:", output.get("errors", output))
        except (OSError, ValueError) as error:
            print("Cloudflare API request failed:", error)
    else:
        print("Skipping Cloudflare API request: Wi-Fi is disconnected.")

    # Sleep before entering loop.
    time.sleep(5)
    while True:
        print("Wi-Fi status:", wifi.get_status())
        try:
            print(sensor.to_string())
            print("Sensor values (C, hPa):", sensor.get_values())
        except OSError as error:
            print("Sensor read failed:", error)
        time.sleep(1)


if __name__ == "__main__":
    main()
