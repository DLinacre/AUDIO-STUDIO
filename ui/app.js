const TOKEN = window.__STUDIO_TOKEN__ || "";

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

// Navigation
const TITLES = {
  "now-playing": ["Now Playing", "Single authoritative transport clock & live lyrics"],
  "routing": ["Audio Routing", "Multi-speaker WASAPI synchronization, ASRC drift & DSP bypass"],
  "desktop-lyrics": ["Desktop Lyrics", "Windows WorkerW wallpaper overlay, SMTC & LRCLIB search"],
  "karaoke": ["Karaoke Studio", "Centre-vocal reduction, live pitch monitor & WAV recorder"],
  "library": ["Library & Queue", "Local audio tracks, party queue & curated online catalog"],
  "copilot": ["Audio Copilot", "Diagnostic-backed explanations & safe user-confirmed repairs"],
  "diagnostics": ["Diagnostics & Settings", "Hardware clock drift, underruns & UI themes"]
};

document.querySelectorAll(".nav-btn").forEach(btn => {
  btn.addEventListener("click", () => {
    const tab = btn.dataset.tab;
    document.querySelectorAll(".nav-btn").forEach(b => b.classList.toggle("active", b === btn));
    document.querySelectorAll(".tab-panel").forEach(p => p.classList.toggle("active", p.id === `tab-${tab}`));
    document.getElementById("pageTitle").textContent = TITLES[tab][0];
    document.getElementById("pageSub").textContent = TITLES[tab][1];
  });
});

let lastState = null;

function drawSpectrum(bins) {
  const cv = document.getElementById("spectrumCanvas");
  if (!cv) return;
  const ctx = cv.getContext("2d");
  const w = cv.width, h = cv.height;
  ctx.clearRect(0, 0, w, h);
  if (!bins || !bins.length) return;
  const bw = w / bins.length;
  for (let i = 0; i < bins.length; i++) {
    const val = Math.min(1, Math.max(0, bins[i] * 2.5));
    const bh = val * (h - 10);
    ctx.fillStyle = "#38bdf8";
    ctx.fillRect(i * bw + 3, h - bh, Math.max(4, bw - 6), bh);
  }
}

function renderEndpoints(endpoints) {
  const wrap = document.getElementById("endpointsContainer");
  if (!endpoints.length) {
    wrap.innerHTML = `<div class="hint">No audio endpoints detected yet. On Windows, WASAPI endpoints appear automatically.</div>`;
    return;
  }
  wrap.innerHTML = "";
  endpoints.forEach(ep => {
    const row = document.createElement("div");
    row.className = "endpoint-row";
    row.innerHTML = `
      <div class="endpoint-top">
        <div>
          <strong>${ep.name || ep.id}</strong>
          <span class="badge">${ep.state}</span>
          <span class="mono">${ep.sample_rate} Hz · ${ep.format} · ${ep.channels}ch · ${ep.is_bluetooth ? "Bluetooth" : "Wired"}</span>
        </div>
        <div class="btn-row">
          <button class="btn btn-ghost" data-act="primary">Set Primary</button>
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
        refreshState();
      }).catch(err => showToast(err.message, true)));
    row.querySelector('[data-act="toggle"]').addEventListener("change", e =>
      api("POST", "/api/routing/endpoint", { id: ep.id, enabled: e.target.checked }).catch(err => showToast(err.message, true)));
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
    <th>Endpoint</th><th>State</th><th>Format</th><th>Drift (ppm)</th>
    <th>Buffer (ms)</th><th>ASRC Ratio</th><th>Underruns</th><th>Recoveries</th><th>Error</th>
  </tr></thead><tbody>`;
  endpoints.forEach(ep => {
    html += `<tr>
      <td>${ep.name || ep.id}</td><td>${ep.state}</td><td>${ep.sample_rate} Hz ${ep.format}</td>
      <td>${ep.drift_ppm.toFixed(1)}</td><td>${ep.buffer_depth_ms.toFixed(2)}</td>
      <td>${ep.resampling_ratio.toFixed(6)}</td><td>${ep.underruns}</td>
      <td>${ep.recovery_events}</td><td>${ep.last_error || "—"}</td>
    </tr>`;
  });
  html += `</tbody></table>`;
  wrap.innerHTML = html;
}

async function refreshState() {
  try {
    const s = await api("GET", "/api/state");
    lastState = s;
    document.body.dataset.theme = s.settings.ui_theme || "cyberpunk";
    document.getElementById("uiThemeSelect").value = s.settings.ui_theme || "cyberpunk";

    document.getElementById("engineStatusPill").textContent = s.paused ? "Engine Paused" : "Engine Active";
    document.getElementById("enginePauseBtn").textContent = s.paused ? "Resume Engine" : "Pause Engine";
    const totalUnd = s.endpoints.reduce((a, b) => a + b.underruns, 0);
    document.getElementById("sidebarClockStat").textContent = `${s.sample_rate} Hz · ${totalUnd} underruns`;

    document.getElementById("meterL").style.width = `${Math.min(100, s.peak_left * 100)}%`;
    document.getElementById("meterR").style.width = `${Math.min(100, s.peak_right * 100)}%`;
    document.getElementById("transportModeBadge").textContent = s.mode === "loopback" ? "Loopback Mirror" : "Studio Transport";

    document.getElementById("npTimeLabel").textContent = `${fmtMs(s.transport_pos_ms)} / ${fmtMs(s.transport_duration_ms)}`;
    if (s.transport_duration_ms > 0) {
      document.getElementById("npSeekSlider").value = Math.round((s.transport_pos_ms / s.transport_duration_ms) * 1000);
    }

    document.getElementById("desktopAttachBadge").textContent = s.lyrics.desktop_phase || "unknown";
    document.getElementById("desktopAttachDetail").textContent = s.lyrics.desktop_detail || "No desktop status reported yet.";
    if (s.lyrics.track_title) {
      document.getElementById("npTitle").textContent = s.lyrics.track_title;
      document.getElementById("npArtist").textContent = s.lyrics.track_artist || "Unknown Artist";
    }
    document.getElementById("npLyricsBadge").textContent = s.lyrics.state || "idle";

    document.getElementById("micToggleBtn").textContent = s.mic_enabled ? "Disable Mic" : "Enable Mic";
    document.getElementById("micNoteDisplay").textContent = s.mic_note || "--";
    document.getElementById("micHzDisplay").textContent = `${s.mic_pitch_hz.toFixed(1)} Hz · Peak ${s.mic_peak.toFixed(2)}`;

    drawSpectrum(s.spectrum);
    renderDiagnosticsTable(s.endpoints);
    if (!document.getElementById("endpointsContainer").dataset.rendered ||
        document.getElementById("endpointsContainer").childElementCount !== s.endpoints.length) {
      renderEndpoints(s.endpoints);
      document.getElementById("endpointsContainer").dataset.rendered = "1";
    }
  } catch (err) {
    document.getElementById("engineStatusPill").textContent = "Disconnected";
  }
}

async function refreshLibrary() {
  try {
    const q = document.getElementById("libSearchInput").value || "";
    const data = await api("GET", `/api/library?q=${encodeURIComponent(q)}`);
    const lib = document.getElementById("libraryList");
    lib.innerHTML = "";
    if (!data.tracks.length) {
      lib.innerHTML = `<div class="hint">No local tracks imported yet.</div>`;
    }
    data.tracks.forEach(t => {
      const row = document.createElement("div");
      row.className = "lib-row";
      row.innerHTML = `
        <div class="lib-top">
          <div>
            <strong>${t.title}</strong> <span class="muted">${t.artist || ""}</span>
            <div class="mono">Karaoke: ${t.karaoke_status}${t.karaoke_method ? " (" + t.karaoke_method + ")" : ""} · Lyrics: ${t.lyrics_status}</div>
            ${t.karaoke_error ? `<div class="mono" style="color:var(--err)">${t.karaoke_error}</div>` : ""}
          </div>
          <div class="btn-row">
            <button class="btn btn-primary" data-act="play">Play</button>
            <button class="btn btn-ghost" data-act="inst">Create Instrumental</button>
            <button class="btn btn-ghost" data-act="queue">+ Queue</button>
            <button class="btn btn-ghost" data-act="del">Delete</button>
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
      div.innerHTML = `<div class="lib-top"><span>${idx + 1}. <strong>${t.title}</strong> (${t.artist || "Unknown"})</span></div>`;
      qWrap.appendChild(div);
    });

    const cWrap = document.getElementById("catalogList");
    cWrap.innerHTML = "";
    data.catalog.slice(0, 12).forEach(t => {
      const div = document.createElement("div");
      div.className = "lib-row";
      div.innerHTML = `<div class="lib-top">
        <div><strong>${t.title}</strong> <span class="mono">${t.artist} · ${t.genre}</span></div>
        <a class="btn btn-ghost" href="${t.external_url}" target="_blank" rel="noopener">Open Source</a>
      </div>`;
      cWrap.appendChild(div);
    });
  } catch (e) {}
}

// Wire controls
document.getElementById("masterVolSlider").addEventListener("input", e =>
  api("POST", "/api/transport/control", { master_volume: Number(e.target.value) }).catch(() => {}));
document.getElementById("masterMuteBtn").addEventListener("click", () =>
  api("POST", "/api/transport/control", { master_muted: !(lastState && lastState.master_muted) }).catch(() => {}));
document.getElementById("enginePauseBtn").addEventListener("click", () =>
  api("POST", "/api/routing/mode", { paused: !(lastState && lastState.paused) }).catch(() => {}));

document.getElementById("npPlayBtn").addEventListener("click", () =>
  api("POST", "/api/transport/control", { playing: !(lastState && lastState.transport_playing) }).catch(() => {}));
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
  document.getElementById("npVocalVal").textContent = v < 0.2 ? "Original" : (v > 0.8 ? "Instrumental" : `${Math.round(v*100)}% Inst`);
  api("POST", "/api/transport/control", { vocal_mix: v }).catch(() => {});
});

document.getElementById("modeLoopbackBtn").addEventListener("click", () =>
  api("POST", "/api/routing/mode", { mode: "loopback" }).then(() => showToast("Switched to System Loopback Mirror")));
document.getElementById("modeTransportBtn").addEventListener("click", () =>
  api("POST", "/api/routing/mode", { mode: "studio_transport" }).then(() => showToast("Switched to Studio Transport")));
document.getElementById("syncToneBtn").addEventListener("click", () =>
  api("POST", "/api/routing/test-tone").then(() => showToast("Playing stereo sync test chime...")));
document.getElementById("calibrateBtn").addEventListener("click", () =>
  api("POST", "/api/routing/calibrate").then(r => showToast(r.note)));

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
    if (!l.lines || !l.lines.length) {
      stage.innerHTML = `<div class="lyric-muted">Play media or search LRCLIB in Desktop Lyrics to view timed lines.</div>`;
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
    box.innerHTML = res.lines.map(l => `<div class="lyric-line"><span class="mono">[${fmtMs(l.t_ms)}]</span> ${l.text}</div>`).join("");
  } catch (e) {
    lastLookupLrc = null;
    box.innerHTML = `<div class="lyric-muted">${e.message}</div>`;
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

async function askCopilot(question) {
  const box = document.getElementById("copilotAnswerBox");
  const actRow = document.getElementById("copilotActionsRow");
  actRow.innerHTML = "";
  try {
    const res = await api("POST", "/api/copilot/ask", { question });
    box.textContent = `[Model: ${res.model_used}]\n\n${res.answer}\n\n--- Live Diagnostics ---\n${res.diagnostic_summary}`;
    (res.suggested_actions || []).forEach(a => {
      const b = document.createElement("button");
      b.className = "btn btn-primary";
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
    box.textContent = `Copilot error: ${e.message}`;
  }
}

document.querySelectorAll(".copilot-q").forEach(b => b.addEventListener("click", () => askCopilot(b.dataset.q)));
document.getElementById("copilotAskBtn").addEventListener("click", () =>
  askCopilot(document.getElementById("copilotQuestionInput").value.trim()));
document.getElementById("copilotEnableChk").addEventListener("change", e =>
  api("POST", "/api/settings", { copilot_enabled: e.target.checked }).then(() => showToast("Copilot preference updated.")));
document.getElementById("uiThemeSelect").addEventListener("change", e =>
  api("POST", "/api/settings", { ui_theme: e.target.value }).then(refreshState));

api("GET", "/api/copilot/status").then(d => {
  document.getElementById("copilotProbeInfo").textContent =
    `Ollama: ${d.ollama_reachable ? "Connected (" + d.installed_models.join(", ") + ")" : "Not running"} | ` +
    `Recommended Lightweight: ${d.recommended_lightweight} | Windows Speech: ${d.speech_available ? "Available" : "Windows-only"}`;
}).catch(() => {});

refreshState();
refreshLibrary();
refreshLyrics();
setInterval(refreshState, 250);
setInterval(refreshLyrics, 500);
