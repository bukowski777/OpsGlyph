use crate::collector::ProbeResult;
use crate::dashboard::{Dashboard, RouteError};
use crate::live::HttpSource;
use axum::extract::{DefaultBodyLimit, Path, State};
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
            timeout_s INTEGER NOT NULL DEFAULT 3 CHECK (timeout_s BETWEEN 1 AND 30),
            json_check TEXT,
            fast_confirmation INTEGER NOT NULL DEFAULT 0 CHECK (fast_confirmation IN (0, 1))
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
    let columns = {
        let mut statement = connection.prepare("PRAGMA table_info(http_sources)")?;
        statement
            .query_map([], |row| row.get::<_, String>(1))?
            .collect::<Result<Vec<_>, _>>()?
    };
    if !columns.iter().any(|name| name == "timeout_s") {
        connection.execute(
            "ALTER TABLE http_sources ADD COLUMN timeout_s INTEGER NOT NULL DEFAULT 3
             CHECK (timeout_s BETWEEN 1 AND 30)",
            [],
        )?;
    }
    if !columns.iter().any(|name| name == "json_check") {
        connection.execute("ALTER TABLE http_sources ADD COLUMN json_check TEXT", [])?;
    }
    if !columns.iter().any(|name| name == "fast_confirmation") {
        connection.execute(
            "ALTER TABLE http_sources ADD COLUMN fast_confirmation INTEGER NOT NULL DEFAULT 0
             CHECK (fast_confirmation IN (0, 1))",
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
        "SELECT id, name, url, approved_address, expected_status, interval_s, timeout_s, json_check,
                fast_confirmation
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
            row.get::<_, Option<String>>(7)?,
            row.get::<_, bool>(8)?,
        ))
    })?;
    let mut sources = Vec::new();
    for row in rows {
        let (
            id,
            name,
            url,
            address,
            expected_status,
            interval_s,
            timeout_s,
            json_check,
            fast_confirmation,
        ) = row?;
        sources.push(HttpSource {
            id,
            name,
            url,
            approved_address: address.parse()?,
            expected_status,
            interval_s: u64::from(interval_s),
            fast_confirmation,
            timeout_s: u64::from(timeout_s),
            json_check: json_check
                .as_deref()
                .map(serde_json::from_str)
                .transpose()?,
        });
    }
    Ok(Stored { revision, sources })
}

fn save(
    connection: &mut Connection,
    expected: i64,
    id: &str,
    replacement: Option<&HttpSource>,
    creating: bool,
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
    if !creating {
        transaction.execute("DELETE FROM http_sources WHERE id = ?1", [id])?;
    }
    if let Some(source) = replacement {
        insert(&transaction, source)?;
    }
    // Older versions could leave an open record behind after deleting a source.
    if creating || replacement.is_none() {
        crate::history::end_tracking(&transaction, id)?;
    }
    if replacement.is_none() {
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
         (id, name, url, approved_address, expected_status, interval_s, timeout_s, json_check,
          fast_confirmation)
         VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)",
        params![
            source.id,
            source.name,
            source.url,
            source.approved_address.to_string(),
            source.expected_status,
            u16::try_from(source.interval_s)?,
            u8::try_from(source.timeout_s)?,
            source
                .json_check
                .as_ref()
                .map(serde_json::to_string)
                .transpose()?,
            source.fast_confirmation,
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
        // Leave room for escaped JSON field names and values at the URL limit.
        .layer(DefaultBodyLimit::max(2 * 1024))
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
    let invalid = (
        StatusCode::UNPROCESSABLE_ENTITY,
        "Invalid or unapproved HTTP source.",
    );
    let probe = replacement
        .as_ref()
        .map(|source| live.prepare_http(source))
        .transpose()
        .map_err(|_| invalid)?;
    let creating = existing_id.is_none();
    let id = existing_id
        .or_else(|| replacement.as_ref().map(|source| source.id.clone()))
        .ok_or((StatusCode::BAD_REQUEST, "Invalid source change."))?;
    let stored = dashboard
        .clone()
        .database(|connection| load_stored(connection))
        .await?;
    let previous = stored.sources.iter().find(|source| source.id == id);
    if creating {
        if previous.is_some() {
            return Err((
                StatusCode::CONFLICT,
                "A source with this ID already exists.",
            ));
        }
        if !live.has_http_capacity(stored.sources.len()) {
            return Err(invalid);
        }
    } else if previous.is_none() {
        return Err((StatusCode::NOT_FOUND, "HTTP source not found."));
    } else if previous == replacement.as_ref() {
        return Ok(());
    }
    let revision = stored.revision;
    let updated = dashboard
        .database(move |connection| {
            live.apply_http(&id, creating, replacement.as_ref().zip(probe), || {
                save(connection, revision, &id, replacement.as_ref(), creating)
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
    let (result, reason) = live.test_http(source).await.map_err(|_| {
        (
            StatusCode::UNPROCESSABLE_ENTITY,
            "Invalid or unapproved HTTP source.",
        )
    })?;
    let mut output = match result {
        ProbeResult::Healthy { latency_ms } => json!({"outcome":"healthy","latency_ms":latency_ms}),
        ProbeResult::Failed => json!({"outcome":"failed"}),
        ProbeResult::Unknown => json!({"outcome":"unknown"}),
    };
    if let Some(reason) = reason {
        output["reason"] = json!(reason);
    }
    Ok(Json(output))
}
