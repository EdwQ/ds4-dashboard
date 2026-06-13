# DS4 Dashboard

A self-contained real-time dashboard for monitoring DS4 server metrics.

## Features

- Real-time token usage, request counts, cache hit rate
- Generation speed (prefill + incremental + generation TPS)
- MTP (Multi-Token Prediction) speculative decoding stats
- Live progress bar and output text during generation
- Configuration display (context size, KV cache settings, backend)
- Auto dark/light theme
- Metrics persistence to JSON file

## Usage

```bash
# Build
make

# Run standalone (serves dashboard page, proxies metrics from ds4-server)
./ds4-dashboard

# Custom port and remote ds4-server
./ds4-dashboard 8080 localhost:9333

# Open in browser
open http://localhost:9333/dashboard
```

## Endpoints

| Path         | Description                    |
|-------------|--------------------------------|
| `/dashboard` | HTML dashboard page            |
| `/metrics`   | Cumulative metrics JSON        |
| `/status`    | Live generation status JSON    |
| `/config`    | Startup configuration JSON     |

## Integration

Use `ds4_dashboard.h` / `ds4_dashboard.c` in any C project that embeds an HTTP
server. Call `ds4_dashboard_handle_http()` from your request handler.
