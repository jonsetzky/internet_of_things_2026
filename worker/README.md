# payload-ingest Worker

The Cloudflare Worker that the ESP32 voice agent and the tester talk to: it takes uploaded speech, runs speech-to-text, the LLM and text-to-speech on Workers AI, and serves the reply audio as numbered PCM frames. Its routes and wire format are documented at the top of [`src/entry.py`](src/entry.py).

It runs at `https://payload-ingest.jkarna23.workers.dev`, as a Python Worker that keeps sessions in the D1 database `payloads`.

## Deploy

Needs Node.js. Log in once with `npx wrangler login`, then run from the repository root:

```powershell
.\worker\deploy.ps1 -DryRun   # build and validate, upload nothing
.\worker\deploy.ps1           # deploy the code
```

The first run installs wrangler into `worker/node_modules`.

## Settings in Cloudflare

The Worker's variables, secret and bindings are set in the Cloudflare dashboard, on the [Worker's settings page](https://dash.cloudflare.com/66e316d47033040c3dcb9787338f778d/workers/services/view/payload-ingest/production/settings), and are not meant to be changed from this repository.

A deploy keeps the variables and the secret, because [`wrangler.jsonc`](wrangler.jsonc) sets `keep_vars` and leaves out `vars`. Wrangler cannot keep dashboard bindings, so `wrangler.jsonc` lists `AI` and `DB` too. Keep them matching the dashboard, or the next deploy changes or removes them. The defaults in `entry.py` are only used when a variable is missing.

## Device key

Every request needs the key in an `X-Device-Key` header. For the tester, put it in `worker/.env`, which git ignores:

```
DEVICE_KEY=your-device-key
```

The firmware takes it at compile time from `voice-agent/firmware/AgentSecrets.h`. After changing the secret in the dashboard, update both and reflash the ESP32. The secret can hold several comma-separated keys, which allows you to rotate one device at a time.

## Database

After the first deploy to a new D1 database, create the tables with an authenticated `POST /init`.
