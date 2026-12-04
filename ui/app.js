const TOKEN = window.__STUDIO_TOKEN__ || "";

function el(tag, className = "", text = null) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text !== null && text !== undefined) node.textContent = String(text);
  return node;
}

function safeExternalHttpUrl(rawUrl) {
  try {
    const u = new URL(String(rawUrl || ""));
    return (u.protocol === "https:" || u.protocol === "http:") ? u.href : "#";
  } catch {
    return "#";
  }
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
  const text = await res.text();
  let data = {};
  try {
    data = text ? JSON.parse(text) : {};
  } catch {
    throw new Error(`HTTP ${res.status}: non-JSON response`);
  }
  if (!res.ok || data.ok === false) {
    throw new Error(data.error || `HTTP ${res.status}`);
  }
  return data;
}

function showToast(msg, isError = false) {
  const toastEl = document.getElementById("toastBanner");
  if (!toastEl) return;
  toastEl.textContent = msg;
  toastEl.style.borderColor = isError ? "var(--err)" : "var(--accent)";
  toastEl.classList.remove("hidden");
  clearTimeout(window.__toastTimer);
  window.__toastTimer = setTimeout(() => toastEl.classList.add("hidden"), 4200);
}

function handleApiErr(err) {
  showToast(err && err.message ? err.message : "Request failed", true);
}

function fmtMs(ms) {
  const total = Math.max(0, Math.floor(ms / 1000));
  const m = Math.floor(total / 60);
  const s = total % 60;
  return `${m}:${String(s).padStart(2, "0")}`;
}

// Navigation
const TITLES = {
  "now-playing": ["Now Playing", "Live Windows audio playback, synchronized speakers & lyrics"],
  "routing": ["Speakers & Sync", "Choose which speakers play, follow Windows default, and adjust delay"],
  "desktop-lyrics": ["Desktop Lyrics", "Windows wallpaper overlay (WorkerW) & LRCLIB search"],
  "karaoke": ["Karaoke & Mic", "Live microphone FX, pitch monitor, WAV recorder & vocal reduction"],
  "library": ["Music Library", "Local audio tracks, party queue & reference catalog"],
  "copilot": ["Troubleshoot", "Guided audio & Bluetooth checks with optional local AI"],
  "diagnostics": ["Settings & Info", "Hardware clock diagnostics, updates, themes & support"]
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

  const accent = getComputedStyle(document.body).getPropertyValue("--accent").trim() || "#3b82f6";
  ctx.fillStyle = accent;

  if (!bins || !bins.length) {
    ctx.globalAlpha = 0.25;
    ctx.fillRect(2, h - 3, w - 4, 2);
    ctx.globalAlpha = 1;
    return;
  }

  const count = barCountOverride || bins.length;
  const bw = w / count;
  for (let i = 0; i < count; i++) {
    const srcIdx = Math.min(bins.length - 1, Math.floor((i * bins.length) / count));
    const raw = Number(bins[srcIdx] || 0);
    const val = Math.min(1, Math.max(0.06, raw * 2.5));
    const bh = val * (h - 6);
    ctx.globalAlpha = raw > 0.01 ? 0.95 : 0.28;
    ctx.fillRect(i * bw + 2, h - bh, Math.max(2, bw - 4), bh);
  }
  ctx.globalAlpha = 1;
}

function updateCalibrationSelectors(endpoints, devices) {
  const refSel = document.getElementById("calRefSelect");
  const targetSel = document.getElementById("calTargetSelect");
  const micSel = document.getElementById("calMicSelect");
  if (refSel) {
    const prevRef = refSel.value;
    refSel.textContent = "";
    (endpoints || []).forEach(ep => {
      const opt = document.createElement("option");
      opt.value = ep.id;
      opt.textContent = ep.name || ep.id;
      refSel.appendChild(opt);
    });
    if (prevRef && Array.from(refSel.options).some(o => o.value === prevRef)) {
      refSel.value = prevRef;
    } else {
      const pri = (endpoints || []).find(e => e.is_primary);
      if (pri) refSel.value = pri.id;
    }
  }
  if (targetSel) {
    const prev = targetSel.value;
    targetSel.textContent = "";
    (endpoints || []).forEach(ep => {
      const opt = document.createElement("option");
      opt.value = ep.id;
      opt.textContent = ep.name || ep.id;
      targetSel.appendChild(opt);
    });
    if (prev && Array.from(targetSel.options).some(o => o.value === prev)) {
      targetSel.value = prev;
    } else {
      const sec = (endpoints || []).find(e => !e.is_primary);
      if (sec) targetSel.value = sec.id;
    }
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
  const undoBtn = document.getElementById("calUndoBtn");
  const cancelBtn = document.getElementById("calCancelBtn");
  if (!txt || !cal) return;
  const activeRun = cal.state === "preparing_mic" || cal.state === "capturing" || cal.state === "processing";
  if (cal.state === "preparing_mic") {
    txt.textContent = cal.message || "Opening microphone capture stream...";
  } else if (cal.state === "capturing" || cal.state === "processing") {
    txt.textContent = cal.message || `Capturing (${cal.phase || cal.state})...`;
  } else if (cal.state === "measured" && cal.valid) {
    const sign = cal.delay_ms >= 0 ? "+" : "";
    const rec = cal.recommended_delay_endpoint_id ? ` · Apply ${Number(cal.recommended_delay_ms || 0).toFixed(1)} ms` : "";
    txt.textContent = `Measured: ${sign}${Number(cal.delay_ms || 0).toFixed(1)} ms (corr ${Number(cal.peak_correlation || 0).toFixed(2)})${rec}`;
  } else if (cal.state === "failed") {
    txt.textContent = `Failed: ${cal.message || "Signal not detected on microphone"}`;
  } else if (cal.state === "cancelled") {
    txt.textContent = cal.message || "Cancelled";
  } else {
    txt.textContent = cal.message || "Idle";
  }
  if (applyBtn) applyBtn.disabled = !(cal.state === "measured" && cal.valid && !cal.applied);
  if (undoBtn) undoBtn.disabled = !cal.can_undo;
  if (cancelBtn) cancelBtn.disabled = !activeRun;
}

function renderRailDevices(endpoints, devices, stateObj = null) {
  const list = document.getElementById("railDevicesList");
  const btBanner = document.getElementById("discoveredBtBanner");

  const merged = new Map();
  (devices || []).forEach(d => {
    if (d.is_capture) return;
    merged.set(d.id, {
      id: d.id,
      name: d.name,
      is_bluetooth: !!d.is_bluetooth,
      is_hands_free: !!d.is_hands_free,
      bt_profile_label: d.bt_profile_label || "",
      is_connected: d.is_active !== false,
      is_primary: !!d.is_default,
      enabled: false,
      state: d.is_active ? "standby" : "disconnected",
      sample_rate: d.sample_rate || 0,
      connection_type: d.connection_type || (d.is_bluetooth ? "Bluetooth Audio" : "Wired"),
      applied_delay_ms: 0
    });
  });
  (endpoints || []).forEach(ep => {
    const prev = merged.get(ep.id) || {};
    merged.set(ep.id, {
      ...prev,
      ...ep,
      bt_profile_label: ep.bt_profile_label || prev.bt_profile_label || "",
      connection_type: prev.connection_type || (ep.is_bluetooth ? (ep.bt_profile_label || "Bluetooth Audio") : "Wired")
    });
  });

  const rows = Array.from(merged.values());
  const btRows = rows.filter(r => r.is_bluetooth);
  const btConnected = btRows.filter(r => r.is_connected !== false);
  const peripherals = (stateObj && Array.isArray(stateObj.bluetooth_peripherals)) ? stateObj.bluetooth_peripherals : [];
  const adapterState = (stateObj && stateObj.bluetooth_adapter) ? stateObj.bluetooth_adapter : "unknown";

  const navBtEl = document.getElementById("navBtCount");
  if (navBtEl) {
    if (btConnected.length > 0) {
      navBtEl.textContent = `${btConnected.length} BT`;
    } else {
      navBtEl.textContent = adapterState === "no_adapter"
        ? "No BT"
        : (adapterState === "disabled" ? "BT Off" : `${btConnected.length} BT`);
    }
  }

  const diagBtEl = document.getElementById("railDiagBtCount");
  if (diagBtEl) {
    if (peripherals.length > 0) {
      const connPer = peripherals.filter(p => p.link_state === "connected").length;
      const pairedPer = peripherals.filter(p => p.is_paired === true).length;
      diagBtEl.textContent = `${btConnected.length} audio / ${connPer} conn / ${pairedPer} paired`;
    } else if (adapterState === "no_adapter") {
      diagBtEl.textContent = "No adapter";
    } else if (adapterState === "disabled") {
      diagBtEl.textContent = "BT off";
    } else {
      diagBtEl.textContent = `${btConnected.length} active / ${btRows.length} known`;
    }
  }

  const srcSummary = document.getElementById("railSourceSummary");
  if (srcSummary && stateObj) {
    const priName = stateObj.primary_device_name || (rows.find(r => r.is_primary)?.name) || "Windows Default";
    srcSummary.textContent = stateObj.mode === "loopback"
      ? `Source: ${priName}`
      : "Source: Studio Player";
  }

  if (btBanner) {
    btBanner.textContent = "";
    const adapterTxt = adapterState === "no_adapter"
      ? "No Bluetooth adapter detected"
      : (adapterState === "disabled" ? "Bluetooth radio off"
      : (adapterState === "enabled" ? "Bluetooth ready" : "Bluetooth status unknown"));
    const hdr = el("div");
    hdr.appendChild(el("strong", "", `${adapterTxt} · ${btConnected.length} active BT output(s)`));
    if (peripherals.length > 0) {
      hdr.appendChild(document.createTextNode(` · ${peripherals.length} paired device(s)`));
    }
    btBanner.appendChild(hdr);
    const row = el("div", "btn-row");
    btRows.forEach(b => {
      const prof = b.bt_profile_label || (b.is_hands_free ? "Hands-Free (HFP)" : "Bluetooth");
      const label = `${b.name} (${b.is_connected !== false ? prof : "Offline"})`;
      row.appendChild(el("span", `badge ${b.is_connected !== false ? "badge-accent" : "badge-warn"}`, label));
    });
    peripherals.filter(p => (p.render_endpoint_ids || []).length === 0).forEach(p => {
      const label = `${p.name || p.aep_id} [${p.kind} · ${p.link_state}]`;
      row.appendChild(el("span", "badge", label));
    });
    if (!btRows.length && !peripherals.length) {
      row.appendChild(el("span", "hint", "Pair a Bluetooth speaker in Windows Settings and click Scan Devices."));
    }
    btBanner.appendChild(row);
  }

  const adviceBanner = document.getElementById("routingAdviceBanner");
  if (adviceBanner) {
    const enabledHfp = rows.filter(r => r.enabled && r.is_hands_free);
    const enabledBt = rows.filter(r => r.enabled && r.is_bluetooth);
    const starvedEps = rows.filter(r => r.enabled && Number(r.underruns || 0) > 25);
    if (enabledHfp.length > 0 || enabledBt.length >= 2 || starvedEps.length > 0) {
      adviceBanner.textContent = "";
      adviceBanner.classList.remove("hidden");
      const msgWrap = el("div");
      const actBtn = el("button", "btn btn-primary btn-sm");
      actBtn.type = "button";
      if (enabledHfp.length > 0) {
        const h0 = enabledHfp[0];
        msgWrap.appendChild(el("strong", "", "Hands-Free (HFP) Guard: "));
        msgWrap.appendChild(document.createTextNode(
          `"${h0.name || h0.id}" is using the low-bandwidth 16 kHz mono Hands-Free profile. Switch to Bluetooth Stereo (A2DP) for clean music audio.`));
        actBtn.textContent = "Switch to Stereo";
        actBtn.addEventListener("click", () => {
          api("POST", "/api/copilot/apply", { action_id: "fix_hfp_guard" })
            .then(r => { showToast(r.message || "Switched to Stereo."); lastEndpointSignature = ""; refreshState(); })
            .catch(handleApiErr);
        });
      } else {
        if (enabledBt.length >= 2) {
          msgWrap.appendChild(el("strong", "", "Dual-Bluetooth tip: "));
          msgWrap.appendChild(document.createTextNode(
            `You have ${enabledBt.length} Bluetooth speakers enabled at once. Most Windows PCs share one Bluetooth radio, which can starve the 2nd headset/speaker. For reliable two-speaker playback, pair 1 wired/USB speaker with 1 Bluetooth speaker, or click Re-Sync.`));
        } else {
          const s0 = starvedEps[0];
          msgWrap.appendChild(el("strong", "", "Audio dropout detected: "));
          msgWrap.appendChild(document.createTextNode(
            `"${s0.name || s0.id}" reported ${s0.underruns} buffer underruns. Click Re-Sync Speakers to rebuild its audio buffer.`));
        }
        actBtn.textContent = "Re-Sync Speakers";
        actBtn.addEventListener("click", () => {
          api("POST", "/api/copilot/apply", { action_id: "reinit_endpoints" })
            .then(r => { showToast(r.message || "Speakers re-synced."); refreshState(); })
            .catch(handleApiErr);
        });
      }
      adviceBanner.appendChild(msgWrap);
      adviceBanner.appendChild(actBtn);
    } else {
      adviceBanner.classList.add("hidden");
      adviceBanner.textContent = "";
    }
  }

  if (!list) return;
  if (!rows.length) {
    list.textContent = "";
    list.appendChild(el("div", "hint", "No audio outputs detected yet. Click Scan to check Windows devices."));
    return;
  }

  const hintOnly = list.querySelector(":scope > .hint");
  if (hintOnly) hintOnly.remove();

  const existingById = new Map();
  Array.from(list.children).forEach(node => {
    if (node.dataset && node.dataset.devId) existingById.set(node.dataset.devId, node);
  });

  const keepIds = new Set();
  const isLoopback = !stateObj || stateObj.mode === "loopback";
  rows.forEach(ep => {
    keepIds.add(ep.id);
    const ledCls = ep.is_connected === false ? "led-off" : (ep.enabled ? (ep.is_bluetooth ? "led-bt" : "led-on") : "led-off");
    const roleTag = ep.is_primary && isLoopback
      ? "Windows Source"
      : (ep.is_bluetooth
          ? (ep.is_connected === false ? "BT Offline" : (ep.enabled ? "Mirrored · BT" : "Bluetooth"))
          : (ep.enabled ? "Mirrored" : "Wired"));
    const srText = (ep.sample_rate && ep.sample_rate > 0) ? `${ep.sample_rate} Hz` : "Rate unknown";

    let item = existingById.get(ep.id);
    if (!item) {
      item = el("div", "rail-dev-item");
      item.dataset.devId = ep.id;

      const left = el("div", "rail-dev-left");
      const led = el("span", `led ${ledCls}`);
      led.dataset.role = "led";
      left.appendChild(led);

      const meta = el("div");
      meta.style.minWidth = "0";
      const nameDiv = el("div", "rail-dev-name", ep.name || ep.id);
      nameDiv.dataset.role = "name";
      nameDiv.title = ep.name || ep.id;
      meta.appendChild(nameDiv);
      const subDiv = el("div", "rail-dev-sub", `${roleTag} · ${srText}`);
      subDiv.dataset.role = "sub";
      meta.appendChild(subDiv);
      const mWrap = el("div", "rail-dev-meter");
      const mFill = el("div", "rail-dev-meter-fill");
      mFill.dataset.role = "railMeter";
      mWrap.appendChild(mFill);
      meta.appendChild(mWrap);
      left.appendChild(meta);

      const lbl = el("label", "btn-row");
      lbl.style.flexShrink = "0";
      const srcPill = el("span", "badge badge-accent", "Source");
      srcPill.dataset.role = "srcPill";
      srcPill.title = "Windows plays directly to this speaker; Audio Studio captures it and mirrors to other speakers you turn on";
      const chk = el("input");
      chk.type = "checkbox";
      chk.className = "switch";
      chk.dataset.role = "chk";
      chk.checked = !!ep.enabled;
      chk.disabled = ep.is_connected === false;
      chk.addEventListener("change", e => {
        const curId = item.dataset.devId;
        const curName = item.querySelector('[data-role="name"]').textContent;
        api("POST", "/api/routing/endpoint", { id: curId, enabled: e.target.checked })
          .then(() => {
            showToast(`${e.target.checked ? "Turned on" : "Turned off"} "${curName || curId}"`);
            refreshState();
          })
          .catch(err => {
            e.target.checked = !e.target.checked;
            showToast(err.message, true);
          });
      });
      const showSrcBadge = isLoopback && !!ep.is_primary;
      srcPill.classList.toggle("hidden", !showSrcBadge);
      chk.classList.toggle("hidden", showSrcBadge);
      lbl.appendChild(srcPill);
      lbl.appendChild(chk);

      item.appendChild(left);
      item.appendChild(lbl);
      list.appendChild(item);
    } else {
      const led = item.querySelector('[data-role="led"]');
      const nameDiv = item.querySelector('[data-role="name"]');
      const subDiv = item.querySelector('[data-role="sub"]');
      const rMeter = item.querySelector('[data-role="railMeter"]');
      const srcPill = item.querySelector('[data-role="srcPill"]');
      const chk = item.querySelector('[data-role="chk"]');
      const nextLed = `led ${ledCls}`;
      if (led && led.className !== nextLed) led.className = nextLed;
      const nextName = ep.name || ep.id;
      if (nameDiv && nameDiv.textContent !== nextName) {
        nameDiv.textContent = nextName;
        nameDiv.title = nextName;
      }
      const nextSub = `${roleTag} · ${srText}`;
      if (subDiv && subDiv.textContent !== nextSub) subDiv.textContent = nextSub;
      if (rMeter) {
        const lvl = ep.enabled ? Math.min(100, Math.round(Math.max(Number(ep.peak_left || 0), Number(ep.peak_right || 0)) * 100)) : 0;
        rMeter.style.width = `${lvl}%`;
      }
      const showSrcBadge = isLoopback && !!ep.is_primary;
      if (srcPill) srcPill.classList.toggle("hidden", !showSrcBadge);
      if (chk) {
        chk.classList.toggle("hidden", showSrcBadge);
        if (document.activeElement !== chk) chk.checked = !!ep.enabled;
        chk.disabled = ep.is_connected === false;
      }
    }
  });

  existingById.forEach((node, id) => {
    if (!keepIds.has(id)) node.remove();
  });
}

function renderEndpoints(endpoints) {
  const wrap = document.getElementById("endpointsContainer");
  wrap.textContent = "";
  if (!endpoints.length) {
    const card = el("div", "card");
    card.appendChild(el("div", "hint", 'No audio outputs detected yet. Click "Scan Devices" above to refresh Windows WASAPI endpoints.'));
    wrap.appendChild(card);
    return;
  }
  const isLoopback = !lastState || lastState.mode === "loopback";
  endpoints.forEach(ep => {
    const cls = "endpoint-row"
      + (ep.is_bluetooth ? " is-bt" : "")
      + (ep.is_primary ? " is-primary" : "")
      + (!ep.is_primary && ep.enabled ? " is-mirrored" : "");
    const row = el("div", cls);
    const typeLabel = ep.is_bluetooth
      ? (ep.bt_profile_label || (ep.is_hands_free ? "BT Hands-Free (HFP)" : "Bluetooth"))
      : "Wired";
    const epState = String(ep.state || "").toLowerCase();
    const stateCls = epState === "active" ? "badge-ok" : (epState === "disconnected" || epState === "error" ? "badge-warn" : "");

    const top = el("div", "endpoint-top");
    const infoRow = el("div", "btn-row");
    infoRow.appendChild(el("strong", "", ep.name || ep.id));
    if (ep.is_primary) infoRow.appendChild(el("span", "badge badge-accent", isLoopback ? "Windows Source" : "Primary"));
    else if (ep.enabled) infoRow.appendChild(el("span", "badge badge-ok", "Mirrored"));
    infoRow.appendChild(el("span", `badge ${stateCls}`, epState || "unknown"));
    infoRow.appendChild(el("span", `badge ${ep.is_hands_free ? "badge-warn" : ""}`, typeLabel));
    if (ep.bt_latency_source === "memory") {
      infoRow.appendChild(el("span", "badge badge-accent", "BT Memory Restored"));
    } else if (ep.bt_latency_source === "calibrated") {
      infoRow.appendChild(el("span", "badge badge-ok", "Calibrated"));
    }
    const srText = ep.sample_rate > 0 ? `${ep.sample_rate} Hz` : "Rate unknown";
    infoRow.appendChild(el("span", "mono hint", `${srText} · ${ep.format || "Unknown"} · ${ep.channels || 2}ch`));

    const actRow = el("div", "btn-row");
    const priBtn = el("button", "btn btn-ghost btn-sm", ep.is_primary ? "Current Source" : "Set as Source");
    priBtn.disabled = !!ep.is_primary;
    priBtn.addEventListener("click", () =>
      api("POST", "/api/routing/mode", { primary_device_id: ep.id, follow_windows_default: false }).then(() => {
        showToast(`Capture source set to "${ep.name || ep.id}"`);
        lastEndpointSignature = "";
        refreshState();
      }).catch(err => showToast(err.message, true)));

    if (isLoopback && ep.is_primary) {
      const capTag = el("span", "hint", "Captured directly by Windows");
      actRow.appendChild(priBtn);
      actRow.appendChild(capTag);
    } else {
      const enLbl = el("label", "switch-row");
      const enChk = el("input");
      enChk.type = "checkbox";
      enChk.className = "switch";
      enChk.checked = !!ep.enabled;
      enChk.disabled = ep.is_connected === false;
      enChk.addEventListener("change", e =>
        api("POST", "/api/routing/endpoint", { id: ep.id, enabled: e.target.checked }).then(() => {
          lastEndpointSignature = "";
          refreshState();
        }).catch(err => {
          e.target.checked = !e.target.checked;
          showToast(err.message, true);
        }));
      enLbl.appendChild(enChk);
      enLbl.appendChild(el("span", "", ep.enabled ? "On" : "Off"));
      actRow.appendChild(priBtn);
      actRow.appendChild(enLbl);
    }

    top.appendChild(infoRow);
    top.appendChild(actRow);

    const hwLatTxt = (ep.hardware_latency_ms !== undefined && Number(ep.hardware_latency_ms) >= 0)
      ? `${Number(ep.hardware_latency_ms).toFixed(1)} ms`
      : "—";
    const stats = el("div", "mono hint",
      `Buffer: ${Number(ep.applied_delay_ms || 0).toFixed(1)} ms · HW Queue: ${hwLatTxt} · Drift: ${Number(ep.drift_ppm || 0).toFixed(1)} ppm · Underruns: ${ep.underruns || 0}`);

    const meterRow = el("div", "ep-meter-row");
    meterRow.appendChild(el("span", "mono hint", "Live Output L"));
    const mTrackL = el("div", "ep-meter-track");
    const mFillL = el("div", "ep-meter-fill");
    mFillL.dataset.epMeterL = ep.id;
    mFillL.style.width = `${Math.min(100, Math.round(Number(ep.peak_left || 0) * 100))}%`;
    mTrackL.appendChild(mFillL);
    meterRow.appendChild(mTrackL);
    meterRow.appendChild(el("span", "mono hint", "R"));
    const mTrackR = el("div", "ep-meter-track");
    const mFillR = el("div", "ep-meter-fill");
    mFillR.dataset.epMeterR = ep.id;
    mFillR.style.width = `${Math.min(100, Math.round(Number(ep.peak_right || 0) * 100))}%`;
    mTrackR.appendChild(mFillR);
    meterRow.appendChild(mTrackR);

    const ctrls = el("div", "endpoint-controls");
    const mkInput = (label, attrs, evt, fn) => {
      const l = el("label", "", label);
      const inp = el("input");
      Object.entries(attrs).forEach(([k, v]) => { inp[k] = v; });
      inp.addEventListener(evt, fn);
      l.appendChild(inp);
      return l;
    };
    const mkSelect = (label, options, selectedVal, fn) => {
      const l = el("label", "", label);
      const sel = el("select");
      options.forEach(([val, txt]) => {
        const o = el("option", "", txt);
        o.value = val;
        sel.appendChild(o);
      });
      sel.value = String(selectedVal);
      sel.addEventListener("change", fn);
      l.appendChild(sel);
      return l;
    };

    const curVol = (ep.volume !== undefined) ? Number(ep.volume) : 1.0;
    const curCh = (ep.channel_mode !== undefined) ? ep.channel_mode : 0;
    const curClarity = (ep.clarity !== undefined) ? ep.clarity : 0;

    const volLbl = el("label");
    const volHead = el("span", "", `Volume (${Math.round(curVol * 100)}%)`);
    const volInp = el("input");
    volInp.type = "range";
    volInp.min = "0";
    volInp.max = "1.5";
    volInp.step = "0.05";
    volInp.value = String(curVol);
    let volTimer = null;
    volInp.addEventListener("input", e => {
      const val = Number(e.target.value);
      volHead.textContent = `Volume (${Math.round(val * 100)}%)`;
      clearTimeout(volTimer);
      volTimer = setTimeout(() => {
        api("POST", "/api/routing/endpoint", { id: ep.id, volume: val }).catch(err => showToast(err.message, true));
      }, 60);
    });
    volInp.addEventListener("change", e => {
      clearTimeout(volTimer);
      api("POST", "/api/routing/endpoint", { id: ep.id, volume: Number(e.target.value) }).catch(err => showToast(err.message, true));
    });
    volLbl.appendChild(volHead);
    volLbl.appendChild(volInp);
    ctrls.appendChild(volLbl);

    ctrls.appendChild(mkInput("Delay Offset (ms)", { type: "number", step: "5", value: ep.user_offset_ms || 0 }, "change", e =>
      api("POST", "/api/routing/endpoint", { id: ep.id, user_offset_ms: Number(e.target.value) }).catch(err => showToast(err.message, true))));
    ctrls.appendChild(mkInput("Bluetooth Latency (ms)", { type: "number", step: "10", min: "0", max: "600", value: ep.bluetooth_latency_ms || 0 }, "change", e =>
      api("POST", "/api/routing/endpoint", { id: ep.id, bluetooth_latency_ms: Number(e.target.value) }).catch(err => showToast(err.message, true))));
    ctrls.appendChild(mkSelect("Channel", [["0", "Stereo (L+R)"], ["1", "Mono Sum"], ["2", "Left Only"], ["3", "Right Only"]], curCh, e =>
      api("POST", "/api/routing/endpoint", { id: ep.id, channel_mode: Number(e.target.value) }).catch(err => showToast(err.message, true))));
    ctrls.appendChild(mkSelect("Clarity EQ", [["0", "Off (Natural)"], ["1", "Light"], ["2", "Crisp"]], curClarity, e =>
      api("POST", "/api/routing/endpoint", { id: ep.id, clarity: Number(e.target.value), bypass: Number(e.target.value) === 0 }).catch(err => showToast(err.message, true))));

    const limLbl = el("label", "switch-row");
    const limChk = el("input");
    limChk.type = "checkbox";
    limChk.className = "switch";
    limChk.checked = ep.soft_limiter !== false;
    limChk.addEventListener("change", e =>
      api("POST", "/api/routing/endpoint", { id: ep.id, soft_limiter: e.target.checked }).then(() => {
        showToast(`${ep.name || ep.id}: Clip protection ${e.target.checked ? "enabled" : "disabled"}`);
      }).catch(err => {
        e.target.checked = !e.target.checked;
        showToast(err.message, true);
      }));
    limLbl.appendChild(limChk);
    limLbl.appendChild(el("span", "", "Clip Protection"));
    ctrls.appendChild(limLbl);

    row.appendChild(top);
    row.appendChild(stats);
    row.appendChild(meterRow);
    row.appendChild(ctrls);
    wrap.appendChild(row);
  });
}

let lastSceneSig = "";
function renderScenes(scenes) {
  const list = Array.isArray(scenes) ? scenes : [];
  const sig = list.map(sc => `${sc.id}:${sc.name}:${sc.endpoint_count}`).join("|");
  if (sig === lastSceneSig) return;
  lastSceneSig = sig;

  const bar = document.getElementById("scenesBar");
  const railWrap = document.getElementById("railScenesWrap");
  const railList = document.getElementById("railScenesList");

  const buildChips = (container, allowDelete) => {
    if (!container) return;
    container.textContent = "";
    if (!list.length) {
      if (allowDelete) container.appendChild(el("span", "hint", "No saved scenes yet. Configure your speakers above and save a scene."));
      return;
    }
    list.forEach(sc => {
      const chip = el("div", "scene-chip");
      const applyBtn = el("button", "scene-chip-apply", sc.name);
      applyBtn.type = "button";
      applyBtn.title = `Apply speaker scene "${sc.name}"`;
      applyBtn.addEventListener("click", () => {
        api("POST", "/api/scenes", { action: "apply", id: sc.id }).then(() => {
          showToast(`Applied speaker scene "${sc.name}"`);
          lastEndpointSignature = "";
          refreshState();
        }).catch(handleApiErr);
      });
      chip.appendChild(applyBtn);
      if (allowDelete) {
        const delBtn = el("button", "scene-chip-del", "×");
        delBtn.type = "button";
        delBtn.title = `Delete scene "${sc.name}"`;
        delBtn.addEventListener("click", () => {
          api("POST", "/api/scenes", { action: "delete", id: sc.id }).then(() => {
            showToast(`Deleted scene "${sc.name}"`);
            lastSceneSig = "";
            refreshState();
          }).catch(handleApiErr);
        });
        chip.appendChild(delBtn);
      }
      container.appendChild(chip);
    });
  };

  buildChips(bar, true);
  if (railWrap && railList) {
    railWrap.classList.toggle("hidden", list.length === 0);
    buildChips(railList, false);
  }
}

function renderDiagnosticsTable(endpoints) {
  const wrap = document.getElementById("diagTableWrap");
  wrap.textContent = "";
  const tbl = el("table", "diag-table");
  const thead = el("thead");
  const htr = el("tr");
  ["Endpoint", "Type", "State", "Format", "Drift (ppm)", "Buffer (ms)", "ASRC Ratio", "Underruns", "Recoveries", "Error"]
    .forEach(h => htr.appendChild(el("th", "", h)));
  thead.appendChild(htr);
  tbl.appendChild(thead);

  const tbody = el("tbody");
  endpoints.forEach(ep => {
    const kind = ep.is_bluetooth ? (ep.bt_profile_label || (ep.is_hands_free ? "BT Hands-Free" : "Bluetooth")) : "Wired";
    const srText = ep.sample_rate > 0 ? `${ep.sample_rate} Hz` : "Rate unknown";
    const tr = el("tr");
    [
      ep.name || ep.id,
      kind,
      ep.state,
      `${srText} ${ep.format || ""}`.trim(),
      Number(ep.drift_ppm || 0).toFixed(1),
      Number(ep.buffer_depth_ms || 0).toFixed(2),
      Number(ep.resampling_ratio || 1).toFixed(6),
      String(ep.underruns),
      String(ep.recovery_events),
      ep.last_error || "—"
    ].forEach(cell => tr.appendChild(el("td", "", cell)));
    tbody.appendChild(tr);
  });
  tbl.appendChild(tbody);
  wrap.appendChild(tbl);
}

async function scanDevices(announce = false) {
  try {
    const res = await api(announce ? "POST" : "GET", announce ? "/api/devices/scan" : "/api/devices");
    lastDevices = res.devices || [];
    if (lastState) renderRailDevices(lastState.endpoints, lastDevices, lastState);
    if (announce) {
      const bt = lastDevices.filter(d => d.is_bluetooth && d.is_active);
      showToast(`Found ${lastDevices.filter(d => !d.is_capture).length} output(s) (${bt.length} active Bluetooth).`);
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

    const rawTheme = s.settings.ui_theme || "dark";
    const normTheme = rawTheme === "cyberpunk" ? "dark" : rawTheme;
    document.body.dataset.theme = normTheme;
    const themeSel = document.getElementById("uiThemeSelect");
    if (themeSel && document.activeElement !== themeSel) {
      if (Array.from(themeSel.options).some(o => o.value === normTheme)) {
        themeSel.value = normTheme;
      }
    }

    const followVal = s.settings.follow_windows_default !== false;
    ["railFollowDefaultChk", "followDefaultChk"].forEach(fid => {
      const cb = document.getElementById(fid);
      if (cb && document.activeElement !== cb) cb.checked = followVal;
    });
    const hfpGuardChk = document.getElementById("hfpAutoGuardChk");
    if (hfpGuardChk && document.activeElement !== hfpGuardChk && s.settings.hfp_auto_guard !== undefined) {
      hfpGuardChk.checked = s.settings.hfp_auto_guard !== false;
    }

    const masterVolEl = document.getElementById("masterVolSlider");
    if (masterVolEl && document.activeElement !== masterVolEl && s.master_volume !== undefined) {
      masterVolEl.value = String(s.master_volume);
    }

    const copilotChk = document.getElementById("copilotEnableChk");
    if (copilotChk && document.activeElement !== copilotChk && s.settings.copilot_enabled !== undefined) {
      copilotChk.checked = !!s.settings.copilot_enabled;
    }
    const dlModeEl = document.getElementById("dlModeSelect");
    if (dlModeEl && document.activeElement !== dlModeEl && s.settings.desktop_mode) {
      dlModeEl.value = s.settings.desktop_mode;
    }
    const dlFollowEl = document.getElementById("dlFollowSelect");
    if (dlFollowEl && document.activeElement !== dlFollowEl && s.settings.media_follow_mode) {
      dlFollowEl.value = s.settings.media_follow_mode;
    }
    const dlThemeEl = document.getElementById("dlThemeSelect");
    if (dlThemeEl && document.activeElement !== dlThemeEl && s.settings.theme_index !== undefined) {
      dlThemeEl.value = String(s.settings.theme_index);
    }
    const dlFontEl = document.getElementById("dlFontSlider");
    if (dlFontEl && document.activeElement !== dlFontEl && s.settings.font_scale !== undefined) {
      dlFontEl.value = String(s.settings.font_scale);
      const fv = document.getElementById("dlFontVal");
      if (fv) fv.textContent = `${Number(s.settings.font_scale).toFixed(2)}x`;
    }
    const dlOffEl = document.getElementById("dlOffsetInput");
    if (dlOffEl && document.activeElement !== dlOffEl && s.settings.global_sync_offset_ms !== undefined) {
      dlOffEl.value = String(s.settings.global_sync_offset_ms);
    }

    const totalUnd = s.endpoints.reduce((a, b) => a + b.underruns, 0);
    const activeEps = s.endpoints.filter(e => e.enabled && String(e.state || "").toLowerCase() === "active");
    const maxDelayDiff = activeEps.length > 1
      ? Math.max(...activeEps.map(e => e.applied_delay_ms)) - Math.min(...activeEps.map(e => e.applied_delay_ms))
      : 0;

    const healthDot = document.getElementById("engineHealthDot");
    const pill = document.getElementById("engineStatusPill");
    if (s.paused) {
      healthDot.className = "health-dot paused";
      pill.textContent = "Engine paused";
    } else if (s.engine_errors > 0 && activeEps.length === 0) {
      healthDot.className = "health-dot err";
      pill.textContent = "Audio error";
    } else if (s.endpoints.some(e => e.enabled && String(e.state || "").toLowerCase() === "recovering")) {
      healthDot.className = "health-dot paused";
      pill.textContent = "Recovering";
    } else if (s.endpoints.some(e => e.enabled && String(e.state || "").toLowerCase() === "disconnected")) {
      healthDot.className = "health-dot err";
      pill.textContent = "Device disconnected";
    } else if (activeEps.length === 0) {
      healthDot.className = "health-dot err";
      pill.textContent = "No active output";
    } else {
      healthDot.className = "health-dot";
      pill.textContent = "All systems operational";
    }

    const pauseBtn = document.getElementById("enginePauseBtn");
    pauseBtn.textContent = s.paused ? "Resume" : "Pause";
    pauseBtn.classList.toggle("is-paused", !!s.paused);
    const muteBtn = document.getElementById("masterMuteBtn");
    muteBtn.textContent = s.master_muted ? "Unmute" : "Mute";
    muteBtn.classList.toggle("is-toggled", !!s.master_muted);
    document.getElementById("sidebarClockStat").textContent = `${s.sample_rate > 0 ? s.sample_rate + " Hz" : "Rate unknown"} · ${totalUnd} underruns`;

    document.getElementById("meterL").style.width = `${Math.min(100, s.peak_left * 100)}%`;
    document.getElementById("meterR").style.width = `${Math.min(100, s.peak_right * 100)}%`;
    document.getElementById("transportModeBadge").textContent = s.mode === "loopback" ? "Windows Audio Mirror" : "Studio Player";
    const followBadge = document.getElementById("npFollowBadge");
    if (followBadge) {
      followBadge.textContent = s.mode === "loopback"
        ? (followVal ? "Following Windows Default" : "Pinned Source")
        : (s.instrumental_loaded ? "Track Loaded" : "No Track Loaded");
    }

    const modeLb = document.getElementById("modeLoopbackBtn");
    const modeTr = document.getElementById("modeTransportBtn");
    if (modeLb && modeTr) {
      modeLb.className = s.mode === "loopback" ? "btn btn-sm active-mode" : "btn btn-sm btn-ghost";
      modeTr.className = s.mode === "studio_transport" ? "btn btn-sm active-mode" : "btn btn-sm btn-ghost";
    }

    const pitchEl = document.getElementById("npPitchSlider");
    if (pitchEl && document.activeElement !== pitchEl && s.pitch_semitones !== undefined) {
      pitchEl.value = String(s.pitch_semitones);
      document.getElementById("npPitchVal").textContent = `${s.pitch_semitones} st`;
    }
    const speedEl = document.getElementById("npSpeedSlider");
    if (speedEl && document.activeElement !== speedEl && s.playback_speed !== undefined) {
      speedEl.value = String(s.playback_speed);
      document.getElementById("npSpeedVal").textContent = `${Number(s.playback_speed).toFixed(2)}x`;
    }

    const playIcon = document.getElementById("npPlayIcon");
    if (playIcon) {
      playIcon.textContent = "";
      const p = document.createElementNS("http://www.w3.org/2000/svg", "path");
      p.setAttribute("d", s.transport_playing ? "M6 5h4v14H6zm8 0h4v14h-4z" : "M8 5v14l11-7z");
      playIcon.appendChild(p);
    }

    document.getElementById("npTimeLabel").textContent = `${fmtMs(s.transport_pos_ms)} / ${fmtMs(s.transport_duration_ms)}`;
    const seekEl = document.getElementById("npSeekSlider");
    if (seekEl && s.transport_duration_ms > 0 && document.activeElement !== seekEl) {
      seekEl.value = Math.round((s.transport_pos_ms / s.transport_duration_ms) * 1000);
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
      document.getElementById("npArtist").textContent = "Play any Windows media app or load a track from Music Library";
    }
    document.getElementById("npLyricsBadge").textContent = s.lyrics.state || "idle";

    document.getElementById("micToggleBtn").textContent = s.mic_enabled ? "Disable Mic" : "Enable Mic";
    document.getElementById("micNoteDisplay").textContent = s.mic_note || "--";
    document.getElementById("micHzDisplay").textContent = `${s.mic_pitch_hz.toFixed(1)} Hz · Peak ${s.mic_peak.toFixed(2)}`;
    document.getElementById("npMicNote").textContent = s.mic_note || "--";
    document.getElementById("npMicHz").textContent = `${s.mic_pitch_hz.toFixed(1)} Hz`;
    document.getElementById("npMicStateBadge").textContent = s.mic_enabled ? "Mic Live" : "Mic Off";

    updateCalibrationSelectors(s.endpoints, lastDevices);
    renderCalibrationStatus(s.calibration);

    document.getElementById("railDiagSr").textContent = s.sample_rate > 0 ? `${s.sample_rate} Hz` : "Rate unknown";
    document.getElementById("railDiagEndpoints").textContent = `${activeEps.length} / ${s.endpoints.length}`;
    document.getElementById("railDiagUnderruns").textContent = `${totalUnd}`;
    document.getElementById("railDiagSync").textContent = activeEps.length > 1
      ? `Δ ${maxDelayDiff.toFixed(1)} ms`
      : (activeEps.length === 1 ? "Single Output" : "Idle");
    document.getElementById("railDiagBadge").textContent = s.paused ? "Paused" : (totalUnd > 0 ? "Check" : (activeEps.length > 0 ? "Healthy" : "Standby"));
    document.getElementById("railSyncBadge").textContent = activeEps.length > 0 ? `${activeEps.length} Active` : "Standby";
    document.getElementById("railDriftSummary").textContent = activeEps.length
      ? `${activeEps.length} speaker(s) active · Delay Δ ${maxDelayDiff.toFixed(1)} ms`
      : "Toggle a speaker on above to mirror Windows audio";

    const dropWarn = document.getElementById("recordingDropWarning");
    if (dropWarn) {
      const drops = Number(s.recording_dropped_frames || 0);
      if (drops > 0) {
        dropWarn.textContent = `Warning: ${drops} audio frames dropped during async WAV recording due to disk backpressure.`;
        dropWarn.classList.remove("hidden");
      } else {
        dropWarn.classList.add("hidden");
      }
    }

    drawBars("spectrumCanvas", s.spectrum);
    drawBars("sidebarSpectrumCanvas", s.spectrum, 16);
    renderDiagnosticsTable(s.endpoints);
    renderRailDevices(s.endpoints, lastDevices, s);
    renderScenes(s.scenes);
    renderUpdateStatus(s.update, s.settings);

    const epSig = s.endpoints.map(e => `${e.id}:${e.state}:${e.enabled}:${e.is_primary}:${e.is_bluetooth}:${e.volume}:${e.channel_mode}:${e.clarity}:${e.soft_limiter !== false}`).join("|");
    const routingWrap = document.getElementById("endpointsContainer");
    if (epSig !== lastEndpointSignature && !routingWrap.contains(document.activeElement)) {
      lastEndpointSignature = epSig;
      renderEndpoints(s.endpoints);
    } else {
      s.endpoints.forEach(ep => {
        const esc = (typeof CSS !== "undefined" && typeof CSS.escape === "function")
          ? CSS.escape(ep.id)
          : String(ep.id).replace(/["\\]/g, "\\$&");
        const ml = routingWrap.querySelector(`[data-ep-meter-l="${esc}"]`);
        const mr = routingWrap.querySelector(`[data-ep-meter-r="${esc}"]`);
        if (ml) ml.style.width = `${Math.min(100, Math.round(Number(ep.peak_left || 0) * 100))}%`;
        if (mr) mr.style.width = `${Math.min(100, Math.round(Number(ep.peak_right || 0) * 100))}%`;
      });
    }
  } catch (err) {
    document.getElementById("engineStatusPill").textContent = "Disconnected";
    document.getElementById("engineHealthDot").className = "health-dot err";
    const railBadge = document.getElementById("railDiagBadge");
    if (railBadge) railBadge.textContent = "Offline";
    const railSum = document.getElementById("railDriftSummary");
    if (railSum) railSum.textContent = err && err.message ? `Backend unreachable: ${err.message}` : "Backend unreachable";
  }
}

async function refreshLibrary() {
  try {
    const q = document.getElementById("libSearchInput").value || "";
    const data = await api("GET", `/api/library?q=${encodeURIComponent(q)}`);
    const lib = document.getElementById("libraryList");
    lib.textContent = "";

    if (!data.tracks.length) {
      lib.appendChild(el("div", "hint", "No local tracks imported yet."));
    }

    data.tracks.forEach(t => {
      const row = el("div", "lib-row");
      const top = el("div", "lib-top");
      const info = el("div");
      info.appendChild(el("strong", "", t.title));
      info.appendChild(document.createTextNode(" "));
      info.appendChild(el("span", "hint", t.artist || ""));
      info.appendChild(el("div", "mono hint",
        `Karaoke: ${t.karaoke_status}${t.karaoke_method ? " (" + t.karaoke_method + ")" : ""} · Lyrics: ${t.lyrics_status}`));
      if (t.karaoke_error) {
        const errDiv = el("div", "mono", t.karaoke_error);
        errDiv.style.color = "var(--err)";
        info.appendChild(errDiv);
      }

      const btns = el("div", "btn-row");
      const playB = el("button", "btn btn-primary btn-sm", "Play");
      playB.addEventListener("click", async () => {
        try {
          await api("POST", "/api/transport/load", { track_id: t.id });
          showToast(`Playing "${t.title}"`);
        } catch (e) { showToast(e.message, true); }
      });
      const instB = el("button", "btn btn-ghost btn-sm", "Create Instrumental");
      instB.addEventListener("click", async () => {
        try {
          showToast(`Running Centre-Vocal Reduction on "${t.title}"...`);
          const res = await api("POST", "/api/karaoke/process", { track_id: t.id });
          showToast(`Instrumental ready (${res.method}).`);
          refreshLibrary();
        } catch (e) { showToast(e.message, true); refreshLibrary(); }
      });
      const qB = el("button", "btn btn-ghost btn-sm", "+ Queue");
      qB.addEventListener("click", async () => {
        try {
          await api("POST", "/api/queue", { action: "add", track_id: t.id });
          refreshLibrary();
        } catch (e) { handleApiErr(e); }
      });
      const delB = el("button", "btn btn-ghost btn-sm", "Delete");
      delB.addEventListener("click", async () => {
        try {
          await api("DELETE", `/api/library/${encodeURIComponent(t.id)}`);
          refreshLibrary();
        } catch (e) { handleApiErr(e); }
      });
      btns.appendChild(playB);
      btns.appendChild(instB);
      btns.appendChild(qB);
      btns.appendChild(delB);

      top.appendChild(info);
      top.appendChild(btns);
      row.appendChild(top);
      lib.appendChild(row);
    });

    const qWrap = document.getElementById("queueList");
    qWrap.textContent = "";
    if (!data.queue.length) {
      qWrap.appendChild(el("div", "hint", "Party queue is empty."));
    } else {
      data.queue.forEach((t, idx) => {
        const div = el("div", "lib-row");
        const top = el("div", "lib-top");
        const sp = el("span");
        sp.appendChild(document.createTextNode(`${idx + 1}. `));
        sp.appendChild(el("strong", "", t.title));
        sp.appendChild(document.createTextNode(` (${t.artist || "Unknown"})`));
        top.appendChild(sp);
        div.appendChild(top);
        qWrap.appendChild(div);
      });
    }

    const cWrap = document.getElementById("catalogList");
    cWrap.textContent = "";
    (data.catalog || []).slice(0, 12).forEach(t => {
      const div = el("div", "lib-row");
      const top = el("div", "lib-top");
      const info = el("div");
      info.appendChild(el("strong", "", t.title));
      info.appendChild(document.createTextNode(" "));
      info.appendChild(el("span", "mono hint", `${t.artist} · ${t.genre}`));
      const a = el("a", "btn btn-ghost btn-sm", "Open");
      a.href = safeExternalHttpUrl(t.external_url);
      a.target = "_blank";
      a.rel = "noopener noreferrer";
      top.appendChild(info);
      top.appendChild(a);
      div.appendChild(top);
      cWrap.appendChild(div);
    });
  } catch (e) {
    const lib = document.getElementById("libraryList");
    if (lib) lib.appendChild(el("div", "hint", `Could not load library: ${e.message}`));
  }
}

// Wire transport & overview controls
document.getElementById("masterVolSlider").addEventListener("input", e =>
  api("POST", "/api/transport/control", { master_volume: Number(e.target.value) }).catch(handleApiErr));
document.getElementById("masterMuteBtn").addEventListener("click", () =>
  api("POST", "/api/transport/control", { master_muted: !(lastState && lastState.master_muted) }).catch(handleApiErr));
document.getElementById("enginePauseBtn").addEventListener("click", () =>
  api("POST", "/api/routing/mode", { paused: !(lastState && lastState.paused) }).catch(handleApiErr));

document.getElementById("npPlayBtn").addEventListener("click", () => {
  if (lastState && !lastState.instrumental_loaded) {
    showToast("Import and play a track in Music Library to use Studio Player.", false);
    return;
  }
  api("POST", "/api/transport/control", { playing: !(lastState && lastState.transport_playing) }).catch(handleApiErr);
});
document.getElementById("npPrevBtn").addEventListener("click", () => {
  if (lastState && !lastState.instrumental_loaded) return;
  api("POST", "/api/transport/control", { seek_ms: 0 }).catch(handleApiErr);
});
document.getElementById("npNextBtn").addEventListener("click", () =>
  api("POST", "/api/queue", { action: "next" }).then(r => { showToast(`Playing "${r.title}"`); refreshLibrary(); }).catch(handleApiErr));

document.getElementById("npSeekSlider").addEventListener("change", e => {
  if (!lastState || !lastState.transport_duration_ms) return;
  const ms = (Number(e.target.value) / 1000) * lastState.transport_duration_ms;
  api("POST", "/api/transport/control", { seek_ms: ms }).catch(handleApiErr);
});
document.getElementById("npSpeedSlider").addEventListener("input", e => {
  document.getElementById("npSpeedVal").textContent = `${Number(e.target.value).toFixed(2)}x`;
  api("POST", "/api/transport/control", { speed: Number(e.target.value) }).catch(handleApiErr);
});
document.getElementById("npPitchSlider").addEventListener("input", e => {
  document.getElementById("npPitchVal").textContent = `${e.target.value} st`;
  api("POST", "/api/transport/control", { pitch: Number(e.target.value) }).catch(handleApiErr);
});
document.getElementById("npVocalSlider").addEventListener("input", e => {
  const v = Number(e.target.value);
  setVocalUi(v);
  api("POST", "/api/transport/control", { vocal_mix: v }).catch(handleApiErr);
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
    api("POST", "/api/transport/control", { vocal_mix: v }).catch(handleApiErr);
  });
});
document.getElementById("openKaraokeQuickBtn").addEventListener("click", () => activateTab("karaoke"));

// Follow Windows default toggles
["railFollowDefaultChk", "followDefaultChk"].forEach(fid => {
  const cb = document.getElementById(fid);
  if (!cb) return;
  cb.addEventListener("change", e => {
    const val = e.target.checked;
    api("POST", "/api/routing/mode", { follow_windows_default: val })
      .then(() => {
        showToast(val ? "Following Windows Default output" : "Source speaker pinned");
        lastEndpointSignature = "";
        refreshState();
      })
      .catch(err => {
        e.target.checked = !val;
        handleApiErr(err);
      });
  });
});

const hfpGuardEl = document.getElementById("hfpAutoGuardChk");
if (hfpGuardEl) {
  hfpGuardEl.addEventListener("change", e => {
    const val = e.target.checked;
    api("POST", "/api/settings", { hfp_auto_guard: val })
      .then(() => showToast(val ? "HFP Auto-Guard enabled (prefers Stereo A2DP)" : "HFP Auto-Guard disabled"))
      .catch(err => {
        e.target.checked = !val;
        handleApiErr(err);
      });
  });
}

// Device scan & routing buttons
document.getElementById("scanDevicesBtn").addEventListener("click", () => scanDevices(true));
document.getElementById("railScanBtBtn").addEventListener("click", () => scanDevices(true));
document.getElementById("railTestChimeBtn").addEventListener("click", () =>
  api("POST", "/api/routing/test-tone").then(() => showToast("Playing stereo sync test chime...")).catch(handleApiErr));

document.getElementById("modeLoopbackBtn").addEventListener("click", () =>
  api("POST", "/api/routing/mode", { mode: "loopback" }).then(() => {
    showToast("Switched to Windows Audio Mirror");
    refreshState();
  }).catch(handleApiErr));
document.getElementById("modeTransportBtn").addEventListener("click", () =>
  api("POST", "/api/routing/mode", { mode: "studio_transport" }).then(() => {
    showToast("Switched to Studio Player");
    refreshState();
  }).catch(handleApiErr));
document.getElementById("syncToneBtn").addEventListener("click", () =>
  api("POST", "/api/routing/test-tone").then(() => showToast("Playing stereo sync test chime...")).catch(handleApiErr));
document.getElementById("calibrateBtn").addEventListener("click", () => {
  const refSel = document.getElementById("calRefSelect");
  const refId = refSel ? refSel.value : "";
  const targetId = document.getElementById("calTargetSelect").value;
  const micId = document.getElementById("calMicSelect").value;
  api("POST", "/api/routing/calibrate", {
    action: "start",
    reference_endpoint_id: refId,
    target_endpoint_id: targetId,
    mic_device_id: micId
  }).then(r => showToast(r.note || "Acoustic calibration started.")).catch(handleApiErr);
});
document.getElementById("calCancelBtn").addEventListener("click", () =>
  api("POST", "/api/routing/calibrate", { action: "cancel" }).then(r => showToast(r.note)).catch(handleApiErr));
document.getElementById("calApplyBtn").addEventListener("click", () => {
  api("POST", "/api/routing/calibrate", {
    action: "apply"
  }).then(r => {
    showToast(`Applied measured offset: ${Number(r.applied_offset_ms || 0).toFixed(1)} ms`);
    refreshState();
  }).catch(handleApiErr);
});
document.getElementById("calUndoBtn").addEventListener("click", () => {
  api("POST", "/api/routing/calibrate", { action: "undo" }).then(r => {
    showToast(r.note || "Restored previous offsets.");
    refreshState();
  }).catch(handleApiErr);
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
  }).then(() => showToast("Desktop lyrics settings saved.")).catch(handleApiErr));
document.getElementById("dlRetryBtn").addEventListener("click", () =>
  api("POST", "/api/lyrics/desktop", { retry_attach: true }).then(() => showToast("Triggered wallpaper attachment retry.")).catch(handleApiErr));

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
      stage.textContent = "";
      stage.appendChild(el("div", "lyric-muted", "Play music on Windows or search LRCLIB in Desktop Lyrics to display timed lines."));
      if (miniPrev) miniPrev.textContent = "No active synced lines yet";
      return;
    }

    stage.textContent = "";
    l.lines.forEach((line, idx) => {
      const div = el("div", "lyric-line" + (idx === l.active_index ? " active" : ""), line.text || "♪");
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
  } catch (e) {
    const stage = document.getElementById("npLyricsStage");
    if (stage && !stage.children.length) {
      stage.appendChild(el("div", "lyric-muted", `Lyrics unavailable: ${e.message}`));
    }
  }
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
    box.textContent = "";
    res.lines.forEach(l => {
      const row = el("div", "lyric-line");
      row.appendChild(el("span", "mono", `[${fmtMs(l.t_ms)}]`));
      row.appendChild(document.createTextNode(" " + (l.text || "")));
      box.appendChild(row);
    });
  } catch (e) {
    lastLookupLrc = null;
    box.textContent = "";
    box.appendChild(el("div", "lyric-muted", e.message));
  }
});

document.getElementById("lrcSaveActiveBtn").addEventListener("click", async () => {
  try {
    if (!activeTrackId) return showToast("Load a local track into Studio Player first.", true);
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
  } catch (e) { handleApiErr(e); }
});

document.getElementById("saveCustomLrcBtn").addEventListener("click", async () => {
  try {
    if (!activeTrackId) return showToast("Load a local track into Studio Player first.", true);
    const txt = document.getElementById("customLrcInput").value;
    if (!txt.trim()) return showToast("Paste LRC or plain lyrics first.", true);
    const synced = /\[\d{1,2}:\d{2}/.test(txt);
    await api("POST", "/api/library/lyrics", { track_id: activeTrackId, lyrics: txt, synced, source: "manual" });
    showToast("Saved custom lyrics to active track.");
    refreshLyrics();
    refreshLibrary();
  } catch (e) { handleApiErr(e); }
});

document.getElementById("exportDiagBtn").addEventListener("click", async () => {
  try {
    const r = await api("GET", "/api/diagnostics/report");
    const box = document.getElementById("diagReportBox");
    box.textContent = r.report;
    box.classList.remove("hidden");
    showToast("Generated diagnostic report.");
  } catch (e) { showToast(e.message, true); }
});

function pushMicParams(forceEnabled = null) {
  const gain = Number(document.getElementById("micGainSlider").value);
  const rev = Number(document.getElementById("micReverbSlider").value);
  const gVal = document.getElementById("micGainVal");
  const rVal = document.getElementById("micReverbVal");
  if (gVal) gVal.textContent = `${gain.toFixed(2)}x`;
  if (rVal) rVal.textContent = `${Math.round(rev * 100)}%`;
  const enabled = forceEnabled !== null ? forceEnabled : !!(lastState && lastState.mic_enabled);
  return api("POST", "/api/karaoke/mic", {
    enabled,
    fx_mode: Number(document.getElementById("micFxSelect").value),
    gain,
    reverb_mix: rev
  });
}

document.getElementById("micToggleBtn").addEventListener("click", () =>
  pushMicParams(!(lastState && lastState.mic_enabled)).then(refreshState).catch(e => showToast(e.message, true)));
document.getElementById("micFxSelect").addEventListener("change", () =>
  pushMicParams().catch(e => showToast(e.message, true)));
document.getElementById("micGainSlider").addEventListener("input", () =>
  pushMicParams().catch(e => showToast(e.message, true)));
document.getElementById("micReverbSlider").addEventListener("input", () =>
  pushMicParams().catch(e => showToast(e.message, true)));

document.getElementById("recStartBtn").addEventListener("click", () =>
  api("POST", "/api/karaoke/record", { action: "start" }).then(r => showToast(`Recording WAV to ${r.path}`)).catch(e => showToast(e.message, true)));
document.getElementById("recStopBtn").addEventListener("click", () =>
  api("POST", "/api/karaoke/record", { action: "stop" }).then(() => showToast("Recording saved.")).catch(e => showToast(e.message, true)));

const saveSceneBtn = document.getElementById("saveSceneBtn");
if (saveSceneBtn) {
  saveSceneBtn.addEventListener("click", () => {
    const inp = document.getElementById("sceneNameInput");
    const name = inp ? inp.value.trim() : "";
    if (!name) return showToast("Enter a scene name first.", true);
    api("POST", "/api/scenes", { action: "save", name }).then(res => {
      if (inp) inp.value = "";
      lastSceneSig = "";
      showToast(`Saved speaker scene "${res.name || name}"`);
      refreshState();
    }).catch(handleApiErr);
  });
}

function formatImportToast(res) {
  if (res.is_folder) {
    const parts = [`Imported ${res.imported_count || 0} track(s) from folder`];
    if (res.skipped_existing > 0) parts.push(`${res.skipped_existing} already in library`);
    if (res.failed_count > 0) parts.push(`${res.failed_count} skipped/failed`);
    return parts.join(" · ");
  }
  if (res.is_batch) {
    return `Imported ${res.imported_count || 0} selected track(s)` + (res.failed_count > 0 ? ` (${res.failed_count} failed)` : "");
  }
  return `Imported "${res.title}"`;
}

const importBrowseBtn = document.getElementById("importBrowseBtn");
if (importBrowseBtn) {
  importBrowseBtn.addEventListener("click", async () => {
    try {
      const res = await api("POST", "/api/library/pick-file", {});
      if (!res.cancelled && Array.isArray(res.file_paths) && res.file_paths.length > 1) {
        showToast(`Importing ${res.file_paths.length} selected audio files...`);
        const imp = await api("POST", "/api/library/import", { file_paths: res.file_paths });
        showToast(formatImportToast(imp));
        refreshLibrary();
      } else if (!res.cancelled && res.file_path) {
        document.getElementById("importPathInput").value = res.file_path;
      }
    } catch (e) {
      showToast(e.message, true);
    }
  });
}

const importFolderBtn = document.getElementById("importFolderBtn");
if (importFolderBtn) {
  importFolderBtn.addEventListener("click", async () => {
    try {
      const res = await api("POST", "/api/library/pick-folder", {});
      if (!res.cancelled && res.folder_path) {
        document.getElementById("importPathInput").value = res.folder_path;
        const recursiveChk = document.getElementById("importRecursiveChk");
        const recursive = recursiveChk ? recursiveChk.checked : true;
        showToast("Scanning & importing folder...");
        const imp = await api("POST", "/api/library/import-folder", {
          folder_path: res.folder_path,
          recursive
        });
        showToast(formatImportToast(imp));
        refreshLibrary();
      }
    } catch (e) {
      showToast(e.message, true);
    }
  });
}

document.getElementById("importBtn").addEventListener("click", async () => {
  try {
    const recursiveChk = document.getElementById("importRecursiveChk");
    const res = await api("POST", "/api/library/import", {
      file_path: document.getElementById("importPathInput").value.trim(),
      title: document.getElementById("importTitleInput").value.trim(),
      artist: document.getElementById("importArtistInput").value.trim(),
      recursive: recursiveChk ? recursiveChk.checked : true
    });
    showToast(formatImportToast(res));
    refreshLibrary();
  } catch (e) { showToast(e.message, true); }
});
document.getElementById("libSearchInput").addEventListener("input", refreshLibrary);
document.getElementById("queueNextBtn").addEventListener("click", () =>
  api("POST", "/api/queue", { action: "next" }).then(r => { showToast(`Playing "${r.title}"`); refreshLibrary(); }).catch(e => showToast(e.message, true)));
document.getElementById("queueClearBtn").addEventListener("click", () =>
  api("POST", "/api/queue", { action: "clear" }).then(refreshLibrary).catch(handleApiErr));

async function askCopilot(question) {
  const box = document.getElementById("copilotAnswerBox");
  const actRow = document.getElementById("copilotActionsRow");
  const techDetails = document.getElementById("copilotTechDetails");
  const rawDiag = document.getElementById("copilotRawDiag");
  actRow.textContent = "";
  try {
    const res = await api("POST", "/api/copilot/ask", { question });
    const header = res.used_local_llm ? `[Local AI: ${res.model_used}]\n\n` : "";
    box.textContent = `${header}${res.answer}`;
    if (techDetails && rawDiag) {
      if (res.diagnostic_summary) {
        rawDiag.textContent = res.diagnostic_summary;
        techDetails.classList.remove("hidden");
      } else {
        techDetails.classList.add("hidden");
      }
    }

    (res.suggested_actions || []).forEach(a => {
      const b = document.createElement("button");
      b.className = "btn btn-primary btn-sm";
      b.textContent = a.label;
      b.title = a.description;
      b.addEventListener("click", async () => {
        try {
          if (a.requires_confirmation && !confirm(`${a.label}\n\n${a.description}\n\nApply this repair now?`)) return;
          const applyRes = await api("POST", "/api/copilot/apply", { action_id: a.id });
          showToast(applyRes.message);
          refreshState();
        } catch (e) { handleApiErr(e); }
      });
      actRow.appendChild(b);
    });
  } catch (e) {
    box.textContent = `Diagnostic error: ${e.message}`;
  }
}

document.querySelectorAll(".copilot-q").forEach(b => b.addEventListener("click", () => askCopilot(b.dataset.q)));
document.getElementById("copilotAskBtn").addEventListener("click", () =>
  askCopilot(document.getElementById("copilotQuestionInput").value.trim()));
document.getElementById("copilotQuestionInput").addEventListener("keydown", e => {
  if (e.key === "Enter") {
    e.preventDefault();
    askCopilot(e.target.value.trim());
  }
});

document.getElementById("copilotEnableChk").addEventListener("change", e =>
  api("POST", "/api/settings", { copilot_enabled: e.target.checked })
    .then(() => showToast("AI preference updated."))
    .catch(err => { e.target.checked = !e.target.checked; handleApiErr(err); }));
document.getElementById("copilotSaveCfgBtn").addEventListener("click", () => {
  const bk = document.getElementById("copilotBackendSelect").value;
  const ep = document.getElementById("copilotEndpointInput").value.trim();
  const mdl = document.getElementById("copilotModelInput").value.trim();
  api("POST", "/api/settings", {
    copilot_backend: bk,
    copilot_endpoint: ep,
    copilot_model: mdl
  }).then(() => {
    showToast("Saved local AI settings.");
    refreshCopilotStatus();
  }).catch(e => showToast(e.message, true));
});
document.getElementById("uiThemeSelect").addEventListener("change", e =>
  api("POST", "/api/settings", { ui_theme: e.target.value }).then(refreshState).catch(handleApiErr));

document.getElementById("whisperSaveBtn").addEventListener("click", () => {
  const exe = document.getElementById("whisperExeInput").value.trim();
  const mdl = document.getElementById("whisperModelInput").value.trim();
  api("POST", "/api/settings", { whisper_exe_path: exe, whisper_model_path: mdl })
    .then(() => { showToast("Saved Whisper paths."); refreshCopilotStatus(); })
    .catch(handleApiErr);
});
document.getElementById("whisperTranscribeBtn").addEventListener("click", () => {
  if (!activeTrackId) return showToast("Load a local track into Studio Player first.", true);
  showToast("Running local whisper.cpp transcription...");
  api("POST", "/api/whisper/transcribe", { track_id: activeTrackId })
    .then(() => {
      showToast("Whisper draft saved as Unverified AI Transcript.");
      refreshLyrics();
      refreshLibrary();
    }).catch(handleApiErr);
});

function refreshCopilotStatus() {
  api("GET", "/api/copilot/status").then(d => {
    const bkSel = document.getElementById("copilotBackendSelect");
    const epInp = document.getElementById("copilotEndpointInput");
    const mdlInp = document.getElementById("copilotModelInput");
    if (bkSel && d.backend) bkSel.value = d.backend;
    if (epInp && !epInp.matches(":focus") && d.endpoint !== undefined) epInp.value = d.endpoint;
    if (mdlInp && !mdlInp.matches(":focus") && d.model !== undefined) mdlInp.value = d.model;
    const wExe = document.getElementById("whisperExeInput");
    const wMdl = document.getElementById("whisperModelInput");
    const wStat = document.getElementById("whisperStatusText");
    if (wExe && document.activeElement !== wExe && d.whisper_exe_path !== undefined) wExe.value = d.whisper_exe_path;
    if (wMdl && document.activeElement !== wMdl && d.whisper_model_path !== undefined) wMdl.value = d.whisper_model_path;
    if (wStat) {
      wStat.textContent = d.whisper_supported === false
        ? "Unavailable on Linux (Windows runtime required for whisper.cpp execution)."
        : (d.whisper_configured
            ? "Configured — outputs are tagged Unverified AI Transcript until reviewed."
            : "Not configured — set local whisper-cli.exe and GGML model paths below.");
    }
    document.getElementById("copilotProbeInfo").textContent =
      `Built-in Offline Troubleshooter: Ready (no AI required). Optional local AI — ` +
      `Ollama (${d.ollama_endpoint || "127.0.0.1:11434"}): ${d.ollama_reachable ? "Connected (" + (d.installed_models || []).join(", ") + ")" : "Not running"} · ` +
      `llama.cpp (${d.llama_cpp_endpoint || "127.0.0.1:8080"}): ${d.llama_cpp_reachable ? "Connected" : "Not running"}`;
  }).catch(err => {
    const probe = document.getElementById("copilotProbeInfo");
    if (probe) probe.textContent = `Status unavailable: ${err.message}`;
  });
}
refreshCopilotStatus();

function renderUpdateStatus(upd, settings) {
  if (!upd) return;
  const ver = upd.current_version || "1.2.1-dev";
  const chan = upd.current_channel || "development";
  const verTag = document.getElementById("sidebarVersionTag");
  const badge = document.getElementById("updateVersionBadge");
  const msgEl = document.getElementById("updateStatusMsg");
  const metaEl = document.getElementById("updateMetaLine");
  const progWrap = document.getElementById("updateProgressWrap");
  const progFill = document.getElementById("updateProgressFill");
  const progPct = document.getElementById("updateProgressPct");
  const checkBtn = document.getElementById("checkUpdatesBtn");
  const instBtn = document.getElementById("installUpdateBtn");
  const cancelBtn = document.getElementById("cancelUpdateBtn");
  const notesLink = document.getElementById("updateReleaseNotesLink");
  const hdrBtn = document.getElementById("headerUpdateBtn");

  if (verTag) verTag.textContent = `v${ver}`;
  if (badge) badge.textContent = `v${ver}`;
  if (msgEl) {
    msgEl.textContent = upd.last_error
      ? `Update notice: ${upd.last_error}`
      : (upd.message || "Ready to check GitHub Releases for SHA-256 verified updates.");
  }
  if (metaEl) {
    const shaShort = upd.latest_sha256 ? `${upd.latest_sha256.slice(0, 16)}…` : "--";
    metaEl.textContent = `Channel: ${chan} · Latest: ${upd.latest_tag || "--"} · SHA-256: ${shaShort}`;
  }
  if (notesLink && upd.release_notes_url) {
    notesLink.href = upd.release_notes_url;
  }

  const busy = !!upd.busy;
  const isDownloading = upd.state === "downloading" || upd.state === "verifying";
  if (progWrap) progWrap.classList.toggle("hidden", !isDownloading);
  if (progFill) progFill.style.width = `${Math.max(0, Math.min(100, Number(upd.progress_percent || 0)))}%`;
  if (progPct) progPct.textContent = `${Number(upd.progress_percent || 0)}%`;

  if (checkBtn) checkBtn.disabled = busy;
  if (instBtn) {
    instBtn.classList.toggle("hidden", !upd.update_available || busy);
    if (upd.latest_tag) instBtn.textContent = `Download & Install ${upd.latest_tag}`;
  }
  if (cancelBtn) cancelBtn.classList.toggle("hidden", !(busy && isDownloading));

  if (hdrBtn) {
    if (upd.update_available) {
      hdrBtn.classList.remove("hidden");
      hdrBtn.textContent = upd.busy ? `Updating ${upd.progress_percent || 0}%` : `Update ${upd.latest_tag || "Available"}`;
    } else {
      hdrBtn.classList.add("hidden");
    }
  }

  if (settings) {
    const ac = document.getElementById("autoCheckUpdatesChk");
    const ai = document.getElementById("autoInstallUpdatesChk");
    const ip = document.getElementById("includePrereleaseChk");
    if (ac && document.activeElement !== ac && settings.auto_check_updates !== undefined) {
      ac.checked = !!settings.auto_check_updates;
    }
    if (ai && document.activeElement !== ai && settings.auto_install_updates !== undefined) {
      ai.checked = !!settings.auto_install_updates;
    }
    if (ip && document.activeElement !== ip && settings.include_prerelease_updates !== undefined) {
      ip.checked = !!settings.include_prerelease_updates;
    }
  }
}

const hdrUpdateBtn = document.getElementById("headerUpdateBtn");
if (hdrUpdateBtn) {
  hdrUpdateBtn.addEventListener("click", () => activateTab("diagnostics"));
}

const checkUpdatesBtn = document.getElementById("checkUpdatesBtn");
if (checkUpdatesBtn) {
  checkUpdatesBtn.addEventListener("click", () => {
    api("POST", "/api/updates/check", {})
      .then(d => {
        renderUpdateStatus(d.update);
        showToast("Checking GitHub Releases for verified updates...");
      })
      .catch(handleApiErr);
  });
}

const installUpdateBtn = document.getElementById("installUpdateBtn");
if (installUpdateBtn) {
  installUpdateBtn.addEventListener("click", () => {
    api("POST", "/api/updates/install", {})
      .then(d => {
        renderUpdateStatus(d.update);
        showToast("Downloading and verifying SHA-256 of installer...");
      })
      .catch(handleApiErr);
  });
}

const cancelUpdateBtn = document.getElementById("cancelUpdateBtn");
if (cancelUpdateBtn) {
  cancelUpdateBtn.addEventListener("click", () => {
    api("POST", "/api/updates/cancel", {})
      .then(d => {
        renderUpdateStatus(d.update);
        showToast("Cancelling update download...");
      })
      .catch(handleApiErr);
  });
}

[
  ["autoCheckUpdatesChk", "auto_check_updates"],
  ["autoInstallUpdatesChk", "auto_install_updates"],
  ["includePrereleaseChk", "include_prerelease_updates"]
].forEach(([elId, key]) => {
  const elNode = document.getElementById(elId);
  if (!elNode) return;
  elNode.addEventListener("change", e => {
    const payload = {};
    payload[key] = e.target.checked;
    api("POST", "/api/settings", payload)
      .then(() => showToast("Update preference saved."))
      .catch(err => { e.target.checked = !e.target.checked; handleApiErr(err); });
  });
});

document.addEventListener("keydown", e => {
  const tag = (e.target && e.target.tagName) ? e.target.tagName.toUpperCase() : "";
  if (tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT" || (e.target && e.target.isContentEditable)) {
    return;
  }
  if (!lastState) return;
  if (e.code === "Space") {
    if (lastState.instrumental_loaded) {
      e.preventDefault();
      api("POST", "/api/transport/control", { playing: !lastState.transport_playing })
        .then(refreshState).catch(handleApiErr);
    }
  } else if (e.key === "m" || e.key === "M") {
    e.preventDefault();
    api("POST", "/api/transport/control", { master_muted: !lastState.master_muted })
      .then(refreshState).catch(handleApiErr);
  } else if (e.key === "p" || e.key === "P") {
    e.preventDefault();
    api("POST", "/api/routing/mode", { paused: !lastState.paused })
      .then(refreshState).catch(handleApiErr);
  } else if ((e.key === "ArrowLeft" || e.key === "ArrowRight") && lastState.instrumental_loaded && lastState.transport_duration_ms > 0) {
    e.preventDefault();
    const delta = e.key === "ArrowRight" ? 5000 : -5000;
    const target = Math.max(0, Math.min(lastState.transport_duration_ms, (lastState.transport_pos_ms || 0) + delta));
    api("POST", "/api/transport/control", { seek_ms: target })
      .then(refreshState).catch(handleApiErr);
  }
});

refreshState();
scanDevices(false);
refreshLibrary();
refreshLyrics();
setInterval(refreshState, 250);
setInterval(refreshLyrics, 500);
setInterval(() => scanDevices(false), 5000);
