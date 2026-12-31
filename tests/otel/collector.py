#!/usr/bin/env python3
"""Exercise the Linux exporter with the same OTLP request schema as a collector."""
import http.server
import json
import os
import queue
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path


def exercise(binary, metrics_service):
    exports = queue.Queue()
    refused = threading.Event()

    class Collector(http.server.BaseHTTPRequestHandler):
        def do_POST(self):
            assert self.path == "/v1/metrics"
            assert self.headers["Content-Type"] == "application/x-protobuf"
            body = self.rfile.read(int(self.headers["Content-Length"]))
            request = metrics_service.ExportMetricsServiceRequest.FromString(body)
            assert len(request.resource_metrics) == 1
            if not refused.is_set():
                self.send_response(503)
                refused.set()
            else:
                self.send_response(200)
            self.send_header("Content-Length", "0")
            self.end_headers()
            exports.put(request.resource_metrics[0])

        def log_message(self, *_args):
            pass

    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        http_port = sock.getsockname()[1]

    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Collector) as collector:
        thread = threading.Thread(target=collector.serve_forever, daemon=True)
        thread.start()
        env = {
            **os.environ,
            "ISERE_HTTP_PORT": str(http_port),
            "ISERE_OTEL_HOST": "127.0.0.1",
            "ISERE_OTEL_PORT": str(collector.server_port),
            "ISERE_OTEL_INTERVAL_MS": "1000",
            "ISERE_OTEL_INSTANCE_ID": "integration-node",
            "ISERE_CRON_CLOCK": f"{time.time_ns() // 1_000_000},60",
            "ISERE_TEST_SCHEDULED": "1",
            "ISERE_NDJSON": "0",
        }
        app = subprocess.Popen([binary], env=env, stderr=subprocess.PIPE, text=True)
        try:
            def request(path, **kwargs):
                req = urllib.request.Request(f"http://127.0.0.1:{http_port}{path}", **kwargs)
                with urllib.request.urlopen(req, timeout=2) as response:
                    return response.status, response.read()

            deadline = time.monotonic() + 15
            while True:
                try:
                    assert request("/__version")[0] == 200
                    break
                except urllib.error.URLError:
                    if app.poll() is not None or time.monotonic() > deadline:
                        raise
                    time.sleep(.03)
            assert request("/?job=initialStretch", method="POST")[0] == 200
            for _ in range(4):
                assert request("/")[0] == 200
            assert request("/__scheduled?cron=0+0+L+FEB+*&time=1")[0] == 202

            while time.monotonic() < deadline:
                resource = exports.get(timeout=max(.1, deadline - time.monotonic()))
                attrs = {a.key: a.value.string_value for a in resource.resource.attributes}
                assert attrs["service.name"] == "cron-test"
                assert attrs["service.instance.id"] == "integration-node"
                metrics = {m.name: m for s in resource.scope_metrics for m in s.metrics}

                def value(point):
                    return getattr(point, point.WhichOneof("value"))

                def label(point, key):
                    return next(a.value.string_value for a in point.attributes if a.key == key)

                def check_hist(name):
                    metric = metrics[name]
                    assert metric.unit == "s" and metric.histogram.aggregation_temporality == 2
                    points = metric.histogram.data_points
                    for point in points:
                        assert point.start_time_unix_nano < point.time_unix_nano
                        assert len(point.bucket_counts) == len(point.explicit_bounds) + 1
                        assert sum(point.bucket_counts) == point.count
                        assert list(point.explicit_bounds) == sorted(set(point.explicit_bounds))
                    return points

                lag = check_hist("isere.event_loop.lag")[0]
                http_duration = metrics.get("isere.http.request.duration")
                if http_duration is None:
                    continue
                dynamic = next((p for p in check_hist(http_duration.name) if label(p, "http.route") == "*"), None)
                crons = check_hist("isere.cron.start_delay")
                every = next(p for p in crons if label(p, "isere.cron.expression") == "* * * * *")
                manual = next(p for p in crons if label(p, "isere.cron.expression") == "0 0 L FEB *")
                assert manual.count == 0
                if dynamic is None or dynamic.count < 5 or every.count == 0:
                    continue
                if not any(count for bound, count in zip(lag.explicit_bounds, lag.bucket_counts[1:])
                           if bound >= .1):
                    continue
                assert lag.count > 0 and every.sum > 0 and dynamic.sum > 0
                requests = metrics["isere.http.requests"].sum
                assert requests.is_monotonic and requests.aggregation_temporality == 2
                assert next(value(p) for p in requests.data_points if label(p, "http.route") == "*") == dynamic.count
                assert metrics["isere.device.heap.used"].gauge.data_points
                assert metrics["isere.js.heap.used"].gauge.data_points
                assert metrics["isere.cron.runs"].sum.data_points
                local = json.loads(request("/__metrics")[1])
                assert local["device"]["event_loop_max_lag_us"] >= local["device"]["event_loop_lag_us"]
                assert next(c["start_delay_samples"] for c in local["crons"] if c["cron"] == "* * * * *") >= every.count
                print("Collector decoded runtime metrics and all three histograms")
                break
            else:
                raise AssertionError("No export contained completed HTTP and cron samples")
        finally:
            collector.shutdown()
            app.terminate()
            _, logs = app.communicate(timeout=5)
            print(logs, file=sys.stderr, end="")
        assert refused.is_set() and "collector returned HTTP 503" in logs
        assert app.returncode == 0


if __name__ == "__main__":
    proto_dir = Path(__file__).resolve().parents[2] / "3rdparty/opentelemetry-proto"
    with tempfile.TemporaryDirectory() as generated:
        schemas = [
            "common/v1/common.proto",
            "resource/v1/resource.proto",
            "metrics/v1/metrics.proto",
            "collector/metrics/v1/metrics_service.proto",
        ]
        subprocess.run(["protoc", f"-I{proto_dir}", f"--python_out={generated}",
                        *(f"opentelemetry/proto/{schema}" for schema in schemas)], check=True)
        sys.path.insert(0, generated)
        from opentelemetry.proto.collector.metrics.v1 import metrics_service_pb2

        exercise(sys.argv[1], metrics_service_pb2)
