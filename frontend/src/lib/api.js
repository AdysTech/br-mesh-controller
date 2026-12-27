// Tiny typed wrapper over the board's REST API (BRIDGE_PLAN.md §6).
//
// esp_http_server has no path params, so per-light ops use ?n=<number>.
// Masked-credential convention (GET/POST /api/config): the board returns
// "****" for a stored secret; send "****" back to leave it unchanged, "" to
// clear it.

async function j(url, opts = {}) {
  const r = await fetch(url, { cache: 'no-store', ...opts });
  let body = null;
  try { body = await r.json(); } catch { /* empty body (e.g. on reboot) */ }
  if (!r.ok) throw new Error((body && body.error) || `${r.status} ${r.statusText}`);
  return body;
}

const json = (o) => ({
  method: 'POST',
  headers: { 'content-type': 'application/json' },
  body: JSON.stringify(o),
});

export const api = {
  status: () => j('/api/status'),
  lights: () => j('/api/lights'),

  scan: () => j('/api/scan', json({})),
  scanStop: () => j('/api/scan/stop'),
  raw: (sec, mode = 'active') => j('/api/raw', json({ sec, mode })),

  light: (n, op) => j(`/api/light?n=${n}`, json(op)),
  rename: (n, name) =>
    j(`/api/light?n=${n}`, {
      method: 'PATCH',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ name }),
    }),
  del: (n) => j(`/api/light?n=${n}`, { method: 'DELETE' }),

  // Groups (Phase 2): one FastCon frame to a gid drives every member at once.
  // Same ?g=<gid> query convention as per-light ?n=<number>.
  groups: () => j('/api/groups'),
  createGroup: (name) => j('/api/groups', json({ name })),
  group: (gid, op) => j(`/api/group?g=${gid}`, json(op)),
  renameGroup: (gid, name) =>
    j(`/api/group?g=${gid}`, {
      method: 'PATCH',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ name }),
    }),
  delGroup: (gid) => j(`/api/group?g=${gid}`, { method: 'DELETE' }),
  // Assign a light to a gid (g=0 unassigns). Query params only — no body.
  assignGroup: (gid, n) => j(`/api/group/assign?g=${gid}&n=${n}`, { method: 'POST' }),

  config: () => j('/api/config'),
  saveConfig: (cfg) => j('/api/config', json(cfg)),
  provision: () => j('/api/provision', { method: 'POST' }),
  factoryReset: () => j('/api/factory-reset', { method: 'POST' }),

  // Portable backup/restore: the board's full state (settings + raw mesh key +
  // light list) as a flat JSON snapshot. backup() GETs it (for download/e2e);
  // restore() POSTs a snapshot back (the board reboots to apply it).
  backup: () => j('/api/backup'),
  restore: (snapshot) => j('/api/restore', json(snapshot)),

  // OTA (Phase 4, A/B safe): the board streams the body into the INACTIVE
  // slot, verifies the optional x-ota-sha256 digest, commits, and reboots.
  // fetch() has no upload-progress callback, so these go through XHR.
  otaStatus: () => j('/api/ota/status'),
  otaFirmware: (file, sha256, onProgress) =>
    upload('/api/ota/firmware', file, sha256, onProgress),
  otaSpa: (file, sha256, onProgress) =>
    upload('/api/ota/spa', file, sha256, onProgress),
};

// Binary upload (file -> board). onProgress(done, total) fires per
// readystatechange; the board answers 200/4xx JSON like every other route,
// so the error contract matches j() (throws with body.error).
function upload(url, file, sha256, onProgress) {
  return new Promise((resolve, reject) => {
    const x = new XMLHttpRequest();
    x.open('POST', url);
    if (sha256) x.setRequestHeader('x-ota-sha256', sha256);
    if (onProgress)
      x.upload.onprogress = (e) => {
        if (e.lengthComputable) onProgress(e.loaded, e.total);
      };
    x.onload = () => {
      let body = null;
      try { body = JSON.parse(x.responseText); } catch { /* empty body (reboot) */ }
      if (x.status >= 200 && x.status < 300) resolve(body);
      else reject(new Error((body && body.error) || `${x.status} ${x.statusText}`));
    };
    x.onerror = () => reject(new Error('network error during upload'));
    x.send(file);
  });
}
