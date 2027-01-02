# Pico 2 UART export

Build Pico 2 firmware with `-DCMAKE_BUILD_TYPE=Debug` to emit logs and metric samples as JSON Lines on UART0 at **115200 baud, 8N1**. Such a build is compiled with `-Og`, which optimizes less and suits a debugger. Each complete line is one UTF-8 JSON object. The [board guide](AGENTS.md) shows how to connect the Pico 2 to a debug probe.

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

## Capture and forward to OpenTelemetry

[`otel/uart_to_otlp.mjs`](otel/uart_to_otlp.mjs) turns the records into OTLP JSON, which the Collector's [`otlpjsonfile` receiver](https://github.com/open-telemetry/opentelemetry-collector-contrib/tree/v0.167.0/receiver/otlpjsonfilereceiver) reads. It needs Node.js 22 or later and nothing else. In an app's repository, the paths below start with `node_modules/@jeeyo/isere/`.

| Record | Becomes |
| --- | --- |
| `log` | A log record with the line as its body. |
| `t=dev` | Gauges: `isere.uptime`, `isere.cpu.utilization`, `isere.heap.free`, `isere.heap.min_free` and `isere.heap.in_use`. |
| `t=req`, `t=cron` | A span that ends when the record arrived and lasted `wall_us`, with the other fields as attributes. |
| A truncated sample | A log record with `isere.truncated`. |

Each line is converted by itself: nothing is added up or averaged. Counts and latency distributions of requests are for the Collector to make, for example with its `spanmetrics` connector. When you change a record in the firmware, keep it so that renaming its fields is enough.

Run it on the computer the debug probe is connected to, while capturing, since the times are those of arrival. On macOS:

```sh
UART_PORT=/dev/cu.usbmodemYOURPROBE
mkdir -p build-otel
(stty -f "$UART_PORT" 115200 raw -echo; exec cat) < "$UART_PORT" \
  | node portable/pico2/otel/uart_to_otlp.mjs --name my-app --instance my-board >> build-otel/uart.jsonl
```

On Linux, `stty` takes `-F` in place of `-f`, and the port is `/dev/ttyACM0` or similar. `--name` and `--instance` become `service.name` and `service.instance.id`: give each board its own.

[`otel/collector.yaml`](otel/collector.yaml) reads that file, or the one in `ISERE_UART_FILE`, and prints what it receives. The [dev container](../linux/AGENTS.md) has the Collector:

```sh
otelcol-contrib --config portable/pico2/otel/collector.yaml
```

A container on macOS can't see USB devices, so capture outside it; the file is in the shared folder. To send the data on, add an exporter in a file of your own and pass it with a second `--config`.

In isère's repository, `node --test tests/otel/uart.test.mjs` checks the conversion, and where `otelcol-contrib` is installed, that the Collector receives every record. `ISERE_UART=<file>` has it use a capture of yours.
