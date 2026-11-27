#!/usr/bin/env node
// A stand-in Bambuddy for testing the board without touching real printers.
//
//   node tools/fake_bambuddy.js [port] [--key KEY]
//
// Serves the three endpoints the board uses, with five fake printers, and logs every
// request. Type commands on stdin:
//   await N      printer N finishes and awaits a plate clear
//   run N P      printer N printing at P %
//   idle N       printer N idle
//   off N        printer N disconnected from Bambuddy
//   fail N CODE  printer N's next clear-plate answers HTTP CODE
//   bare N       printer N's next good clear-plate answers 200 with an empty body (no success field)
//   slow         the next status answer takes 6 s (longer than the board's timeout)
//   list         print the printers
//   queue N      add N pending jobs to the queue (for paging); "queue 0" empties it
// Like Bambuddy, clear-plate is limited to 10 a minute (429 after that), and a printer
// that is not awaiting a clear answers 400.

const http = require('http');

const args = process.argv.slice(2);
const port = Number(args.find((a) => /^\d+$/.test(a)) || 8000);
const keyAt = args.indexOf('--key');
const apiKey = keyAt >= 0 ? args[keyAt + 1] : '';

const printers = [1, 2, 3, 4, 5].map((id) => ({
  id,
  name: ['fake a1 one', 'fake mini two', 'fake mini three', 'FAKE MINI FOUR', 'fake a1 five'][id - 1],
  access_code: 'never-shown-' + id, // the real list carries this; the board must filter it out
  state: id === 2 ? 'RUNNING' : 'IDLE',
  connected: true,
  awaiting: false,
  progress: id === 2 ? 40 : 0,
  remaining: id === 2 ? 75 : 0,
  failNext: 0,
  bareNext: false,
}));
// The print queue: printer 2's job printing, the rest pending (one unassigned, one manual, one scheduled).
let queueId = 100;
const job = (printer_id, status, name, extra = {}) => ({
  id: queueId++, printer_id, target_model: printer_id ? null : 'A1 Mini', status, position: queueId - 100,
  archive_name: null, library_file_name: name + '.gcode.3mf', print_time_seconds: 3600 + queueId * 300,
  filament_color: ['#2850E0', '#000000', '#FFFFFF', '#E04040'][queueId % 4], scheduled_time: null, manual_start: false, ...extra,
});
const queue = [
  job(2, 'printing', 'Benchy PLA'),
  job(1, 'pending', 'Cable clips x20 PETG'),
  job(null, 'pending', 'Seatbelt Cover 2mm thickness 2pc JX-0001 A1 mini PETG'),
  job(4, 'pending', 'Hook', { manual_start: true }),
  job(5, 'pending', 'Spool holder', { scheduled_time: '2026-12-01T08:00:00Z' }),
  job(1, 'completed', 'old job'),
];
let slowNext = false;
const posts = [];
let clears = 0;

const find = (id) => printers.find((p) => p.id === Number(id));

function send(res, code, body) {
  const s = JSON.stringify(body);
  res.writeHead(code, { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(s) });
  res.end(s);
}

http
  .createServer((req, res) => {
    const t = new Date().toLocaleTimeString();
    if (apiKey && req.headers['x-api-key'] !== apiKey) {
      console.log(`${t} ${req.method} ${req.url} -> 401 (key)`);
      return send(res, 401, { detail: 'Not authenticated' });
    }
    let m;
    if (req.method === 'GET' && req.url === '/api/v1/printers/') {
      console.log(`${t} GET list`);
      return send(res, 200, printers.map((p) => ({ id: p.id, name: p.name, model: 'A1', access_code: p.access_code })));
    }
    if (req.method === 'GET' && (m = req.url.match(/^\/api\/v1\/printers\/(\d+)\/status$/))) {
      const p = find(m[1]);
      if (!p) return send(res, 404, { detail: 'Printer not found' });
      const body = {
        name: p.name, state: p.state, connected: p.connected, awaiting_plate_clear: p.awaiting,
        progress: p.progress, remaining_time: p.remaining, subtask_name: 'cube', padding: 'x'.repeat(2500),
      };
      if (slowNext) {
        slowNext = false;
        console.log(`${t} GET status ${p.id} (slow)`);
        return setTimeout(() => send(res, 200, body), 6000);
      }
      return send(res, 200, body);
    }
    if (req.method === 'POST' && (m = req.url.match(/^\/api\/v1\/printers\/(\d+)\/clear-plate$/))) {
      const p = find(m[1]);
      const now = Date.now();
      while (posts.length && now - posts[0] > 60000) posts.shift();
      posts.push(now);
      let code = 200;
      let body = { success: true, message: 'Plate cleared' };
      if (!p) [code, body] = [404, { detail: 'Printer not found' }];
      else if (posts.length > 10) [code, body] = [429, { detail: 'Too many requests' }];
      else if (p.failNext) [code, body, p.failNext] = [p.failNext, { detail: 'forced failure' }, 0];
      else if (!p.awaiting) [code, body] = [400, { detail: 'Printer is not awaiting plate clear' }];
      else {
        p.awaiting = false;
        p.state = 'IDLE';
        clears++;
        if (p.bareNext) {
          p.bareNext = false;
          console.log(`${t} POST clear-plate ${m[1]} -> 200, empty body`);
          res.writeHead(200, { 'Content-Length': 0 });
          return res.end();
        }
      }
      console.log(`${t} POST clear-plate ${m[1]} -> ${code}  (${posts.length} in the last minute, ${clears} cleared in all)`);
      return send(res, code, body);
    }
    if (req.method === 'GET' && req.url.startsWith('/api/v1/queue/')) {
      const want = (new URL(req.url, 'http://x').searchParams.get('status') || '').split(',').filter(Boolean);
      const jobs = queue.filter((j) => !want.length || want.includes(j.status));
      console.log(`${t} GET queue (${jobs.length})`);
      return send(res, 200, jobs.map((j) => ({ ...j, printer_name: j.printer_id ? find(j.printer_id).name : null, padding: 'x'.repeat(1500) })));
    }
    console.log(`${t} ${req.method} ${req.url} -> 404`);
    send(res, 404, { detail: 'Not Found' });
  })
  .listen(port, '0.0.0.0', () => console.log(`fake Bambuddy on 0.0.0.0:${port}${apiKey ? ' (API key required)' : ''}`));

process.stdin.setEncoding('utf8');
process.stdin.on('data', (chunk) => {
  for (const line of chunk.split(/\r?\n/)) {
    const [cmd, a, b] = line.trim().split(/\s+/);
    if (!cmd) continue;
    const p = find(a);
    if (cmd === 'list') printers.forEach((q) => console.log(q.id, q.name, q.state, q.awaiting ? 'AWAITING' : '', q.connected ? '' : 'OFF'));
    else if (cmd === 'slow') slowNext = true;
    else if (cmd === 'queue') {
      const n = Number(a || 0);
      if (!n) queue.length = 0;
      for (let i = 0; i < n; i++) queue.push(job((i % 5) + 1, 'pending', 'extra job ' + (i + 1)));
      console.log(`queue: ${queue.length} jobs`);
    }
    else if (!p) console.log('no printer ' + a);
    else if (cmd === 'await') Object.assign(p, { state: 'FINISH', awaiting: true, progress: 100, remaining: 0, connected: true });
    else if (cmd === 'run') Object.assign(p, { state: 'RUNNING', awaiting: false, progress: Number(b || 10), remaining: 60, connected: true });
    else if (cmd === 'idle') Object.assign(p, { state: 'IDLE', awaiting: false, progress: 0, remaining: 0, connected: true });
    else if (cmd === 'off') p.connected = false;
    else if (cmd === 'fail') p.failNext = Number(b || 500);
    else if (cmd === 'bare') p.bareNext = true;
    else console.log('unknown command ' + cmd);
  }
});
