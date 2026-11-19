"""Send prompts to Cloudflare Workers AI using the token from .env."""

import requests

API_BASE_URL = "https://api.cloudflare.com/client/v4/accounts/66e316d47033040c3dcb9787338f778d/ai/run/"


def read_token(env_path=".env"):
    """Read WORKERS_API_TOKEN from a simple KEY=value .env file."""
    with open(env_path) as env_file:
        for line in env_file:
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            key, value = line.split("=", 1)
            if key.strip() == "WORKERS_API_TOKEN":
                value = value.strip()
                if len(value) >= 2 and value[0] == value[-1] and value[0] in "\"'":
                    value = value[1:-1]
                if value:
                    return value
                break
    raise ValueError("Set WORKERS_API_TOKEN in .env")


def run(model, inputs, env_path=".env"):
    headers = {"Authorization": "Bearer " + read_token(env_path)}
    response = requests.post(
        API_BASE_URL + model,
        headers=headers,
        json={"messages": inputs},
        timeout=60,
    )
    try:
        return response.json()
    finally:
        response.close()


def main():
    inputs = [
        {"role": "system", "content": "You are a friendly assistant that helps write stories"},
        {"role": "user", "content": "Write a short story about a llama that goes on a journey to find an orange cloud"},
    ]
    print(run("@cf/zai-org/glm-4.7-flash", inputs))


if __name__ == "__main__":
    main()
