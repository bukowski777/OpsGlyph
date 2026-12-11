"use strict";

const deviceText = (message) => window.opsGlyphI18n.t(message);

const deviceEndpoint = "./api/v1/admin/devices";
const pairForm = document.querySelector("#pair-device");
const pairName = document.querySelector("#device-name");
const pairButton = pairForm.querySelector('button[type="submit"]');
const pairFeedback = document.querySelector("#device-feedback");
const credentialsPanel = document.querySelector("#pairing-credentials");
const credentialId = document.querySelector("#paired-device-id");
const credentialToken = document.querySelector("#paired-device-token");
const pairedDevices = document.querySelector("#paired-devices");
let pairingBusy = false;
let pairedDeviceState = [];

function setDeviceFeedback(message) {
  pairFeedback.dataset.message = message;
  pairFeedback.textContent = deviceText(message);
}

function hideToken() {
  credentialsPanel.hidden = true;
  credentialId.value = "";
  credentialToken.value = "";
}

async function loadDevices() {
  const response = await fetchWithTimeout(deviceEndpoint);
  if (!response.ok) throw new Error(deviceText("Device list unavailable."));
  pairedDeviceState = await response.json();
  renderDevices();
}

function renderDevices() {
  pairedDevices.replaceChildren();
  if (!pairedDeviceState.length) {
    pairedDevices.append(element("li", "device-row", deviceText("No devices paired.")));
    return;
  }
  for (const device of pairedDeviceState) {
    const row = element("li", "device-row");
    const label = element("strong", "", device.name);
    const revoke = element("button", "secondary-button", deviceText("Revoke"));
    revoke.type = "button";
    revoke.setAttribute("aria-label", `${deviceText("Revoke")} ${device.name}`);
    revoke.addEventListener("click", () => {
      if (pairingBusy) return;
      revoke.textContent = deviceText("Confirm revoke");
      revoke.setAttribute("aria-label", `${deviceText("Confirm revoke")} ${device.name}`);
      revoke.addEventListener("click", () => changeDevice("DELETE", device, revoke), { once: true });
    }, { once: true });
    row.append(label, revoke);
    pairedDevices.append(row);
  }
}

async function changeDevice(method, device, button) {
  if (pairingBusy) return;
  pairingBusy = true;
  button.disabled = true;
  pairedDevices.inert = true;
  pairName.disabled = true;
  setDeviceFeedback(method === "POST" ? "Pairing device…" : "Revoking device…");
  try {
    const intent = document.querySelector('meta[name="opsglyph-intent"]').content;
    const path = method === "POST" ? deviceEndpoint : `${deviceEndpoint}/${encodeURIComponent(device.id)}`;
    const response = await fetchWithTimeout(path, {
      method,
      headers: { "X-OpsGlyph-Intent": intent, "Content-Type": "application/json" },
      body: method === "POST" ? JSON.stringify(device) : undefined,
    });
    if (!response.ok) throw new Error(deviceText(response.status === 409 ? "The device limit was reached." : "The change was rejected."));
    if (method === "POST") {
      const credentials = await response.json();
      if (window.location.hash === "#devices") {
        credentialId.value = credentials.id;
        credentialToken.value = credentials.token;
        credentialsPanel.hidden = false;
        pairName.value = "";
      }
      setDeviceFeedback("Device paired.");
    } else {
      hideToken();
      setDeviceFeedback("Device revoked.");
    }
    await loadDevices();
  } catch (error) {
    setDeviceFeedback(error.message);
  } finally {
    pairingBusy = false;
    pairedDevices.inert = false;
    pairName.disabled = false;
    button.disabled = false;
  }
}

pairForm.addEventListener("submit", (event) => {
  event.preventDefault();
  changeDevice("POST", { name: pairName.value }, pairButton);
});
document.querySelector("#dismiss-token").addEventListener("click", hideToken);

function updateDevicePage() {
  if (window.location.hash === "#devices") {
    loadDevices().catch((error) => { setDeviceFeedback(error.message); });
  } else {
    hideToken();
  }
}
window.addEventListener("hashchange", updateDevicePage);
window.addEventListener("opsglyph:localechange", () => {
  renderDevices();
  if (pairFeedback.dataset.message) pairFeedback.textContent = deviceText(pairFeedback.dataset.message);
});
window.addEventListener("pagehide", hideToken);
updateDevicePage();
