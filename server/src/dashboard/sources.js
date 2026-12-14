"use strict";

const sourceText = (message) => window.opsGlyphI18n.t(message);

const sourceEndpoint = "./api/v1/admin/sources";
const sourceForm = document.querySelector("#source-form");
const sourceFormHeading = document.querySelector("#source-form-heading");
const sourceId = document.querySelector("#source-id");
const sourceName = document.querySelector("#source-name");
const sourceUrl = document.querySelector("#source-url");
const sourceAddress = document.querySelector("#source-address");
const sourceStatus = document.querySelector("#source-status");
const sourceInterval = document.querySelector("#source-interval");
const sourceTimeout = document.querySelector("#source-timeout");
const sourceFastConfirmation = document.querySelector("#source-fast-confirmation");
const jsonType = document.querySelector("#source-json-type");
const jsonField = document.querySelector("#source-json-field");
const jsonText = document.querySelector("#source-json-text");
const jsonBoolean = document.querySelector("#source-json-boolean");
const jsonHint = document.querySelector("#source-json-hint");
const sourceFeedback = document.querySelector("#source-feedback");
const sourceList = document.querySelector("#source-admin-list");
const sourceMode = document.querySelector("#sources-mode");
const sourceNotice = document.querySelector("#sources-notice");
const sourceCount = document.querySelector("#source-count");
const saveSource = document.querySelector("#save-source");
const cancelSource = document.querySelector("#cancel-source");
let sourceState = { editable: false, approved_addresses: [], sources: [] };
let editingSource = null;
let sourceBusy = false;

function sourceIntent() {
  return document.querySelector('meta[name="opsglyph-intent"]')?.content || "";
}

function setSourceFeedback(message, error = false) {
  sourceFeedback.dataset.message = message;
  sourceFeedback.textContent = sourceText(message);
  sourceFeedback.dataset.state = error ? "error" : "saved";
}

function validateJsonCheck() {
  const valid = (value, limit) => new TextEncoder().encode(value).length <= limit && !/\p{Cc}/u.test(value);
  jsonField.setCustomValidity(jsonField.value.trim() && valid(jsonField.value, 64)
    ? "" : sourceText("Enter a field name of up to 64 bytes without control characters."));
  jsonText.setCustomValidity(valid(jsonText.value, 128)
    ? "" : sourceText("Enter up to 128 bytes without control characters."));
}

function showJsonCheck() {
  const kind = jsonType.value;
  for (const [input, active] of [[jsonField, kind !== "status"], [jsonText, kind === "text"], [jsonBoolean, kind === "boolean"]]) {
    input.disabled = !active;
    input.parentElement.hidden = !active;
  }
  jsonHint.hidden = kind === "status";
  validateJsonCheck();
}

function resetSourceForm() {
  editingSource = null;
  sourceForm.reset();
  sourceStatus.value = "200";
  sourceInterval.value = "15";
  sourceTimeout.value = "3";
  showJsonCheck();
  sourceId.disabled = false;
  sourceFormHeading.textContent = sourceText("Add HTTP source");
  saveSource.textContent = sourceText("Add source");
  cancelSource.hidden = true;
}

function renderAddressOptions() {
  const selected = sourceAddress.value;
  sourceAddress.replaceChildren();
  for (const address of sourceState.approved_addresses) {
    const option = document.createElement("option");
    option.value = address;
    option.textContent = address;
    sourceAddress.append(option);
  }
  if (sourceState.approved_addresses.includes(selected)) sourceAddress.value = selected;
}

function editSource(source) {
  setSourceFeedback("");
  editingSource = source.id;
  sourceId.value = source.id;
  sourceId.disabled = true;
  sourceName.value = source.name;
  sourceUrl.value = source.url;
  sourceAddress.value = source.approved_address;
  sourceStatus.value = String(source.expected_status);
  sourceInterval.value = String(source.interval_s);
  sourceTimeout.value = String(source.timeout_s);
  sourceFastConfirmation.checked = source.fast_confirmation === true;
  const rule = source.json_check;
  const isBoolean = typeof rule?.equals === "boolean";
  jsonType.value = !rule ? "status" : isBoolean ? "boolean" : "text";
  jsonField.value = rule?.field ?? "";
  jsonText.value = isBoolean ? "" : rule?.equals ?? "";
  jsonBoolean.value = isBoolean ? String(rule.equals) : "true";
  showJsonCheck();
  sourceFormHeading.textContent = `${sourceText("Edit")} ${source.name}`;
  saveSource.textContent = sourceText("Save source");
  cancelSource.hidden = false;
  sourceName.focus();
}

function actionButton(label, action) {
  const button = element("button", "secondary-button", label);
  button.type = "button";
  button.disabled = sourceBusy || !sourceState.editable;
  button.addEventListener("click", action);
  return button;
}

function renderSources() {
  sourceMode.textContent = sourceState.editable ? "LIVE" : "DEMO";
  sourceMode.dataset.mode = sourceState.editable ? "live" : "demo";
  sourceCount.textContent = window.opsGlyphI18n.locale === "fr"
    ? `${sourceState.sources.length} configurée${sourceState.sources.length === 1 ? "" : "s"}`
    : `${sourceState.sources.length} configured`;
  sourceNotice.textContent = sourceState.editable
    ? sourceText("Changes apply immediately to live monitoring. Only bootstrap-approved socket addresses are available.")
    : sourceText("HTTP source management is LIVE-only. DEMO remains an offline fixture replay.");
  sourceForm.inert = sourceBusy || !sourceState.editable;
  sourceForm.hidden = !sourceState.editable;
  document.querySelector("#demo-sources-help").hidden = sourceState.editable;
  renderAddressOptions();
  sourceList.replaceChildren();
  if (!sourceState.sources.length) {
    sourceList.append(element("li", "source-admin-empty", sourceText(sourceState.editable ? "No HTTP sources configured." : "No live sources in DEMO mode.")));
    return;
  }
  for (const source of sourceState.sources) {
    const item = element("li", "source-admin-row");
    const copy = element("div", "source-admin-copy");
    copy.append(
      element("strong", "", source.name),
      element("code", "", source.url),
      element("small", "", window.opsGlyphI18n.locale === "fr"
        ? `${source.approved_address} · HTTP ${source.expected_status} · toutes les ${source.interval_s} s · délai ${source.timeout_s} s`
        : `${source.approved_address} · HTTP ${source.expected_status} · every ${source.interval_s}s · timeout ${source.timeout_s}s`),
    );
    if (source.json_check) {
      copy.append(element("small", "", `${sourceText("JSON field")} · ${source.json_check.field}`));
    }
    if (source.fast_confirmation) {
      copy.append(element("small", "", sourceText("Fast confirmation")));
    }
    const actions = element("div", "source-admin-actions");
    const test = actionButton(sourceText("Test"), () => testSource(source, test));
    const edit = actionButton(sourceText("Edit"), () => editSource(source));
    const remove = actionButton(sourceText("Remove"), () => {
      const confirm = actionButton(sourceText("Confirm remove"), () => removeSource(source.id));
      confirm.setAttribute("aria-label", `${confirm.textContent} ${source.name}`);
      remove.replaceWith(confirm);
      confirm.focus();
    });
    for (const button of [test, edit, remove]) {
      button.setAttribute("aria-label", `${button.textContent} ${source.name}`);
    }
    actions.append(test, edit, remove);
    item.append(copy, actions);
    sourceList.append(item);
  }
}

async function loadSources() {
  const response = await requestJson(sourceEndpoint, { headers: { Accept: "application/json" } });
  if (!response.ok) throw new Error(`${sourceText("Source list returned")} ${response.status}`);
  const value = response.data;
  if (!value || !Array.isArray(value.sources) || !Array.isArray(value.approved_addresses)) {
    throw new Error(sourceText("Source list is invalid"));
  }
  sourceState = value;
  sourceList.inert = false;
  renderSources();
}

async function refreshAfterChange(message) {
  try {
    await loadSources();
    setSourceFeedback(message);
  } catch {
    // The mutation was confirmed. Don't offer actions on a stale list.
    sourceList.inert = true;
    setSourceFeedback("Changes saved. Reload the page to refresh the source list.", true);
  }
}

async function saveSourceChange(event) {
  event.preventDefault();
  if (!sourceState.editable || sourceBusy || !sourceForm.reportValidity()) return;
  const payload = {
    id: sourceId.value,
    name: sourceName.value,
    url: sourceUrl.value,
    approved_address: sourceAddress.value,
    expected_status: Number(sourceStatus.value),
    interval_s: Number(sourceInterval.value),
    timeout_s: Number(sourceTimeout.value),
  };
  if (sourceFastConfirmation.checked) payload.fast_confirmation = true;
  if (jsonType.value !== "status") {
    payload.json_check = {
      field: jsonField.value,
      equals: jsonType.value === "boolean" ? jsonBoolean.value === "true" : jsonText.value,
    };
  }
  const method = editingSource ? "PATCH" : "POST";
  const path = editingSource ? `${sourceEndpoint}/${encodeURIComponent(editingSource)}` : sourceEndpoint;
  sourceBusy = true;
  renderSources();
  setSourceFeedback(editingSource ? "Saving source…" : "Adding source…");
  try {
    const response = await requestJson(path, {
      method,
      headers: { "Content-Type": "application/json", "X-OpsGlyph-Intent": sourceIntent() },
      body: JSON.stringify(payload),
    });
    if (!response.ok) throw new Error(response.status === 422 ? sourceText("The destination is invalid or not operator-approved.") : `${sourceText("Change returned")} ${response.status}`);
    resetSourceForm();
    await refreshAfterChange("Source configuration applied.");
  } catch (error) {
    setSourceFeedback(`${sourceText("Source change not confirmed.")} ${error.message}`, true);
  } finally {
    sourceBusy = false;
    renderSources();
  }
}

async function removeSource(id) {
  if (sourceBusy) return;
  sourceBusy = true;
  renderSources();
  setSourceFeedback("Removing source…");
  try {
    const response = await requestJson(`${sourceEndpoint}/${encodeURIComponent(id)}`, {
      method: "DELETE",
      headers: { "X-OpsGlyph-Intent": sourceIntent() },
    });
    if (!response.ok) throw new Error(`${sourceText("Remove returned")} ${response.status}`);
    if (editingSource === id) resetSourceForm();
    await refreshAfterChange("Source removed.");
  } catch (error) {
    setSourceFeedback(`${sourceText("Source removal not confirmed.")} ${error.message}`, true);
  } finally {
    sourceBusy = false;
    renderSources();
  }
}

async function testSource(source, button) {
  if (sourceBusy) return;
  sourceBusy = true;
  button.disabled = true;
  button.textContent = sourceText("Testing…");
  setSourceFeedback(`Testing ${source.name}…`);
  try {
    const response = await requestJson(`${sourceEndpoint}/${encodeURIComponent(source.id)}/test`, {
      method: "POST",
      headers: { "X-OpsGlyph-Intent": sourceIntent() },
    }, (source.timeout_s ?? 3) * 1000 + REQUEST_TIMEOUT_MS);
    if (!response.ok) throw new Error(`${sourceText("Test returned")} ${response.status}`);
    const result = response.data;
    const latency = Number.isSafeInteger(result.latency_ms)
      ? window.opsGlyphI18n.locale === "fr" ? ` en ${result.latency_ms} ms` : ` in ${result.latency_ms} ms`
      : "";
    const reason = httpReason(result.reason);
    setSourceFeedback(`${source.name} · ${sourceText(result.outcome)}${latency}${reason ? " · " + reason : ""}.`, result.outcome !== "healthy");
  } catch (error) {
    setSourceFeedback(`${sourceText("Test failed.")} ${error.message}`, true);
  } finally {
    sourceBusy = false;
    renderSources();
  }
}

async function updateSourcesPage() {
  if (window.location.hash !== "#sources") return;
  try {
    await loadSources();
  } catch (error) {
    sourceNotice.textContent = `${sourceText("Sources unavailable.")} ${error.message}`;
    sourceForm.hidden = true;
  }
}

jsonType.addEventListener("change", showJsonCheck);
jsonField.addEventListener("input", validateJsonCheck);
jsonText.addEventListener("input", validateJsonCheck);
sourceForm.addEventListener("submit", saveSourceChange);
cancelSource.addEventListener("click", () => { resetSourceForm(); setSourceFeedback("Edit cancelled."); });
window.addEventListener("hashchange", updateSourcesPage);
window.addEventListener("opsglyph:localechange", () => {
  validateJsonCheck();
  renderSources();
  if (editingSource) {
    const source = sourceState.sources.find((value) => value.id === editingSource);
    sourceFormHeading.textContent = source ? `${sourceText("Edit")} ${source.name}` : sourceText("Add HTTP source");
    saveSource.textContent = sourceText("Save source");
  } else {
    sourceFormHeading.textContent = sourceText("Add HTTP source");
    saveSource.textContent = sourceText("Add source");
  }
  cancelSource.textContent = sourceText("Cancel edit");
  if (sourceFeedback.dataset.message) sourceFeedback.textContent = sourceText(sourceFeedback.dataset.message);
});
updateSourcesPage();
