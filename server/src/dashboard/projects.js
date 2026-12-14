"use strict";

const projectText = (message) => window.opsGlyphI18n.t(message);

const projectEndpoint = "./api/v1/admin/projects";
const projectGlyphs = ["pulse", "grid", "focus"];
const projectList = document.querySelector("#project-list");
const projectSourceList = document.querySelector("#project-source-list");
const projectCount = document.querySelector("#project-count");
const projectFeedback = document.querySelector("#project-feedback");
const addProject = document.querySelector("#add-project");
const discardProjects = document.querySelector("#discard-projects");
const saveProjects = document.querySelector("#save-projects");
let projectState = { saved: null, draft: [], sources: [], busy: false, conflict: false };

function cloneProjects(projects) {
  return projects.map((project) => ({
    ...project,
    sources: project.sources.map((source) => ({ ...source })),
  }));
}

function projectIntent() {
  return document.querySelector('meta[name="opsglyph-intent"]')?.content || "";
}

function setProjectFeedback(message, state = "") {
  projectFeedback.dataset.message = message;
  projectFeedback.textContent = projectText(message);
  if (state) projectFeedback.dataset.state = state;
  else delete projectFeedback.dataset.state;
}

function projectAssignment(id) {
  for (let index = 0; index < projectState.draft.length; index += 1) {
    const assignment = projectState.draft[index].sources.find((source) => source.id === id);
    if (assignment) return { index, assignment };
  }
  return null;
}

function projectSourceCatalog() {
  const catalog = new Map(projectState.sources.map((source) => [source.id, source]));
  for (const project of projectState.draft) {
    for (const assignment of project.sources) {
      if (!catalog.has(assignment.id)) {
        catalog.set(assignment.id, {
          id: assignment.id,
          name: assignment.id,
          kind: "unavailable",
          unavailable: true,
        });
      }
    }
  }
  return [...catalog.values()].sort((left, right) => left.id.localeCompare(right.id));
}

function renderProjectIdentity() {
  projectList.replaceChildren();
  projectState.draft.forEach((project, index) => {
    const card = element("article", "project-card");
    const header = element("div", "project-card-heading");
    const identity = element("strong", "", `${projectText("Project")} ${index + 1}`);
    identity.prepend(glyphIcon(project.glyph));
    header.append(identity);
    const remove = element("button", "text-button", projectText("Remove"));
    remove.type = "button";
    remove.disabled = projectState.busy || projectState.draft.length === 1;
    remove.addEventListener("click", () => {
      projectState.draft.splice(index, 1);
      renderProjects();
      addProject.focus();
    });
    header.append(remove);

    const fields = element("div", "project-fields");
    const idLabel = element("label", "", projectText("Project ID"));
    const id = document.createElement("input");
    id.type = "text";
    id.maxLength = 64;
    id.pattern = "[-A-Za-z0-9._]+";
    id.required = true;
    id.value = project.id;
    id.disabled = projectState.busy;
    id.addEventListener("input", () => { project.id = id.value; });
    idLabel.append(id);

    const nameLabel = element("label", "", projectText("Display name"));
    const name = document.createElement("input");
    name.type = "text";
    name.maxLength = 48;
    name.required = true;
    name.value = project.name;
    name.disabled = projectState.busy;
    name.addEventListener("input", () => {
      project.name = name.value;
      for (const owner of projectSourceList.querySelectorAll('[data-project-focus^="owner:"]')) {
        owner.options[index + 1].textContent = project.name || project.id || identity.textContent;
      }
    });
    nameLabel.append(name);

    const glyphLabel = element("label", "", projectText("Glyph"));
    const glyph = document.createElement("select");
    glyph.disabled = projectState.busy;
    for (const value of projectGlyphs) {
      const option = element("option", "", value[0].toUpperCase() + value.slice(1));
      option.value = value;
      option.selected = project.glyph === value;
      glyph.append(option);
    }
    glyph.addEventListener("change", () => {
      project.glyph = glyph.value;
      identity.firstElementChild.replaceWith(glyphIcon(glyph.value));
    });
    glyphLabel.append(glyph);
    fields.append(idLabel, nameLabel, glyphLabel);
    card.append(header, fields);
    projectList.append(card);
  });
}

function renderProjectSources() {
  const focusKey = document.activeElement?.dataset.projectFocus;
  projectSourceList.replaceChildren();
  const catalog = projectSourceCatalog();
  if (!catalog.length) {
    const empty = element("p", "source-admin-empty", projectText("No sources are configured yet."));
    const link = element("a", "", projectText("HTTP sources"));
    link.href = "#sources";
    empty.append(" ", link);
    projectSourceList.append(empty);
    return;
  }
  for (const source of catalog) {
    const current = projectAssignment(source.id);
    const row = element("div", "project-source-row");
    const copy = element("div", "project-source-copy");
    copy.append(
      element("strong", "", source.name),
      element("small", "", source.unavailable ? `${source.id} · ${projectText("unavailable")}` : `${source.id} · ${source.kind}`),
    );

    const projectLabel = element("label", "", projectText("Project"));
    const owner = document.createElement("select");
    owner.dataset.projectFocus = `owner:${source.id}`;
    owner.disabled = projectState.busy;
    const none = element("option", "", projectText("Not assigned"));
    none.value = "";
    owner.append(none);
    projectState.draft.forEach((project, index) => {
      const option = element("option", "", project.name || project.id || `${projectText("Project")} ${index + 1}`);
      option.value = String(index);
      option.selected = current?.index === index;
      owner.append(option);
    });
    projectLabel.append(owner);

    const requirementLabel = element("label", "", projectText("Coverage"));
    const requirement = document.createElement("select");
    requirement.dataset.projectFocus = `coverage:${source.id}`;
    requirement.disabled = projectState.busy || !current;
    for (const [value, label] of [["required", "Required"], ["optional", "Optional"]]) {
      const option = element("option", "", projectText(label));
      option.value = value;
      option.selected = current ? current.assignment.required === (value === "required") : value === "required";
      requirement.append(option);
    }
    requirementLabel.append(requirement);

    owner.addEventListener("change", () => {
      for (const project of projectState.draft) {
        project.sources = project.sources.filter((assignment) => assignment.id !== source.id);
      }
      if (owner.value !== "") {
        projectState.draft[Number(owner.value)].sources.push({ id: source.id, required: true });
      }
      renderProjectSources();
    });
    requirement.addEventListener("change", () => {
      const assignment = projectAssignment(source.id);
      if (assignment) assignment.assignment.required = requirement.value === "required";
    });
    row.append(copy, projectLabel, requirementLabel);
    projectSourceList.append(row);
  }
  if (focusKey) {
    [...projectSourceList.querySelectorAll("select")]
      .find((control) => control.dataset.projectFocus === focusKey)
      ?.focus();
  }
}

function renderProjects() {
  projectCount.textContent = window.opsGlyphI18n.locale === "fr"
    ? `${projectState.draft.length} projet${projectState.draft.length === 1 ? "" : "s"} sur 3`
    : `${projectState.draft.length} of 3 projects`;
  addProject.disabled = projectState.busy || projectState.draft.length >= 3;
  discardProjects.disabled = projectState.busy || !projectState.saved;
  discardProjects.textContent = projectText(projectState.conflict ? "Reload latest" : "Discard changes");
  saveProjects.disabled = projectState.busy || !projectState.saved;
  renderProjectIdentity();
  renderProjectSources();
}

function validProjects() {
  if (projectState.draft.length < 1 || projectState.draft.length > 3) return false;
  const ids = new Set();
  const glyphs = new Set();
  for (const project of projectState.draft) {
    if (!/^[-A-Za-z0-9._]{1,64}$/.test(project.id)
      || project.name.trim() !== project.name
      || project.name.length < 1
      || project.name.length > 48
      || ids.has(project.id)
      || glyphs.has(project.glyph)) return false;
    ids.add(project.id);
    glyphs.add(project.glyph);
  }
  return true;
}

async function loadProjects() {
  const response = await requestJson(projectEndpoint, { headers: { Accept: "application/json" } });
  if (!response.ok) throw new Error(`${projectText("Project list returned")} ${response.status}`);
  const value = response.data;
  if (!Number.isSafeInteger(value?.revision) || !Array.isArray(value.projects) || !Array.isArray(value.sources)) {
    throw new Error(projectText("Project list is invalid"));
  }
  projectState.saved = { revision: value.revision, projects: cloneProjects(value.projects) };
  projectState.draft = cloneProjects(value.projects);
  projectState.sources = value.sources;
  projectState.conflict = false;
  setProjectFeedback("Project configuration loaded.");
  renderProjects();
}

async function saveProjectConfiguration() {
  if (projectState.busy || !projectState.saved) return;
  if (!validProjects()) {
    setProjectFeedback("Use one to three unique project IDs, names, and Glyphs.", "error");
    return;
  }
  projectState.busy = true;
  renderProjects();
  setProjectFeedback("Saving projects…");
  try {
    const response = await requestJson(projectEndpoint, {
      method: "PUT",
      headers: {
        Accept: "application/json",
        "Content-Type": "application/json",
        "X-OpsGlyph-Intent": projectIntent(),
      },
      body: JSON.stringify({ revision: projectState.saved.revision, projects: projectState.draft }),
    });
    if (response.status === 409) {
      projectState.conflict = true;
      setProjectFeedback("A newer project map was saved. Your changes are still here. Reload latest to replace them.", "conflict");
      return;
    }
    if (response.status === 422) {
      setProjectFeedback("The project map or source assignments are invalid.", "error");
      return;
    }
    if (!response.ok) throw new Error(`${projectText("Save returned")} ${response.status}`);
    const value = response.data;
    projectState.saved = { revision: value.revision, projects: cloneProjects(value.projects) };
    projectState.draft = cloneProjects(value.projects);
    projectState.sources = value.sources;
    projectState.conflict = false;
    setProjectFeedback("Projects saved.", "saved");
  } catch (error) {
    setProjectFeedback(`${projectText("Projects were not saved.")} ${error.message}`, "error");
  } finally {
    projectState.busy = false;
    renderProjects();
  }
}

async function updateProjectsPage() {
  if (window.location.hash !== "#projects" || projectState.busy || projectState.conflict) return;
  try {
    await loadProjects();
  } catch (error) {
    setProjectFeedback(`${projectText("Projects unavailable.")} ${error.message}`, "error");
  }
}

addProject.addEventListener("click", () => {
  if (projectState.draft.length >= 3) return;
  const glyph = projectGlyphs.find((value) => !projectState.draft.some((project) => project.glyph === value));
  const ids = new Set(projectState.draft.map((project) => project.id));
  let number = 1;
  while (ids.has(`project-${number}`)) number += 1;
  projectState.draft.push({ id: `project-${number}`, name: `Project ${number}`, glyph, sources: [] });
  renderProjects();
  projectList.lastElementChild.querySelector("input").focus();
});
discardProjects.addEventListener("click", async () => {
  if (!projectState.saved) return;
  if (projectState.conflict) {
    try {
      await loadProjects();
      setProjectFeedback("Latest project configuration loaded.");
    } catch (error) {
      setProjectFeedback(`${projectText("Projects unavailable.")} ${error.message}`, "error");
    }
    return;
  }
  projectState.draft = cloneProjects(projectState.saved.projects);
  setProjectFeedback("Unsaved project changes discarded.");
  renderProjects();
});
saveProjects.addEventListener("click", saveProjectConfiguration);
window.addEventListener("hashchange", updateProjectsPage);
window.addEventListener("opsglyph:localechange", () => {
  if (projectFeedback.dataset.message) projectFeedback.textContent = projectText(projectFeedback.dataset.message);
  renderProjects();
});
updateProjectsPage();
