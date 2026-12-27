<!-- Board + build info, the stale-SPA check (baked SPA version vs the
     board's served build tag from /api/status "spa"), and WS health. -->
<script>
  import { api } from '../lib/api.js';
  import { logStream } from '../lib/ws.js';
  import { sha256File } from '../lib/sha256.js';

  let s = $state(null);
  let open = $state(false);
  let err = $state('');

  // Update (OTA) panel state — NOTE: the variable is never named `state`
  // (Svelte 5 runes rule, see CLAUDE.md §7).
  let fwFile = $state(null);
  let spaFile = $state(null);
  let busy = $state('');                    // '' | 'fw' | 'spa'
  let prog = $state({ fw: { done: 0, total: 0 }, spa: { done: 0, total: 0 } });
  let msg = $state({ ok: false, text: '' });

  const stateCb = () => {};
  stateCb.__open = (o) => { open = o; };
  logStream.subscribe(stateCb);

  const baked = typeof __SPA_VERSION__ !== 'undefined' ? __SPA_VERSION__ : '(dev)';
  const matches = $derived(!!s && !!s.spa && s.spa === baked);

  $effect(() => {
    let alive = true;
    async function load() {
      try { if (alive) { s = await api.status(); err = ''; } }
      catch (e) { if (alive) err = String(e); }
    }
    load();
    const t = setInterval(load, 10000);
    return () => { alive = false; clearInterval(t); };
  });

  function uptime(sec) {
    if (!sec && sec !== 0) return '—';
    const h = Math.floor(sec / 3600), m = Math.floor((sec % 3600) / 60), ss = sec % 60;
    return (h ? h + 'h ' : '') + m + 'm ' + ss + 's';
  }
  function kb(v) {
    return (v || v === 0) ? v + ' KB' : '—';
  }
  const pct = (which) =>
    prog[which].total ? Math.round((prog[which].done * 100) / prog[which].total) : 0;

  // One OTA transfer: hash the image (the board re-checks the same digest),
  // stream it, then wait for the board to reboot back and re-poll status.
  // The board answers BEFORE it reboots (delay(1500) on the firmware side),
  // so a resolved promise = committed; the slot/partition flip shows up in
  // the next /api/ota/status poll.
  async function push(which, file) {
    const label = which === 'fw' ? 'firmware' : 'SPA image';
    if (!file) return;
    const sure = confirm(
      `Update the ${label} (${kb(file.size)})?\n` +
      'The board reboots and is unreachable for a few seconds afterwards.'
    );
    if (!sure) return;

    busy = which;
    prog[which] = { done: 0, total: file.size };
    msg.ok = false;
    msg.text = 'hashing…';
    try {
      const sha = await sha256File(file);
      msg.text = 'uploading…';
      const onProg = (done, total) => {
        prog[which].done = done;
        prog[which].total = total;
      };
      const res = which === 'fw'
        ? await api.otaFirmware(file, sha, onProg)
        : await api.otaSpa(file, sha, onProg);
      msg.ok = true;
      msg.text = `Committed (${res.bytes} bytes) — board rebooting into the new ${label}…`;
      await waitOnline(40);   // ~40 s: WiFi reconnect + engine + httpd
      s = await api.status();  // fresh status: the slot/partition has flipped
    } catch (e) {
      msg.ok = false;
      msg.text = String((e && e.message) || e);
    } finally {
      busy = '';
    }
  }

  async function waitOnline(tries) {
    for (let i = 0; i < tries; i++) {
      await new Promise((r) => setTimeout(r, 1000));
      try { await api.status(); return; } catch { /* still booting */ }
    }
  }
</script>

<div class="panel">
  <h2>Build</h2>
  {#if s}
    <table class="kv">
      <tbody>
      <tr><td>firmware</td><td class="mono">{s.fw}</td></tr>
      <tr><td>SPA on board</td><td class="mono">{s.spa || '—'}</td></tr>
      <tr>
        <td>SPA in this browser</td>
        <td class="mono">{baked}</td>
      </tr>
      <tr>
        <td>build match</td>
        <td>
          {#if matches}<span class="badge ok">match</span>
          {:else}<span class="badge bad">mismatch — reflash the FS ({`pio run -t uploadfs`}) or the app</span>{/if}
        </td>
      </tr>
    </tbody>
    </table>
  {:else}
    <div class="dim">{err || 'loading…'}</div>
  {/if}
</div>

{#if s}
  <div class="panel">
    <h2>Board</h2>
    <table class="kv">
      <tbody>
      <tr><td>board</td><td>{s.board}</td></tr>
      <tr><td>name</td><td class="mono">{s.name}</td></tr>
      <tr><td>IP</td><td class="mono">{s.ip}</td></tr>
      <tr><td>network</td><td>{s.ssid} · {s.rssi} dBm</td></tr>
      <tr><td>lights registered</td><td>{s.lights}</td></tr>
      {#if s.ctrl_id}
        <tr>
          <td>MQTT bridge</td>
          <td>
            {#if s.mqtt}<span class="badge ok">online</span>
            {:else if s.mqtt_enabled}<span class="badge mid">connecting…</span>
            {:else}<span class="badge bad">disabled</span>{/if}
            <span class="mono dim">{s.ctrl_id}</span>
          </td>
        </tr>
      {/if}
      <tr>
        <td>scanning</td>
        <td>{#if s.scanning}<span class="badge mid">active</span>{:else}idle{/if}</td>
      </tr>
      <tr><td>uptime</td><td>{uptime(s.uptime_s)}</td></tr>
      <tr><td>free heap</td><td>{kb(s.free_heap_kb)} <span class="dim">(min-seen {kb(s.min_free_heap_kb)})</span></td></tr>
      <tr><td>largest free block</td><td>{kb(s.largest_free_internal_block_kb)} <span class="dim">(internal)</span></td></tr>
      <tr><td>PSRAM</td><td>{#if s.psram_size_kb}{kb(s.psram_free_kb)} free / {kb(s.psram_size_kb)} total{:else}none{/if}</td></tr>
    </tbody>
    </table>
  </div>

  <div class="panel">
    <h2>Live log link</h2>
    <table class="kv">
      <tbody>
      <tr>
        <td>websocket /ws/log</td>
        <td>
          {#if open}<span class="badge ok">open</span>
          {:else}<span class="badge mid">reconnecting…</span>{/if}
        </td>
      </tr>
      <tr><td>ring buffer</td><td>{logStream.ring.length} lines kept client-side</td></tr>
    </tbody>
    </table>
  </div>
{/if}

<div class="panel">
  <h2>Update (A/B safe)</h2>
  <div class="dim" style="margin-bottom:12px">
    Each upload is SHA-256 verified (here and on the board), lands in the
    <em>inactive</em> slot, then the board reboots into it — a bad firmware
    rolls back automatically, a bad SPA image leaves the old one served.
  </div>

  <h3>Firmware</h3>
  <div class="row">
    <input type="file" accept=".bin"
           on:change={(e) => fwFile = e.target.files[0] || null} />
    <button
      class="primary"
      disabled={!fwFile || !!busy}
      on:click={() => push('fw', fwFile)}>
      {busy === 'fw' ? 'updating…' : 'Update'}
    </button>
    {#if fwFile}<span class="dim mono">{kb(fwFile.size)}</span>{/if}
  </div>
  {#if busy === 'fw'}
    <div class="bar"><div style="width:{pct('fw')}%"></div></div>
    <div class="dim">{pct('fw')}% — {kb(prog.fw.done)} of {kb(prog.fw.total)}</div>
  {/if}
  <div class="dim" style="margin-top:4px">
    file: the app image <span class="mono">.pio/build/…/firmware.bin</span>
    <span class="dim">(not firmware.factory.bin)</span>
  </div>

  <h3>SPA (web UI)</h3>
  <div class="row">
    <input type="file" accept=".bin"
           on:change={(e) => spaFile = e.target.files[0] || null} />
    <button
      class="primary"
      disabled={!spaFile || !!busy}
      on:click={() => push('spa', spaFile)}>
      {busy === 'spa' ? 'updating…' : 'Update'}
    </button>
    {#if spaFile}<span class="dim mono">{kb(spaFile.size)}</span>{/if}
  </div>
  {#if busy === 'spa'}
    <div class="bar"><div style="width:{pct('spa')}%"></div></div>
    <div class="dim">{pct('spa')}% — {kb(prog.spa.done)} of {kb(prog.spa.total)}</div>
  {/if}
  <div class="dim" style="margin-top:4px">
    file: the LittleFS image <span class="mono">littlefs.bin</span>
    (the <span class="mono">pio run -t buildfs</span> artifact)
  </div>

  {#if msg.text}
    <div class="note {msg.ok ? 'ok' : 'err'}">{msg.text}</div>
  {/if}
</div>

<div class="panel">
  <h2>Verification</h2>
  <div class="dim">
    from the host: <span class="mono">curl http://brmesh/api/status</span> — the
    "spa" field is the build tag this page compares against. DevTools shows the
    running tag in <span class="mono">&lt;meta name="spa-version"&gt;</span>.
  </div>
</div>
