#!/usr/bin/env node
// Turns what a debug build sends over the UART (../UART.md) into OTLP JSON, a line for each
// record, as the OpenTelemetry Collector's otlpjsonfile receiver reads it (collector.yaml).
//
//   node uart_to_otlp.mjs [--name <service.name>] [--instance <service.instance.id>] < uart > out.jsonl
//
//   log lines         logs
//   device samples    metrics (gauges)
//   requests, crons   traces (a span each, whose end is when its record arrived)
//
// Keep it thin: each line becomes one message by itself, with its fields renamed. Nothing is kept
// from one line to the next, added up or averaged; that is the Collector's work. A new field in
// the firmware's records should need no more than a name here.
//
// Times are this computer's, when a line arrives: the board has no clock until SNTP sets it.
// So convert while capturing. Lines that a reset cut short are left out.

import { randomBytes } from 'node:crypto';
import { createInterface } from 'node:readline';
import { pathToFileURL } from 'node:url';
import { parseArgs } from 'node:util';

const GAUGES = [
  // in the record, name, unit
  ['uptime_ms', 'isere.uptime', 'ms'],
  ['cpu', 'isere.cpu.utilization', '1'],
  ['heap_free', 'isere.heap.free', 'By'],
  ['heap_min_free', 'isere.heap.min_free', 'By'],
  ['heap_in_use', 'isere.heap.in_use', 'By'],
];

const COSTS = [
  ['cpu_us', 'isere.cpu_us'],
  ['alloc', 'isere.mem.allocated'],
  ['peak', 'isere.mem.peak'],
  ['net', 'isere.mem.net'],
  ['conn_bytes', 'isere.connection.bytes'],
  ['call_us', 'isere.call_us'],
];

// 64-bit integers are strings in OTLP JSON
function attribute(key, v) {
  const value = typeof v === 'string' ? { stringValue: v }
    : typeof v === 'boolean' ? { boolValue: v }
      : Number.isInteger(v) ? { intValue: String(v) } : { doubleValue: v };
  return { key, value };
}

const attributes = (entries) => entries.filter(([, v]) => v !== undefined).map(([k, v]) => attribute(k, v));

function span(m, ns) {
  const request = m.t === 'req';
  const failed = m.status >= 500 || (!request && m.status !== 200);
  return {
    traceId: randomBytes(16).toString('hex'),
    spanId: randomBytes(8).toString('hex'),
    name: request ? 'HTTP' : `cron ${m.cron}`,
    kind: request ? 2 : 1,   // server, internal
    startTimeUnixNano: String(ns - BigInt(m.wall_us) * 1000n),
    endTimeUnixNano: String(ns),
    attributes: attributes([
      ...(request ? [['url.path', m.path], ['http.response.status_code', m.status]]
        : [['isere.cron.expression', m.cron], ['isere.cron.scheduled_ms', m.scheduled_ms], ['isere.cron.status', m.status]]),
      ...COSTS.map(([from, to]) => [to, m[from]]),
    ]),
    status: failed ? { code: 2 } : {},
  };
}

// The OTLP message for a line that arrived at `now` (ms since 1970); null if it is no record
export function convert(line, now, { name = 'isere', instance } = {}) {
  let record, m;
  try {
    record = JSON.parse(line);
    if (record === null || record.v !== 1 || typeof record.body !== 'string') return null;
    if (record.kind === 'metric' && !record.truncated) m = JSON.parse(record.body);
  } catch {
    return null;
  }
  const ns = BigInt(now) * 1_000_000n;
  const resource = { attributes: attributes([['service.name', name], ['service.instance.id', instance]]) };
  const scope = { name: 'isere.uart' };
  if (m !== undefined && m !== null && m.t === 'dev') {
    const metrics = GAUGES.filter(([from]) => typeof m[from] === 'number').map(([from, metric, unit]) => ({
      name: metric, unit, gauge: { dataPoints: [{ timeUnixNano: String(ns), asDouble: m[from] }] },
    }));
    return { resourceMetrics: [{ resource, scopeMetrics: [{ scope, metrics }] }] };
  }
  if (m !== undefined && m !== null && (m.t === 'req' || m.t === 'cron')) {
    return { resourceSpans: [{ resource, scopeSpans: [{ scope, spans: [span(m, ns)] }] }] };
  }
  // log lines, and samples that were cut off or are of no known kind, as they are
  const logRecord = {
    timeUnixNano: String(ns),
    observedTimeUnixNano: String(ns),
    body: { stringValue: record.body },
    attributes: attributes([['isere.uptime_us', record.uptime_us], ['isere.truncated', record.truncated]]),
  };
  return { resourceLogs: [{ resource, scopeLogs: [{ scope, logRecords: [logRecord] }] }] };
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const { values } = parseArgs({ options: { name: { type: 'string' }, instance: { type: 'string' } } });
  for await (const line of createInterface({ input: process.stdin })) {
    const message = convert(line, Date.now(), values);
    if (message !== null) process.stdout.write(`${JSON.stringify(message)}\n`);
  }
}
