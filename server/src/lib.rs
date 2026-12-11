use axum::body::Bytes;
use axum::extract::State;
use axum::http::{HeaderMap, HeaderValue, StatusCode, header};
use axum::response::{IntoResponse, Response};
use axum::routing::get;
use axum::{Extension, Json, Router};
use headers::{ETag, HeaderMapExt, IfNoneMatch};
use ring::digest::{SHA256, digest};
use serde_json::{Value, json};
use std::error::Error;
use std::path::Path;
use std::sync::Arc;
use std::time::Duration;
use tokio::time::Instant;
use uuid::Uuid;

mod dashboard;
mod history;
mod live;
mod pairing;
mod projects;
mod sources;

pub mod collector;

pub use dashboard::DashboardAccess;

const SNAPSHOT_LIMIT: usize = 12 * 1024;
const LAYOUT_ALLOWANCE: usize = 96;
const INCIDENT_AT: Duration = Duration::from_secs(5);
const RECOVERY_AT: Duration = Duration::from_secs(10);

const PROJECT_VIEW_HEADER: &str = "x-opsglyph-view";
const PROJECT_AGE_HEADER: &str = "x-opsglyph-project-age";

#[derive(serde::Serialize)]
struct ProjectView {
    revision: u32,
    observation: u64,
    #[serde(skip)]
    age_s: u64,
    items: Vec<Value>,
}

struct Snapshot {
    body: Bytes,
    etag: ETag,
    etag_key: String,
}

impl Snapshot {
    fn new(
        fixture: &[u8],
        generation: &str,
        sequence: u64,
    ) -> Result<Self, Box<dyn Error + Send + Sync>> {
        let mut document: Value = serde_json::from_slice(fixture)?;
        let fields = document
            .as_object_mut()
            .ok_or("DEMO fixture must be an object")?;
        if fields.get("schema_version").and_then(Value::as_u64) != Some(1)
            || fields.get("sequence").and_then(Value::as_u64) != Some(sequence)
            || fields.get("mode").and_then(Value::as_str) != Some("demo")
        {
            return Err(format!("invalid DEMO fixture at sequence {sequence}").into());
        }
        fields.insert("generation".to_owned(), json!(generation));
        Self::encode(&document, generation, sequence)
    }

    fn encode(
        document: &Value,
        generation: &str,
        sequence: u64,
    ) -> Result<Self, Box<dyn Error + Send + Sync>> {
        let body = serde_json::to_vec(document)?;
        if body.len() > SNAPSHOT_LIMIT - LAYOUT_ALLOWANCE {
            return Err("snapshot exceeds 12 KiB envelope budget".into());
        }
        let etag_key = format!("{generation}-{sequence}");
        Ok(Self {
            body: body.into(),
            etag: format!("\"{etag_key}\"").parse()?,
            etag_key,
        })
    }

    fn body_for_view(
        &self,
        layout: Option<&dashboard::Layout>,
        view: Option<&ProjectView>,
    ) -> Option<Bytes> {
        if layout.is_none() && view.is_none() {
            return Some(self.body.clone());
        }
        let mut document: Value = serde_json::from_slice(&self.body).ok()?;
        if let Some(layout) = layout {
            layout.apply_to(&mut document);
        }
        if let Some(view) = view {
            document["projects"] = serde_json::to_value(view).ok()?;
        }
        loop {
            let body = serde_json::to_vec(&document).ok()?;
            if body.len() <= SNAPSHOT_LIMIT {
                return Some(body.into());
            }
            // The grouped view can omit aggregate detail to respect the existing envelope.
            view?;
            document["targets"].as_array_mut()?.pop()?;
            document["truncated"] = Value::Bool(true);
        }
    }
}

struct Demo {
    started: Instant,
    healthy: Snapshot,
    incident: Snapshot,
    recovered: Snapshot,
}

impl Demo {
    fn new() -> Result<Self, Box<dyn Error + Send + Sync>> {
        let generation = format!("demo-{}", Uuid::new_v4().simple());
        let healthy = Snapshot::new(
            include_bytes!("../../contracts/v1/fixtures/healthy.json"),
            &generation,
            1,
        )?;
        let incident = Snapshot::new(
            include_bytes!("../../contracts/v1/fixtures/incident.json"),
            &generation,
            2,
        )?;
        let recovered = Snapshot::new(
            include_bytes!("../../contracts/v1/fixtures/recovered.json"),
            &generation,
            3,
        )?;
        Ok(Self {
            started: Instant::now(),
            healthy,
            incident,
            recovered,
        })
    }

    fn snapshot(&self) -> &Snapshot {
        let elapsed = self.started.elapsed();
        if elapsed < INCIDENT_AT {
            &self.healthy
        } else if elapsed < RECOVERY_AT {
            &self.incident
        } else {
            &self.recovered
        }
    }
}

#[derive(Clone)]
enum Feed {
    Demo(Arc<Demo>),
    Live(Arc<live::Live>),
}

pub fn demo_router() -> Result<Router, Box<dyn Error + Send + Sync>> {
    Ok(device_router(Feed::Demo(Arc::new(Demo::new()?)), None))
}

pub fn demo_routers(
    database: &Path,
    access: DashboardAccess,
) -> Result<(Router, Router), Box<dyn Error + Send + Sync>> {
    demo_with_device_access(database, access, false)
}

pub fn paired_demo_routers(
    database: &Path,
    access: DashboardAccess,
) -> Result<(Router, Router), Box<dyn Error + Send + Sync>> {
    demo_with_device_access(database, access, true)
}

fn demo_with_device_access(
    database: &Path,
    access: DashboardAccess,
    paired: bool,
) -> Result<(Router, Router), Box<dyn Error + Send + Sync>> {
    let feed = Feed::Demo(Arc::new(Demo::new()?));
    let (dashboard, registry) = dashboard::router(feed.clone(), database, access)?;
    Ok((device_router(feed, Some((registry, paired))), dashboard))
}

pub fn live_routers(
    config: &Path,
    settings: Option<(&Path, DashboardAccess, bool)>,
) -> Result<(Router, Option<Router>), Box<dyn Error + Send + Sync>> {
    let feed = Feed::Live(Arc::new(live::Live::start(
        config,
        settings.map(|(database, _, _)| database),
    )?));
    if let Some((database, access, paired)) = settings {
        let (dashboard, registry) = dashboard::router(feed.clone(), database, access)?;
        return Ok((
            device_router(feed, Some((registry, paired))),
            Some(dashboard),
        ));
    }
    Ok((device_router(feed, None), None))
}

fn device_router(feed: Feed, dashboard: Option<(Arc<dashboard::Dashboard>, bool)>) -> Router {
    let mut snapshot = Router::new().route("/api/v1/device/snapshot", get(device_snapshot));
    if let Some((dashboard, paired)) = dashboard {
        snapshot = snapshot.layer(Extension(dashboard.clone()));
        if paired {
            snapshot = snapshot.route_layer(axum::middleware::from_fn_with_state(
                dashboard,
                pairing::require_device,
            ));
        }
    }
    Router::new()
        .route("/healthz", get(|| async { Json(json!({"status": "ok"})) }))
        .route(
            "/readyz",
            get(|| async { Json(json!({"status": "ready"})) }),
        )
        .merge(snapshot)
        .with_state(feed)
}

async fn device_snapshot(
    State(feed): State<Feed>,
    dashboard: Option<Extension<Arc<dashboard::Dashboard>>>,
    request: HeaderMap,
) -> Response {
    let dashboard = dashboard.map(|Extension(dashboard)| dashboard);
    let layout = dashboard
        .as_ref()
        .map(|dashboard| dashboard.screen_layout());
    if request
        .get(PROJECT_VIEW_HEADER)
        .is_some_and(|view| view == "projects")
        && let (Feed::Live(live), Some(dashboard)) = (&feed, dashboard)
    {
        let live = live.clone();
        return dashboard
            .database(move |connection| {
                let (revision, projects) = projects::load(connection)?;
                live.with_projected_snapshot(&projects, |snapshot, items, observation, age_s| {
                    response_for_snapshot(
                        snapshot,
                        layout.as_ref(),
                        request,
                        Some(ProjectView {
                            revision,
                            observation,
                            age_s,
                            items,
                        }),
                    )
                })
            })
            .await
            .unwrap_or_else(IntoResponse::into_response);
    }
    match feed {
        Feed::Demo(demo) => response_for_snapshot(demo.snapshot(), layout.as_ref(), request, None),
        Feed::Live(live) => live.with_snapshot(|snapshot| {
            response_for_snapshot(snapshot, layout.as_ref(), request, None)
        }),
    }
}

fn response_for_snapshot(
    snapshot: &Snapshot,
    layout: Option<&dashboard::Layout>,
    request: HeaderMap,
    view: Option<ProjectView>,
) -> Response {
    let etag = if layout.is_some() || view.is_some() {
        let mut key = snapshot.etag_key.clone();
        if let Some(layout) = layout {
            key.push_str(&format!("-layout-{}", layout.revision));
        }
        if let Some(view) = &view {
            // Provider revalidation can renew a project's coverage without changing v1.
            let Ok(encoded) = serde_json::to_vec(view) else {
                return StatusCode::INTERNAL_SERVER_ERROR.into_response();
            };
            let hash = digest(&SHA256, &encoded);
            let mut prefix = [0_u8; 16];
            prefix.copy_from_slice(&hash.as_ref()[..16]);
            key.push_str(&format!(
                "-projects-{}-{:032x}",
                view.revision,
                u128::from_be_bytes(prefix)
            ));
        }
        match format!("\"{key}\"").parse::<ETag>() {
            Ok(tag) => tag,
            Err(_) => return StatusCode::INTERNAL_SERVER_ERROR.into_response(),
        }
    } else {
        snapshot.etag.clone()
    };

    let mut response_headers = HeaderMap::new();
    response_headers.typed_insert(etag.clone());
    response_headers.insert(header::VARY, HeaderValue::from_static(PROJECT_VIEW_HEADER));
    if let Some(view) = &view
        && let Ok(age) = HeaderValue::from_str(&view.age_s.to_string())
    {
        response_headers.insert(PROJECT_AGE_HEADER, age);
    }
    response_headers.insert(
        header::CACHE_CONTROL,
        HeaderValue::from_static("private, no-cache"),
    );

    if request
        .typed_get::<IfNoneMatch>()
        .is_some_and(|validator| !validator.precondition_passes(&etag))
    {
        return (StatusCode::NOT_MODIFIED, response_headers).into_response();
    }

    response_headers.insert(
        header::CONTENT_TYPE,
        HeaderValue::from_static("application/json"),
    );
    let Some(body) = snapshot.body_for_view(layout, view.as_ref()) else {
        return StatusCode::INTERNAL_SERVER_ERROR.into_response();
    };
    (response_headers, body).into_response()
}
