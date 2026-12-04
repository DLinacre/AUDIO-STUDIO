#!/usr/bin/env node
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { createRequire } from "node:module";

const require = createRequire(import.meta.url);
let JSDOM;
try {
  ({ JSDOM } = require("/tmp/ui_test_deps/node_modules/jsdom"));
} catch {
  ({ JSDOM } = require("jsdom"));
}

const repoRoot = path.resolve(path.dirname(new URL(import.meta.url).pathname), "..");
const htmlRaw = fs.readFileSync(path.join(repoRoot, "ui", "index.html"), "utf8");
const jsRaw = fs.readFileSync(path.join(repoRoot, "ui", "app.js"), "utf8");

let failNextPost = false;
let simulateOffline = false;
let currentStatePayload = {
  ok: true,
  mode: "loopback",
  paused: false,
  sample_rate: 48000,
  master_volume: 1.0,
  master_muted: false,
  peak_left: 0.25,
  peak_right: 0.22,
  transport_playing: false,
  transport_pos_ms: 0,
  transport_duration_ms: 120000,
  engine_errors: 0,
  recording_active: false,
  recording_dropped_frames: 0,
  bluetooth_adapter: "enabled",
  bluetooth_peripherals: [
    { aep_id: "aep-1", name: "Living Room BT Speaker", link_state: "connected", kind: "audio_output", is_paired: true, render_endpoint_ids: ["ep-bt-2"] },
    { aep_id: "aep-2", name: "MX Master 3", link_state: "connected", kind: "other_peripheral", is_paired: true, render_endpoint_ids: [] }
  ],
  spectrum: new Array(32).fill(0.1),
  mic_enabled: false,
  mic_note: "--",
  mic_pitch_hz: 0.0,
  mic_peak: 0.0,
  settings: { ui_theme: "dark", follow_windows_default: true, copilot_enabled: true },
  lyrics: {
    desktop_phase: "standby",
    desktop_detail: "Waiting for Windows Explorer desktop",
    track_title: "",
    track_artist: "",
    state: "idle"
  },
  calibration: {
    state: "idle",
    phase: "idle",
    valid: false,
    delay_ms: 0,
    reference_arrival_ms: 0,
    target_arrival_ms: 0,
    peak_correlation: 0,
    applied: false,
    can_undo: false,
    message: "Idle"
  },
  endpoints: [
    {
      id: "ep-wired-1",
      name: "Speakers (Realtek Audio)",
      is_primary: true,
      is_bluetooth: false,
      is_hands_free: false,
      is_connected: true,
      enabled: true,
      state: "active",
      sample_rate: 48000,
      channels: 2,
      format: "Float32",
      drift_ppm: 0.2,
      buffer_depth_ms: 20.0,
      resampling_ratio: 1.0,
      endpoint_latency_ms: 10.0,
      hardware_latency_ms: 4.5,
      bluetooth_latency_ms: 0.0,
      bt_latency_source: "none",
      user_offset_ms: 0.0,
      measured_delay_valid: false,
      measured_relative_delay_ms: 0.0,
      total_delay_ms: 10.0,
      applied_delay_ms: 0.0,
      volume: 1.0,
      muted: false,
      channel_mode: 0,
      clarity: 0,
      bypass: true,
      underruns: 0,
      recovery_events: 0,
      last_error: ""
    },
    {
      id: "ep-bt-2",
      name: "Living Room BT Speaker",
      is_primary: false,
      is_bluetooth: true,
      is_hands_free: false,
      bt_profile_label: "Bluetooth Audio — Profile Unknown",
      is_connected: true,
      enabled: true,
      state: "active",
      sample_rate: 0,
      channels: 2,
      format: "PCM16",
      drift_ppm: -1.5,
      buffer_depth_ms: 30.0,
      resampling_ratio: 0.99998,
      endpoint_latency_ms: 24.0,
      hardware_latency_ms: -1.0,
      bluetooth_latency_ms: 0.0,
      bt_latency_source: "none",
      user_offset_ms: 0.0,
      measured_delay_valid: true,
      measured_relative_delay_ms: 92.4,
      total_delay_ms: 24.0,
      applied_delay_ms: 0.0,
      volume: 0.85,
      muted: false,
      channel_mode: 0,
      clarity: 0,
      bypass: true,
      underruns: 0,
      recovery_events: 0,
      last_error: ""
    }
  ]
};

let currentDevicesPayload = {
  ok: true,
  bluetooth_adapter: "enabled",
  devices: [
    { id: "ep-wired-1", name: "Speakers (Realtek Audio)", is_bluetooth: false, is_active: true, is_capture: false, is_default: true, sample_rate: 48000 },
    { id: "ep-bt-2", name: "Living Room BT Speaker", is_bluetooth: true, is_active: true, is_capture: false, is_default: false, sample_rate: 0 },
    { id: "mic-1", name: "USB Condenser Mic", is_capture: true, is_active: true, is_default: true }
  ],
  bluetooth_peripherals: []
};

function makeJsonResponse(obj, status = 200) {
  const txt = JSON.stringify(obj);
  return {
    ok: status >= 200 && status < 300,
    status,
    async text() { return txt; },
    async json() { return obj; }
  };
}

// Strip module/external script tag and inline app.js cleanly for jsdom
const patchedHtml = htmlRaw
  .replace('<script src="app.js"></script>', "")
  .replace("</body>", `<script>window.__STUDIO_TOKEN__="test-token";</script></body>`);

const dom = new JSDOM(patchedHtml, {
  url: "http://127.0.0.1:48221/",
  runScripts: "dangerously",
  pretendToBeVisual: true
});

const { window } = dom;
const errors = [];

window.addEventListener("error", ev => {
  errors.push(`window.error: ${ev.error ? ev.error.stack || ev.error.message : ev.message}`);
});
window.addEventListener("unhandledrejection", ev => {
  errors.push(`unhandledrejection: ${ev.reason && ev.reason.stack ? ev.reason.stack : ev.reason}`);
});
const origConsoleError = window.console.error.bind(window.console);
window.console.error = (...args) => {
  errors.push(`console.error: ${args.join(" ")}`);
  origConsoleError(...args);
};

// Canvas & DOM mocks missing in jsdom
window.HTMLCanvasElement.prototype.getContext = () => ({
  clearRect() {},
  fillRect() {},
  fillStyle: "",
  createLinearGradient: () => ({ addColorStop() {} })
});
window.HTMLElement.prototype.scrollIntoView = () => {};
window.confirm = () => true;

window.fetch = async (url, opts = {}) => {
  if (simulateOffline) throw new Error("Network offline");
  if (failNextPost && (opts.method === "POST" || opts.method === "DELETE")) {
    failNextPost = false;
    return makeJsonResponse({ ok: false, error: "Injected API failure" }, 400);
  }
  const u = String(url);
  if (u.startsWith("/api/state")) return makeJsonResponse(currentStatePayload);
  if (u.startsWith("/api/devices")) return makeJsonResponse(currentDevicesPayload);
  if (u === "/api/library/pick-folder") {
    return makeJsonResponse({ ok: true, cancelled: false, folder_path: "C:\\Music\\PartyMix" });
  }
  if (u === "/api/library/import-folder") {
    return makeJsonResponse({ ok: true, is_folder: true, folder_path: "C:\\Music\\PartyMix", scanned_files: 12, imported_count: 10, skipped_existing: 2, failed_count: 0 });
  }
  if (u.startsWith("/api/library")) {
    return makeJsonResponse({
      ok: true,
      tracks: [
        { id: "trk-1", title: "Test Song", artist: "Tester", karaoke_status: "ready", karaoke_method: "centre_vocal_reduction", lyrics_status: "synced" }
      ],
      queue: []
    });
  }
  if (u.startsWith("/api/lyrics/current")) {
    return makeJsonResponse({ ok: true, track_id: "trk-1", track_offset_ms: 0, active_index: 0, lines: [{ t_ms: 0, text: "Hello world" }] });
  }
  if (u.startsWith("/api/copilot/status")) {
    return makeJsonResponse({ ok: true, backend: "deterministic", endpoint: "", model: "", ollama_reachable: false, llama_cpp_reachable: false, speech_available: false, whisper_supported: false, whisper_configured: false, whisper_exe_path: "", whisper_model_path: "" });
  }
  if (u.startsWith("/api/copilot/ask")) {
    return makeJsonResponse({ ok: true, model_used: "deterministic", answer: "All good.", diagnostic_summary: "48kHz", suggested_actions: [] });
  }
  if (u.startsWith("/api/diagnostics/report")) {
    return makeJsonResponse({ ok: true, report: "Diagnostic report OK" });
  }
  return makeJsonResponse({ ok: true, note: "OK", applied_offset_ms: 0 });
};

// Prevent infinite polling timers from keeping Node alive after tests finish
const activeTimers = [];
const origSetInterval = window.setInterval.bind(window);
window.setInterval = (fn, ms) => {
  const id = origSetInterval(fn, ms);
  activeTimers.push(id);
  return id;
};

// Execute ui/app.js
const scriptEl = window.document.createElement("script");
scriptEl.textContent = jsRaw;
window.document.body.appendChild(scriptEl);

const wait = ms => new Promise(r => setTimeout(r, ms));

await wait(80);

// 1. Verify zero runtime errors on initial bootstrap + scanDevices
assert.equal(errors.length, 0, `Unexpected startup errors:\n${errors.join("\n")}`);

// 2. Verify sample rate is NOT fabricated as 48000 Hz when 0
const btSub = window.document.querySelector('#railDevicesList [data-dev-id="ep-bt-2"] [data-role="sub"]');
assert(btSub, "Expected BT device row in #railDevicesList");
assert(!btSub.textContent.includes("48000 Hz"), `Should not fabricate 48000 Hz when sample_rate is 0: got "${btSub.textContent}"`);
assert(btSub.textContent.includes("Rate unknown"), `Expected "Rate unknown" for unknown sample rate: got "${btSub.textContent}"`);

// 3. Verify incremental #railDevicesList preserves checkbox DOM identity & focus across refreshState polls
const btChkBefore = window.document.querySelector('#railDevicesList [data-dev-id="ep-bt-2"] [data-role="chk"]');
assert(btChkBefore, "Expected checkbox inside #railDevicesList");
btChkBefore.focus();
assert.equal(window.document.activeElement, btChkBefore, "Checkbox should have focus");

await window.refreshState();
await wait(20);
const btChkAfter = window.document.querySelector('#railDevicesList [data-dev-id="ep-bt-2"] [data-role="chk"]');
assert.equal(btChkAfter, btChkBefore, "#railDevicesList checkbox DOM node must NOT be destroyed/rebuilt on poll");
assert.equal(window.document.activeElement, btChkBefore, "#railDevicesList checkbox must retain focus across refreshState");

// 4. Verify all 7 navigation tabs switch cleanly
const tabs = ["now-playing", "routing", "desktop-lyrics", "karaoke", "library", "copilot", "diagnostics"];
for (const tab of tabs) {
  const btn = window.document.querySelector(`.nav-btn[data-tab="${tab}"]`);
  assert(btn, `Missing nav button for tab "${tab}"`);
  btn.click();
  const panel = window.document.getElementById(`tab-${tab}`);
  assert(panel && panel.classList.contains("active"), `Tab panel "tab-${tab}" did not activate`);
}

// 5. Verify zero active outputs NEVER says "All systems operational" / "All Systems Online"
currentStatePayload.endpoints.forEach(e => { e.enabled = false; e.state = "standby"; });
await window.refreshState();
const statusPillZero = window.document.getElementById("engineStatusPill").textContent;
assert.equal(statusPillZero, "No active output", `Expected "No active output", got "${statusPillZero}"`);

// 6. Verify disconnected / offline state is reported honestly
simulateOffline = true;
await window.refreshState();
assert.equal(window.document.getElementById("engineStatusPill").textContent, "Disconnected");
simulateOffline = false;

// 7. Verify API failures in button handlers do NOT cause unhandledrejection
failNextPost = true;
window.document.getElementById("modeLoopbackBtn").click();
await wait(30);
assert.equal(errors.length, 0, `Unhandled error after injected API failure:\n${errors.join("\n")}`);

// 8. Verify Reference+Target calibration selectors, Whisper Linux honesty, & recording drop warning
const calRef = window.document.getElementById("calRefSelect");
const calTgt = window.document.getElementById("calTargetSelect");
assert(calRef && calRef.options.length === 2, "Expected 2 speakers in #calRefSelect");
assert(calTgt && calTgt.options.length === 2, "Expected 2 speakers in #calTargetSelect");
assert(window.document.getElementById("whisperStatusText").textContent.includes("Unavailable on Linux"));

currentStatePayload.recording_dropped_frames = 128;
currentStatePayload.calibration = {
  state: "measured",
  phase: "measured",
  valid: true,
  delay_ms: 92.4,
  reference_arrival_ms: 20.0,
  target_arrival_ms: 112.4,
  peak_correlation: 0.88,
  recommended_delay_endpoint_id: "ep-wired-1",
  recommended_delay_ms: 92.4,
  applied: false,
  can_undo: true,
  message: "Measured"
};
await window.refreshState();
assert(!window.document.getElementById("recordingDropWarning").classList.contains("hidden"));
assert(!window.document.getElementById("calApplyBtn").disabled);
assert(!window.document.getElementById("calUndoBtn").disabled);

// 9. Verify ♥ Show Support link and Auto-Updater UI controls
const supportLink = window.document.getElementById("headerSupportLink");
assert(supportLink && supportLink.getAttribute("href") === "https://www.paypal.me/dlinacre16", "Header Show Support link missing");
const hdrUpdateBtn = window.document.getElementById("headerUpdateBtn");
assert(hdrUpdateBtn && hdrUpdateBtn.classList.contains("hidden"), "Header update button should start hidden");

currentStatePayload.update = {
  current_version: "1.0.0-dev",
  current_channel: "development",
  state: "update_available",
  update_available: true,
  busy: false,
  latest_tag: "v1.0.1",
  latest_sha256: "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
  progress_percent: 0,
  message: "Update v1.0.1 is available."
};
await window.refreshState();
assert(!hdrUpdateBtn.classList.contains("hidden"), "Header update button must appear when update_available=true");
assert(!window.document.getElementById("installUpdateBtn").classList.contains("hidden"), "Install Update button must appear");

// 10. Exercise scan button, follow_windows_default toggle, diagnostic export, copilot ask, whisper save, update check, scenes & browse
const followChk = window.document.getElementById("railFollowDefaultChk");
assert(followChk && followChk.checked === true, "Expected Follow Windows Default checked by default");
followChk.checked = false;
followChk.dispatchEvent(new window.Event("change"));
window.document.getElementById("scanDevicesBtn").click();
window.document.getElementById("exportDiagBtn").click();
window.document.getElementById("copilotAskBtn").click();
window.document.getElementById("whisperSaveBtn").click();
window.document.getElementById("checkUpdatesBtn").click();
currentStatePayload.scenes = [{ id: "desk_only", name: "Desk Only", follow_windows_default: true, endpoint_count: 2 }];
await window.refreshState();
assert(window.document.getElementById("scenesBar").textContent.includes("Desk Only"), "Scene chip missing in #scenesBar");
assert(!window.document.getElementById("railScenesWrap").classList.contains("hidden"), "Rail scenes wrap should show when scenes exist");
assert(window.document.getElementById("importBrowseBtn"), "#importBrowseBtn missing");
const importFolderBtn = window.document.getElementById("importFolderBtn");
const importRecursiveChk = window.document.getElementById("importRecursiveChk");
assert(importFolderBtn, "#importFolderBtn missing");
assert(importRecursiveChk && importRecursiveChk.checked === true, "#importRecursiveChk should default checked");
importFolderBtn.click();
await wait(50);
assert.equal(window.document.getElementById("importPathInput").value, "C:\\Music\\PartyMix", "Add Folder should populate #importPathInput");

// 11. Verify v1.2.0 HFP Auto-Guard toggle, per-speaker live meters, BT Memory badge, and HFP Switch-to-Stereo banner
const hfpChk = window.document.getElementById("hfpAutoGuardChk");
assert(hfpChk && hfpChk.checked === true, "Expected #hfpAutoGuardChk checked by default");
currentStatePayload.endpoints[1].enabled = true;
currentStatePayload.endpoints[1].is_hands_free = true;
currentStatePayload.endpoints[1].bt_latency_source = "memory";
currentStatePayload.endpoints[1].peak_left = 0.64;
currentStatePayload.endpoints[1].peak_right = 0.58;
await window.refreshState();
const epMeterL = window.document.querySelector('[data-ep-meter-l="ep-bt-2"]');
assert(epMeterL && epMeterL.style.width === "64%", `Expected 64% live speaker meter, got "${epMeterL && epMeterL.style.width}"`);
const routingAdvice = window.document.getElementById("routingAdviceBanner");
assert(routingAdvice && !routingAdvice.classList.contains("hidden"), "Expected #routingAdviceBanner visible when HFP active");
assert(routingAdvice.textContent.includes("Switch to Stereo"), "Expected Switch to Stereo button in HFP banner");
assert(window.document.getElementById("endpointsContainer").textContent.includes("BT Memory Restored"), "Expected BT Memory Restored badge");

assert.equal(errors.length, 0, `Errors detected during UI smoke test:\n${errors.join("\n")}`);

activeTimers.forEach(id => window.clearInterval(id));
dom.window.close();
console.log("PASS: ui_smoke_test.mjs verified all 7 tabs, incremental rail DOM, status honesty, and error handling with 0 JS errors.");
