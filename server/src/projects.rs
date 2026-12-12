use crate::dashboard::{Dashboard, RouteError};
use axum::extract::{DefaultBodyLimit, State};
use axum::http::StatusCode;
use axum::routing::get;
use axum::{Json, Router};
use rusqlite::{Connection, OptionalExtension, TransactionBehavior, params};
use serde::{Deserialize, Serialize};
use std::collections::HashSet;
use std::error::Error;
use std::sync::Arc;

type DatabaseResult<T> = Result<T, Box<dyn Error + Send + Sync>>;

#[derive(Clone, Debug, Eq, PartialEq, Serialize)]
pub(super) struct Source {
    pub(super) id: String,
    pub(super) name: String,
    pub(super) kind: String,
}

#[derive(Clone, Eq, PartialEq, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(super) struct Assignment {
    pub(super) id: String,
    pub(super) required: bool,
}

#[derive(Clone, Copy, Eq, Hash, PartialEq, Deserialize, Serialize)]
#[serde(rename_all = "snake_case")]
pub(super) enum Glyph {
    Pulse,
    Grid,
    Focus,
}

#[derive(Clone, Eq, PartialEq, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(super) struct Project {
    pub(super) id: String,
    pub(super) name: String,
    pub(super) glyph: Glyph,
    pub(super) sources: Vec<Assignment>,
}

#[derive(Clone, Eq, PartialEq, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(super) struct Document {
    pub(super) projects: Vec<Project>,
}

#[derive(Serialize)]
struct Collection {
    revision: u32,
    projects: Vec<Project>,
    sources: Vec<Source>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Update {
    revision: u32,
    projects: Vec<Project>,
}

enum SaveResult {
    Saved(u32, Document),
    Conflict,
    Invalid,
}

pub(super) fn initialize(connection: &Connection, sources: &[Source]) -> DatabaseResult<()> {
    connection.execute_batch(
        "CREATE TABLE IF NOT EXISTS project_settings (
            id INTEGER PRIMARY KEY CHECK (id = 1),
            revision INTEGER NOT NULL CHECK (revision >= 0),
            document TEXT NOT NULL
        ) STRICT;",
    )?;
    let transaction = connection.unchecked_transaction()?;
    let stored = transaction
        .query_row(
            "SELECT revision, document FROM project_settings WHERE id = 1",
            [],
            |row| Ok((row.get::<_, u32>(0)?, row.get::<_, String>(1)?)),
        )
        .optional()?;
    let document = default_document(sources);
    match stored {
        None => {
            transaction.execute(
                "INSERT INTO project_settings (id, revision, document) VALUES (1, 0, ?1)",
                params![serde_json::to_string(&document)?],
            )?;
        }
        Some((0, encoded)) if !sources.is_empty() => {
            let current: Document = serde_json::from_str(&encoded)?;
            if current == default_document(&[]) {
                transaction.execute(
                    "UPDATE project_settings SET document = ?1 WHERE id = 1",
                    params![serde_json::to_string(&document)?],
                )?;
            }
        }
        Some(_) => {}
    }
    transaction.commit()?;
    Ok(())
}

fn default_document(sources: &[Source]) -> Document {
    let mut assignments: Vec<_> = sources
        .iter()
        .map(|source| Assignment {
            id: source.id.clone(),
            required: true,
        })
        .collect();
    assignments.sort_by(|left, right| left.id.cmp(&right.id));
    Document {
        projects: vec![Project {
            id: "default".to_owned(),
            name: "Operations".to_owned(),
            glyph: Glyph::Pulse,
            sources: assignments,
        }],
    }
}

pub(super) fn load(connection: &Connection) -> DatabaseResult<(u32, Document)> {
    let (revision, encoded) = connection.query_row(
        "SELECT revision, document FROM project_settings WHERE id = 1",
        [],
        |row| Ok((row.get::<_, u32>(0)?, row.get::<_, String>(1)?)),
    )?;
    Ok((revision, serde_json::from_str(&encoded)?))
}

pub(super) fn detach_source(connection: &Connection, id: &str) -> DatabaseResult<bool> {
    let (revision, mut document) = load(connection)?;
    let mut changed = false;
    for project in &mut document.projects {
        let before = project.sources.len();
        project.sources.retain(|source| source.id != id);
        changed |= project.sources.len() != before;
    }
    if !changed {
        return Ok(false);
    }
    let revision = revision
        .checked_add(1)
        .ok_or("project settings revision exhausted")?;
    connection.execute(
        "UPDATE project_settings SET revision = ?1, document = ?2 WHERE id = 1",
        params![revision, serde_json::to_string(&document)?],
    )?;
    Ok(true)
}

fn save(
    connection: &mut Connection,
    expected: u32,
    document: Document,
    sources: &[Source],
) -> DatabaseResult<SaveResult> {
    let transaction = connection.transaction_with_behavior(TransactionBehavior::Immediate)?;
    let (current_revision, current) = load(&transaction)?;
    if current == document {
        return Ok(SaveResult::Saved(current_revision, current));
    }
    if expected != current_revision {
        return Ok(SaveResult::Conflict);
    }
    if !valid(&document, &current, sources) {
        return Ok(SaveResult::Invalid);
    }
    let revision = current_revision
        .checked_add(1)
        .ok_or("project settings revision exhausted")?;
    transaction.execute(
        "UPDATE project_settings SET revision = ?1, document = ?2 WHERE id = 1",
        params![revision, serde_json::to_string(&document)?],
    )?;
    transaction.commit()?;
    Ok(SaveResult::Saved(revision, document))
}

fn valid(document: &Document, current: &Document, sources: &[Source]) -> bool {
    if !(1..=3).contains(&document.projects.len()) {
        return false;
    }
    let catalogue: HashSet<_> = sources.iter().map(|source| source.id.as_str()).collect();
    let previous: HashSet<_> = current
        .projects
        .iter()
        .flat_map(|project| project.sources.iter())
        .map(|source| source.id.as_str())
        .collect();
    let mut project_ids = HashSet::new();
    let mut glyphs = HashSet::new();
    let mut source_ids = HashSet::new();
    for project in &document.projects {
        if !valid_id(&project.id)
            || !valid_name(&project.name)
            || !project_ids.insert(project.id.as_str())
            || !glyphs.insert(project.glyph)
        {
            return false;
        }
        for source in &project.sources {
            if !valid_id(&source.id)
                || !source_ids.insert(source.id.as_str())
                || (!catalogue.contains(source.id.as_str())
                    && !previous.contains(source.id.as_str()))
            {
                return false;
            }
        }
    }
    source_ids.len() <= 32
}

fn valid_id(value: &str) -> bool {
    !value.is_empty()
        && value.len() <= 64
        && value
            .bytes()
            .all(|byte| byte.is_ascii_alphanumeric() || matches!(byte, b'-' | b'_' | b'.'))
}

fn valid_name(value: &str) -> bool {
    !value.is_empty()
        && value.len() <= 48
        && value.trim() == value
        && !value.chars().any(char::is_control)
}

pub(super) fn routes() -> Router<Arc<Dashboard>> {
    Router::new()
        .route("/api/v1/admin/projects", get(list).put(update))
        .layer(DefaultBodyLimit::max(8 * 1024))
}

async fn update(
    State(dashboard): State<Arc<Dashboard>>,
    Json(update): Json<Update>,
) -> Result<Json<Collection>, RouteError> {
    let catalogue = dashboard.clone();
    let (result, sources) = dashboard
        .database(move |connection| {
            // Source writes use the same database lock and publish LIVE changes before
            // releasing it, so this catalogue cannot accept a just-removed source.
            let sources = catalogue.project_sources();
            let result = save(
                connection,
                update.revision,
                Document {
                    projects: update.projects,
                },
                &sources,
            )?;
            Ok((result, sources))
        })
        .await?;
    match result {
        SaveResult::Saved(revision, document) => Ok(Json(Collection {
            revision,
            projects: document.projects,
            sources,
        })),
        SaveResult::Conflict => Err((
            StatusCode::CONFLICT,
            "Project settings changed. Reload and retry.",
        )),
        SaveResult::Invalid => Err((
            StatusCode::UNPROCESSABLE_ENTITY,
            "Configure one to three valid projects with distinct Glyphs and sources.",
        )),
    }
}

async fn list(State(dashboard): State<Arc<Dashboard>>) -> Result<Json<Collection>, RouteError> {
    let catalogue = dashboard.clone();
    dashboard
        .database(move |connection| {
            // Read both under the same lock as source changes, off the async runtime.
            let (revision, document) = load(connection)?;
            Ok(Collection {
                revision,
                projects: document.projects,
                sources: catalogue.project_sources(),
            })
        })
        .await
        .map(Json)
}
