#include "otel.h"

#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "platform.h"
#include "pb_encode.h"
#include "opentelemetry/proto/metrics/v1/metrics.pb.h"

#define STR_VALUE(x) #x
#define STR(x) STR_VALUE(x)
#define IO_TIMEOUT_MS 2000
#define MAX_POINTS 16384
#define MAX_PAYLOAD (512u * 1024u)

typedef opentelemetry_proto_metrics_v1_Metric metric_t;
typedef opentelemetry_proto_metrics_v1_NumberDataPoint number_t;
typedef opentelemetry_proto_common_v1_KeyValue attribute_t;

// Merge the in-process subdivisions at inclusive power-of-two boundaries in
// microseconds. There is one more count than bounds, for overflow.
#define FIRST_BOUND_POWER 6
#define LAST_BOUND_POWER 26
#define BOUNDS (LAST_BOUND_POWER - FIRST_BOUND_POWER + 1)

typedef struct {
  size_t len;
  pb_byte_t data[];
} payload_t;

typedef struct {
  isere_otel_point_t metric;
  size_t histogram_index;
} sample_t;

typedef struct {
  sample_t *samples;
  size_t len, cap;
  uint64_t (*histograms)[BOUNDS + 1];
  size_t hist_len, hist_cap;
  uint64_t now_ns;
  int failed;
} snapshot_t;

typedef struct {
  const snapshot_t *snapshot;
  size_t first, end;
} series_t;

static struct {
  pthread_mutex_t lock;
  pthread_cond_t ready;
  snapshot_t *pending;
  const char *host;
  const char *port;
  char instance[256];
  uint64_t start_ns;
  uint64_t interval_us;
  uint64_t next_us;
  int enabled;
} exporter = { .lock = PTHREAD_MUTEX_INITIALIZER, .ready = PTHREAD_COND_INITIALIZER };

static uint64_t wall_ns(void)
{
  struct timespec now;
  clock_gettime(CLOCK_REALTIME, &now);
  return (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

static int copy_histogram(snapshot_t *snapshot, const isere_hist_count_t *hist)
{
  if (snapshot->hist_len == snapshot->hist_cap) {
    size_t cap = snapshot->hist_cap == 0 ? 16 : snapshot->hist_cap * 2;
    void *space = realloc(snapshot->histograms, cap * sizeof(*snapshot->histograms));
    if (space == NULL) {
      return 0;
    }
    snapshot->histograms = space;
    snapshot->hist_cap = cap;
  }
  uint64_t *counts = snapshot->histograms[snapshot->hist_len++];
  int bucket = 0;
  for (int i = 0; i <= BOUNDS; i++) {
    int last = i == BOUNDS ? ISERE_HIST_BUCKETS - 1 :
      isere_metrics_bucket((1ull << (FIRST_BOUND_POWER + i)) - 1);
    counts[i] = 0;
    while (bucket <= last) {
      counts[i] += hist[bucket++];
    }
  }
  return 1;
}

static void collect_point(void *ctx, const isere_otel_point_t *point)
{
  snapshot_t *snapshot = ctx;
  if (snapshot->failed) {
    return;
  }
  if (snapshot->len == snapshot->cap) {
    size_t cap = snapshot->cap == 0 ? 128 : snapshot->cap * 2;
    if (cap > MAX_POINTS) {
      snapshot->failed = 1;
      return;
    }
    sample_t *samples = realloc(snapshot->samples, cap * sizeof(*samples));
    if (samples == NULL) {
      snapshot->failed = 1;
      return;
    }
    snapshot->samples = samples;
    snapshot->cap = cap;
  }
  sample_t *sample = &snapshot->samples[snapshot->len++];
  sample->metric = *point;
  if (point->kind == ISERE_OTEL_HISTOGRAM) {
    sample->histogram_index = snapshot->hist_len;
    sample->metric.histogram.buckets = NULL;
    snapshot->failed = !copy_histogram(snapshot, point->histogram.buckets);
  }
}

static void free_snapshot(snapshot_t *snapshot)
{
  if (snapshot != NULL) {
    free(snapshot->samples);
    free(snapshot->histograms);
    free(snapshot);
  }
}

static bool encode_string(pb_ostream_t *stream, const pb_field_t *field, void *const *arg)
{
  const char *s = *arg;
  return pb_encode_tag_for_field(stream, field) &&
    pb_encode_string(stream, (const pb_byte_t *)s, strlen(s));
}

static pb_callback_t string_field(const char *s)
{
  return (pb_callback_t){ .funcs.encode = encode_string, .arg = (void *)s };
}

static bool encode_attributes(pb_ostream_t *stream, const pb_field_t *field, void *const *arg)
{
  for (const isere_otel_attr_t *a = *arg; a->key != NULL; a++) {
    attribute_t attr = { 0 };
    attr.key = string_field(a->key);
    attr.has_value = true;
    attr.value.which_value = opentelemetry_proto_common_v1_AnyValue_string_value_tag;
    attr.value.value.string_value = string_field(a->value);
    if (!pb_encode_tag_for_field(stream, field) ||
        !pb_encode_submessage(stream, opentelemetry_proto_common_v1_KeyValue_fields, &attr)) {
      return false;
    }
  }
  return true;
}

static bool encode_resource(pb_ostream_t *stream, const pb_field_t *field, void *const *arg)
{
  const isere_otel_attr_t attrs[] = {
    { "service.name", isere_app.name }, { "service.version", isere_app.version },
    { "service.instance.id", exporter.instance }, { "isere.build.id", isere_build_id },
    { "isere.js.engine", ISERE_ENGINE_NAME }, { NULL, NULL },
  };
  void *data = (void *)attrs;
  return encode_attributes(stream, field, &data);
}

static bool encode_numbers(pb_ostream_t *stream, const pb_field_t *field, void *const *arg)
{
  const series_t *series = *arg;
  for (size_t i = series->first; i < series->end; i++) {
    const isere_otel_point_t *p = &series->snapshot->samples[i].metric;
    const isere_otel_attr_t attrs[] = { p->attrs[0], p->attrs[1], { NULL, NULL } };
    number_t n = { 0 };
    n.time_unix_nano = series->snapshot->now_ns;
    n.start_time_unix_nano = p->kind == ISERE_OTEL_COUNTER ? exporter.start_ns : 0;
    n.which_value = opentelemetry_proto_metrics_v1_NumberDataPoint_as_double_tag;
    n.value.as_double = p->value;
    n.attributes = (pb_callback_t){ .funcs.encode = encode_attributes, .arg = (void *)attrs };
    if (!pb_encode_tag_for_field(stream, field) ||
        !pb_encode_submessage(stream, opentelemetry_proto_metrics_v1_NumberDataPoint_fields, &n)) {
      return false;
    }
  }
  return true;
}

static bool encode_bucket_counts(pb_ostream_t *stream, const pb_field_t *field, void *const *arg)
{
  const uint64_t *counts = *arg;
  if (!pb_encode_tag(stream, PB_WT_STRING, field->tag) ||
      !pb_encode_varint(stream, (BOUNDS + 1) * sizeof(*counts))) {
    return false;
  }
  for (int i = 0; i <= BOUNDS; i++) {
    if (!pb_encode_fixed64(stream, &counts[i])) {
      return false;
    }
  }
  return true;
}

static bool encode_bounds(pb_ostream_t *stream, const pb_field_t *field, void *const *arg)
{
  if (!pb_encode_tag(stream, PB_WT_STRING, field->tag) ||
      !pb_encode_varint(stream, BOUNDS * sizeof(double))) {
    return false;
  }
  for (int i = 0; i < BOUNDS; i++) {
    double seconds = ((1ull << (FIRST_BOUND_POWER + i)) - 1) / 1e6;
    if (!pb_encode_fixed64(stream, &seconds)) {
      return false;
    }
  }
  return true;
}

static bool encode_histograms(pb_ostream_t *stream, const pb_field_t *field, void *const *arg)
{
  const series_t *series = *arg;
  const snapshot_t *snapshot = series->snapshot;
  for (size_t i = series->first; i < series->end; i++) {
    const sample_t *sample = &snapshot->samples[i];
    const isere_otel_point_t *p = &sample->metric;
    const isere_otel_attr_t attrs[] = { p->attrs[0], p->attrs[1], { NULL, NULL } };
    opentelemetry_proto_metrics_v1_HistogramDataPoint h = { 0 };
    h.start_time_unix_nano = exporter.start_ns;
    h.time_unix_nano = snapshot->now_ns;
    h.count = p->histogram.count;
    h.has_sum = true;
    h.sum = p->histogram.sum_us / 1e6;
    h.attributes = (pb_callback_t){ .funcs.encode = encode_attributes, .arg = (void *)attrs };
    h.bucket_counts = (pb_callback_t){
      .funcs.encode = encode_bucket_counts, .arg = (void *)snapshot->histograms[sample->histogram_index],
    };
    h.explicit_bounds.funcs.encode = encode_bounds;
    if (!pb_encode_tag_for_field(stream, field) ||
        !pb_encode_submessage(stream, opentelemetry_proto_metrics_v1_HistogramDataPoint_fields, &h)) {
      return false;
    }
  }
  return true;
}

static bool encode_metrics(pb_ostream_t *stream, const pb_field_t *field, void *const *arg)
{
  const snapshot_t *snapshot = *arg;
  for (size_t i = 0; i < snapshot->len;) {
    const isere_otel_point_t *p = &snapshot->samples[i].metric;
    size_t end = i + 1;
    while (end < snapshot->len && strcmp(snapshot->samples[end].metric.name, p->name) == 0) {
      end++;
    }
    series_t series = { snapshot, i, end };
    pb_callback_t points = { .funcs.encode = encode_numbers, .arg = &series };
    metric_t m = { 0 };
    m.name = string_field(p->name);
    m.unit = string_field(p->unit);
    if (p->kind == ISERE_OTEL_COUNTER) {
      m.which_data = opentelemetry_proto_metrics_v1_Metric_sum_tag;
      m.data.sum.is_monotonic = true;
      m.data.sum.aggregation_temporality =
        opentelemetry_proto_metrics_v1_AggregationTemporality_AGGREGATION_TEMPORALITY_CUMULATIVE;
      m.data.sum.data_points = points;
    } else if (p->kind == ISERE_OTEL_HISTOGRAM) {
      m.which_data = opentelemetry_proto_metrics_v1_Metric_histogram_tag;
      m.data.histogram.aggregation_temporality =
        opentelemetry_proto_metrics_v1_AggregationTemporality_AGGREGATION_TEMPORALITY_CUMULATIVE;
      m.data.histogram.data_points = (pb_callback_t){ .funcs.encode = encode_histograms, .arg = &series };
    } else {
      m.which_data = opentelemetry_proto_metrics_v1_Metric_gauge_tag;
      m.data.gauge.data_points = points;
    }
    if (!pb_encode_tag_for_field(stream, field) ||
        !pb_encode_submessage(stream, opentelemetry_proto_metrics_v1_Metric_fields, &m)) {
      return false;
    }
    i = end;
  }
  return true;
}

static bool encode_scope(pb_ostream_t *stream, const pb_field_t *field, void *const *arg)
{
  opentelemetry_proto_metrics_v1_ScopeMetrics scope = { 0 };
  scope.has_scope = true;
  scope.scope.name = string_field("isere");
  scope.metrics = (pb_callback_t){ .funcs.encode = encode_metrics, .arg = *arg };
  return pb_encode_tag_for_field(stream, field) &&
    pb_encode_submessage(stream, opentelemetry_proto_metrics_v1_ScopeMetrics_fields, &scope);
}

static bool encode_resources(pb_ostream_t *stream, const pb_field_t *field, void *const *arg)
{
  opentelemetry_proto_metrics_v1_ResourceMetrics resource = { 0 };
  resource.has_resource = true;
  resource.resource.attributes.funcs.encode = encode_resource;
  resource.scope_metrics = (pb_callback_t){ .funcs.encode = encode_scope, .arg = *arg };
  return pb_encode_tag_for_field(stream, field) &&
    pb_encode_submessage(stream, opentelemetry_proto_metrics_v1_ResourceMetrics_fields, &resource);
}

static payload_t *encode_snapshot(snapshot_t *snapshot)
{
  // ExportMetricsServiceRequest has the same resource_metrics field as MetricsData.
  opentelemetry_proto_metrics_v1_MetricsData data = { 0 };
  data.resource_metrics = (pb_callback_t){ .funcs.encode = encode_resources, .arg = snapshot };
  size_t len;
  if (!pb_get_encoded_size(&len, opentelemetry_proto_metrics_v1_MetricsData_fields, &data) ||
      len > MAX_PAYLOAD) {
    return NULL;
  }
  payload_t *payload = malloc(sizeof(*payload) + len);
  if (payload == NULL) {
    return NULL;
  }
  pb_ostream_t stream = pb_ostream_from_buffer(payload->data, len);
  if (!pb_encode(&stream, opentelemetry_proto_metrics_v1_MetricsData_fields, &data)) {
    free(payload);
    return NULL;
  }
  payload->len = stream.bytes_written;
  return payload;
}

static int wait_socket(int fd, short events, uint64_t deadline)
{
  struct pollfd p = { .fd = fd, .events = events };
  for (;;) {
    uint64_t now = platform_now_us();
    if (now >= deadline) {
      return 0;
    }
    int rv = poll(&p, 1, (int)((deadline - now + 999) / 1000));
    if (rv < 0 && errno == EINTR) {
      continue;
    }
    return rv > 0 && (p.revents & events) != 0;
  }
}

static int connect_collector(void)
{
  struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM };
  struct addrinfo *addresses;
  if (getaddrinfo(exporter.host, exporter.port, &hints, &addresses) != 0) {
    return -1;
  }
  uint64_t deadline = platform_now_us() + IO_TIMEOUT_MS * 1000;
  int fd = -1;
  for (const struct addrinfo *a = addresses; a != NULL; a = a->ai_next) {
    fd = socket(a->ai_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, a->ai_protocol);
    if (fd < 0) {
      continue;
    }
    if (connect(fd, a->ai_addr, a->ai_addrlen) == 0) {
      break;
    }
    int error = 0;
    socklen_t size = sizeof(error);
    if (errno == EINPROGRESS && wait_socket(fd, POLLOUT, deadline) &&
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) == 0 && error == 0) {
      break;
    }
    close(fd);
    fd = -1;
  }
  freeaddrinfo(addresses);
  return fd;
}

static int send_all(int fd, const void *data, size_t len, uint64_t deadline)
{
  const char *at = data;
  while (len > 0 && wait_socket(fd, POLLOUT, deadline)) {
    ssize_t n = send(fd, at, len, MSG_NOSIGNAL);
    if (n <= 0) {
      if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
        continue;
      }
      return 0;
    }
    at += n;
    len -= (size_t)n;
  }
  return len == 0;
}

static int collector_status(int fd, uint64_t deadline)
{
  char line[128];
  size_t len = 0;
  while (len + 1 < sizeof(line) && wait_socket(fd, POLLIN, deadline)) {
    ssize_t n = recv(fd, line + len, sizeof(line) - len - 1, 0);
    if (n <= 0) {
      if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
        continue;
      }
      break;
    }
    len += (size_t)n;
    line[len] = '\0';
    if (strstr(line, "\r\n") != NULL) {
      int status;
      return sscanf(line, "HTTP/%*u.%*u %d", &status) == 1 ? status : 0;
    }
  }
  return 0;
}

static int send_payload(const payload_t *payload)
{
  char header[512];
  int len = snprintf(header, sizeof(header),
    "POST /v1/metrics HTTP/1.1\r\nHost: %s:%s\r\nContent-Type: application/x-protobuf\r\n"
    "Content-Length: %zu\r\nConnection: close\r\n\r\n", exporter.host, exporter.port, payload->len);
  if (len < 0 || (size_t)len >= sizeof(header)) {
    return 0;
  }
  int fd = connect_collector();
  if (fd < 0) {
    return 0;
  }
  uint64_t deadline = platform_now_us() + IO_TIMEOUT_MS * 1000;
  int status = 0;
  if (send_all(fd, header, (size_t)len, deadline) &&
      send_all(fd, payload->data, payload->len, deadline)) {
    status = collector_status(fd, deadline);
  }
  close(fd);
  return status;
}

static void *export_metrics(void *unused)
{
  int last_status = 200;
  for (;;) {
    pthread_mutex_lock(&exporter.lock);
    while (exporter.pending == NULL) {
      pthread_cond_wait(&exporter.ready, &exporter.lock);
    }
    snapshot_t *snapshot = exporter.pending;
    exporter.pending = NULL;
    pthread_mutex_unlock(&exporter.lock);
    payload_t *payload = encode_snapshot(snapshot);
    free_snapshot(snapshot);
    int status = payload != NULL ? send_payload(payload) : -1;
    if ((status < 200 || status >= 300) && status != last_status) {
      if (status == -1) {
        fprintf(stderr, "[otel] could not encode metrics within snapshot limits\n");
      } else if (status != 0) {
        fprintf(stderr, "[otel] collector returned HTTP %d\n", status);
      } else {
        fprintf(stderr, "[otel] could not deliver metrics to the collector\n");
      }
    }
    last_status = status;
    free(payload);
  }
  return NULL;
}

int isere_otel_init(void)
{
  exporter.host = getenv("ISERE_OTEL_HOST");
  exporter.port = getenv("ISERE_OTEL_PORT");
  if (exporter.host == NULL || *exporter.host == '\0') {
    exporter.host = ISERE_OTEL_HOST;
  }
  if (exporter.port == NULL || *exporter.port == '\0') {
    exporter.port = STR(ISERE_OTEL_PORT);
  }
  const char *id = getenv("ISERE_OTEL_INSTANCE_ID");
  if (id != NULL && *id != '\0') {
    snprintf(exporter.instance, sizeof(exporter.instance), "%s", id);
  } else {
    char hostname[192] = "localhost";
    gethostname(hostname, sizeof(hostname) - 1);
    hostname[sizeof(hostname) - 1] = '\0';
    snprintf(exporter.instance, sizeof(exporter.instance), "%s:%ld", hostname, (long)getpid());
  }
  const char *interval = getenv("ISERE_OTEL_INTERVAL_MS");
  long ms = interval != NULL ? atol(interval) : 0;
  exporter.interval_us = (ms >= 1000 && ms <= 3600000 ? (uint64_t)ms : 15000) * 1000;
  exporter.start_ns = wall_ns();
  pthread_t worker;
  if (pthread_create(&worker, NULL, export_metrics, NULL) != 0) {
    return -1;
  }
  pthread_detach(worker);
  exporter.enabled = 1;
  return 0;
}

void isere_otel_tick(void)
{
  uint64_t now = platform_now_us();
  if (!exporter.enabled || now < exporter.next_us) {
    return;
  }
  exporter.next_us = now + exporter.interval_us;
  snapshot_t *snapshot = calloc(1, sizeof(*snapshot));
  if (snapshot == NULL) {
    return;
  }
  snapshot->now_ns = wall_ns();
  isere_metrics_collect(snapshot, collect_point);
  if (snapshot->failed || snapshot->len == 0) {
    if (snapshot->failed) {
      fprintf(stderr, "[otel] could not collect metrics within snapshot limits\n");
    }
    free_snapshot(snapshot);
    return;
  }

  // Every snapshot is cumulative. If the collector falls behind, keep the latest one.
  pthread_mutex_lock(&exporter.lock);
  snapshot_t *stale = exporter.pending;
  exporter.pending = snapshot;
  pthread_cond_signal(&exporter.ready);
  pthread_mutex_unlock(&exporter.lock);
  free_snapshot(stale);
}
