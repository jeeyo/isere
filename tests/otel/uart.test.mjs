// What a Pico 2's debug build sends over the UART, through portable/pico2/otel: converted to OTLP
// JSON, and read by a Collector, which the dev container has (otelcol-contrib; skipped without).
// uart.jsonl is from a board, with lines added for a cron and for records that were cut off.
//
//   node --test tests/otel/uart.test.mjs
//   ISERE_UART=<file>  use this capture in place of uart.jsonl

import assert from 'node:assert/strict';
import { spawn, spawnSync } from 'node:child_process';
import { appendFileSync, existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { test } from 'node:test';
import { setTimeout as sleep } from 'node:timers/promises';
import { fileURLToPath } from 'node:url';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const OTEL = path.join(HERE, '../../portable/pico2/otel');
const input = readFileSync(process.env.ISERE_UART || path.join(HERE, 'uart.jsonl'), 'utf8');

const attrs = (list) => Object.fromEntries(list.map(({ key, value }) => [key, Object.values(value)[0]]));

// every record in OTLP JSON lines, as { logs, metrics, spans }
function records(text) {
  const all = { logs: [], metrics: [], spans: [] };
  for (const line of text.split('\n').filter(Boolean)) {
    const m = JSON.parse(line);
    for (const r of [...(m.resourceLogs ?? []), ...(m.resourceMetrics ?? []), ...(m.resourceSpans ?? [])]) {
      assert.deepEqual(attrs(r.resource.attributes), { 'service.name': 'test', 'service.instance.id': 'board-1' });
      for (const s of r.scopeLogs ?? []) all.logs.push(...s.logRecords);
      for (const s of r.scopeMetrics ?? []) all.metrics.push(...s.metrics);
      for (const s of r.scopeSpans ?? []) all.spans.push(...s.spans);
    }
  }
  return all;
}

const converted = spawnSync(process.execPath, [path.join(OTEL, 'uart_to_otlp.mjs'), '--name', 'test', '--instance', 'board-1'],
  { input, encoding: 'utf8' });

test('UART records become logs, metrics and spans', { skip: process.env.ISERE_UART && 'not the usual input' }, () => {
  assert.equal(converted.status, 0, converted.stderr);
  const { logs, metrics, spans } = records(converted.stdout);

  // the first line, cut short by a reset, is left out; a truncated sample is a log
  assert.equal(logs.length, 7);
  assert.equal(logs[0].body.stringValue, 'isere: Pico 2, 150 MHz, build debug, heap 435268 bytes');
  const cut = logs.find((l) => attrs(l.attributes)['isere.truncated']);
  assert.equal(cut.body.stringValue, '{"t":"req","path":"/long');

  assert.equal(metrics.length, 3 * 5);
  const free = metrics.find((m) => m.name === 'isere.heap.free');
  assert.equal(free.unit, 'By');
  assert.equal(free.gauge.dataPoints[0].asDouble, 247724);
  assert.equal(metrics.find((m) => m.name === 'isere.cpu.utilization').gauge.dataPoints[0].asDouble, 0.0499);

  assert.equal(spans.length, 5);
  const notFound = spans.find((s) => attrs(s.attributes)['url.path'] === '/nope');
  assert.equal(attrs(notFound.attributes)['http.response.status_code'], '404');
  assert.equal(attrs(notFound.attributes)['isere.mem.net'], '-752');
  assert.equal(BigInt(notFound.endTimeUnixNano) - BigInt(notFound.startTimeUnixNano), 15_690_000n);
  assert.deepEqual(notFound.status, {});
  const cron = spans.find((s) => s.name === 'cron */5 * * * *');
  assert.equal(cron.status.code, 2);
});

const found = spawnSync('otelcol-contrib', ['--version']).error === undefined;

test('the Collector reads them all, also those written while it runs', { skip: !found && 'no otelcol-contrib', timeout: 60_000 }, async () => {
  const dir = mkdtempSync(path.join(os.tmpdir(), 'isere-otel-'));
  const file = path.join(dir, 'uart.jsonl');
  const out = path.join(dir, 'received.jsonl');
  const lines = converted.stdout.split('\n').filter(Boolean);
  const half = lines.length >> 1;
  writeFileSync(file, lines.slice(0, half).map((l) => `${l}\n`).join(''));
  // the shipped configuration, with a file to look at in place of the terminal
  writeFileSync(path.join(dir, 'test.yaml'), JSON.stringify({
    exporters: { file: { path: out } },
    service: { pipelines: Object.fromEntries(['logs', 'metrics', 'traces'].map((p) => [p, { exporters: ['file'] }])) },
  }));
  const collector = spawn('otelcol-contrib', ['--config', path.join(OTEL, 'collector.yaml'), '--config', path.join(dir, 'test.yaml')],
    { env: { ...process.env, ISERE_UART_FILE: file }, stdio: ['ignore', 'ignore', 'pipe'] });
  let log = '';
  collector.stderr.on('data', (d) => { log += d; });
  const ended = new Promise((resolve) => collector.once('close', resolve));

  const count = (r) => r.logs.length + r.metrics.length + r.spans.length;
  const received = () => records(existsSync(out) ? readFileSync(out, 'utf8').replace(/[^\n]*$/, '') : '');
  const until = async (n) => {
    for (let i = 0; count(received()) < n; i++) {
      if (i === 200 || collector.exitCode !== null) throw new Error(`${count(received())} of ${n} records\n${log}`);
      await sleep(100);
    }
  };
  try {
    await until(count(records(lines.slice(0, half).join('\n'))));
    for (const line of lines.slice(half)) appendFileSync(file, `${line}\n`);
    const sent = records(lines.join('\n'));
    await until(count(sent));
    await sleep(500);   // for anything received twice
    const got = received();
    assert.deepEqual(got.logs.map((l) => l.body.stringValue).sort(), sent.logs.map((l) => l.body.stringValue).sort());
    const points = (r) => r.metrics.map((m) => `${m.name} ${m.unit} ${m.gauge.dataPoints[0].asDouble} ${m.gauge.dataPoints[0].timeUnixNano}`).sort();
    assert.deepEqual(points(got), points(sent));
    const spans = (r) => r.spans.map((s) => `${s.traceId} ${s.name} ${s.startTimeUnixNano} ${s.endTimeUnixNano}`).sort();
    assert.deepEqual(spans(got), spans(sent));
    assert.doesNotMatch(log, /\terror\t/);
    console.log(`received ${got.logs.length} logs, ${got.metrics.length} metrics, ${got.spans.length} spans`);
  } finally {
    collector.kill();
    await ended;
    rmSync(dir, { recursive: true, force: true });
  }
});
