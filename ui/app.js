const TOKEN = window.__STUDIO_TOKEN__ || "";

function esc(str) {
  return String(str ?? "")
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;")
    .replace(/'/g, "&#39;");
}

async function api(method, path, body = null) {
  const opts = {
    method,
    headers: { "X-Studio-Token": TOKEN }
  };
  if (body !== null) {
    opts.headers["Content-Type"] = "application/json";
    opts.body = JSON.stringify(body);
  }
  const res = await fetch(path, opts);
  const data = await res.json();
  if (!res.ok || data.ok === false) {
    throw new Error(data.error || `HTTP ${res.status}`);
  }
  return data;
}

function showToast(msg, isError = false) {
  const el = document.getElementById("toastBanner");
  el.textContent = msg;
  el.style.borderColor = isError ? "var(--err)" : "var(--accent)";
  el.classList.remove("hidden");
  clearTimeout(window.__toastTimer);
  window.__toastTimer = setTimeout(() => el.classList.add("hidden"), 4200);
}

function fmtMs(ms) {
  const total = Math.max(0, Math.floor(ms / 1000));
  const m = Math.floor(total / 60);
  const s = total % 60;
  return `${m}:${String(s).padStart(2, "0")}`;
}

function updateLiveClock() {
  const now = new Date();
  const tEl = document.getElementById("liveClockTime");
  const dEl = document.getElementById("liveClockDate");
  if (tEl) tEl.textContent = now.toTimeString().slice(0, 8);
  if (dEl) {
    dEl.textContent = now.toLocaleDateString(undefined, {
      weekday: "short",
      day: "2-digit",
      month: "short",
      year: "numeric"
    });
  }
}
updateLiveClock();
setInterval(updateLiveClock, 1000);

// Navigation
const TITLES = {
  "now-playing": ["Now Playing", "Single authoritative transport clock, Bluetooth sync & live lyrics"],
  "routing": ["Audio Routing", "Automatic Bluetooth discovery, multi-speaker ASRC drift & natural DSP bypass"],
  "desktop-lyrics": ["Desktop Lyrics", "Windows WorkerW wallpaper overlay, SMTC & LRCLIB search"],
  "karaoke": ["Karaoke Studio", "Centre-vocal reduction, live pitch monitor & WAV recorder"],
  "library": ["Music Library", "Local audio tracks, party queue & curated online catalog"],
  "copilot": ["Audio Copilot", "Diagnostic-backed explanations & safe user-confirmed repairs"],
  "diagnostics": ["Diagnostics & Settings", "Hardware clock drift, underruns & UI themes"]
};

function activateTab(tab) {
  if (!TITLES[tab]) return;
  document.querySelectorAll(".nav-btn").forEach(b => b.classList.toggle("active", b.dataset.tab === tab));
  document.querySelectorAll(".tab-panel").forEach(p => p.classList.toggle("active", p.id === `tab-${tab}`));
  document.getElementById("pageTitle").textContent = TITLES[tab][0];
  document.getElementById("pageSub").textContent = TITLES[tab][1];
}

document.querySelectorAll(".nav-btn").forEach(btn => {
  btn.addEventListener("click", () => activateTab(btn.dataset.tab));
});
document.querySelectorAll("[data-jump-tab]").forEach(btn => {
  btn.addEventListener("click", () => activateTab(btn.dataset.jumpTab));
});

let lastState = null;
let lastDevices = [];
let lastEndpointSignature = "";

function drawBars(canvasId, bins, barCountOverride = 0) {
  const cv = document.getElementById(canvasId);
  if (!cv) return;
  const ctx = cv.getContext("2d");
  const w = cv.width, h = cv.height;
  ctx.clearRect(0, 0, w, h);
  if (!bins || !bins.length) return;

  const count = barCountOverride || bins.length;
  const bw = w / count;
  const grad = ctx.createLinearGradient(0, h, 0, 0);
  grad.addColorStop(0, "#38bdf8");
  grad.addColorStop(0.55, "#818cf8");
  grad.addColorStop(1, "#e879f9");
  ctx.fillStyle = grad;

  for (let i = 0; i < count; i++) {
    const srcIdx = Math.min(bins.length - 1, Math.floor((i * bins.length) / count));
    const val = Math.min(1, Math.max(0.05, bins[srcIdx] * 2.5));
    const bh = val * (h - 6);
    ctx.fillRect(i * bw + 2, h - bh, Math.max(3, bw - 4), bh);
  }
}

function updateCalibrationSelectors(endpoints, devices) {
  const targetSel = document.getElementById("calTargetSelect");
  const micSel = document.getElementById("calMicSelect");
  if (targetSel) {
    const prev = targetSel.value;
    targetSel.textContent = "";
    (endpoints || []).forEach(ep => {
      const opt = document.createElement("option");
      opt.value = ep.id;
      opt.textContent = ep.name || ep.id;
      targetSel.appendChild(opt);
    });
    if (prev && Array.from(targetSel.options).some(o => o.value === prev)) targetSel.value = prev;
  }
  if (micSel) {
    const prevMic = micSel.value;
    micSel.textContent = "";
    const defOpt = document.createElement("option");
    defOpt.value = "";
    defOpt.textContent = "Default Windows Microphone";
    micSel.appendChild(defOpt);
    (devices || []).filter(d => d.is_capture && d.is_active !== false).forEach(m => {
      const opt = document.createElement("option");
      opt.value = m.id;
      opt.textContent = m.name || m.id;
      micSel.appendChild(opt);
    });
    if (prevMic && Array.from(micSel.options).some(o => o.value === prevMic)) micSel.value = prevMic;
  }
}

function renderCalibrationStatus(cal) {
  const txt = document.getElementById("calStatusText");
  const applyBtn = document.getElementById("calApplyBtn");
  const cancelBtn = document.getElementById("calCancelBtn");
  if (!txt || !cal) return;
  if (cal.state === "capturing") {
    txt.textContent = `Capturing acoustic chirp on microphone...`;
  } else if (cal.state === "measured" && cal.valid) {
    txt.textContent = `Measured: ${cal.delay_ms.toFixed(1)} ms (corr ${cal.peak_correlation.toFixed(2)}) — ready to apply`;
  } else if (cal.state === "failed") {
    txt.textContent = `Calibration failed: ${cal.message || "Signal not detected on microphone"}`;
  } else if (cal.state === "cancelled") {
    txt.textContent = `Calibration cancelled.`;
  } else {
    txt.textContent = cal.message || "Calibration: idle (requires active microphone near speaker)";
  }
  if (applyBtn) applyBtn.disabled = !(cal.state === "measured" && cal.valid);
  if (cancelBtn) cancelBtn.disabled = (cal.state !== "capturing");
}

function renderRailDevices(endpoints, devices) {
  const list = document.getElementById("railDevicesList");
  const btBanner = document.getElementById("discoveredBtBanner");

  // Merge runtime endpoints with discovered Bluetooth/system descriptors
  const merged = new Map();
  (devices || []).forEach(d => {
    if (d.is_capture) return;
    merged.set(d.id, {
      id: d.id,
      name: d.name,
      is_bluetooth: !!d.is_bluetooth,
      is_hands_free: !!d.is_hands_free,
      is_connected: d.is_active !== false,
      is_primary: !!d.is_default,
      enabled: false,
      state: d.is_active ? "standby" : "disconnected",
      sample_rate: d.sample_rate || 48000,
      connection_type: d.connection_type || (d.is_bluetooth ? "Bluetooth A2DP" : "Wired / System"),
      applied_delay_ms: 0
    });
  });
  (endpoints || []).forEach(ep => {
    const prev = merged.get(ep.id) || {};
    merged.set(ep.id, {
      ...prev,
      ...ep,
      connection_type: prev.connection_type || (ep.is_bluetooth ? (ep.is_hands_free ? "Bluetooth Hands-Free" : "Bluetooth A2DP") : "Wired / System")
    });
  });

  const rows = Array.from(merged.values());
  const btRows = rows.filter(r => r.is_bluetooth);
  const btConnected = btRows.filter(r => r.is_connected !== false);

  const navBtEl = document.getElementById("navBtCount");
  if (navBtEl) navBtEl.textContent = `${btConnected.length} BT`;

  const diagBtEl = document.getElementById("railDiagBtCount");
  if (diagBtEl) diagBtEl.textContent = `${btConnected.length} active / ${btRows.length} paired`;

  if (btBanner) {
    if (!btRows.length) {
      btBanner.innerHTML = `<span><strong>Bluetooth Auto-Discovery:</strong> No Bluetooth audio devices currently detected. Pair or turn on a Bluetooth speaker and click <em>Scan Bluetooth &amp; Audio Devices</em>.</span>`;
    } else {
      const names = btRows.map(b =>
        `<span class="badge ${b.is_connected !== false ? "badge-glow" : "badge-warn"}">${esc(b.name)} (${b.is_connected !== false ? (b.is_hands_free ? "Hands-Free" : "Connected") : "Paired / Offline"})</span>`
      ).join(" ");
      btBanner.innerHTML = `<div><strong>Bluetooth Devices Detected (${btConnected.length} connected):</strong></div><div class="btn-row">${names}</div>`;
    }
  }

  if (!list) return;
  if (!rows.length) {
    list.innerHTML = `<div class="hint">No audio outputs detected yet. Click Scan Bluetooth to probe WASAPI endpoints.</div>`;
    return;
  }

  list.innerHTML = "";
  rows.forEach(ep => {
    const item = document.createElement("div");
    item.className = "rail-dev-item";
    const ledCls = ep.is_connected === false ? "led-off" : (ep.enabled ? (ep.is_bluetooth ? "led-bt" : "led-on") : "led-off");
    const tag = ep.is_bluetooth
      ? (ep.is_hands_free ? "BT Voice" : (ep.is_connected === false ? "BT Offline" : "Bluetooth"))
      : (ep.is_primary ? "Primary" : "Wired");
    item.innerHTML = `
      <div class="rail-dev-left">
        <span class="led ${ledCls}"></span>
        <div style="min-width:0;">
          <div class="rail-dev-name" title="${esc(ep.name || ep.id)}">${esc(ep.name || ep.id)}</div>
          <div class="rail-dev-sub">${esc(tag)} &middot; ${ep.sample_rate || 48000} Hz</div>
        </div>
      </div>
      <label class="btn-row" style="flex-shrink:0;">
        <input type="checkbox" ${ep.enabled ? "checked" : ""} ${ep.is_connected === false ? "disabled" : ""} />
      </label>
    `;
    const chk = item.querySelector("input[type='checkbox']");
    chk.addEventListener("change", e => {
      api("POST", "/api/routing/endpoint", { id: ep.id, enabled: e.target.checked })
        .then(() => {
          showToast(`${e.target.checked ? "Enabled" : "Disabled"} "${ep.name || ep.id}"`);
          refreshState();
        })
        .catch(err => showToast(err.message, true));
    });
    list.appendChild(item);
  });
}

function renderEndpoints(endpoints) {
  const wrap = document.getElementById("endpointsContainer");
  if (!endpoints.length) {
    wrap.innerHTML = `<div class="card"><div class="hint">No audio endpoints detected yet. On Windows, WASAPI wired and Bluetooth endpoints appear automatically. Click "Scan Bluetooth &amp; Audio Devices" above to refresh.</div></div>`;
    return;
  }
  wrap.innerHTML = "";
  endpoints.forEach(ep => {
    const row = document.createElement("div");
    row.className = "endpoint-row" + (ep.is_bluetooth ? " is-bt" : "");
    const typeLabel = ep.is_bluetooth
      ? (ep.is_hands_free ? "Bluetooth Hands-Free (Low-Bandwidth Voice)" : "Bluetooth Stereo (A2DP)")
      : "Wired / System";
    const stateCls = ep.state === "active" ? "badge-ok" : (ep.state === "disconnected" ? "badge-warn" : "");
    row.innerHTML = `
      <div class="endpoint-top">
        <div class="btn-row">
          <strong>${esc(ep.name || ep.id)}</strong>
          ${ep.is_primary ? `<span class="badge badge-glow">Primary</span>` : ""}
          <span class="badge ${stateCls}">${esc(ep.state)}</span>
          <span class="badge">${esc(typeLabel)}</span>
          <span class="mono">${ep.sample_rate} Hz &middot; ${esc(ep.format)} &middot; ${ep.channels}ch</span>
        </div>
        <div class="btn-row">
          <button class="btn btn-ghost btn-sm" data-act="primary">Set Primary</button>
          <label><input type="checkbox" ${ep.enabled ? "checked" : ""} data-act="toggle" /> Enabled</label>
        </div>
      </div>
      <div class="mono">
        Total Pipeline Delay: ${ep.total_delay_ms.toFixed(1)} ms
        (WASAPI ${ep.endpoint_latency_ms.toFixed(1)} + BT ${ep.bluetooth_latency_ms.toFixed(1)} + Offset ${ep.user_offset_ms.toFixed(1)})
        | Applied Sync Delay: ${ep.applied_delay_ms.toFixed(1)} ms
        | Drift: ${ep.drift_ppm.toFixed(1)} ppm | ASRC: ${ep.resampling_ratio.toFixed(6)}
      </div>
      <div class="endpoint-controls">
        <label>Timing Offset (ms) <input type="number" step="5" value="${ep.user_offset_ms}" data-act="offset" /></label>
        <label>Bluetooth Buffer (ms) <input type="number" step="10" min="0" max="600" value="${ep.bluetooth_latency_ms}" data-act="bt" /></label>
        <label>Volume <input type="range" min="0" max="1.5" step="0.05" value="1.0" data-act="vol" /></label>
        <label>Channel Mode
          <select data-act="chan">
            <option value="0">Stereo (L+R)</option>
            <option value="1">Mono Sum</option>
            <option value="2">Left Only</option>
            <option value="3">Right Only</option>
          </select>
        </label>
        <label>Clarity DSP
          <select data-act="clarity">
            <option value="0">Off (Natural Bypass)</option>
            <option value="1">Clarity Light</option>
            <option value="2">Clarity Medium</option>
            <option value="3">Clarity Crisp</option>
          </select>
        </label>
      </div>
    `;
    row.querySelector('[data-act="primary"]').addEventListener("click", () =>
      api("POST", "/api/routing/mode", { primary_device_id: ep.id }).then(() => {
        showToast(`Primary endpoint set to "${ep.name || ep.id}"`);
        lastEndpointSignature = "";
        refreshState();
      }).catch(err => showToast(err.message, true)));
    row.querySelector('[data-act="toggle"]').addEventListener("change", e =>
      api("POST", "/api/routing/endpoint", { id: ep.id, enabled: e.target.checked }).then(() => {
        lastEndpointSignature = "";
        refreshState();
      }).catch(err => showToast(err.message, true)));
    row.querySelector('[data-act="offset"]').addEventListener("change", e =>
      api("POST", "/api/routing/endpoint", { id: ep.id, user_offset_ms: Number(e.target.value) }).catch(err => showToast(err.message, true)));
    row.querySelector('[data-act="bt"]').addEventListener("change", e =>
      api("POST", "/api/routing/endpoint", { id: ep.id, bluetooth_latency_ms: Number(e.target.value) }).catch(err => showToast(err.message, true)));
    row.querySelector('[data-act="vol"]').addEventListener("change", e =>
      api("POST", "/api/routing/endpoint", { id: ep.id, volume: Number(e.target.value) }).catch(err => showToast(err.message, true)));
    row.querySelector('[data-act="chan"]').addEventListener("change", e =>
      api("POST", "/api/routing/endpoint", { id: ep.id, channel_mode: Number(e.target.value) }).catch(err => showToast(err.message, true)));
    row.querySelector('[data-act="clarity"]').addEventListener("change", e =>
      api("POST", "/api/routing/endpoint", { id: ep.id, clarity: Number(e.target.value), bypass: Number(e.target.value) === 0 }).catch(err => showToast(err.message, true)));
    wrap.appendChild(row);
  });
}

function renderDiagnosticsTable(endpoints) {
  const wrap = document.getElementById("diagTableWrap");
  let html = `<table class="diag-table"><thead><tr>
    <th>Endpoint</th><th>Type</th><th>State</th><th>Format</th><th>Drift (ppm)</th>
    <th>Buffer (ms)</th><th>ASRC Ratio</th><th>Underruns</th><th>Recoveries</th><th>Error</th>
  </tr></thead><tbody>`;
  endpoints.forEach(ep => {
    const kind = ep.is_bluetooth ? (ep.is_hands_free ? "BT Hands-Free" : "Bluetooth") : "Wired";
    html += `<tr>
      <td>${esc(ep.name || ep.id)}</td><td>${esc(kind)}</td><td>${esc(ep.state)}</td><td>${ep.sample_rate} Hz ${esc(ep.format)}</td>
      <td>${ep.drift_ppm.toFixed(1)}</td><td>${ep.buffer_depth_ms.toFixed(2)}</td>
      <td>${ep.resampling_ratio.toFixed(6)}</td><td>${ep.underruns}</td>
      <td>${ep.recovery_events}</td><td>${esc(ep.last_error || "—")}</td>
    </tr>`;
  });
  html += `</tbody></table>`;
  wrap.innerHTML = html;
}

async function scanDevices(announce = false) {
  try {
    const res = await api(announce ? "POST" : "GET", announce ? "/api/devices/scan" : "/api/devices");
    lastDevices = res.devices || [];
    if (lastState) renderRailDevices(lastState.endpoints, lastDevices);
    if (announce) {
      const bt = lastDevices.filter(d => d.is_bluetooth && d.is_active);
      showToast(`Scan complete: ${lastDevices.length} outputs found (${bt.length} active Bluetooth).`);
      lastEndpointSignature = "";
      refreshState();
    }
  } catch (e) {
    if (announce) showToast(e.message, true);
  }
}

async function refreshState() {
  try {
    const s = await api("GET", "/api/state");
    lastState = s;
    document.body.dataset.theme = s.settings.ui_theme || "cyberpunk";
    document.getElementById("uiThemeSelect").value = s.settings.ui_theme || "cyberpunk";

    const totalUnd = s.endpoints.reduce((a, b) => a + b.underruns, 0);
    const activeEps = s.endpoints.filter(e => e.enabled && e.state === "active");
    const maxDelayDiff = activeEps.length > 1
      ? Math.max(...activeEps.map(e => e.applied_delay_ms)) - Math.min(...activeEps.map(e => e.applied_delay_ms))
      : 0;

    const healthDot = document.getElementById("engineHealthDot");
    const pill = document.getElementById("engineStatusPill");
    if (s.paused) {
      healthDot.className = "health-dot paused";
      pill.textContent = "Engine Paused";
    } else if (s.engine_errors > 0 && activeEps.length === 0) {
      healthDot.className = "health-dot err";
      pill.textContent = "Check Diagnostics";
    } else {
      healthDot.className = "health-dot";
      pill.textContent = "All Systems Online";
    }

    document.getElementById("enginePauseBtn").textContent = s.paused ? "Resume Engine" : "Pause Engine";
    document.getElementById("sidebarClockStat").textContent = `${s.sample_rate} Hz · ${totalUnd} underruns`;

    document.getElementById("meterL").style.width = `${Math.min(100, s.peak_left * 100)}%`;
    document.getElementById("meterR").style.width = `${Math.min(100, s.peak_right * 100)}%`;
    document.getElementById("transportModeBadge").textContent = s.mode === "loopback" ? "Loopback Mirror" : "Studio Transport";

    const playIcon = document.getElementById("npPlayIcon");
    if (playIcon) {
      playIcon.innerHTML = s.transport_playing
        ? `<path d="M6 5h4v14H6zm8 0h4v14h-4z"/>`
        : `<path d="M8 5v14l11-7z"/>`;
    }

    document.getElementById("npTimeLabel").textContent = `${fmtMs(s.transport_pos_ms)} / ${fmtMs(s.transport_duration_ms)}`;
    if (s.transport_duration_ms > 0) {
      document.getElementById("npSeekSlider").value = Math.round((s.transport_pos_ms / s.transport_duration_ms) * 1000);
    }

    document.getElementById("desktopAttachBadge").textContent = s.lyrics.desktop_phase || "unknown";
    document.getElementById("desktopAttachDetail").textContent = s.lyrics.desktop_detail || "No desktop status reported yet.";
    document.getElementById("overviewDesktopBadge").textContent = s.lyrics.desktop_phase || "unknown";
    document.getElementById("overviewDesktopDetail").textContent = s.lyrics.desktop_detail || "Wallpaper overlay status";

    if (s.lyrics.track_title) {
      document.getElementById("npTitle").textContent = s.lyrics.track_title;
      document.getElementById("npArtist").textContent = s.lyrics.track_artist || "Unknown Artist";
    } else {
      document.getElementById("npTitle").textContent = "System Audio / Ready";
      document.getElementById("npArtist").textContent = "Play any Windows media app or load a local track from Music Library";
    }
    document.getElementById("npLyricsBadge").textContent = s.lyrics.state || "idle";

    document.getElementById("micToggleBtn").textContent = s.mic_enabled ? "Disable Mic" : "Enable Mic";
    document.getElementById("micNoteDisplay").textContent = s.mic_note || "--";
    document.getElementById("micHzDisplay").textContent = `${s.mic_pitch_hz.toFixed(1)} Hz · Peak ${s.mic_peak.toFixed(2)}`;
    document.getElementById("npMicNote").textContent = s.mic_note || "--";
    document.getElementById("npMicHz").textContent = `${s.mic_pitch_hz.toFixed(1)} Hz`;
    document.getElementById("npMicStateBadge").textContent = s.mic_enabled ? "Mic Live" : "Mic Off";

    updateCalibrationSelectors(s.endpoints, scannedDevices);
    renderCalibrationStatus(s.calibration);

    // Right rail diagnostics summary
    document.getElementById("railDiagSr").textContent = `${s.sample_rate} Hz`;
    document.getElementById("railDiagEndpoints").textContent = `${activeEps.length} / ${s.endpoints.length}`;
    document.getElementById("railDiagUnderruns").textContent = `${totalUnd}`;
    document.getElementById("railDiagSync").textContent = activeEps.length > 1
      ? `Offset Δ ${maxDelayDiff.toFixed(1)} ms`
      : (activeEps.length === 1 ? "Single Output" : "Idle");
    document.getElementById("railDiagBadge").textContent = s.paused ? "Paused" : (totalUnd > 0 ? "Check" : "Healthy");
    document.getElementById("railSyncBadge").textContent = activeEps.length > 0 ? `${activeEps.length} Active` : "Standby";
    document.getElementById("railDriftSummary").textContent = activeEps.length
      ? `Max Delay Δ: ${maxDelayDiff.toFixed(1)} ms · Natural Flat Bypass`
      : `Waiting for active audio endpoints`;

    drawBars("spectrumCanvas", s.spectrum);
    drawBars("sidebarSpectrumCanvas", s.spectrum, 16);
    renderDiagnosticsTable(s.endpoints);
    renderRailDevices(s.endpoints, lastDevices);

    // Re-render full routing rows only when endpoint list/states/primary changed AND user isn't typing inside it
    const epSig = s.endpoints.map(e => `${e.id}:${e.state}:${e.enabled}:${e.is_primary}:${e.is_bluetooth}`).join("|");
    const routingWrap = document.getElementById("endpointsContainer");
    if (epSig !== lastEndpointSignature && !routingWrap.contains(document.activeElement)) {
      lastEndpointSignature = epSig;
      renderEndpoints(s.endpoints);
    }
  } catch (err) {
    document.getElementById("engineStatusPill").textContent = "Disconnected";
    document.getElementById("engineHealthDot").className = "health-dot err";
  }
}

async function refreshLibrary() {
  try {
    const q = document.getElementById("libSearchInput").value || "";
    const data = await api("GET", `/api/library?q=${encodeURIComponent(q)}`);
    const lib = document.getElementById("libraryList");
    const quick = document.getElementById("quickLibraryList");
    lib.innerHTML = "";
    quick.innerHTML = "";

    if (!data.tracks.length) {
      lib.innerHTML = `<div class="hint">No local tracks imported yet.</div>`;
      quick.innerHTML = `<div class="hint">Import a WAV/MP3/FLAC in Music Library to play directly or create a karaoke stem.</div>`;
    } else {
      data.tracks.slice(0, 4).forEach(t => {
        const qrow = document.createElement("div");
        qrow.className = "lib-row";
        qrow.innerHTML = `
          <div class="lib-top">
            <div style="min-width:0;">
              <strong>${esc(t.title)}</strong>
              <div class="mono">${esc(t.artist || "Unknown")} &middot; Lyrics: ${esc(t.lyrics_status)}</div>
            </div>
            <div class="btn-row">
              <button class="btn btn-primary btn-sm" data-qplay="${esc(t.id)}">Play</button>
              <button class="btn btn-ghost btn-sm" data-qadd="${esc(t.id)}">+Queue</button>
            </div>
          </div>
        `;
        qrow.querySelector("[data-qplay]").addEventListener("click", () =>
          api("POST", "/api/transport/load", { track_id: t.id })
            .then(() => showToast(`Loaded "${t.title}" onto Studio Transport.`))
            .catch(e => showToast(e.message, true)));
        qrow.querySelector("[data-qadd]").addEventListener("click", () =>
          api("POST", "/api/queue", { action: "add", track_id: t.id }).then(refreshLibrary));
        quick.appendChild(qrow);
      });
    }

    data.tracks.forEach(t => {
      const row = document.createElement("div");
      row.className = "lib-row";
      row.innerHTML = `
        <div class="lib-top">
          <div>
            <strong>${esc(t.title)}</strong> <span class="hint">${esc(t.artist || "")}</span>
            <div class="mono">Karaoke: ${esc(t.karaoke_status)}${t.karaoke_method ? " (" + esc(t.karaoke_method) + ")" : ""} &middot; Lyrics: ${esc(t.lyrics_status)}</div>
            ${t.karaoke_error ? `<div class="mono" style="color:var(--err)">${esc(t.karaoke_error)}</div>` : ""}
          </div>
          <div class="btn-row">
            <button class="btn btn-primary btn-sm" data-act="play">Play</button>
            <button class="btn btn-ghost btn-sm" data-act="inst">Create Instrumental</button>
            <button class="btn btn-ghost btn-sm" data-act="queue">+ Queue</button>
            <button class="btn btn-ghost btn-sm" data-act="del">Delete</button>
          </div>
        </div>
      `;
      row.querySelector('[data-act="play"]').addEventListener("click", async () => {
        try {
          await api("POST", "/api/transport/load", { track_id: t.id });
          showToast(`Loaded "${t.title}" onto Studio Transport.`);
        } catch (e) { showToast(e.message, true); }
      });
      row.querySelector('[data-act="inst"]').addEventListener("click", async () => {
        try {
          showToast(`Running Centre-Vocal Reduction on "${t.title}"...`);
          const res = await api("POST", "/api/karaoke/process", { track_id: t.id });
          showToast(`Instrumental ready (${res.method}).`);
          refreshLibrary();
        } catch (e) { showToast(e.message, true); refreshLibrary(); }
      });
      row.querySelector('[data-act="queue"]').addEventListener("click", async () => {
        await api("POST", "/api/queue", { action: "add", track_id: t.id });
        refreshLibrary();
      });
      row.querySelector('[data-act="del"]').addEventListener("click", async () => {
        await api("DELETE", `/api/library/${encodeURIComponent(t.id)}`);
        refreshLibrary();
      });
      lib.appendChild(row);
    });

    const qWrap = document.getElementById("queueList");
    qWrap.innerHTML = data.queue.length ? "" : `<div class="hint">Party queue is empty.</div>`;
    data.queue.forEach((t, idx) => {
      const div = document.createElement("div");
      div.className = "lib-row";
      div.innerHTML = `<div class="lib-top"><span>${idx + 1}. <strong>${esc(t.title)}</strong> (${esc(t.artist || "Unknown")})</span></div>`;
      qWrap.appendChild(div);
    });

    const cWrap = document.getElementById("catalogList");
    cWrap.innerHTML = "";
    data.catalog.slice(0, 12).forEach(t => {
      const div = document.createElement("div");
      div.className = "lib-row";
      div.innerHTML = `<div class="lib-top">
        <div><strong>${esc(t.title)}</strong> <span class="mono">${esc(t.artist)} &middot; ${esc(t.genre)}</span></div>
        <a class="btn btn-ghost btn-sm" href="${esc(t.external_url)}" target="_blank" rel="noopener">Open Source</a>
      </div>`;
      cWrap.appendChild(div);
    });
  } catch (e) {}
}

// Wire transport & overview controls
document.getElementById("masterVolSlider").addEventListener("input", e =>
  api("POST", "/api/transport/control", { master_volume: Number(e.target.value) }).catch(() => {}));
document.getElementById("masterMuteBtn").addEventListener("click", () =>
  api("POST", "/api/transport/control", { master_muted: !(lastState && lastState.master_muted) }).catch(() => {}));
document.getElementById("enginePauseBtn").addEventListener("click", () =>
  api("POST", "/api/routing/mode", { paused: !(lastState && lastState.paused) }).catch(() => {}));

document.getElementById("npPlayBtn").addEventListener("click", () =>
  api("POST", "/api/transport/control", { playing: !(lastState && lastState.transport_playing) }).catch(() => {}));
document.getElementById("npPrevBtn").addEventListener("click", () =>
  api("POST", "/api/transport/control", { seek_ms: 0 }).catch(() => {}));
document.getElementById("npNextBtn").addEventListener("click", () =>
  api("POST", "/api/queue", { action: "next" }).then(r => { showToast(`Playing "${r.title}"`); refreshLibrary(); }).catch(e => showToast(e.message, true)));

document.getElementById("npSeekSlider").addEventListener("change", e => {
  if (!lastState || !lastState.transport_duration_ms) return;
  const ms = (Number(e.target.value) / 1000) * lastState.transport_duration_ms;
  api("POST", "/api/transport/control", { seek_ms: ms }).catch(() => {});
});
document.getElementById("npSpeedSlider").addEventListener("input", e => {
  document.getElementById("npSpeedVal").textContent = `${Number(e.target.value).toFixed(2)}x`;
  api("POST", "/api/transport/control", { speed: Number(e.target.value) }).catch(() => {});
});
document.getElementById("npPitchSlider").addEventListener("input", e => {
  document.getElementById("npPitchVal").textContent = `${e.target.value} st`;
  api("POST", "/api/transport/control", { pitch: Number(e.target.value) }).catch(() => {});
});
document.getElementById("npVocalSlider").addEventListener("input", e => {
  const v = Number(e.target.value);
  setVocalUi(v);
  api("POST", "/api/transport/control", { vocal_mix: v }).catch(() => {});
});

function setVocalUi(v) {
  document.getElementById("npVocalSlider").value = v;
  document.getElementById("npVocalVal").textContent = v < 0.2 ? "Original" : (v > 0.8 ? "Instrumental" : `${Math.round(v * 100)}% Inst`);
  document.querySelectorAll("[data-vocal-preset]").forEach(btn => {
    const pv = Number(btn.dataset.vocalPreset);
    btn.classList.toggle("active", Math.abs(pv - v) < 0.15);
  });
}

document.querySelectorAll("[data-vocal-preset]").forEach(btn => {
  btn.addEventListener("click", () => {
    const v = Number(btn.dataset.vocalPreset);
    setVocalUi(v);
    api("POST", "/api/transport/control", { vocal_mix: v }).catch(() => {});
  });
});
document.getElementById("openKaraokeQuickBtn").addEventListener("click", () => activateTab("karaoke"));

// Device scan & routing buttons
document.getElementById("scanDevicesBtn").addEventListener("click", () => scanDevices(true));
document.getElementById("railScanBtBtn").addEventListener("click", () => scanDevices(true));
document.getElementById("railTestChimeBtn").addEventListener("click", () =>
  api("POST", "/api/routing/test-tone").then(() => showToast("Playing stereo sync test chime...")));

document.getElementById("modeLoopbackBtn").addEventListener("click", () =>
  api("POST", "/api/routing/mode", { mode: "loopback" }).then(() => showToast("Switched to System Loopback Mirror")));
document.getElementById("modeTransportBtn").addEventListener("click", () =>
  api("POST", "/api/routing/mode", { mode: "studio_transport" }).then(() => showToast("Switched to Studio Transport")));
document.getElementById("syncToneBtn").addEventListener("click", () =>
  api("POST", "/api/routing/test-tone").then(() => showToast("Playing stereo sync test chime...")));
document.getElementById("calibrateBtn").addEventListener("click", () => {
  const targetId = document.getElementById("calTargetSelect").value;
  const micId = document.getElementById("calMicSelect").value;
  api("POST", "/api/routing/calibrate", {
    action: "start",
    target_endpoint_id: targetId,
    mic_device_id: micId
  }).then(r => showToast(r.note || "Acoustic calibration started.")).catch(e => showToast(e.message, true));
});
document.getElementById("calCancelBtn").addEventListener("click", () =>
  api("POST", "/api/routing/calibrate", { action: "cancel" }).then(r => showToast(r.note)));
document.getElementById("calApplyBtn").addEventListener("click", () => {
  const targetId = document.getElementById("calTargetSelect").value;
  api("POST", "/api/routing/calibrate", {
    action: "apply",
    endpoint_id: targetId
  }).then(r => {
    showToast(`Applied measured offset: ${Number(r.applied_offset_ms).toFixed(1)} ms`);
    refreshState();
  }).catch(e => showToast(e.message, true));
});

// Desktop Lyrics controls
document.getElementById("dlFontSlider").addEventListener("input", e =>
  document.getElementById("dlFontVal").textContent = `${Number(e.target.value).toFixed(2)}x`);
document.getElementById("dlApplyBtn").addEventListener("click", () =>
  api("POST", "/api/lyrics/desktop", {
    mode: document.getElementById("dlModeSelect").value,
    media_follow_mode: document.getElementById("dlFollowSelect").value,
    theme_index: Number(document.getElementById("dlThemeSelect").value),
    font_scale: Number(document.getElementById("dlFontSlider").value),
    global_sync_offset_ms: Number(document.getElementById("dlOffsetInput").value)
  }).then(() => showToast("Desktop lyrics settings saved.")));
document.getElementById("dlRetryBtn").addEventListener("click", () =>
  api("POST", "/api/lyrics/desktop", { retry_attach: true }).then(() => showToast("Triggered wallpaper attachment retry.")));

let activeTrackId = "";
let lastLookupLrc = null;

async function refreshLyrics() {
  try {
    const l = await api("GET", "/api/lyrics/current");
    activeTrackId = l.track_id || "";
    document.getElementById("npOffsetBadge").textContent = `${l.track_offset_ms || 0} ms`;
    const stage = document.getElementById("npLyricsStage");
    const miniPrev = document.getElementById("desktopMiniPreviewText");

    if (!l.lines || !l.lines.length) {
      stage.innerHTML = `<div class="lyric-muted">Play media or search LRCLIB in Desktop Lyrics to view timed lines.</div>`;
      if (miniPrev) miniPrev.textContent = "No active synced lines yet";
      return;
    }

    stage.innerHTML = "";
    l.lines.forEach((line, idx) => {
      const div = document.createElement("div");
      div.className = "lyric-line" + (idx === l.active_index ? " active" : "");
      div.textContent = line.text || "♪";
      stage.appendChild(div);
      if (idx === l.active_index) {
        div.scrollIntoView({ block: "nearest", behavior: "smooth" });
      }
    });

    if (miniPrev) {
      const activeIdx = Math.max(0, l.active_index || 0);
      const snippet = l.lines.slice(activeIdx, activeIdx + 2).map(x => x.text || "♪").join("\n");
      miniPrev.textContent = snippet || "Lyrics Ready";
    }
  } catch (e) {}
}

document.getElementById("npOffMinusBtn").addEventListener("click", () =>
  api("POST", "/api/lyrics/offset", { delta_ms: -100 }).then(refreshLyrics).catch(e => showToast(e.message, true)));
document.getElementById("npOffPlusBtn").addEventListener("click", () =>
  api("POST", "/api/lyrics/offset", { delta_ms: 100 }).then(refreshLyrics).catch(e => showToast(e.message, true)));

document.getElementById("lrcLookupBtn").addEventListener("click", async () => {
  const title = document.getElementById("lrcSearchTitle").value.trim();
  const artist = document.getElementById("lrcSearchArtist").value.trim();
  const box = document.getElementById("lrcLookupResult");
  try {
    const res = await api("POST", "/api/lyrics/lookup", { title, artist });
    lastLookupLrc = res;
    box.innerHTML = res.lines.map(l => `<div class="lyric-line"><span class="mono">[${fmtMs(l.t_ms)}]</span> ${esc(l.text)}</div>`).join("");
  } catch (e) {
    lastLookupLrc = null;
    box.innerHTML = `<div class="lyric-muted">${esc(e.message)}</div>`;
  }
});

document.getElementById("lrcSaveActiveBtn").addEventListener("click", async () => {
  if (!activeTrackId) return showToast("Load a local track into Studio Transport first.", true);
  if (!lastLookupLrc || !lastLookupLrc.lines || !lastLookupLrc.lines.length) {
    return showToast("Search LRCLIB first.", true);
  }
  const lrc = lastLookupLrc.lines.map(l => {
    const ms = Math.max(0, Math.floor(l.t_ms));
    const m = Math.floor(ms / 60000);
    const s = Math.floor((ms % 60000) / 1000);
    const cs = Math.floor((ms % 1000) / 10);
    return `[${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}.${String(cs).padStart(2, "0")}]${l.text}`;
  }).join("\n");
  await api("POST", "/api/library/lyrics", { track_id: activeTrackId, lyrics: lrc, synced: !!lastLookupLrc.synced, source: "lrclib" });
  showToast("Attached LRCLIB lyrics to active track.");
  refreshLyrics();
  refreshLibrary();
});

document.getElementById("saveCustomLrcBtn").addEventListener("click", async () => {
  if (!activeTrackId) return showToast("Load a local track into Studio Transport first.", true);
  const txt = document.getElementById("customLrcInput").value;
  if (!txt.trim()) return showToast("Paste LRC or plain lyrics first.", true);
  const synced = /\[\d{1,2}:\d{2}/.test(txt);
  await api("POST", "/api/library/lyrics", { track_id: activeTrackId, lyrics: txt, synced, source: "manual" });
  showToast("Saved custom lyrics to active track.");
  refreshLyrics();
  refreshLibrary();
});

document.getElementById("exportDiagBtn").addEventListener("click", async () => {
  try {
    const r = await api("GET", "/api/diagnostics/report");
    const box = document.getElementById("diagReportBox");
    box.textContent = r.report;
    box.classList.remove("hidden");
    showToast("Generated scrubbed diagnostic report.");
  } catch (e) { showToast(e.message, true); }
});

document.getElementById("micToggleBtn").addEventListener("click", () =>
  api("POST", "/api/karaoke/mic", {
    enabled: !(lastState && lastState.mic_enabled),
    fx_mode: Number(document.getElementById("micFxSelect").value),
    gain: Number(document.getElementById("micGainSlider").value),
    reverb_mix: Number(document.getElementById("micReverbSlider").value)
  }).catch(e => showToast(e.message, true)));

document.getElementById("recStartBtn").addEventListener("click", () =>
  api("POST", "/api/karaoke/record", { action: "start" }).then(r => showToast(`Recording WAV to ${r.path}`)).catch(e => showToast(e.message, true)));
document.getElementById("recStopBtn").addEventListener("click", () =>
  api("POST", "/api/karaoke/record", { action: "stop" }).then(() => showToast("Recording saved.")).catch(e => showToast(e.message, true)));

document.getElementById("importBtn").addEventListener("click", async () => {
  try {
    const res = await api("POST", "/api/library/import", {
      file_path: document.getElementById("importPathInput").value.trim(),
      title: document.getElementById("importTitleInput").value.trim(),
      artist: document.getElementById("importArtistInput").value.trim()
    });
    showToast(`Imported "${res.title}"`);
    refreshLibrary();
  } catch (e) { showToast(e.message, true); }
});
document.getElementById("libSearchInput").addEventListener("input", refreshLibrary);
document.getElementById("queueNextBtn").addEventListener("click", () =>
  api("POST", "/api/queue", { action: "next" }).then(r => { showToast(`Playing "${r.title}"`); refreshLibrary(); }).catch(e => showToast(e.message, true)));
document.getElementById("queueClearBtn").addEventListener("click", () =>
  api("POST", "/api/queue", { action: "clear" }).then(refreshLibrary));

async function askCopilot(question, compactTarget = false) {
  const box = document.getElementById("copilotAnswerBox");
  const railBox = document.getElementById("railCopilotReply");
  const actRow = document.getElementById("copilotActionsRow");
  actRow.innerHTML = "";
  try {
    const res = await api("POST", "/api/copilot/ask", { question });
    const fullText = `[Model: ${res.model_used}]\n\n${res.answer}\n\n--- Live Diagnostics ---\n${res.diagnostic_summary}`;
    box.textContent = fullText;
    if (railBox) railBox.textContent = res.answer;
    if (compactTarget && railBox) railBox.scrollTop = 0;

    (res.suggested_actions || []).forEach(a => {
      const b = document.createElement("button");
      b.className = "btn btn-primary btn-sm";
      b.textContent = a.label;
      b.title = a.description;
      b.addEventListener("click", async () => {
        if (a.requires_confirmation && !confirm(`${a.label}\n\n${a.description}\n\nApply this repair now?`)) return;
        const applyRes = await api("POST", "/api/copilot/apply", { action_id: a.id });
        showToast(applyRes.message);
        refreshState();
      });
      actRow.appendChild(b);
    });
  } catch (e) {
    const msg = `Copilot error: ${e.message}`;
    box.textContent = msg;
    if (railBox) railBox.textContent = msg;
  }
}

document.querySelectorAll(".copilot-q").forEach(b => b.addEventListener("click", () => askCopilot(b.dataset.q)));
document.getElementById("copilotAskBtn").addEventListener("click", () =>
  askCopilot(document.getElementById("copilotQuestionInput").value.trim()));
document.querySelectorAll(".rail-copilot-q").forEach(b => b.addEventListener("click", () => askCopilot(b.dataset.q, true)));
document.getElementById("railCopilotSendBtn").addEventListener("click", () =>
  askCopilot(document.getElementById("railCopilotInput").value.trim(), true));

document.getElementById("copilotEnableChk").addEventListener("change", e =>
  api("POST", "/api/settings", { copilot_enabled: e.target.checked }).then(() => showToast("Copilot preference updated.")));
document.getElementById("copilotSaveCfgBtn").addEventListener("click", () => {
  const bk = document.getElementById("copilotBackendSelect").value;
  const ep = document.getElementById("copilotEndpointInput").value.trim();
  const mdl = document.getElementById("copilotModelInput").value.trim();
  api("POST", "/api/settings", {
    copilot_backend: bk,
    copilot_endpoint: ep,
    copilot_model: mdl
  }).then(() => {
    showToast("Saved local AI backend settings.");
    refreshCopilotStatus();
  }).catch(e => showToast(e.message, true));
});
document.getElementById("uiThemeSelect").addEventListener("change", e =>
  api("POST", "/api/settings", { ui_theme: e.target.value }).then(refreshState));

function refreshCopilotStatus() {
  api("GET", "/api/copilot/status").then(d => {
    const bkSel = document.getElementById("copilotBackendSelect");
    const epInp = document.getElementById("copilotEndpointInput");
    const mdlInp = document.getElementById("copilotModelInput");
    if (bkSel && d.backend) bkSel.value = d.backend;
    if (epInp && !epInp.matches(":focus") && d.endpoint !== undefined) epInp.value = d.endpoint;
    if (mdlInp && !mdlInp.matches(":focus") && d.model !== undefined) mdlInp.value = d.model;
    document.getElementById("copilotProbeInfo").textContent =
      `Ollama (${d.ollama_endpoint || "127.0.0.1:11434"}): ${d.ollama_reachable ? "Connected (" + (d.installed_models || []).join(", ") + ")" : "Not running"} | ` +
      `llama.cpp (${d.llama_cpp_endpoint || "127.0.0.1:8080"}): ${d.llama_cpp_reachable ? "Connected" : "Not running"} | ` +
      `Windows Speech: ${d.speech_available ? "Available" : "Windows-only"}`;
  }).catch(() => {});
}
refreshCopilotStatus();

refreshState();
scanDevices(false);
refreshLibrary();
refreshLyrics();
setInterval(refreshState, 250);
setInterval(refreshLyrics, 500);
setInterval(() => scanDevices(false), 5000);
