use crate::{Feed, device_snapshot};
use axum::extract::{ConnectInfo, DefaultBodyLimit, Request, State};
use axum::http::{HeaderValue, Method, StatusCode, header, uri::Authority};
use axum::middleware::{self, Next};
use axum::response::{Html, IntoResponse, Response};
use axum::routing::get;
use axum::{Json, Router};
use rusqlite::{Connection, OptionalExtension, TransactionBehavior, params};
use serde::{Deserialize, Serialize};
use std::error::Error;
use std::net::{Ipv4Addr, SocketAddr};
use std::path::Path;
use std::sync::{Arc, Mutex, PoisonError};
use std::time::Duration;
use uuid::Uuid;

const SUPERVISOR: Ipv4Addr = Ipv4Addr::new(172, 30, 32, 2);
const INTENT_HEADER: &str = "x-opsglyph-intent";
const MAX_BLOCKS: usize = 5;
const DEFAULT_BLOCKS: [Block; 4] = [
    Block::Health,
    Block::Sources,
    Block::Latency,
    Block::Incidents,
];

#[derive(Clone, Copy)]
pub enum DashboardAccess {
    Loopback,
    HomeAssistantIngress,
}

#[derive(Clone, Copy, PartialEq, Deserialize, Serialize)]
#[serde(rename_all = "snake_case")]
enum Block {
    Health,
    Sources,
    Latency,
    Incidents,
    Delivery,
}

#[derive(Clone, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(super) struct Layout {
    pub(super) revision: u32,
    blocks: Vec<Block>,
}

type DatabaseResult<T> = Result<T, Box<dyn Error + Send + Sync>>;
pub(super) type RouteError = (StatusCode, &'static str);

impl Layout {
    pub(super) fn apply_to(&self, document: &mut serde_json::Value) {
        document["layout"] = serde_json::json!(self.blocks);
    }

    fn valid(&self) -> bool {
        (1..=MAX_BLOCKS).contains(&self.blocks.len())
            && self
                .blocks
                .iter()
                .enumerate()
                .all(|(index, block)| !self.blocks[..index].contains(block))
    }

    fn load(database: &Connection) -> DatabaseResult<Self> {
        let encoded = database
            .query_row(
                "SELECT revision, blocks FROM dashboard_layout WHERE id = 1",
                [],
                |row| Ok((row.get::<_, u32>(0)?, row.get::<_, String>(1)?)),
            )
            .optional()?;
        let Some((revision, blocks)) = encoded else {
            return Ok(Self {
                revision: 0,
                blocks: DEFAULT_BLOCKS.to_vec(),
            });
        };
        let layout = Self {
            revision,
            blocks: serde_json::from_str(&blocks)?,
        };
        if !layout.valid() {
            return Err("invalid stored dashboard layout".into());
        }
        Ok(layout)
    }

    fn save(self, database: &mut Connection) -> DatabaseResult<Option<Self>> {
        let transaction = database.transaction_with_behavior(TransactionBehavior::Immediate)?;
        let current = Self::load(&transaction)?;
        if self.blocks == current.blocks {
            return Ok(Some(current));
        }
        if self.revision != current.revision {
            return Ok(None);
        }
        let revision = current
            .revision
            .checked_add(1)
            .ok_or("dashboard revision exhausted")?;
        transaction.execute(
            "INSERT INTO dashboard_layout (id, revision, blocks) VALUES (1, ?1, ?2)
             ON CONFLICT(id) DO UPDATE SET revision = excluded.revision, blocks = excluded.blocks",
            params![revision, serde_json::to_string(&self.blocks)?],
        )?;
        transaction.commit()?;
        Ok(Some(Self {
            revision,
            blocks: self.blocks,
        }))
    }
}

pub(super) struct Dashboard {
    access: DashboardAccess,
    intent: String,
    database: Mutex<Connection>,
    current_layout: Mutex<Layout>,
    feed: Feed,
}

impl Dashboard {
    pub(super) fn screen_layout(&self) -> Layout {
        self.current_layout
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .clone()
    }

    pub(super) fn live(&self) -> Option<Arc<crate::live::Live>> {
        match &self.feed {
            Feed::Live(live) => Some(live.clone()),
            Feed::Demo(_) => None,
        }
    }

    pub(super) fn project_sources(&self) -> Result<Vec<crate::projects::Source>, RouteError> {
        project_sources(&self.feed).map_err(|_| {
            (
                StatusCode::SERVICE_UNAVAILABLE,
                "Project source catalogue is unavailable.",
            )
        })
    }

    pub(super) async fn database<T: Send + 'static>(
        self: Arc<Self>,
        query: impl FnOnce(&mut Connection) -> DatabaseResult<T> + Send + 'static,
    ) -> Result<T, RouteError> {
        let result = tokio::task::spawn_blocking(move || {
            let mut connection = self
                .database
                .lock()
                .map_err(|_| "dashboard database lock poisoned")?;
            query(&mut connection)
        })
        .await;
        match result {
            Ok(Ok(value)) => Ok(value),
            _ => {
                eprintln!("OpsGlyph could not access the dashboard database");
                Err((
                    StatusCode::SERVICE_UNAVAILABLE,
                    "Dashboard storage is unavailable.",
                ))
            }
        }
    }
}

fn project_sources(feed: &Feed) -> DatabaseResult<Vec<crate::projects::Source>> {
    let mut sources = match feed {
        Feed::Demo(_) => Vec::new(),
        Feed::Live(live) => live.project_sources(),
    };
    sources.sort_by(|left, right| left.id.cmp(&right.id));
    Ok(sources)
}

pub(super) fn router(
    feed: Feed,
    path: &Path,
    access: DashboardAccess,
) -> Result<(Router, Arc<Dashboard>), Box<dyn Error + Send + Sync>> {
    let database = Connection::open(path)?;
    database.busy_timeout(Duration::from_millis(100))?;
    database.execute_batch(
        "CREATE TABLE IF NOT EXISTS dashboard_layout (
            id INTEGER PRIMARY KEY CHECK (id = 1),
            revision INTEGER NOT NULL CHECK (revision > 0),
            blocks TEXT NOT NULL
        ) STRICT;
        CREATE TABLE IF NOT EXISTS paired_devices (
            id TEXT PRIMARY KEY,
            name TEXT NOT NULL,
            token_hash BLOB NOT NULL CHECK (length(token_hash) = 32)
        ) STRICT;",
    )?;
    crate::history::initialize(&database)?;
    crate::sources::initialize(&database)?;
    crate::projects::initialize(&database, &project_sources(&feed)?)?;
    let current_layout = Mutex::new(Layout::load(&database)?);
    let dashboard = Arc::new(Dashboard {
        access,
        intent: Uuid::new_v4().simple().to_string(),
        database: Mutex::new(database),
        current_layout,
        feed: feed.clone(),
    });
    let snapshots = Router::new()
        .route("/api/v1/dashboard/snapshot", get(device_snapshot))
        .with_state(feed);
    let app = Router::new()
        .route("/", get(index))
        .route("/logo.png", get(logo))
        .route("/dashboard.css", get(stylesheet))
        .route("/locale.js", get(locale_script))
        .route("/dashboard.js", get(script))
        .route("/devices.js", get(devices_script))
        .route("/projects.js", get(projects_script))
        .route("/sources.js", get(sources_script))
        .route("/api/v1/dashboard/layout", get(get_layout).put(save_layout))
        .route("/api/v1/admin/incidents", get(crate::history::recent))
        .merge(crate::pairing::routes())
        .merge(crate::projects::routes())
        .merge(crate::sources::routes())
        .with_state(dashboard.clone())
        .merge(snapshots)
        .layer(DefaultBodyLimit::max(1024))
        .layer(middleware::from_fn_with_state(dashboard.clone(), guard));
    Ok((app, dashboard))
}

async fn guard(State(dashboard): State<Arc<Dashboard>>, request: Request, next: Next) -> Response {
    let peer = request
        .extensions()
        .get::<ConnectInfo<SocketAddr>>()
        .map(|value| value.0.ip());
    let headers = request.headers();
    let authorized = match dashboard.access {
        DashboardAccess::Loopback => {
            peer == Some(Ipv4Addr::LOCALHOST.into())
                && headers
                    .get(header::HOST)
                    .and_then(|host| host.to_str().ok())
                    .and_then(|host| host.parse::<Authority>().ok())
                    .is_some_and(|host| matches!(host.host(), "127.0.0.1" | "localhost"))
        }
        DashboardAccess::HomeAssistantIngress => {
            // Supervisor replaces these headers with the authenticated user's identity.
            peer == Some(SUPERVISOR.into())
                && headers
                    .get("x-remote-user-id")
                    .is_some_and(|id| !id.is_empty())
                && headers
                    .get("x-remote-user-groups")
                    .and_then(|groups| groups.to_str().ok())
                    .is_some_and(|groups| {
                        groups
                            .split(',')
                            .any(|group| group.trim() == "system-admin")
                    })
        }
    };
    if !authorized {
        return (StatusCode::FORBIDDEN, "Dashboard access denied.").into_response();
    }
    if !matches!(request.method(), &Method::GET | &Method::HEAD)
        && (headers
            .get(INTENT_HEADER)
            .is_none_or(|value| value.as_bytes() != dashboard.intent.as_bytes())
            || headers
                .get("sec-fetch-site")
                .is_some_and(|site| site == "cross-site"))
    {
        return (
            StatusCode::FORBIDDEN,
            "Refresh the dashboard to save changes.",
        )
            .into_response();
    }
    let mut response = next.run(request).await;
    response
        .headers_mut()
        .insert(header::CACHE_CONTROL, HeaderValue::from_static("no-store"));
    response.headers_mut().insert(
        header::X_CONTENT_TYPE_OPTIONS,
        HeaderValue::from_static("nosniff"),
    );
    response.headers_mut().insert(header::CONTENT_SECURITY_POLICY, HeaderValue::from_static(
        "default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self'; connect-src 'self'; frame-ancestors 'self'; base-uri 'none'; form-action 'none'",
    ));
    response
}

async fn index(State(dashboard): State<Arc<Dashboard>>) -> Html<String> {
    Html(include_str!("dashboard/index.html").replacen("{{csrf}}", &dashboard.intent, 1))
}

async fn stylesheet() -> ([(header::HeaderName, &'static str); 1], &'static str) {
    (
        [(header::CONTENT_TYPE, "text/css; charset=utf-8")],
        include_str!("dashboard/dashboard.css"),
    )
}

async fn logo() -> ([(header::HeaderName, &'static str); 1], &'static [u8]) {
    (
        [(header::CONTENT_TYPE, "image/png")],
        include_bytes!("dashboard/logo.png"),
    )
}

async fn locale_script() -> ([(header::HeaderName, &'static str); 1], &'static str) {
    (
        [(header::CONTENT_TYPE, "text/javascript; charset=utf-8")],
        include_str!("dashboard/locale.js"),
    )
}

async fn script() -> ([(header::HeaderName, &'static str); 1], &'static str) {
    (
        [(header::CONTENT_TYPE, "text/javascript; charset=utf-8")],
        include_str!("dashboard/dashboard.js"),
    )
}

async fn devices_script() -> ([(header::HeaderName, &'static str); 1], &'static str) {
    (
        [(header::CONTENT_TYPE, "text/javascript; charset=utf-8")],
        include_str!("dashboard/devices.js"),
    )
}

async fn sources_script() -> ([(header::HeaderName, &'static str); 1], &'static str) {
    (
        [(header::CONTENT_TYPE, "text/javascript; charset=utf-8")],
        include_str!("dashboard/sources.js"),
    )
}

async fn projects_script() -> ([(header::HeaderName, &'static str); 1], &'static str) {
    (
        [(header::CONTENT_TYPE, "text/javascript; charset=utf-8")],
        include_str!("dashboard/projects.js"),
    )
}

async fn get_layout(State(dashboard): State<Arc<Dashboard>>) -> Result<Json<Layout>, RouteError> {
    dashboard
        .database(|database| Layout::load(database))
        .await
        .map(Json)
}

async fn save_layout(
    State(dashboard): State<Arc<Dashboard>>,
    Json(layout): Json<Layout>,
) -> Result<Json<Layout>, RouteError> {
    if !layout.valid() {
        return Err((
            StatusCode::UNPROCESSABLE_ENTITY,
            "Choose one to five different blocks.",
        ));
    }
    let publisher = dashboard.clone();
    dashboard
        .database(move |database| {
            let saved = layout.save(database)?;
            if let Some(saved) = &saved {
                // Publish while the database lock still serializes competing saves.
                *publisher
                    .current_layout
                    .lock()
                    .unwrap_or_else(PoisonError::into_inner) = saved.clone();
            }
            Ok(saved)
        })
        .await?
        .map(Json)
        .ok_or((
            StatusCode::CONFLICT,
            "The dashboard layout changed. Reload the saved layout.",
        ))
}
