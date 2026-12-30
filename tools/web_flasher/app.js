import { ESPLoader, Transport } from "https://unpkg.com/esptool-js@0.4.5/bundle.js";
import CryptoJS from "https://esm.sh/crypto-js@4.2.0";

const DEFAULT_SLOTS = [
  { id: "bootloader", label: "Bootloader", address: "0x0", url: "./firmware/bootloader.bin", fileName: "", data: null },
  { id: "partitions", label: "Partition Table", address: "0x8000", url: "./firmware/partition-table.bin", fileName: "", data: null },
  { id: "app", label: "Application", address: "0x10000", url: "./firmware/esp32s3_wifi_audio_bridge.bin", fileName: "", data: null },
];

const ui = {
  browserWarning: document.getElementById("browserWarning"),
  connectionStatus: document.getElementById("connectionStatus"),
  connectionStatusText: document.getElementById("connectionStatusText"),
  chipInfo: document.getElementById("chipInfo"),
  baudRate: document.getElementById("baudRate"),
  flashSize: document.getElementById("flashSize"),
  flashMode: document.getElementById("flashMode"),
  flashFreq: document.getElementById("flashFreq"),
  eraseBeforeFlash: document.getElementById("eraseBeforeFlash"),
  connectBtn: document.getElementById("connectBtn"),
  disconnectBtn: document.getElementById("disconnectBtn"),
  eraseBtn: document.getElementById("eraseBtn"),
  loadLocalBtn: document.getElementById("loadLocalBtn"),
  addSlotBtn: document.getElementById("addSlotBtn"),
  firmwareSlots: document.getElementById("firmwareSlots"),
  progressLabel: document.getElementById("progressLabel"),
  progressPercent: document.getElementById("progressPercent"),
  progressBar: document.getElementById("progressBar"),
  flashBtn: document.getElementById("flashBtn"),
  resetBtn: document.getElementById("resetBtn"),
  monitorStartBtn: document.getElementById("monitorStartBtn"),
  monitorStopBtn: document.getElementById("monitorStopBtn"),
  clearLogBtn: document.getElementById("clearLogBtn"),
  consoleLog: document.getElementById("consoleLog"),
  wifiSsid: document.getElementById("wifiSsid"),
  wifiPass: document.getElementById("wifiPass"),
  targetIp: document.getElementById("targetIp"),
  targetPort: document.getElementById("targetPort"),
  togglePassBtn: document.getElementById("togglePassBtn"),
  sendWifiBtn: document.getElementById("sendWifiBtn"),
  readWifiBtn: document.getElementById("readWifiBtn"),
};

let slots = DEFAULT_SLOTS.map((s) => ({ ...s }));
let port = null;
let transport = null;
let esploader = null;
let monitorPort = null;
let monitorReader = null;
let monitorStopRequested = false;

function log(message) {
  ui.consoleLog.textContent += message;
  ui.consoleLog.scrollTop = ui.consoleLog.scrollHeight;
}

function logLine(message) {
  log(`${message}\n`);
}

function setStatus(state, text) {
  ui.connectionStatus.classList.remove("connected", "busy");
  if (state) ui.connectionStatus.classList.add(state);
  ui.connectionStatusText.textContent = text;
}

function setProgress(percent, label) {
  const clamped = Math.max(0, Math.min(100, percent));
  ui.progressBar.style.width = `${clamped.toFixed(1)}%`;
  ui.progressPercent.textContent = `${Math.round(clamped)}%`;
  if (label !== undefined) ui.progressLabel.textContent = label;
}

function updateButtons() {
  const connected = Boolean(esploader);
  const hasAnyFile = slots.some((s) => s.data && s.data.length > 0);
  const monitoring = Boolean(monitorPort);

  ui.connectBtn.disabled = connected || monitoring;
  ui.disconnectBtn.disabled = !connected;
  ui.eraseBtn.disabled = !connected;
  ui.resetBtn.disabled = !connected;
  ui.flashBtn.disabled = !connected || !hasAnyFile;
  ui.monitorStartBtn.disabled = connected || monitoring;
  ui.monitorStopBtn.disabled = !monitoring;
}

function formatBytes(bytes) {
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  return `${(bytes / (1024 * 1024)).toFixed(2)} MB`;
}

function uint8ToBinaryString(u8) {
  const chunkSize = 0x8000;
  let result = "";
  for (let i = 0; i < u8.length; i += chunkSize) {
    const slice = u8.subarray(i, i + chunkSize);
    result += String.fromCharCode.apply(null, slice);
  }
  return result;
}

function parseAddress(addrStr) {
  const trimmed = addrStr.trim();
  const value = trimmed.toLowerCase().startsWith("0x")
    ? parseInt(trimmed, 16)
    : parseInt(trimmed, 10);
  if (!Number.isFinite(value) || value < 0) {
    throw new Error(`Invalid flash offset: "${addrStr}"`);
  }
  return value;
}

const espLoaderTerminal = {
  clean() {
    ui.consoleLog.textContent = "";
  },
  writeLine(data) {
    logLine(data);
  },
  write(data) {
    log(data);
  },
};

function renderSlots() {
  ui.firmwareSlots.innerHTML = "";
  slots.forEach((slot, idx) => {
    const row = document.createElement("div");
    row.className = `slot${slot.data ? " has-file" : ""}`;

    const addrInput = document.createElement("input");
    addrInput.type = "text";
    addrInput.className = "addr-input";
    addrInput.value = slot.address;
    addrInput.title = "Flash offset (e.g. 0x10000)";
    addrInput.addEventListener("input", () => {
      slot.address = addrInput.value;
    });

    const info = document.createElement("div");
    info.className = "slot-file-info";
    const label = document.createElement("div");
    label.className = "slot-label";
    label.textContent = slot.label || `Partition ${idx + 1}`;
    const fileName = document.createElement("div");
    fileName.className = "slot-name";
    fileName.textContent = slot.data
      ? `${slot.fileName} (${formatBytes(slot.data.length)})`
      : "No .bin selected (drop file here)";
    info.append(label, fileName);

    const fileInput = document.createElement("input");
    fileInput.type = "file";
    fileInput.accept = ".bin";
    fileInput.hidden = true;
    fileInput.addEventListener("change", async (e) => {
      const file = e.target.files?.[0];
      if (file) await loadFileIntoSlot(slot, file);
    });

    const pickBtn = document.createElement("button");
    pickBtn.className = "btn small secondary";
    pickBtn.textContent = "Browse";
    pickBtn.addEventListener("click", () => fileInput.click());

    const removeBtn = document.createElement("button");
    removeBtn.className = "btn small secondary";
    removeBtn.textContent = "×";
    removeBtn.title = "Remove slot";
    removeBtn.addEventListener("click", () => {
      if (slots.length > 1) {
        slots.splice(idx, 1);
      } else {
        slot.data = null;
        slot.fileName = "";
      }
      renderSlots();
      updateButtons();
    });

    row.addEventListener("dragover", (e) => {
      e.preventDefault();
      row.classList.add("drag-over");
    });
    row.addEventListener("dragleave", () => row.classList.remove("drag-over"));
    row.addEventListener("drop", async (e) => {
      e.preventDefault();
      row.classList.remove("drag-over");
      const file = e.dataTransfer?.files?.[0];
      if (file) await loadFileIntoSlot(slot, file);
    });

    row.append(addrInput, info, pickBtn, removeBtn, fileInput);
    ui.firmwareSlots.appendChild(row);
  });
}

async function loadFileIntoSlot(slot, file) {
  const buf = await file.arrayBuffer();
  slot.data = uint8ToBinaryString(new Uint8Array(buf));
  slot.fileName = file.name;
  logLine(`[FILE] Loaded ${file.name} (${formatBytes(buf.byteLength)}) at ${slot.address}`);
  renderSlots();
  updateButtons();
}

async function loadLocalFirmware() {
  let loaded = 0;
  for (const slot of slots) {
    if (!slot.url) continue;
    try {
      const res = await fetch(slot.url, { cache: "no-store" });
      if (!res.ok) continue;
      const buf = await res.arrayBuffer();
      slot.data = uint8ToBinaryString(new Uint8Array(buf));
      slot.fileName = slot.url.split("/").pop();
      loaded++;
      logLine(`[AUTO] Loaded ${slot.url} (${formatBytes(buf.byteLength)}) -> ${slot.address}`);
    } catch {
      // Ignore missing optional files
    }
  }
  renderSlots();
  updateButtons();
  if (loaded === 0) {
    logLine("[INFO] No pre-built files found in ./firmware/. Browse/drop .bin files or run: python tools/web_flasher/serve.py --sync-build");
  }
}

async function connect() {
  if (!("serial" in navigator)) return;
  try {
    setStatus("busy", "Connecting...");
    port = await navigator.serial.requestPort();
    transport = new Transport(port, true);
    const baudrate = parseInt(ui.baudRate.value, 10);

    esploader = new ESPLoader({
      transport,
      baudrate,
      romBaudrate: 115200,
      terminal: espLoaderTerminal,
    });

    const chip = await esploader.main();
    ui.chipInfo.textContent = chip || "Connected";
    setStatus("connected", "Connected");
    setProgress(0, `Ready (${chip})`);
    logLine(`[OK] Connected to ${chip} at ${baudrate} baud.`);
  } catch (err) {
    logLine(`[ERROR] Connect failed: ${err?.message || err}`);
    await safeDisconnect();
  } finally {
    updateButtons();
  }
}

async function safeDisconnect() {
  try {
    if (transport) await transport.disconnect();
  } catch {
    // ignore
  }
  port = null;
  transport = null;
  esploader = null;
  ui.chipInfo.textContent = "No device detected";
  setStatus("", "Disconnected");
  updateButtons();
}

async function eraseFlash() {
  if (!esploader) return;
  try {
    setStatus("busy", "Erasing...");
    setProgress(15, "Erasing flash...");
    logLine("[ERASE] Erasing entire flash chip...");
    await esploader.eraseFlash();
    setProgress(100, "Flash erased");
    logLine("[OK] Flash erased successfully.");
    setStatus("connected", "Connected");
  } catch (err) {
    logLine(`[ERROR] Erase failed: ${err?.message || err}`);
    setProgress(0, "Erase failed");
    setStatus("connected", "Connected");
  }
}

async function flashFirmware() {
  if (!esploader) return;
  const activeSlots = slots.filter((s) => s.data && s.data.length > 0);
  if (activeSlots.length === 0) {
    logLine("[WARN] Please load at least one .bin file first.");
    return;
  }

  let fileArray;
  try {
    fileArray = activeSlots.map((s) => ({
      data: s.data,
      address: parseAddress(s.address),
      name: s.fileName || s.label,
    }));
  } catch (err) {
    logLine(`[ERROR] ${err.message}`);
    return;
  }

  try {
    ui.flashBtn.disabled = true;
    ui.eraseBtn.disabled = true;
    setStatus("busy", "Flashing...");

    const totalBytesAll = fileArray.reduce((sum, f) => sum + f.data.length, 0);
    const completedBytesByFile = new Array(fileArray.length).fill(0);

    await esploader.writeFlash({
      fileArray: fileArray.map(({ data, address }) => ({ data, address })),
      flashSize: ui.flashSize.value,
      flashMode: ui.flashMode.value,
      flashFreq: ui.flashFreq.value,
      eraseAll: ui.eraseBeforeFlash.checked,
      compress: true,
      reportProgress(fileIndex, written, total) {
        completedBytesByFile[fileIndex] = written;
        const done = completedBytesByFile.reduce((a, b) => a + b, 0);
        const pct = totalBytesAll > 0 ? (done / totalBytesAll) * 100 : 0;
        const name = fileArray[fileIndex]?.name || `file ${fileIndex + 1}`;
        setProgress(pct, `Writing ${name} (${formatBytes(written)} / ${formatBytes(total)})`);
      },
      calculateMD5Hash(image) {
        return CryptoJS.MD5(CryptoJS.enc.Latin1.parse(image)).toString();
      },
    });

    setProgress(100, "Flash complete! Resetting board...");
    logLine("[OK] Flash complete. Performing hard reset...");
    if (typeof esploader.hardReset === "function") {
      await esploader.hardReset();
    } else if (typeof esploader.after === "function") {
      await esploader.after("hard_reset");
    }
    setProgress(100, "Done! Switch to Serial Monitor to inspect boot logs.");
    setStatus("connected", "Connected");
  } catch (err) {
    logLine(`[ERROR] Flash failed: ${err?.message || err}`);
    setProgress(0, "Flash failed");
    setStatus("connected", "Connected");
  } finally {
    updateButtons();
  }
}

async function resetBoard() {
  if (!esploader) return;
  try {
    if (typeof esploader.hardReset === "function") {
      await esploader.hardReset();
    } else if (transport) {
      await transport.setDTR(false);
      await transport.setRTS(true);
      await new Promise((r) => setTimeout(r, 120));
      await transport.setRTS(false);
    }
    logLine("[OK] Board reset.");
  } catch (err) {
    logLine(`[ERROR] Reset failed: ${err?.message || err}`);
  }
}

async function startMonitor() {
  if (!("serial" in navigator)) return;
  try {
    monitorStopRequested = false;
    monitorPort = await navigator.serial.requestPort();
    await monitorPort.open({ baudRate: 115200 });
    setStatus("connected", "Serial Monitor");
    logLine("[MONITOR] Opened at 115200 baud.");
    updateButtons();

    const decoder = new TextDecoderStream();
    const readableClosed = monitorPort.readable.pipeTo(decoder.writable);
    monitorReader = decoder.readable.getReader();

    while (!monitorStopRequested) {
      const { value, done } = await monitorReader.read();
      if (done) break;
      if (value) log(value);
    }

    await monitorReader.cancel().catch(() => {});
    await readableClosed.catch(() => {});
  } catch (err) {
    if (!monitorStopRequested) {
      logLine(`[MONITOR ERROR] ${err?.message || err}`);
    }
  } finally {
    await stopMonitor();
  }
}

async function stopMonitor() {
  monitorStopRequested = true;
  try {
    if (monitorReader) {
      await monitorReader.cancel();
      monitorReader.releaseLock();
    }
  } catch {
    // ignore
  }
  try {
    if (monitorPort) await monitorPort.close();
  } catch {
    // ignore
  }
  monitorReader = null;
  monitorPort = null;
  if (!esploader) setStatus("", "Disconnected");
  updateButtons();
}

function init() {
  if (!("serial" in navigator)) {
    ui.browserWarning.hidden = false;
    ui.connectBtn.disabled = true;
    ui.monitorStartBtn.disabled = true;
    ui.sendWifiBtn.disabled = true;
    ui.readWifiBtn.disabled = true;
  }

  // Restore last non-secret Wi-Fi config fields
  try {
    const savedSsid = localStorage.getItem("bridge_wifi_ssid");
    const savedIp = localStorage.getItem("bridge_target_ip");
    const savedPort = localStorage.getItem("bridge_target_port");
    if (savedSsid) ui.wifiSsid.value = savedSsid;
    if (savedIp) ui.targetIp.value = savedIp;
    if (savedPort) ui.targetPort.value = savedPort;
  } catch {
    // ignore storage errors
  }

  ui.togglePassBtn.addEventListener("click", () => {
    const showing = ui.wifiPass.type === "text";
    ui.wifiPass.type = showing ? "password" : "text";
    ui.togglePassBtn.textContent = showing ? "Show" : "Hide";
  });
  ui.sendWifiBtn.addEventListener("click", () => sendWifiConfig(false));
  ui.readWifiBtn.addEventListener("click", () => sendWifiConfig(true));

  ui.connectBtn.addEventListener("click", connect);
  ui.disconnectBtn.addEventListener("click", safeDisconnect);
  ui.eraseBtn.addEventListener("click", eraseFlash);
  ui.flashBtn.addEventListener("click", flashFirmware);
  ui.resetBtn.addEventListener("click", resetBoard);
  ui.loadLocalBtn.addEventListener("click", loadLocalFirmware);
  ui.addSlotBtn.addEventListener("click", () => {
    slots.push({
      id: `custom-${Date.now()}`,
      label: "Custom Binary",
      address: "0x10000",
      url: null,
      fileName: "",
      data: null,
    });
    renderSlots();
  });
  ui.monitorStartBtn.addEventListener("click", startMonitor);
  ui.monitorStopBtn.addEventListener("click", stopMonitor);
  ui.clearLogBtn.addEventListener("click", () => {
    ui.consoleLog.textContent = "";
  });

  renderSlots();
  updateButtons();
  logLine("ESP32-S3 Audio Bridge Web Flasher ready.");
  loadLocalFirmware();
}

async function sendSerialLines(lines) {
  let openedTempPort = null;
  let targetPort = monitorPort;

  if (!targetPort) {
    if (esploader) {
      logLine("[INFO] Disconnecting flasher bootloader mode first so we can send UART settings...");
      await safeDisconnect();
    }
    openedTempPort = await navigator.serial.requestPort();
    await openedTempPort.open({ baudRate: 115200 });
    targetPort = openedTempPort;
  }

  const encoder = new TextEncoder();
  const writer = targetPort.writable.getWriter();
  try {
    for (const line of lines) {
      await writer.write(encoder.encode(`${line}\n`));
      await new Promise((r) => setTimeout(r, 80));
    }
  } finally {
    writer.releaseLock();
  }

  if (openedTempPort) {
    // Read brief response from ESP32-S3 before closing
    try {
      const reader = openedTempPort.readable.getReader();
      const decoder = new TextDecoder();
      const deadline = Date.now() + 900;
      while (Date.now() < deadline) {
        const res = await Promise.race([
          reader.read(),
          new Promise((resolve) => setTimeout(() => resolve({ timeout: true }), 250)),
        ]);
        if (res.timeout || res.done) break;
        if (res.value) log(decoder.decode(res.value));
      }
      await reader.cancel().catch(() => {});
      reader.releaseLock();
    } catch {
      // ignore read timeout
    }
    await openedTempPort.close().catch(() => {});
  }
}

async function sendWifiConfig(readOnly) {
  if (!("serial" in navigator)) return;

  try {
    if (readOnly) {
      logLine("[WIFI] Requesting current settings from ESP32-S3...");
      await sendSerialLines(["GET_WIFI"]);
      return;
    }

    const ssid = ui.wifiSsid.value.trim();
    const pass = ui.wifiPass.value;
    const ip = ui.targetIp.value.trim();
    const portNum = parseInt(ui.targetPort.value.trim(), 10);

    if (!ssid) {
      logLine("[WARN] Please enter a Wi-Fi SSID.");
      return;
    }
    if (!/^\d{1,3}(\.\d{1,3}){3}$/.test(ip)) {
      logLine("[WARN] Please enter a valid IPv4 address (e.g. 192.168.1.50).");
      return;
    }
    if (!Number.isFinite(portNum) || portNum < 1024 || portNum > 65535) {
      logLine("[WARN] UDP Port must be between 1024 and 65535.");
      return;
    }

    try {
      localStorage.setItem("bridge_wifi_ssid", ssid);
      localStorage.setItem("bridge_target_ip", ip);
      localStorage.setItem("bridge_target_port", String(portNum));
    } catch {
      // ignore storage errors
    }

    logLine(`[WIFI] Sending settings (SSID=${ssid}, TARGET=${ip}:${portNum})...`);
    await sendSerialLines([
      `WIFI_SSID:${ssid}`,
      `WIFI_PASS:${pass}`,
      `TARGET_IP:${ip}`,
      `TARGET_PORT:${portNum}`,
      "SAVE_WIFI",
    ]);
    logLine("[OK] Settings sent! ESP32-S3 will save to NVS and reboot.");
  } catch (err) {
    logLine(`[WIFI ERROR] ${err?.message || err}`);
  }
}

init();
