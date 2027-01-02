# Pico 2 UART export

Build Pico 2 firmware with `-DDEBUG=ON` to emit logs and metric samples as JSON Lines on UART0 at **115200 baud, 8N1**. This flag also builds the isère core without compiler optimization. Each complete line is one UTF-8 JSON object. The [board guide](AGENTS.md) shows how to connect the Pico 2 to a debug probe.

| Field | Meaning |
| --- | --- |
| `v` | Record format version, currently `1`. |
| `kind` | `log` for boot, network, application, or runtime output. `metric` for the optional metrics stream. |
| `uptime_us` | Microseconds since boot at emission. Emergency records can omit it. Use the host capture time as the observed timestamp. |
| `body` | Original line as a JSON string. For `metric` records, parse this string again to get the metric fields. |
| `truncated` | Present and `true` when the original line exceeded the 1,024-byte buffer. Keep these records as diagnostics and skip their metric payloads. |

For example, a boot diagnostic and a device sample can look like this:

```jsonl
{"v":1,"kind":"log","uptime_us":348902,"body":"isere: USB Ethernet ready, waiting for DHCP"}
{"v":1,"kind":"metric","uptime_us":16235311,"body":"{\"t\":\"dev\",\"uptime_ms\":1001,\"cpu\":0.0201,\"heap_free\":277320,\"heap_min_free\":275256,\"heap_in_use\":151220}"}
```

The firmware buffers incomplete lines per writer to keep FreeRTOS tasks from interleaving records. A reset can cut a record short. The reader should skip malformed lines and resume at the next newline. The recorder skips emergency writes that interrupt an active record. Send native code diagnostics through stdout or stderr to include them in the stream.

## Metrics

Request records (`t=req`) report status, elapsed time, CPU time, and allocation and memory figures. Cron records (`t=cron`) report scheduled jobs and their resource use. Device records (`t=dev`) report uptime, CPU utilization as a fraction, and heap in bytes once per second.

The UART stream defaults to off because synchronous serial output adds latency at 115200 baud. The HTTP metrics endpoint is available in the default build. A build with HTTP metric accounting disabled emits logs only when UART telemetry is on.

## Capture and forward

On macOS, substitute the debug probe's serial device for `UART_PORT` and append its output to a file:

```sh
UART_PORT=/dev/cu.usbmodemYOURPROBE
(stty -f "$UART_PORT" 115200 raw -echo; exec cat) < "$UART_PORT" >> pico2.jsonl
```

Use the Collector's [filelog receiver](https://github.com/open-telemetry/opentelemetry-collector-contrib/tree/main/receiver/filelogreceiver) to tail that regular file and parse the outer JSON. Add the receiver to the Collector's logs pipeline. Here is the receiver configuration for a file accessible to the Collector:

```yaml
receivers:
  filelog/pico2:
    include: [/var/log/isere/pico2.jsonl]
    start_at: beginning
    operators:
      - type: json_parser
        on_error: drop
      - type: move
        from: attributes.body
        to: body
```

This forwards logs and serial sample records as OpenTelemetry log records. For native OpenTelemetry metrics, use a host adapter to decode the `metric` bodies and emit OTLP datapoints. For example, a device record maps cleanly to a CPU utilization gauge and heap gauges in bytes. The adapter can send OTLP directly to a local Collector or write separate log and metric OTLP JSON Lines files for its [OTLP JSON file receiver](https://github.com/open-telemetry/opentelemetry-collector-contrib/tree/v0.167.0/receiver/otlpjsonfilereceiver). Assign a stable device identity per serial port and use host capture time for the [OpenTelemetry observed timestamp](https://opentelemetry.io/docs/specs/otel/logs/data-model/#field-observedtimestamp).
