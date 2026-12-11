use crate::collector::ProbeResult;
use crate::dashboard::{Dashboard, RouteError};
use crate::live::HttpSource;
use axum::extract::{Path, State};
use axum::http::StatusCode;
use axum::routing::{get, post};
use axum::{Json, Router};
use rusqlite::{Connection, TransactionBehavior, params};
use serde::Serialize;
use serde_json::{Value, json};
use std::error::Error;
use std::sync::Arc;

type DatabaseResult<T> = Result<T, Box<dyn Error + Send + Sync>>;

struct Stored {
    revision: i64,
    sources: Vec<HttpSource>,
}

#[derive(Serialize)]
struct Collection {
    mode: &'static str,
    editable: bool,
    approved_addresses: Vec<String>,
    sources: Vec<HttpSource>,
}

pub(super) fn initialize(connection: &Connection) -> DatabaseResult<()> {
    connection.execute_batch(
        "CREATE TABLE IF NOT EXISTS http_sources (
            id TEXT PRIMARY KEY,
            name TEXT NOT NULL,
            url TEXT NOT NULL,
            approved_address TEXT NOT NULL,
            expected_status INTEGER NOT NULL,
            interval_s INTEGER NOT NULL,
            timeout_s INTEGER NOT NULL DEFAULT 3 CHECK (timeout_s BETWEEN 1 AND 30)
        ) STRICT;
        CREATE TABLE IF NOT EXISTS http_sources_state (
            id INTEGER PRIMARY KEY CHECK (id = 1),
            revision INTEGER NOT NULL
        ) STRICT;",
    )?;
    connection.execute(
        "INSERT OR IGNORE INTO http_sources_state (id, revision) VALUES (1, 0)",
        [],
    )?;
    let has_timeout = {
        let mut statement = connection.prepare("PRAGMA table_info(http_sources)")?;
        let columns = statement.query_map([], |row| row.get::<_, String>(1))?;
        let mut found = false;
        for column in columns {
            found |= column? == "timeout_s";
        }
        found
    };
    if !has_timeout {
        connection.execute(
            "ALTER TABLE http_sources ADD COLUMN timeout_s INTEGER NOT NULL DEFAULT 3
             CHECK (timeout_s BETWEEN 1 AND 30)",
            [],
        )?;
    }
    Ok(())
}

pub(super) fn load(connection: &Connection) -> DatabaseResult<Vec<HttpSource>> {
    Ok(load_stored(connection)?.sources)
}

pub(super) fn load_effective(
    connection: &Connection,
    bootstrap: &[HttpSource],
) -> DatabaseResult<(Vec<HttpSource>, bool)> {
    let stored = load_stored(connection)?;
    let should_bootstrap =
        stored.revision == 0 && stored.sources.is_empty() && !bootstrap.is_empty();
    Ok(if should_bootstrap {
        let mut sources = bootstrap.to_vec();
        sources.sort_unstable_by(|left, right| left.id.cmp(&right.id));
        (sources, true)
    } else {
        (stored.sources, false)
    })
}

pub(super) fn commit_bootstrap(
    connection: &mut Connection,
    bootstrap: &[HttpSource],
) -> DatabaseResult<bool> {
    let transaction = connection.transaction_with_behavior(TransactionBehavior::Immediate)?;
    let revision: i64 = transaction.query_row(
        "SELECT revision FROM http_sources_state WHERE id = 1",
        [],
        |row| row.get(0),
    )?;
    let empty = transaction.query_row("SELECT COUNT(*) FROM http_sources", [], |row| {
        row.get::<_, i64>(0)
    })? == 0;
    if revision != 0 || !empty {
        return Ok(false);
    }
    for source in bootstrap {
        insert(&transaction, source)?;
    }
    transaction.commit()?;
    Ok(true)
}

fn load_stored(connection: &Connection) -> DatabaseResult<Stored> {
    let revision = connection.query_row(
        "SELECT revision FROM http_sources_state WHERE id = 1",
        [],
        |row| row.get(0),
    )?;
    let mut statement = connection.prepare(
        "SELECT id, name, url, approved_address, expected_status, interval_s, timeout_s
         FROM http_sources ORDER BY id",
    )?;
    let rows = statement.query_map([], |row| {
        let address: String = row.get(3)?;
        Ok((
            row.get::<_, String>(0)?,
            row.get::<_, String>(1)?,
            row.get::<_, String>(2)?,
            address,
            row.get::<_, u16>(4)?,
            row.get::<_, u16>(5)?,
            row.get::<_, u8>(6)?,
        ))
    })?;
    let mut sources = Vec::new();
    for row in rows {
        let (id, name, url, address, expected_status, interval_s, timeout_s) = row?;
        sources.push(HttpSource {
            id,
            name,
            url,
            approved_address: address.parse()?,
            expected_status,
            interval_s: u64::from(interval_s),
            timeout_s: u64::from(timeout_s),
        });
    }
    Ok(Stored { revision, sources })
}

fn save(
    connection: &mut Connection,
    expected: i64,
    sources: &[HttpSource],
    detached_id: Option<&str>,
    created_id: Option<&str>,
) -> DatabaseResult<bool> {
    let transaction = connection.transaction_with_behavior(TransactionBehavior::Immediate)?;
    let current: i64 = transaction.query_row(
        "SELECT revision FROM http_sources_state WHERE id = 1",
        [],
        |row| row.get(0),
    )?;
    if current != expected {
        return Ok(false);
    }
    transaction.execute("DELETE FROM http_sources", [])?;
    for source in sources {
        insert(&transaction, source)?;
    }
    // Older versions could leave an open record behind after deleting a source.
    if let Some(id) = detached_id.or(created_id) {
        crate::history::end_tracking(&transaction, id)?;
    }
    if let Some(id) = detached_id {
        crate::projects::detach_source(&transaction, id)?;
    }
    transaction.execute(
        "UPDATE http_sources_state SET revision = revision + 1 WHERE id = 1",
        [],
    )?;
    transaction.commit()?;
    Ok(true)
}

fn insert(connection: &Connection, source: &HttpSource) -> DatabaseResult<()> {
    connection.execute(
        "INSERT INTO http_sources
         (id, name, url, approved_address, expected_status, interval_s, timeout_s)
         VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7)",
        params![
            source.id,
            source.name,
            source.url,
            source.approved_address.to_string(),
            source.expected_status,
            u16::try_from(source.interval_s)?,
            u8::try_from(source.timeout_s)?,
        ],
    )?;
    Ok(())
}

pub(super) fn routes() -> Router<Arc<Dashboard>> {
    Router::new()
        .route("/api/v1/admin/sources", get(list).post(create))
        .route(
            "/api/v1/admin/sources/{id}",
            axum::routing::patch(update).delete(remove),
        )
        .route("/api/v1/admin/sources/{id}/test", post(test))
}

async fn list(State(dashboard): State<Arc<Dashboard>>) -> Result<Json<Collection>, RouteError> {
    let Some(live) = dashboard.live() else {
        return Ok(Json(Collection {
            mode: "demo",
            editable: false,
            approved_addresses: Vec::new(),
            sources: Vec::new(),
        }));
    };
    let sources = dashboard
        .clone()
        .database(|connection| load(connection))
        .await?;
    Ok(Json(Collection {
        mode: "live",
        editable: true,
        approved_addresses: live
            .approved_addresses()
            .into_iter()
            .map(|address| address.to_string())
            .collect(),
        sources,
    }))
}

async fn create(
    State(dashboard): State<Arc<Dashboard>>,
    Json(source): Json<HttpSource>,
) -> Result<(StatusCode, Json<HttpSource>), RouteError> {
    let source_for_response = source.clone();
    change(dashboard, None, Some(source)).await?;
    Ok((StatusCode::CREATED, Json(source_for_response)))
}

async fn update(
    State(dashboard): State<Arc<Dashboard>>,
    Path(id): Path<String>,
    Json(source): Json<HttpSource>,
) -> Result<Json<HttpSource>, RouteError> {
    if source.id != id {
        return Err((
            StatusCode::UNPROCESSABLE_ENTITY,
            "Source ID cannot be changed.",
        ));
    }
    let response = source.clone();
    change(dashboard, Some(id), Some(source)).await?;
    Ok(Json(response))
}

async fn remove(
    State(dashboard): State<Arc<Dashboard>>,
    Path(id): Path<String>,
) -> Result<StatusCode, RouteError> {
    change(dashboard, Some(id), None).await?;
    Ok(StatusCode::NO_CONTENT)
}

async fn change(
    dashboard: Arc<Dashboard>,
    existing_id: Option<String>,
    replacement: Option<HttpSource>,
) -> Result<(), RouteError> {
    let Some(live) = dashboard.live() else {
        return Err((
            StatusCode::CONFLICT,
            "HTTP sources are available in LIVE mode only.",
        ));
    };
    if replacement
        .as_ref()
        .is_some_and(|source| !live.permits_http(source))
    {
        return Err((
            StatusCode::UNPROCESSABLE_ENTITY,
            "Invalid or unapproved HTTP source.",
        ));
    }
    let mut stored = dashboard
        .clone()
        .database(|connection| load_stored(connection))
        .await?;
    let detached_id = replacement.is_none().then(|| existing_id.clone()).flatten();
    let created_id = replacement
        .as_ref()
        .filter(|_| existing_id.is_none())
        .map(|source| source.id.clone());
    match (existing_id, replacement) {
        (None, Some(source)) => {
            if stored.sources.iter().any(|current| current.id == source.id) {
                return Err((
                    StatusCode::CONFLICT,
                    "A source with this ID already exists.",
                ));
            }
            stored.sources.push(source);
        }
        (Some(id), Some(source)) => {
            let Some(current) = stored.sources.iter_mut().find(|current| current.id == id) else {
                return Err((StatusCode::NOT_FOUND, "HTTP source not found."));
            };
            *current = source;
        }
        (Some(id), None) => {
            let before = stored.sources.len();
            stored.sources.retain(|source| source.id != id);
            if stored.sources.len() == before {
                return Err((StatusCode::NOT_FOUND, "HTTP source not found."));
            }
        }
        (None, None) => return Err((StatusCode::BAD_REQUEST, "Invalid source change.")),
    }
    let prepared = live.prepare_http(stored.sources.clone()).map_err(|_| {
        (
            StatusCode::UNPROCESSABLE_ENTITY,
            "Invalid or unapproved HTTP source.",
        )
    })?;
    let revision = stored.revision;
    let updated = dashboard
        .database(move |connection| {
            live.apply_http(prepared, || {
                save(
                    connection,
                    revision,
                    &stored.sources,
                    detached_id.as_deref(),
                    created_id.as_deref(),
                )
            })
        })
        .await?;
    if !updated {
        return Err((
            StatusCode::CONFLICT,
            "HTTP sources changed. Reload and retry.",
        ));
    }
    Ok(())
}

async fn test(
    State(dashboard): State<Arc<Dashboard>>,
    Path(id): Path<String>,
) -> Result<Json<Value>, RouteError> {
    let Some(live) = dashboard.live() else {
        return Err((
            StatusCode::CONFLICT,
            "HTTP sources are available in LIVE mode only.",
        ));
    };
    let source = dashboard
        .database(move |connection| load(connection))
        .await?
        .into_iter()
        .find(|source| source.id == id)
        .ok_or((StatusCode::NOT_FOUND, "HTTP source not found."))?;
    let result = live.test_http(source).await.map_err(|_| {
        (
            StatusCode::UNPROCESSABLE_ENTITY,
            "Invalid or unapproved HTTP source.",
        )
    })?;
    Ok(Json(match result {
        ProbeResult::Healthy { latency_ms } => json!({"outcome":"healthy","latency_ms":latency_ms}),
        ProbeResult::Failed => json!({"outcome":"failed"}),
        ProbeResult::Unknown => json!({"outcome":"unknown"}),
    }))
}
