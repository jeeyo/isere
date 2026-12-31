// Compares when isère finds each cron due with a second, slower reading of the same syntax
// written on Date: node tests/cron/run.mjs <cron_due>
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';

const MONTHS = ['JAN', 'FEB', 'MAR', 'APR', 'MAY', 'JUN', 'JUL', 'AUG', 'SEP', 'OCT', 'NOV', 'DEC'];
const WEEKDAYS = ['SUN', 'MON', 'TUE', 'WED', 'THU', 'FRI', 'SAT'];

function inList(text, value, min, max, names = []) {
  const number = (s) => (names.includes(s) ? names.indexOf(s) + min : Number(s));
  return text.split(',').some((item) => {
    const [range, step] = item.split('/');
    let [first, last] = range === '*' ? [min, max] : range.split('-').map(number);
    if (last === undefined) last = step === undefined ? first : max;
    // walks the range, around its end if it wraps
    for (let v = first, n = 0; ; v = v === max ? min : v + 1, n++) {
      if (v === value && n % Number(step || 1) === 0) return true;
      if (v === last) return false;
    }
  });
}

const fields = (expression) => expression.toUpperCase().trim().split(/ +/);

function dayDue(expression, date) {
  const [, , day, month, weekday] = fields(expression);
  if (!inList(month, date.getUTCMonth() + 1, 1, 12, MONTHS)) return false;

  const y = date.getUTCFullYear();
  const m = date.getUTCMonth();
  const d = date.getUTCDate();
  const length = new Date(Date.UTC(y, m + 1, 0)).getUTCDate();
  const nearest = (target) => {
    // the closest day from Monday to Friday that is in the month
    if (target < 1 || target > length) return 0;
    for (const offset of [0, -1, 1, -2, 2]) {
      const w = new Date(Date.UTC(y, m, target + offset)).getUTCDay();
      if (target + offset >= 1 && target + offset <= length && w !== 0 && w !== 6) return target + offset;
    }
    return 0;
  };
  const dayMatches = () => {
    const last = /^L(?:-(\d+))?(W?)$/.exec(day);
    if (last) {
      const target = length - Number(last[1] || 0);
      return d === (last[2] ? nearest(target) : target);
    }
    if (/W$/.test(day)) return d === nearest(parseInt(day, 10));
    return inList(day, d, 1, 31);
  };
  const weekdayMatches = () => {
    const w = date.getUTCDay() + 1;
    if (weekday === 'L') return w === 7;
    const nth = /^(\w+)#(\d)$/.exec(weekday);
    if (nth) return inList(nth[1], w, 1, 7, WEEKDAYS) && Math.ceil(d / 7) === Number(nth[2]);
    const last = /^(\d|[A-Z]{3})L$/.exec(weekday);
    if (last) return inList(last[1], w, 1, 7, WEEKDAYS) && d + 7 > length;
    return inList(weekday, w, 1, 7, WEEKDAYS);
  };
  if (day !== '*' && weekday !== '*') return dayMatches() || weekdayMatches();
  return (day === '*' || dayMatches()) && (weekday === '*' || weekdayMatches());
}

// four years with a leap day, and the days around 1970, 2100 (not a leap year) and 2400 (one)
const minutes = (from, to) => [Date.parse(from) / 60_000, (Date.parse(to) - Date.parse(from)) / 60_000];
const periods = [
  minutes('2023-01-01T00:00Z', '2027-01-01T00:00Z'),
  minutes('1970-01-01T00:00Z', '1970-04-01T00:00Z'),
  minutes('2100-02-01T00:00Z', '2100-04-01T00:00Z'),
  minutes('2400-02-01T00:00Z', '2400-04-01T00:00Z'),
];
let checked = 0;
for (const [first, count] of periods) {
  const out = execFileSync(process.argv[2], [String(first), String(count)], { maxBuffer: 1 << 28, encoding: 'utf8' });
  const found = new Map();
  let current;
  for (const line of out.trimEnd().split('\n')) {
    if (/^\d+$/.test(line)) current.push(Number(line));
    else found.set(line, current = []);
  }
  for (const [expression, got] of found) {
    const [minute, hour] = fields(expression);
    const ofDay = [];
    for (let m = 0; m < 1440; m++) {
      if (inList(hour, Math.floor(m / 60), 0, 23) && inList(minute, m % 60, 0, 59)) ofDay.push(m);
    }
    const want = [];
    for (let day = first; day < first + count; day += 1440) {
      if (dayDue(expression, new Date(day * 60_000))) want.push(...ofDay.map((m) => day + m));
    }
    assert.deepEqual(got.slice(0, 50), want.slice(0, 50), expression);
    assert.equal(got.length, want.length, expression);
    assert.ok(got.every((m, i) => m === want[i]), expression);
    checked++;
  }
}
console.log(`${checked / periods.length} expressions, ${checked} comparisons`);
