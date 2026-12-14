"use strict";

const i18n = window.opsGlyphI18n;
const t = (message, values) => i18n.t(message, values);

const BLOCKS = [
  { id: "health", title: "System health", description: "Overall health and host resource readings" },
  { id: "sources", title: "Fresh sources", description: "Freshness for each configured source" },
  { id: "latency", title: "Web API latency", description: "Latest reading and genuine snapshot trend" },
  { id: "incidents", title: "Open incidents", description: "Current incidents reported by the snapshot" },
  { id: "delivery", title: "GitHub Actions", description: "Latest workflow runs on configured branches" },
];

const DEFAULT_LAYOUT = { revision: 0, blocks: ["health", "sources", "latency", "incidents"] };
const LAYOUT_ENDPOINT = "./api/v1/dashboard/layout";
const SNAPSHOT_ENDPOINT = "./api/v1/dashboard/snapshot";
const POLL_DELAY_MS = 5000;
const REQUEST_TIMEOUT_MS = 4500;

const state = {
  saved: null,
  draft: [],
  snapshot: null,
  snapshotEtag: null,
  snapshotError: false,
  layoutLoading: true,
  layoutSaving: false,
  conflict: false,
  pollTimer: null,
  pollController: null,
  stopped: false,
};

const elements = {
  dashboardView: document.querySelector("#dashboard-view"),
  configureView: document.querySelector("#configure-view"),
  devicesView: document.querySelector("#devices-view"),
  sourcesView: document.querySelector("#sources-view"),
  projectsView: document.querySelector("#projects-view"),
  viewLinks: [...document.querySelectorAll("[data-view-link]")],
  connection: document.querySelector("#connection-state"),
  snapshotLabels: [...document.querySelectorAll("[data-snapshot-mode]")],
  snapshotProfile: document.querySelector("#snapshot-profile"),
  readingTime: document.querySelector("#reading-time"),
  savedDashboard: document.querySelector("#saved-dashboard"),
  dashboardEmpty: document.querySelector("#dashboard-empty"),
  editState: document.querySelector("#edit-state"),
  blockList: document.querySelector("#block-list"),
  blockTemplate: document.querySelector("#block-control-template"),
  selectionCount: document.querySelector("#selection-count"),
  saveFeedback: document.querySelector("#save-feedback"),
  reloadLayout: document.querySelector("#reload-layout"),
  discardLayout: document.querySelector("#discard-layout"),
  saveLayout: document.querySelector("#save-layout"),
  layoutPreview: document.querySelector("#layout-preview"),
  previewEmpty: document.querySelector("#preview-empty"),
};

function allowedBlocks(blocks) {
  return Array.isArray(blocks)
    ? blocks.filter((id, index) => BLOCKS.some((block) => block.id === id) && blocks.indexOf(id) === index)
    : [];
}

function validLayout(value) {
  return value
    && Number.isSafeInteger(value.revision)
    && value.revision >= 0
    && Array.isArray(value.blocks)
    && allowedBlocks(value.blocks).length === value.blocks.length
    && value.blocks.length > 0;
}

function sameBlocks(left, right) {
  return left.length === right.length && left.every((value, index) => value === right[index]);
}

function isDirty() {
  return Boolean(state.saved) && !sameBlocks(state.draft, state.saved.blocks);
}

function text(value, fallback = "No data") {
  return value === null || value === undefined || value === "" ? t(fallback) : String(value);
}

function dateLabel(value, includeDate = false) {
  if (!value) return t("No timestamp");
  const parsed = new Date(value);
  if (Number.isNaN(parsed.valueOf())) return t("Invalid timestamp");
  return i18n.formatDate(parsed, includeDate
    ? { dateStyle: "medium", timeStyle: "medium" }
    : { timeStyle: "medium" });
}

function element(tag, className, content) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (content !== undefined) node.textContent = content;
  return node;
}

function noData(title, detail) {
  const container = element("div", "no-data");
  container.append(element("strong", "", title), element("p", "", detail));
  return container;
}

function cardShell(block, status, severity = "unknown") {
  const card = element("article", "signal-card");
  card.dataset.block = block;
  const historical = state.snapshotError && state.snapshot;
  card.dataset.severity = historical ? "unknown" : severity;
  const heading = element("div", "card-heading");
  heading.append(element("h2", "", t(BLOCKS.find((item) => item.id === block)?.title || block)));
  if (historical || status) heading.append(element("span", "card-status", historical ? t("Last reading") : status));
  card.append(heading);
  return card;
}

function confirmedIncidents(snapshot) {
  if (state.snapshotError) return [];
  return snapshot.incidents.filter(incident => snapshot.targets.some(target =>
    target.id === incident.target_id && target.freshness === "fresh" &&
    (target.health === "critical" || (target.health === "warning" && incident.severity === "warning"))));
}

function healthLabel(value) {
  return t(({ ok: "Healthy", warning: "Attention", critical: "Incident", disabled: "Paused" })[value] || "Unknown");
}

function glyphIcon(glyph) {
  const icon = document.querySelector("#glyph-template").content.firstElementChild.cloneNode(true);
  const path = icon.querySelector("path");
  if (glyph === "grid") path.setAttribute("d", "M0 2H29V19H0ZM14 2V19");
  if (glyph === "focus") path.setAttribute("d", "M0 10L14 0L29 10L14 20Z");
  return icon;
}

function renderHealth(snapshot) {
  const summary = snapshot?.summary;
  const host = snapshot?.targets?.find((target) => target.kind === "host");
  const verified = summary?.total > 0 && summary.fresh === summary.total &&
    snapshot.targets.every(target => target.freshness === "fresh" && target.health === "ok");
  const health = state.snapshotError || (summary?.health === "ok" && !verified)
    ? "unknown" : summary?.health || "unknown";
  const card = cardShell("health", "", health);
  if (!snapshot || !summary) {
    card.append(noData(t("Waiting for a snapshot"), t("Health will appear with the first snapshot.")));
    return card;
  }

  const reading = element("div", "primary-reading");
  reading.append(element("strong", "health-word", summary.total || state.snapshotError ? healthLabel(health) : t("Not configured")));
  reading.firstChild.prepend(glyphIcon("pulse"));
  const signal = confirmedIncidents(snapshot).find(incident => incident.severity === health);
  if (signal) reading.append(element("span", "signal-title", signal.title));
  card.append(reading);

  if (host?.metrics) {
    const hostData = element("div", "host-data");
    if (state.snapshotError || host.freshness !== "fresh" || host.health === "unknown") {
      hostData.append(element("small", "card-footer", `${t("Last reading")} · ${dateLabel(host.observed_at, true)}`));
    }
    const metrics = element("div", "metric-strip");
    [
      ["CPU", host.metrics.cpu_pct, "%"],
      ["RAM", host.metrics.ram_pct, "%"],
      [t("Disk"), host.metrics.disk_pct, "%"],
    ].forEach(([label, value, suffix]) => {
      const metric = element("div", "metric");
      metric.append(element("span", "", label), element("strong", "", value == null ? t("No data") : `${value}${suffix}`));
      metrics.append(metric);
    });
    hostData.append(metrics);
    card.append(hostData);
  } else {
    card.append(noData(t("Host metrics unavailable"), t("The snapshot does not contain a host target.")));
  }
  return card;
}

function httpReason(reason) {
  if (reason === "content_mismatch") return t("Content mismatch");
  if (reason === "content_unavailable") return t("JSON unavailable");
  return "";
}

function currentHttpReason(target) {
  return !state.snapshotError && target?.kind === "http" && target.freshness === "fresh"
    ? httpReason(target.metrics?.reason) : "";
}

function renderSources(snapshot) {
  const summary = snapshot?.summary;
  const card = cardShell("sources", "");
  if (!snapshot || !summary) {
    card.append(noData(t("Waiting for sources"), t("Freshness will appear with the first snapshot.")));
    return card;
  }

  const reading = element("div", "primary-reading");
  const fresh = state.snapshotError ? "—" : text(summary.fresh, "—");
  reading.append(element("strong", "", `${fresh}/${text(summary.total, "—")}`), element("span", "", t("fresh")));
  card.append(reading);

  const list = element("ul", "source-list");
  (snapshot.targets || []).forEach((target) => {
    const row = element("li", "source-row");
    const copy = element("div", "");
    const lastSuccess = target.kind === "http"
      ? ` · ${t("last success")} ${target.metrics?.last_success_at ? dateLabel(target.metrics.last_success_at) : t("Never")}`
      : "";
    const reason = currentHttpReason(target);
    copy.append(element("strong", "", text(target.name)), element("small", "", `${reason || text(target.kind)} · ${t("checked")} ${dateLabel(target.observed_at)}${lastSuccess}`));
    const observed = state.snapshotError ? "unknown" : target.freshness || "unknown";
    const health = observed === "fresh" ? target.health : "unknown";
    const freshness = element("span", "freshness");
    freshness.dataset.state = health;
    freshness.append(element("strong", "", health === "ok" ? t("Healthy") : t(health)));
    if (observed !== "unknown") freshness.append(element("small", "", t(observed)));
    row.append(copy, freshness);
    list.append(row);
  });
  card.append(list.childElementCount ? list : noData(t("No sources configured"), t("The snapshot contains no targets.")));
  return card;
}

function renderLatency(snapshot) {
  const target = snapshot?.targets?.find((item) => item.kind === "http" || item.name === "Web API");
  const latency = target?.metrics?.latency_ms;
  const current = !state.snapshotError && target?.freshness === "fresh" && target.health !== "unknown";
  const failed = current && ["critical", "warning"].includes(target.health);
  const reason = currentHttpReason(target);
  const status = reason || t(failed ? "Check failed" : "Unavailable");
  const badge = target && !current ? t("Last reading") : "";
  const card = cardShell("latency", badge, current ? target.health : "unknown");
  if (!snapshot || !target) {
    card.append(noData(t("Waiting for Web API"), t("Latency will appear when an HTTP target is present.")));
    return card;
  }

  const reading = element("div", "primary-reading");
  reading.append(
    element("strong", "", latency == null ? "—" : String(latency)),
    element("span", "", latency == null ? status : t("milliseconds")),
  );
  card.append(reading);

  const trend = element("div", "trend");
  const points = Array.isArray(target.sparkline) ? target.sparkline.filter((value) => Number.isFinite(value)) : [];
  if (points.length) {
    const sparkline = document.querySelector("#trend-template").content.firstElementChild.cloneNode(true);
    sparkline.setAttribute("aria-label", `${t("Web API latency")}: ${points.join(", ")} ${t("milliseconds")}`);
    const max = Math.max(...points, 1);
    const samples = points.map((value, index) => {
      const x = points.length === 1 ? 300 : index * 300 / (points.length - 1);
      return `${x},${56 - value * 52 / max}`;
    });
    sparkline.querySelector("polyline").setAttribute("points", samples.join(" "));
    sparkline.querySelector("circle").setAttribute("cy", 56 - points.at(-1) * 52 / max);
    trend.append(sparkline);
  } else {
    trend.append(noData(t("No latency trend"), t("The snapshot contains no sparkline samples.")));
  }

  const footer = element("div", "card-footer");
  const freshness = current ? t("fresh") : dateLabel(target.observed_at, true);
  footer.append(element("span", "", text(target.name)));
  if (points.length) footer.append(element("span", "", `${t("Peak")} ${Math.max(...points)} ms`));
  footer.append(element("strong", "", freshness));
  trend.append(footer);
  card.append(trend);
  return card;
}

function renderIncidents(snapshot) {
  const count = snapshot?.summary?.open_incidents;
  const incidents = Array.isArray(snapshot?.incidents) ? snapshot.incidents : [];
  const confirmed = snapshot ? confirmedIncidents(snapshot) : [];
  const complete = snapshot?.summary?.total > 0 && snapshot.summary.fresh === snapshot.summary.total;
  const historical = state.snapshotError || (count > 0 ? confirmed.length < count : !complete);
  const severity = confirmed.some(incident => incident.severity === "critical") ? "critical"
    : confirmed.length ? "warning" : count === 0 && !historical ? "ok" : "unknown";
  const card = cardShell("incidents", "", severity);
  if (!snapshot) {
    card.append(noData(t("Waiting for incidents"), t("Incident state will appear with the first snapshot.")));
    return card;
  }

  const reading = element("div", "primary-reading");
  const label = historical ? "open at last reading" : count === 1 ? "open incident" : "open incidents";
  reading.append(element("strong", "", text(count, "—")), element("span", "", t(label)));
  card.append(reading);

  if (!incidents.length) {
    if (historical) {
      card.append(noData(t("Current incident state unknown"), t("Waiting for data")));
    } else {
      card.append(noData(t("No open incidents"), t("This snapshot contains no incident reports.")));
    }
    return card;
  }

  const list = element("ul", "incident-list");
  incidents.forEach((incident) => {
    const row = element("li", "incident-row");
    const dot = element("span", "incident-severity");
    const current = confirmed.includes(incident);
    dot.dataset.state = current ? incident.severity : "unknown";
    dot.setAttribute("aria-hidden", "true");
    const copy = element("div", "");
    const source = current ? `${t(incident.severity)} · ${text(incident.target_id)}` : `${t("Earlier report")} · ${text(incident.target_id)}`;
    copy.append(element("strong", "", text(incident.title)), element("small", "", source));
    row.append(dot, copy, element("span", "incident-time", dateLabel(incident.opened_at)));
    list.append(row);
  });
  card.append(list);
  return card;
}

const renderers = {
  health: renderHealth,
  sources: renderSources,
  latency: renderLatency,
  incidents: renderIncidents,
  delivery: renderDelivery,
};

function renderDelivery(snapshot) {
  const targets = snapshot?.targets?.filter((target) => target.kind === "github") || [];
  const card = cardShell("delivery", targets.length ? String(targets.length) : t("No data"));
  if (!targets.length) {
    card.append(noData(t("No GitHub sources configured"), t("Configure a repository and branch to show the latest run.")));
    return card;
  }
  const list = element("ul", "source-list");
  for (const target of targets) {
    const run = target.metrics?.workflow;
    const row = element("li", "source-row");
    const copy = element("div", "");
    const reported = text(run?.conclusion || run?.status, "No run reported").replaceAll("_", " ");
    const collection = target.metrics?.collection_status;
    const states = {
      pending: t("Checking GitHub"),
      rate_limited: t("Rate limited"),
      unavailable: t("GitHub unavailable"),
    };
    const issue = !state.snapshotError && Object.hasOwn(states, collection) ? states[collection] : "";
    const current = !state.snapshotError && !issue && target.freshness === "fresh" && (collection == null || collection === "current");
    const status = issue || (current ? reported : run ? `${t("Last reading")}: ${reported}` : t("No current result"));
    const details = [text(run?.branch, "No branch data"), dateLabel(run?.updated_at)];
    if (Number.isFinite(run?.duration_s)) details.push(`${run.duration_s} s`);
    copy.append(element("strong", "", text(target.name)), element("small", "", details.join(" · ")));
    if (typeof run?.url === "string" && /^https:\/\/github\.com\/[A-Za-z0-9._-]+\/[A-Za-z0-9._-]+\/actions\/runs\/[1-9][0-9]*$/.test(run.url)) {
      const link = element("a", "", t("View run on GitHub"));
      link.href = run.url;
      link.target = "_blank";
      link.rel = "noopener noreferrer";
      copy.append(link);
    }
    const tag = element("span", "freshness", status);
    tag.dataset.state = current ? target.health : "unknown";
    row.append(copy, tag);
    list.append(row);
  }
  card.append(list);
  return card;
}

function renderDashboard(container, blocks, snapshot) {
  const fragment = document.createDocumentFragment();
  blocks.forEach((block) => {
    if (renderers[block]) fragment.append(renderers[block](snapshot));
  });
  container.replaceChildren(fragment);
}

function renderSavedDashboard() {
  const blocks = state.saved?.blocks || DEFAULT_LAYOUT.blocks;
  renderDashboard(elements.savedDashboard, blocks, state.snapshot);
  elements.savedDashboard.hidden = blocks.length === 0;
  elements.dashboardEmpty.hidden = blocks.length !== 0;
}

function renderPreview() {
  renderDashboard(elements.layoutPreview, state.draft, state.snapshot);
  elements.layoutPreview.hidden = state.draft.length === 0;
  elements.previewEmpty.hidden = state.draft.length !== 0;
}

function updateEditorState() {
  const dirty = isDirty();
  const busy = state.layoutLoading || state.layoutSaving;
  let label = dirty ? "Unsaved changes" : state.saved ? "Saved layout" : "Layout unavailable";
  let status = dirty ? "dirty" : "saved";
  if (state.layoutLoading) {
    label = "Loading layout";
    status = "loading";
  } else if (state.layoutSaving) {
    label = "Saving changes";
    status = "loading";
  } else if (state.conflict) {
    label = "Newer layout found";
    status = "dirty";
  }
  elements.editState.textContent = t(label);
  elements.editState.dataset.state = status;
  elements.selectionCount.textContent = i18n.locale === "fr"
    ? `${state.draft.length} sélectionné${state.draft.length === 1 ? "" : "s"}`
    : `${state.draft.length} selected`;
  elements.blockList.inert = busy || !state.saved;
  elements.saveLayout.disabled = busy || state.conflict || !dirty || state.draft.length === 0;
  elements.discardLayout.disabled = busy || !dirty;
  elements.reloadLayout.disabled = busy;
}

function renderBlockEditor() {
  const fragment = document.createDocumentFragment();
  const ordered = state.draft.map(id => BLOCKS.find(block => block.id === id));
  const unselected = BLOCKS.filter(block => !state.draft.includes(block.id));
  [...ordered, ...unselected].forEach((block) => {
    const node = elements.blockTemplate.content.firstElementChild.cloneNode(true);
    const checkbox = node.querySelector("input");
    const selectedIndex = state.draft.indexOf(block.id);
    const isSelected = selectedIndex !== -1;
    const title = node.querySelector(".block-copy strong");
    const description = node.querySelector(".block-copy small");
    const order = node.querySelector(".order-number");
    const up = node.querySelector(".move-up");
    const down = node.querySelector(".move-down");

    node.dataset.selected = String(isSelected);
    checkbox.checked = isSelected;
    checkbox.dataset.blockId = block.id;
    checkbox.setAttribute("aria-label", `${t("Show")} ${t(block.title)}`);
    title.textContent = t(block.title);
    description.textContent = t(block.description);
    order.textContent = isSelected ? String(selectedIndex + 1).padStart(2, "0") : "—";
    up.setAttribute("aria-label", `${t("Move")} ${t(block.title)} ${t("up")}`);
    down.setAttribute("aria-label", `${t("Move")} ${t(block.title)} ${t("down")}`);
    up.disabled = !isSelected || selectedIndex === 0;
    down.disabled = !isSelected || selectedIndex === state.draft.length - 1;

    checkbox.addEventListener("change", () => {
      if (checkbox.checked && !state.draft.includes(block.id)) state.draft.push(block.id);
      if (!checkbox.checked) state.draft = state.draft.filter((id) => id !== block.id);
      if (!state.conflict) clearFeedback();
      renderConfiguration();
      elements.blockList.querySelector(`input[data-block-id="${block.id}"]`)?.focus();
    });
    up.addEventListener("click", () => moveBlock(block.id, -1));
    down.addEventListener("click", () => moveBlock(block.id, 1));
    fragment.append(node);
  });
  elements.blockList.replaceChildren(fragment);
  updateEditorState();
}

function moveBlock(id, direction) {
  const index = state.draft.indexOf(id);
  const next = index + direction;
  if (index < 0 || next < 0 || next >= state.draft.length) return;
  [state.draft[index], state.draft[next]] = [state.draft[next], state.draft[index]];
  if (!state.conflict) clearFeedback();
  renderConfiguration();
  const moved = elements.blockList.querySelector(`input[data-block-id="${id}"]`);
  const button = moved.closest(".block-control").querySelector(direction < 0 ? ".move-up" : ".move-down");
  (button.disabled ? moved : button).focus();
}

function renderConfiguration() {
  renderBlockEditor();
  renderPreview();
}

function setFeedback(message, status = "") {
  elements.saveFeedback.textContent = message;
  if (status) elements.saveFeedback.dataset.state = status;
  else delete elements.saveFeedback.dataset.state;
}

function clearFeedback() {
  setFeedback("");
  elements.reloadLayout.hidden = true;
}

async function requestJson(url, options = {}, timeoutMs = REQUEST_TIMEOUT_MS) {
  const controller = new AbortController();
  const timeout = window.setTimeout(() => controller.abort(), timeoutMs);
  const externalSignal = options.signal;
  const abortFromExternal = () => controller.abort();
  if (externalSignal?.aborted) controller.abort();
  else externalSignal?.addEventListener("abort", abortFromExternal, { once: true });
  try {
    const response = await fetch(url, { ...options, signal: controller.signal, credentials: "same-origin" });
    const data = response.ok && response.status !== 204 ? await response.json() : null;
    return { ok: response.ok, status: response.status, data, etag: response.headers.get("ETag") };
  } finally {
    window.clearTimeout(timeout);
    externalSignal?.removeEventListener("abort", abortFromExternal);
  }
}

async function readLayout({ preserveDraft = false } = {}) {
  state.layoutLoading = true;
  updateEditorState();
  try {
    const response = await requestJson(LAYOUT_ENDPOINT, { headers: { Accept: "application/json" } });
    if (!response.ok) throw new Error(`${t("Layout request returned")} ${response.status}`);
    const layout = response.data;
    if (!validLayout(layout)) throw new Error(t("Layout response is invalid"));
    const draft = preserveDraft ? [...state.draft] : [...layout.blocks];
    state.saved = { revision: layout.revision, blocks: [...layout.blocks] };
    state.draft = draft;
    state.conflict = false;
    clearFeedback();
    if (preserveDraft && !sameBlocks(draft, layout.blocks)) {
      setFeedback(t("Saved layout reloaded. Your unsaved choices are preserved."));
    }
    renderSavedDashboard();
  } catch (error) {
    elements.reloadLayout.hidden = false;
    setFeedback(`${t("Layout could not be loaded.")} ${error.message}`, "error");
  } finally {
    state.layoutLoading = false;
    renderConfiguration();
  }
}

async function saveLayout() {
  if (!state.saved || !isDirty() || state.draft.length === 0 || state.layoutSaving) return;
  const intent = document.querySelector('meta[name="opsglyph-intent"]')?.content;
  if (!intent || intent === "{{csrf}}") {
    setFeedback(t("Save protection is unavailable. Reload the page before trying again."), "error");
    return;
  }

  state.layoutSaving = true;
  state.conflict = false;
  updateEditorState();
  setFeedback(t("Saving changes…"));
  const payload = JSON.stringify({ revision: state.saved.revision, blocks: state.draft });
  if (new TextEncoder().encode(payload).byteLength > 1024) {
    state.layoutSaving = false;
    setFeedback(t("This layout is too large to save."), "error");
    updateEditorState();
    return;
  }
  try {
    const response = await requestJson(LAYOUT_ENDPOINT, {
      method: "PUT",
      headers: {
        Accept: "application/json",
        "Content-Type": "application/json",
        "X-OpsGlyph-Intent": intent,
      },
      body: payload,
    });
    if (response.status === 409) {
      state.conflict = true;
      elements.reloadLayout.hidden = false;
      setFeedback(t("A newer saved layout exists. Reload it, then save your preserved choices."), "conflict");
      return;
    }
    if (response.status === 422) {
      setFeedback(t("This layout is invalid. Select at least one unique dashboard block."), "error");
      return;
    }
    if (!response.ok) throw new Error(`${t("Save returned")} ${response.status}`);
    const layout = response.data;
    if (!validLayout(layout)) throw new Error(t("Saved layout response is invalid"));
    state.saved = { revision: layout.revision, blocks: [...layout.blocks] };
    state.draft = [...layout.blocks];
    clearFeedback();
    setFeedback(t("Changes saved."), "saved");
    renderSavedDashboard();
  } catch (error) {
    setFeedback(`${t("Changes were not saved.")} ${error.message}`, "error");
  } finally {
    state.layoutSaving = false;
    renderConfiguration();
  }
}

function discardLayout() {
  if (!state.saved) return;
  if (state.conflict) {
    readLayout();
    return;
  }
  state.draft = [...state.saved.blocks];
  state.conflict = false;
  clearFeedback();
  setFeedback(t("Unsaved changes discarded."));
  renderConfiguration();
}

function renderSnapshotStatus() {
  const snapshot = state.snapshot;
  const demo = snapshot?.mode === "demo";
  const status = state.snapshotError ? "error" : snapshot ? "online" : "connecting";
  let detail = "Connecting";
  if (state.snapshotError) detail = snapshot ? "Update failed · last good reading" : "Snapshot unavailable";
  else if (snapshot) detail = demo ? "DEMO replay" : "Live monitoring";
  elements.connection.dataset.state = status;
  const mode = state.snapshotError && snapshot ? `${snapshot.mode.toUpperCase()} · ` : "";
  elements.connection.querySelector("span:last-child").textContent = mode + t(detail);
  for (const label of elements.snapshotLabels) {
    label.hidden = !snapshot;
    label.textContent = snapshot ? snapshot.mode.toUpperCase() : "";
  }
  elements.snapshotProfile.textContent = snapshot
    ? t(demo ? "Synthetic operations replay" : "Configured sources") : t("Waiting for data");
  const elapsed = snapshot?.mode === "live" ? Math.floor((Date.now() - Date.parse(snapshot.generated_at)) / 1000) : NaN;
  const age = Number.isFinite(elapsed) && elapsed >= 0 ? ` · ${t("Age")} ${elapsed} s` : "";
  elements.readingTime.textContent = snapshot
    ? `${dateLabel(snapshot.generated_at, true)} · ${i18n.locale === "fr" ? "séquence" : "sequence"} ${text(snapshot.sequence, "—")}${age}`
    : t(state.snapshotError ? "No snapshot received" : "Waiting for data");
}

async function pollSnapshot() {
  if (state.stopped) return;
  state.pollController = new AbortController();
  try {
    const headers = { Accept: "application/json" };
    if (state.snapshotEtag) headers["If-None-Match"] = state.snapshotEtag;
    const response = await requestJson(SNAPSHOT_ENDPOINT, { signal: state.pollController.signal, headers });
    if (response.status === 304) {
      if (!state.snapshotEtag || response.etag !== state.snapshotEtag) {
        state.snapshotEtag = null;
        throw new Error(t("Snapshot is not a supported v1 document"));
      }
      if (!state.snapshotError) {
        if (state.snapshot.mode === "live") renderSnapshotStatus();
        return;
      }
    } else {
      if (!response.ok) throw new Error(`${t("Snapshot returned")} ${response.status}`);
      const snapshot = response.data;
      if (snapshot?.schema_version !== 1 || !["demo", "live"].includes(snapshot.mode) ||
          !snapshot.summary || !Array.isArray(snapshot.targets) || !Array.isArray(snapshot.incidents)) {
        throw new Error(t("Snapshot is not a supported v1 document"));
      }
      state.snapshot = snapshot;
      state.snapshotEtag = response.etag;
    }
    state.snapshotError = false;
    renderSnapshotStatus();
    renderSavedDashboard();
    renderPreview();
  } catch {
    if (!state.stopped && !state.pollController.signal.aborted) {
      const wasOnline = state.snapshot && !state.snapshotError;
      state.snapshotError = true;
      renderSnapshotStatus();
      if (wasOnline) {
        renderSavedDashboard();
        renderPreview();
      }
    }
  } finally {
    state.pollController = null;
    if (!state.stopped) state.pollTimer = window.setTimeout(pollSnapshot, POLL_DELAY_MS);
  }
}

function syncView(event) {
  const hash = window.location.hash.slice(1);
  const view = ["configure", "projects", "sources", "devices"].includes(hash) ? hash : "dashboard";
  elements.dashboardView.hidden = view !== "dashboard";
  elements.configureView.hidden = view !== "configure";
  elements.devicesView.hidden = view !== "devices";
  elements.sourcesView.hidden = view !== "sources";
  elements.projectsView.hidden = view !== "projects";
  elements.viewLinks.forEach((link) => {
    const active = link.dataset.viewLink === view;
    if (active) link.setAttribute("aria-current", "page");
    else link.removeAttribute("aria-current");
  });
  if (event?.type === "hashchange") {
    document.querySelector("#workspace").focus({ preventScroll: true });
    window.scrollTo(0, 0);
  }
  document.title = t({ configure: "Configure dashboard · OpsGlyph", projects: "Projects · OpsGlyph", sources: "HTTP sources · OpsGlyph", devices: "Paired devices · OpsGlyph" }[view] || "OpsGlyph console");
}

function stopPolling() {
  state.stopped = true;
  if (state.pollTimer) window.clearTimeout(state.pollTimer);
  state.pollController?.abort();
}

function localizeDashboard() {
  syncView();
  renderSnapshotStatus();
  renderSavedDashboard();
  renderConfiguration();
}

document.querySelector(".skip-link").addEventListener("click", event => {
  event.preventDefault();
  document.querySelector("#workspace").focus();
});
elements.saveLayout.addEventListener("click", saveLayout);
elements.discardLayout.addEventListener("click", discardLayout);
elements.reloadLayout.addEventListener("click", () => readLayout({ preserveDraft: Boolean(state.saved) }));
window.addEventListener("hashchange", syncView);
window.addEventListener("opsglyph:localechange", localizeDashboard);
window.addEventListener("pagehide", stopPolling);
window.addEventListener("pageshow", (event) => {
  if (event.persisted && state.stopped) {
    state.stopped = false;
    if (!state.pollController) pollSnapshot();
  }
});

syncView();
renderSavedDashboard();
renderConfiguration();
readLayout();
pollSnapshot();
