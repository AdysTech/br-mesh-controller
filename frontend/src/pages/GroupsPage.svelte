<!-- Phase 2 — group-level control. One FastCon frame to a gid drives EVERY
     member bulb at the same instant (verified on-air: simultaneous, not
     sequential, and the group's state overrides each bulb's own mode). A bulb
     holds ONE gid at a time, so "membership" = assign a light to a gid; a
     group's state is the last frame broadcast to that gid (restored on
     refresh). The card reuses the .light anatomy for consistent styling.
     (No variable may be named `state` — Svelte 5 runes.) -->
<script>
  import { api } from '../lib/api.js';
  import ColorPicker from '../lib/ColorPicker.svelte';

  let groups = $state([]); // [{gid,name,on,brightness,rgb,ct,mode,members}]
  let lights = $state([]);
  let local = $state({}); // gid -> {on, brightness, rgb, ct, mode}
  let err = $state('');
  let note = $state('');
  let renaming = $state(0); // gid being renamed, 0 = none
  let renameText = $state('');
  let newGroup = $state('');

  // Addressable lights (n≥1, de-duped by mac) — the only ones assignable. Same
  // filter as the Lights page.
  const controllable = $derived(
    (() => {
      const seen = new Set();
      return lights.filter((l) => {
        if (!l.n || seen.has(l.mac)) return false;
        seen.add(l.mac);
        return true;
      });
    })()
  );

  // A bulb's current gid is DERIVED from the groups' member lists — the
  // per-light API does not expose gid. n -> gid, default 1 (the default group).
  const lightGid = $derived(
    (() => {
      const m = {};
      for (const g of groups) for (const n of g.members) m[n] = g.gid;
      return m;
    })()
  );

  // A group frame is one broadcast every member hears, so the shared kelvin
  // range is the INTERSECTION of the members' ranges (board default if empty).
  const kelvin = $derived(
    (() => {
      if (!controllable.length) return { min: 2700, max: 6000 };
      let min = Math.max(...controllable.map((l) => l.min_kelvin ?? 2700));
      let max = Math.min(...controllable.map((l) => l.max_kelvin ?? 6000));
      if (min > max) { min = 2700; max = 6000; }
      return { min, max };
    })()
  );

  // Every group gets a card (header + rename + delete) so an EMPTY one — e.g. a
  // freshly-created group — stays reachable to rename or delete, not just via the
  // Membership dropdown. The control body (toggle/bright/color) renders only when
  // a group has ≥1 member (an empty group has nothing to drive). `withMembers` now
  // backs the summary banner only. (Name avoids the `state` rune trap.)
  const withMembers = $derived(groups.filter((g) => (g.members || []).length > 0));

  // Seed one group card's optimistic copy from the server's believed state.
  // colorMode: 0 = white, 1 = rgb, 2 = ct (a NUMBER here, not a string).
  function seed(g) {
    return {
      on: !!g.on,
      brightness: g.brightness ?? 127,
      rgb: Array.isArray(g.rgb) ? g.rgb.slice() : [255, 255, 255],
      ct: g.ct ?? 4000,
      mode: g.mode === 2 ? 'ct' : 'rgb',
    };
  }
  // Read-only template accessor (Svelte 5: no $state mutation during render).
  function stg(g) {
    return local[g.gid] || seed(g);
  }

  async function load() {
    try {
      const [g, l] = await Promise.all([api.groups(), api.lights()]);
      groups = g;
      lights = l;
      for (const gr of groups) if (!local[gr.gid]) local[gr.gid] = seed(gr);
      err = '';
    } catch (e) { err = String(e); }
  }

  // ── control — each op is exactly ONE group frame on air ────────────────
  async function toggle(g, on) {
    const s = stg(g); const prev = s.on;
    s.on = on;
    err = note = '';
    try { await api.group(g.gid, { on }); }
    catch (e) { s.on = prev; err = String(e); }
  }
  async function setBrightness(g, v) {
    stg(g).brightness = v;
    err = note = '';
    try { await api.group(g.gid, { brightness: v }); }
    catch (e) { err = String(e); }
  }
  async function setColor(g, rgb) {
    stg(g).rgb = rgb; stg(g).mode = 'rgb';
    err = note = '';
    try { await api.group(g.gid, { rgb }); }
    catch (e) { err = String(e); }
  }
  async function setCt(g, ct) {
    stg(g).ct = ct; stg(g).mode = 'ct';
    err = note = '';
    try { await api.group(g.gid, { ct }); }
    catch (e) { err = String(e); }
  }

  // ── membership — one gid per light ─────────────────────────────────────
  async function assign(l, gid) {
    err = note = '';
    try {
      await api.assignGroup(gid, l.n);
      note = gid ? `#${l.n} → “${groups.find((x) => x.gid === gid)?.name ?? gid}”`
                 : `#${l.n} → default group`;
      load();
    } catch (e) { err = String(e); }
  }

  // ── create / rename / delete ───────────────────────────────────────────
  async function create() {
    const name = newGroup.trim();
    if (!name) return;
    err = note = '';
    try {
      await api.createGroup(name);
      newGroup = '';
      note = `created group “${name}”`;
      load();
    } catch (e) { err = String(e); }
  }
  function beginRename(g) { renaming = g.gid; renameText = g.name; }
  async function commitRename(g) {
    const name = renameText.trim();
    renaming = 0;
    if (!name || name === g.name) return;
    err = '';
    try { await api.renameGroup(g.gid, name); note = `renamed to “${name}”`; load(); }
    catch (e) { err = String(e); }
  }
  async function del(g) {
    const n = (g.members || []).length;
    const msg = n
      ? `Delete group #{g.gid} “${g.name}”?\n${n} light(s) will return to the default group.`
      : `Delete group #{g.gid} “${g.name}”? (it has no lights)`;
    if (!confirm(msg)) return;
    err = note = '';
    try { await api.delGroup(g.gid); delete local[g.gid]; load(); }
    catch (e) { err = String(e); }
  }

  $effect(() => { load(); });
</script>

<div class="panel">
  <h2>Group control</h2>
  <div class="note info" style="margin-top:0">
    One broadcast frame to a group drives <b>every member at the same instant</b>,
    and the group's state overrides each bulb's own mode. A bulb sits in exactly
    one group.
  </div>

  <div class="row" style="margin-top:12px">
    <input placeholder="new group name" value={newGroup}
           oninput={(e) => (newGroup = e.target.value)}
           onkeyup={(e) => e.key === 'Enter' && create()} style="flex:1" />
    <button class="primary" onclick={create}>Add group</button>
  </div>

  {#if groups.length === 0 && !err}
    <div class="note info">No groups yet — add one above, then assign lights below.</div>
  {:else if withMembers.length === 0 && !err}
    <div class="note info">Groups exist but none have lights yet — assign members below.</div>
  {/if}

  {#each groups as g (g.gid)}
    {@const s = stg(g)}
    {@const hasMembers = (g.members || []).length > 0}
    <div class="light" style="margin-top:12px" class:empty={!hasMembers}>
      <div class="head">
        {#if renaming === g.gid}
          <span class="name">
            <input value={renameText}
                   oninput={(e) => (renameText = e.target.value)}
                   onkeyup={(e) => e.key === 'Enter' && commitRename(g)}
                   onblur={() => commitRename(g)} autofocus />
            <button class="tiny" onclick={() => (renaming = 0)}>cancel</button>
          </span>
        {:else}
          <span class="name">{g.name}</span>
        {/if}
        {#if hasMembers}
          <button class="switch" class:on={s.on} role="switch" aria-checked={s.on}
                  title={s.on ? 'turn off' : 'turn on'}
                  onclick={() => toggle(g, !s.on)}></button>
        {/if}
        <span class="meta" style="margin-left:auto">
          #{g.gid} · {(g.members || []).length} light(s){hasMembers ? '' : ' · empty'}
        </span>
        <button class="tiny" onclick={() => beginRename(g)}>rename</button>
        <button class="tiny danger" onclick={() => del(g)}>delete</button>
      </div>

      {#if hasMembers}
        <div class="slider-row">
          <span class="dim">bright</span>
          <input type="range" min="0" max="127"
                 onchange={(e) => setBrightness(g, +e.target.value)}
                 bind:value={s.brightness} />
          <span class="val">{s.brightness}</span>
        </div>

        <div class="color-row">
          <span class="dim">color</span>
          <ColorPicker rgb={s.rgb} ct={s.ct}
                       minKelvin={kelvin.min} maxKelvin={kelvin.max}
                       mode={s.mode === 'ct' ? 'ct' : 'rgb'}
                       on:color={(e) => setColor(g, e.detail.rgb)}
                       on:ct={(e) => setCt(g, e.detail.ct)} />
        </div>
      {:else}
        <div class="note info" style="margin-top:10px">
          No lights in this group yet — assign one below, or delete it.
        </div>
      {/if}
    </div>
  {/each}
</div>

<div class="panel">
  <h2>Membership</h2>
  {#if controllable.length === 0}
    <div class="note info">No lights registered yet — add one on the Lights page first.</div>
  {:else}
    {#each controllable as l (l.mac + ':' + l.n)}
      {@const cur = lightGid[l.n] ?? 1}
      <div class="row" style="margin-bottom:6px">
        <span class="dim" style="min-width:12ch">#{l.n} · {l.name}</span>
        <select value={cur} onchange={(e) => assign(l, +e.target.value)}>          
          {#each groups as g (g.gid)}
            <option value={g.gid}>{g.name}</option>
          {/each}
        </select>
      </div>
    {/each}
  {/if}
</div>

{#if note}<div class="note ok">{note}</div>{/if}
{#if err}<div class="note err">{err}</div>{/if}
