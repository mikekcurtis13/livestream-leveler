// Livestream Leveler web demo: upload a show or service recording, get a
// before/after A/B page rendered through the real processor chain.
//
// No npm dependencies on purpose — Node's http + child_process, ffmpeg,
// and the StreamLevelerRender CLI. Jobs run one at a time (the render is
// CPU-bound; two at once just makes both slower) and every job's files
// are deleted after RETENTION_HOURS.

'use strict';

const http = require('node:http');
const fs = require('node:fs');
const fsp = require('node:fs/promises');
const path = require('node:path');
const crypto = require('node:crypto');
const { spawn } = require('node:child_process');

const PORT = Number(process.env.PORT || 8080);
const DATA_DIR = process.env.DATA_DIR || path.join(__dirname, 'data');
const RENDERER = process.env.RENDERER || 'stream-leveler-render';
const FFMPEG = process.env.FFMPEG || 'ffmpeg';
const MAX_UPLOAD_BYTES = Number(process.env.MAX_UPLOAD_BYTES || 2 * 1024 ** 3);
const MAX_SECONDS = Number(process.env.MAX_SECONDS || 2 * 60 * 60);
const RETENTION_HOURS = Number(process.env.RETENTION_HOURS || 24);
const MAX_QUEUE = Number(process.env.MAX_QUEUE || 20);
const WAVEFORM_BUCKETS = 2000;
const PUBLIC_DIR = path.join(__dirname, 'public');

// Plugin defaults, passed explicitly: the renderer's own Voice Offset
// default (5) predates the plugin's (7), and the demo has to sound like
// the plugin out of the box.
const RENDER_ARGS = ['--auto-learn', '--progress', '--voice-bias', '7'];

// Share of the progress bar each stage owns.
const STAGES = {
  decode: [0.00, 0.06],
  learn:  [0.06, 0.46],
  render: [0.46, 0.88],
  encode: [0.88, 1.00],
};

const jobs = new Map();   // id -> job (in memory; a restart loses the queue, files get swept)
const queue = [];
let running = false;

fs.mkdirSync(DATA_DIR, { recursive: true });

// ── helpers ─────────────────────────────────────────────────────────────

function jobDir(id) { return path.join(DATA_DIR, id); }

function publicJob(job) {
  const position = queue.indexOf(job.id);
  return {
    id: job.id,
    status: job.status,
    stage: job.stage,
    progress: Math.round(job.progress * 1000) / 1000,
    queuePosition: position >= 0 ? position + (running ? 1 : 0) : 0,
    error: job.error || null,
    result: job.status === 'done' ? job.result : null,
    expiresAt: job.expiresAt,
  };
}

function setStage(job, stage, fraction = 0) {
  const [a, b] = STAGES[stage];
  job.stage = stage;
  job.progress = a + (b - a) * Math.min(1, Math.max(0, fraction));
}

function run(cmd, args, { onLine, onStdout } = {}) {
  return new Promise((resolve, reject) => {
    const child = spawn(cmd, args, { stdio: ['ignore', 'pipe', 'pipe'] });
    let out = '';
    let err = '';
    let partial = '';
    child.stdout.on('data', (chunk) => {
      if (onStdout) return onStdout(chunk);
      const text = partial + chunk.toString();
      const lines = text.split('\n');
      partial = lines.pop();
      for (const line of lines) {
        out += line + '\n';
        if (onLine) onLine(line);
      }
    });
    child.stderr.on('data', (chunk) => {
      err += chunk.toString();
      if (err.length > 200_000) err = err.slice(-100_000);
    });
    child.on('error', reject);
    child.on('close', (code) => {
      if (partial) { out += partial; if (onLine) onLine(partial); }
      if (code === 0) resolve({ out, err });
      else reject(new Error(`${path.basename(cmd)} exited ${code}: ${err.slice(-800)}`));
    });
  });
}

async function probeSeconds(file) {
  const { err } = await run(FFMPEG, ['-hide_banner', '-i', file, '-f', 'null', '-t', '0', '-']).catch((e) => ({ err: e.message }));
  const m = /Duration: (\d+):(\d+):(\d+(?:\.\d+)?)/.exec(err || '');
  return m ? Number(m[1]) * 3600 + Number(m[2]) * 60 + Number(m[3]) : null;
}

async function loudness(file) {
  const { err } = await run(FFMPEG, ['-hide_banner', '-nostats', '-i', file,
    '-af', 'ebur128=peak=true', '-f', 'null', '-']);
  const summary = err.slice(err.lastIndexOf('Summary:'));
  const num = (re) => { const m = re.exec(summary); return m ? Number(m[1]) : null; };
  return {
    integratedLufs: num(/I:\s+(-?[\d.]+) LUFS/),
    rangeLu: num(/LRA:\s+(-?[\d.]+) LU/),
    truePeakDbtp: num(/Peak:\s+(-?[\d.]+|-inf) dBFS/),
  };
}

// Min/max + RMS per bucket from an 8 kHz mono decode. The peak envelope
// is what people recognise as "a waveform"; the RMS body underneath is
// what actually shows the consistency.
async function waveform(file, seconds) {
  const rate = 8000;
  const total = Math.max(1, Math.floor(seconds * rate));
  const per = Math.max(1, Math.floor(total / WAVEFORM_BUCKETS));
  const peaks = [];
  const rms = [];
  let max = 0, sumSq = 0, n = 0;
  let carry = Buffer.alloc(0);

  const flush = () => {
    peaks.push(Math.round(max * 1000) / 1000);
    rms.push(Math.round(Math.sqrt(sumSq / Math.max(1, n)) * 1000) / 1000);
    max = 0; sumSq = 0; n = 0;
  };

  await run(FFMPEG, ['-hide_banner', '-nostats', '-i', file, '-ac', '1', '-ar', String(rate),
    '-f', 'f32le', '-'], {
    onStdout: (chunk) => {
      const buf = carry.length ? Buffer.concat([carry, chunk]) : chunk;
      const usable = buf.length - (buf.length % 4);
      for (let i = 0; i < usable; i += 4) {
        const v = buf.readFloatLE(i);
        const a = Math.abs(v);
        if (a > max) max = a;
        sumSq += v * v;
        if (++n === per) flush();
      }
      carry = buf.subarray(usable);
    },
  });
  if (n > 0) flush();
  return { peaks, rms, secondsPerBucket: per / rate };
}

// ── the job ─────────────────────────────────────────────────────────────

async function processJob(job) {
  const dir = jobDir(job.id);
  const upload = path.join(dir, 'upload');
  const beforeWav = path.join(dir, 'before.wav');
  const afterWav = path.join(dir, 'after.wav');

  job.status = 'processing';
  setStage(job, 'decode');

  const sourceSeconds = await probeSeconds(upload);
  if (!sourceSeconds) throw new Error('That file has no audio we can read. Try an MP3, WAV, or MP4.');
  const seconds = Math.min(sourceSeconds, MAX_SECONDS);

  await run(FFMPEG, ['-hide_banner', '-nostats', '-y', '-i', upload, '-vn', '-t', String(seconds),
    '-ac', '2', '-ar', '48000', '-c:a', 'pcm_s16le', '-progress', 'pipe:1', beforeWav], {
    onLine: (line) => {
      const m = /^out_time_us=(\d+)/.exec(line);
      if (m) setStage(job, 'decode', Number(m[1]) / 1e6 / seconds);
    },
  });
  await fsp.rm(upload, { force: true });

  let learn = null;
  await run(RENDERER, [beforeWav, afterWav, ...RENDER_ARGS], {
    onLine: (line) => {
      const p = /^progress (learn|render) ([\d.]+)/.exec(line);
      if (p) return setStage(job, p[1], Number(p[2]));
      const l = /^autoLearn trimDb=(-?[\d.]+) window=(\w+) windowSeconds=([\d.]+)/.exec(line);
      if (l) learn = { trimDb: Number(l[1]), window: l[2], windowSeconds: Number(l[3]) };
    },
  });

  setStage(job, 'encode');
  const mp3 = (src, dst) => run(FFMPEG, ['-hide_banner', '-nostats', '-y', '-i', src,
    '-c:a', 'libmp3lame', '-b:a', '160k', dst]);
  const [beforeLoud, afterLoud, beforeWave, afterWave] = await Promise.all([
    loudness(beforeWav),
    loudness(afterWav),
    waveform(beforeWav, seconds),
    waveform(afterWav, seconds),
    mp3(beforeWav, path.join(dir, 'before.mp3')),
    mp3(afterWav, path.join(dir, 'after.mp3')),
  ]);
  await Promise.all([fsp.rm(beforeWav, { force: true }), fsp.rm(afterWav, { force: true })]);

  job.result = {
    fileName: job.fileName,
    seconds,
    truncated: sourceSeconds > MAX_SECONDS,
    learn,
    before: { audio: `/files/${job.id}/before.mp3`, loudness: beforeLoud, waveform: beforeWave },
    after: { audio: `/files/${job.id}/after.mp3`, loudness: afterLoud, waveform: afterWave },
  };
  job.status = 'done';
  job.stage = 'done';
  job.progress = 1;
  await fsp.writeFile(path.join(dir, 'result.json'), JSON.stringify(publicJob(job)));
}

async function pump() {
  if (running) return;
  const id = queue.shift();
  if (!id) return;
  const job = jobs.get(id);
  if (!job) return pump();
  running = true;
  const started = Date.now();
  try {
    await processJob(job);
    console.log(`job ${id} done in ${((Date.now() - started) / 1000).toFixed(1)}s`);
  } catch (e) {
    console.error(`job ${id} failed:`, e.message);
    job.status = 'error';
    job.error = e.message.startsWith('That file') ? e.message
      : 'Something went wrong rendering that file. Try an MP3 or WAV export.';
    await fsp.rm(jobDir(id), { recursive: true, force: true }).catch(() => {});
  } finally {
    running = false;
    pump();
  }
}

// ── cleanup ─────────────────────────────────────────────────────────────

async function sweep() {
  const cutoff = Date.now() - RETENTION_HOURS * 3600 * 1000;
  for (const name of await fsp.readdir(DATA_DIR).catch(() => [])) {
    const dir = path.join(DATA_DIR, name);
    const stat = await fsp.stat(dir).catch(() => null);
    if (stat && stat.mtimeMs < cutoff) {
      const job = jobs.get(name);
      if (job && (job.status === 'queued' || job.status === 'processing')) continue;
      await fsp.rm(dir, { recursive: true, force: true });
      jobs.delete(name);
    }
  }
}
setInterval(() => sweep().catch((e) => console.error('sweep', e)), 15 * 60 * 1000).unref();

// ── http ────────────────────────────────────────────────────────────────

const MIME = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript', '.css': 'text/css',
  '.svg': 'image/svg+xml', '.mp3': 'audio/mpeg', '.json': 'application/json', '.png': 'image/png' };

function send(res, status, body, headers = {}) {
  const isObj = typeof body === 'object' && !Buffer.isBuffer(body);
  res.writeHead(status, { 'Content-Type': isObj ? 'application/json' : 'text/plain', ...headers });
  res.end(isObj ? JSON.stringify(body) : body);
}

// Range-aware so the browser can seek inside a 2-hour MP3 without
// downloading all of it first.
async function serveFile(req, res, file) {
  const stat = await fsp.stat(file).catch(() => null);
  if (!stat || !stat.isFile()) return send(res, 404, 'Not found');
  const type = MIME[path.extname(file)] || 'application/octet-stream';
  const headers = { 'Content-Type': type, 'Accept-Ranges': 'bytes', 'Cache-Control': 'public, max-age=3600' };
  const range = /^bytes=(\d*)-(\d*)$/.exec(req.headers.range || '');
  if (range && (range[1] || range[2])) {
    let start = range[1] ? Number(range[1]) : stat.size - Number(range[2]);
    let end = range[1] && range[2] ? Number(range[2]) : stat.size - 1;
    start = Math.max(0, start);
    end = Math.min(end, stat.size - 1);
    if (start > end) return send(res, 416, '', { 'Content-Range': `bytes */${stat.size}` });
    res.writeHead(206, { ...headers, 'Content-Range': `bytes ${start}-${end}/${stat.size}`, 'Content-Length': end - start + 1 });
    return fs.createReadStream(file, { start, end }).pipe(res);
  }
  res.writeHead(200, { ...headers, 'Content-Length': stat.size });
  fs.createReadStream(file).pipe(res);
}

async function createJob(req, res) {
  if (queue.length >= MAX_QUEUE) return send(res, 503, { error: 'The demo is busy right now. Try again in a few minutes.' });
  const declared = Number(req.headers['content-length'] || 0);
  if (declared > MAX_UPLOAD_BYTES) return send(res, 413, { error: 'That file is too big. Export just the audio (MP3 or WAV) and try again.' });

  const id = crypto.randomUUID();
  const dir = jobDir(id);
  await fsp.mkdir(dir, { recursive: true });
  const rawName = String(req.headers['x-file-name'] || 'recording');
  let fileName;
  try { fileName = decodeURIComponent(rawName); } catch { fileName = rawName; }
  fileName = fileName.replace(/[^\w .()\-]/g, '').slice(0, 120) || 'recording';

  let received = 0;
  let tooBig = false;
  const out = fs.createWriteStream(path.join(dir, 'upload'));
  req.on('data', (chunk) => {
    received += chunk.length;
    if (received > MAX_UPLOAD_BYTES && !tooBig) { tooBig = true; req.unpipe(out); out.destroy(); req.resume(); }
  });
  req.pipe(out);

  const ok = await new Promise((resolve) => {
    out.on('finish', () => resolve(true));
    out.on('close', () => resolve(!tooBig && out.writableFinished));
    req.on('aborted', () => resolve(false));
    req.on('error', () => resolve(false));
  });
  if (!ok || tooBig || received === 0) {
    await fsp.rm(dir, { recursive: true, force: true });
    return send(res, tooBig ? 413 : 400, { error: tooBig ? 'That file is too big. Export just the audio (MP3 or WAV) and try again.' : 'Upload did not finish.' });
  }

  const job = { id, status: 'queued', stage: 'queued', progress: 0, fileName,
    expiresAt: new Date(Date.now() + RETENTION_HOURS * 3600 * 1000).toISOString() };
  jobs.set(id, job);
  queue.push(id);
  pump();
  send(res, 201, publicJob(job));
}

async function getJob(res, id) {
  const job = jobs.get(id);
  if (job) return send(res, 200, publicJob(job), { 'Cache-Control': 'no-store' });
  // Survives a restart: finished jobs are read back from disk.
  const saved = await fsp.readFile(path.join(jobDir(id), 'result.json'), 'utf8').catch(() => null);
  if (saved) return send(res, 200, JSON.parse(saved), { 'Cache-Control': 'no-store' });
  send(res, 404, { error: 'That demo has expired or never existed.' });
}

// Where the "start your trial" button goes, set per deploy.
const CTA_URL = process.env.CTA_URL || 'https://www.producedbymkc.com/';
const indexHtml = fs.readFileSync(path.join(PUBLIC_DIR, 'index.html'), 'utf8')
  .replaceAll('{{CTA_URL}}', CTA_URL.replace(/"/g, '%22'))
  .replaceAll('{{MAX_HOURS}}', String(Math.round(MAX_SECONDS / 360) / 10));

const UUID = '[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}';
const JOB_RE = new RegExp(`^/api/jobs/(${UUID})$`);
const FILE_RE = new RegExp(`^/files/(${UUID})/(before|after)\\.mp3$`);

const server = http.createServer(async (req, res) => {
  try {
    const url = new URL(req.url, 'http://local');
    const p = url.pathname;
    if (req.method === 'POST' && p === '/api/jobs') return await createJob(req, res);
    if (req.method === 'GET' && p === '/healthz') return send(res, 200, 'ok');
    let m;
    if (req.method === 'GET' && (m = JOB_RE.exec(p))) return await getJob(res, m[1]);
    if (req.method === 'GET' && (m = FILE_RE.exec(p))) return await serveFile(req, res, path.join(jobDir(m[1]), `${m[2]}.mp3`));
    if (req.method === 'GET' && (p === '/' || p === '/index.html')) return send(res, 200, indexHtml, { 'Content-Type': MIME['.html'], 'Cache-Control': 'no-cache' });
    send(res, 404, 'Not found');
  } catch (e) {
    console.error(e);
    if (!res.headersSent) send(res, 500, { error: 'Server error' });
  }
});

// Uploads of a full-length video can take a while on venue Wi-Fi.
server.requestTimeout = 0;
server.headersTimeout = 60_000;
server.listen(PORT, () => {
  console.log(`Livestream Leveler demo on :${PORT} (data ${DATA_DIR})`);
  sweep().catch(() => {});
});
