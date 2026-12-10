# IoT course project 2026

A push-to-talk voice assistant: a microcontroller records speech over a Bluetooth hands-free headset, streams it to a cloud Worker, and plays back the spoken reply.

| Folder | Contents |
| --- | --- |
| [`voice-agent/`](voice-agent) | Course project, ESP32 voice agent firmware and its host tests |
| [`experiments/`](experiments) | Earlier experiments, such as the Pico W JBL tone sketch and the [Cloudflare Workers AI test](experiments/CloudflareAiTest), and their host tests |
| [`worker/`](worker) | Cloudflare Worker the voice agent talks to, and its deploy script |
| [`tester/`](tester) | Windows desktop tester for the voice agent Worker |
| [`exercise/`](exercise) | Course exercise, its earlier version with a built-in sensor driver |
| [`notes/`](notes) | Assignment brief and early planning notes |
