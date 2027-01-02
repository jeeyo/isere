# Linux environment for developing isère and for tools/linux.sh (build, node:test suite,
# valgrind, wrk). .devcontainer uses it too, with an OpenTelemetry Collector added.
#
#   docker build -t isere-linux -f tools/linux.Dockerfile tools
#   docker run --rm -v "$PWD":/app -w /app isere-linux tools/linux.sh
FROM ubuntu:24.04 AS base

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update \
  && apt-get install -y --no-install-recommends \
     build-essential cmake git xxd curl ca-certificates gdb valgrind wrk clang libclang-rt-18-dev python3 python3-toml openssl postgresql \
  && curl -fsSL https://deb.nodesource.com/setup_22.x | bash - \
  && apt-get install -y --no-install-recommends nodejs \
  && rm -rf /var/lib/apt/lists/*

RUN git config --system --add safe.directory '*'

# for portable/pico2/UART.md
FROM base AS devcontainer
COPY --from=otel/opentelemetry-collector-contrib:0.167.0 /otelcol-contrib /usr/local/bin/

# the last stage is what a build without --target makes
FROM base
