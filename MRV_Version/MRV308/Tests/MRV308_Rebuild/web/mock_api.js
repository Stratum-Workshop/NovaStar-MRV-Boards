/* MRV308_Rebuild - DEVELOPMENT ONLY mock of the board API, for previewing web/index.html
 * without hardware (host/preview_web.ps1 injects it). Never packed into PART_WEB.
 * Shapes follow fw/telemetry.c and fw/jobs.c; values are synthetic. __META__ is replaced
 * with fw/api_meta.json by the preview script. */
(function () {
  'use strict';
  const META = __META__;
  const T0 = performance.now(), BOOT_US = 3 * 3600e6 + 125e6, UTC0 = Date.UTC(2026, 11, 3, 9, 0, 0) * 1000;
  const us = () => Math.round(BOOT_US + (performance.now() - T0) * 1000);
  let snapUs = us(), nextId = 3;
  const ctr = {rx_frames: 1234567, rx_bytes: 987654321, rx_fcs: 0, rx_err: 0, rx_fifo_drop: 0, tx_frames: 234567, tx_bytes: 45678901,
    arp_fail: 0, ip_bad_hdr: 0, ip_bad_csum: 0, udp_rx: 4321, udp_noport: 12, tcp_rx: 345678, tcp_bad: 0, tcp_noslot: 0, tcp_ooo: 3,
    tcp_tx: 123456, tcp_rst: 4, tcp_retx: 17, tcp_busy503: 2, tcp_busy_drop: 0, tcp_accept: 321, slow_busy_cyc: 123456789, spi: 45678, ip_other: 0};
  let job = {id: 2, kind: 'iperf3-client', state: 'running', peer: '192.168.1.10', dir: 'peer->board', proto: 'tcp', init: 0,
             startUs: us() - 3e6, time_s: 15, ivl: [], reason: 0};
  const journal = [];
  for (let i = 1; i <= 23; i++) {
    const kind = [1, 2, 3][i % 3], res = i === 12 ? 3 : i % 7 === 0 ? 1 : i % 11 === 0 ? 2 : 0, udp = kind !== 1 && i % 2 === 0;
    const dur = kind === 1 ? 9.1e6 : res === 3 ? 30.0e6 : 10.02e6, bytes = kind === 1 ? 0 : Math.round(1.16e9 * (0.9 + (i % 5) / 50)) * (res === 3 ? 3 : 1);
    journal.push([0, i, 1 + (i > 12), kind, res, res === 1 ? 1 : res === 2 ? -1 : res === 3 ? -2 : 0, i % 4 ? 0 : 123456789, '192.168.1.' + (10 + i % 3),
      kind === 1 ? 1 : udp ? 17 : 6, i % 2, i < 4 ? null : UTC0 - (30 - i) * 3600e6, i < 4 ? 0 : (i === 9 ? 2 : 1), dur, kind === 1 ? 0 : 10,
      kind === 1 ? 56 : udp ? 1400 : 131072, udp ? 900e6 : 0, bytes, kind === 1 ? 10 : 812345, kind === 1 ? (res ? 10 : 0) : udp ? 37 : 0, udp ? 2 : 0,
      udp ? 3276800 : 0, udp ? 0 : 41, kind === 1 ? 210 : 0, kind === 1 ? 260 : 0, kind === 1 ? 480 : 0, kind === 1 ? 0 : res === 3 ? 30 : i === 23 ? 75 : 10]);
  }
  let seq = 0; for (const r of journal) { seq += 1 + (r[1] % 5 === 0); r[0] = seq; }   /* gaps: boot records */
  const nextSeq = seq + 1;

  function tickState() {
    const now = us();
    if (now - snapUs >= 1e6) {                         /* the board snapshots once per second */
      const dt = (now - snapUs) / 1e6; snapUs = now;
      const rate = job.state === 'running' && job.kind !== 'ping' ? 941e6 : 0.3e6;
      ctr.rx_frames += Math.round(rate / 8 / 1538 * dt); ctr.rx_bytes += Math.round(rate / 8 * dt);
      ctr.tx_frames += Math.round(rate / 8 / 1538 * dt / 4); ctr.tx_bytes += Math.round(rate / 8 * dt / 30);
      if (job.state === 'running') {
        const el = (now - job.startUs) / 1e6;
        if (job.kind === 'ping') { job.sent = Math.min(job.count, Math.floor(el) + 1); job.recv = job.sent; if (job.sent >= job.count && el > job.count) finish('done', 0); }
        else { while (job.ivl.length < Math.floor(el) && job.ivl.length < 40) job.ivl.push(Math.round(117.6e6 * (0.97 + Math.random() * 0.04))); if (el >= job.time_s) finish('done', 0); }
      }
    }
  }
  function finish(state, reason) { job.state = state; job.reason = reason; job.endUs = us(); }
  function renderJob() {
    const j = {id: job.id, kind: job.kind, state: job.state};
    if (job.kind === 'none') return j;
    Object.assign(j, {peer: job.peer, dir: job.dir, proto: job.proto, init: job.init,
      elapsed_ms: Math.round(((job.endUs || snapUs) - job.startUs) / 1000), bytes: job.ivl.reduce((a, b) => a + b, 0)});
    if (job.kind === 'ping') Object.assign(j, {count: job.count, sent: job.sent || 0, recv: job.recv || 0, rtt_min_us: job.recv ? 180 : null, rtt_max_us: job.recv ? 420 : null});
    else {
      j.time_s = job.time_s;
      if (job.ivl.length) { j.ivl_n = job.ivl.length; j.ivl_b = job.ivl[job.ivl.length - 1]; }
      if (job.state !== 'running' && job.state !== 'starting') Object.assign(j, {lost: 0, pk: 812345, jit_q16: 0, retx: 41});
    }
    j.reason = job.reason;
    return j;
  }
  const adc = (v, raw, q, cal) => [v, raw, q, cal];
  function apiS() {
    tickState();
    return {t: snapUs, now: us() + 1500, disc: 0,
      time: {state: 'synced', server: '192.168.1.1', stratum: 2, tz_min: 180, cnt: [57, 3, 1, 7], utc_us: UTC0 + snapUs, unc_us: 1800, age_s: 412, delay_us: 640, step_us: -230},
      ip: '192.168.1.57', src: 'dhcp', link: {q: 'ok', up: 1, mbps: 1000, fdx: 1},
      rate: {rx: job.state === 'running' && job.kind !== 'ping' ? 956123456 : 312000, tx: job.state === 'running' ? 31234567 : 48000, q: 'ok'},
      fpga: {clk: [1, 0, 1, 0], busy: 3.4, q: 'ok'}, mcu: {busy: 17, stack: 1712},
      sens: {t: snapUs - 4000, vdda: adc(3.297, 1490, 'est', 'vref-nominal'), pa2: adc(1.873, 2326, 'est', 'vref-nominal'),
        vin: adc(4.912, 2326, 'ok', 'pa2-div'), pb0: adc(0.412, 512, 'est', 'vref-nominal'), rt1_node: adc(null, null, 'fault', 'vref-nominal'),
        tmcu: adc(38.21, 1712, 'uncal', 'typical-formula')},
      job: renderJob()};
  }
  const apiId = () => ({name: 'MRV308_Rebuild', mac: '02:5a:3c:11:9e:07',
    fpga: {build: '0x6d2c19a4', build_unix: 1796288400, features: '0x0000003c', le: 9874, ebr: 31, pll: 1, reset_epoch: 3, img: 'diag'},
    mcu: {fw: '0.1-dev', clk_hz: 48000000, reset: 'power-on', boot: 41},
    net: {ip: '192.168.1.57', mask: '255.255.255.0', gw: '192.168.1.1', src: 'dhcp', hostname: 'MRV308_Rebuild',
      dhcp: {state: 3, server: '192.168.1.1', lease: 86400, left: 80123, dns: '192.168.1.1', ntp: '192.168.1.1'}, ntp_cfg: null, phy_addr: 2, phy_raw: 0x382c},
    cal: {version: 2, flags: 2, saved_utc_s: 1796284800, pa2_points: 3, pa2_resid_mv: 6, note: 'UT61E SN1234'},
    pico: {q: 'ok', ver: 'writer-1.1', clk_hz: 125000000, usb: 1, act: 4711, ram_free: 180224, age_ms: 1500, lines: [212, 0]},
    mem: {jedec: 'c84016', flash_bytes: 4194304, flash_q: 'ok', rec: [3, 3, 1], slots: [[3, 182203], [0, 0]], active: 0,
      web: 'ok', web_len: 21480, journal: [37, 0, 12, 0], err: [0, 0, 0, 0]}});
  const cols = META.journal_cols;
  function rec(r) {
    const o = {}; cols.forEach((c, i) => o[c] = r[i]);
    return {seq: o.seq, id: o.id, boot: o.boot, fpga_build: '0x6d2c19a4', mcu_build: '0x00000100', kind: META.kinds[o.kind], result: META.results[o.result],
      reason: o.reason, initiator: o.initiator, local: '192.168.1.57', local_port: 5201, peer: o.peer, peer_port: 5201, proto: o.proto, board_sends: o.board_sends,
      start_utc_us: o.start_utc_us, end_utc_us: o.start_utc_us === null ? null : o.start_utc_us + o.dur_us, utc_valid: o.utc_valid,
      start_mono_us: 1e9, end_mono_us: 1e9 + o.dur_us, time_s: o.time_s, len: o.len, bitrate: o.bitrate, bytes: o.bytes, packets: o.packets, lost: o.lost,
      ooo: o.ooo, jit_q16: o.jit_q16, retx: o.retx, ping_sent: o.kind === 1 ? 10 : 0, ping_recv: o.kind === 1 ? 10 - o.lost : 0,
      rtt_us: [o.rtt_min_us, o.rtt_mean_us, o.rtt_max_us], link_speed: o.result === 3 ? null : 2, duplex: o.result === 3 ? null : 1,
      ctr_before: [100, 200, 0, 0, 3, 0], ctr_after: o.result === 3 ? null : [900100, 30200, 0, 0, 44, 0],
      nsamples: o.nsamples, peer_version: o.kind === 1 ? '' : 'iperf 3.16'};
  }
  const J = (o, status) => new Response(JSON.stringify(o), {status: status || 200, headers: {'Content-Type': 'application/json'}});
  const q = (url, k) => { const m = url.match(new RegExp('[?&]' + k + '=(\\d+)')); return m ? Number(m[1]) : 0; };
  window.fetch = async function (url, opt) {
    await new Promise(r => setTimeout(r, 15 + Math.random() * 25));
    const path = url.split('?')[0], post = opt && opt.method === 'POST';
    if (post && path === '/api/job') {
      tickState();
      const b = JSON.parse(opt.body || '{}');
      if (job.state === 'running' || job.state === 'starting') return J({busy: true, job: renderJob()}, 409);
      job = {id: nextId++, kind: b.kind === 'ping' ? 'ping' : 'iperf3-client', state: 'running', peer: b.target || b.peer,
             dir: b.kind === 'ping' || !b.reverse ? 'board->peer' : 'peer->board', proto: b.kind === 'ping' ? 'icmp' : b.proto,
             init: 7, startUs: us(), time_s: b.duration_s || 10, count: b.count, ivl: [], reason: 0};
      return J({ok: true, job: renderJob()});
    }
    if (post && path === '/api/job/stop') { if (job.state === 'running') finish('cancelled', job.kind === 'ping' ? -1 : 10); return J({ok: true}); }
    if (path === '/api/meta') return J(META);
    if (path === '/api/s') return J(apiS());
    if (path === '/api/id') return J(apiId());
    if (path === '/api/ctr') { tickState(); return J(Object.assign({t: snapUs, disc: 0, byte_basis: 'dst MAC through FCS; no preamble/SFD/IFG'}, ctr)); }
    if (path === '/api/journal/info') return J({summary_slots: 1152, summary_retained_min: 1120, summary_retained_max: 1135, summary_basis: 'records, including one BOOT record per power-up', detail_records: 384, detail_jobs_min: 88, detail_basis: '30 s throughput jobs; checkpoint at start and every 10 s',
      policy: 'oldest overwritten first; detail ring separate so it never evicts summaries', valid_records: journal.length + 6, crc_errors_at_mount: 0,
      next_seq: nextSeq, max_tail_loss: 'the last <= 10 s of a running job: it is checkpointed at start and every 10 s, and rebuilt as interrupted at the next boot'});
    if (path === '/api/journal') {
      const before = q(url, 'before') || nextSeq, n = Math.min(6, q(url, 'n') || 6);
      const items = journal.filter(r => r[0] < before).sort((a, b) => b[0] - a[0]).slice(0, n);
      return J({items, next: items.length ? items[items.length - 1][0] : 1});
    }
    if (path === '/api/journal/rec' || path === '/api/journal/ivl') {
      const r = journal.find(x => x[0] === q(url, 'seq'));
      if (!r) return J({error: 'no such job summary'}, 404);
      if (path === '/api/journal/rec') return J(rec(r));
      const n = r[cols.indexOf('nsamples')], s = [], from = q(url, 'from'), end = Math.min(n, from + 40);
      for (let i = from + 1; i <= end; i++) s.push([i, Math.round(r[cols.indexOf('bytes')] / n * (0.96 + 0.08 * Math.random()))]);
      return J({seq: r[0], id: r[1], n, from, s, next: end < n ? end : null, complete: r[1] !== 5});
    }
    return J({error: 'not found'}, 404);
  };
})();
