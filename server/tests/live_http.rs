use axum::Router;
use axum::body::{Body, to_bytes};
use axum::http::{Request, StatusCode};
use axum::routing::get;
use opsglyph_server::{DashboardAccess, live_routers};
use serde_json::{Value, json};
use std::sync::Arc;
use std::sync::atomic::{AtomicU16, AtomicU64, Ordering};
use std::time::Duration;
use tokio::time::{sleep, timeout};
use tower::ServiceExt;
use uuid::Uuid;

async fn wait_for_health(app: &Router, health: &str, incidents: u64) -> Value {
    timeout(Duration::from_secs(5), async {
        loop {
            let response = app
                .clone()
                .oneshot(
                    Request::get("/api/v1/device/snapshot")
                        .body(Body::empty())
                        .unwrap(),
                )
                .await
                .unwrap();
            assert_eq!(response.status(), StatusCode::OK);
            let bytes = to_bytes(response.into_body(), 12 * 1024).await.unwrap();
            let snapshot: Value = serde_json::from_slice(&bytes).unwrap();
            assert_eq!(snapshot["mode"], "live");
            if snapshot["summary"]["health"] == health
                && snapshot["summary"]["open_incidents"] == incidents
            {
                return snapshot;
            }
            sleep(Duration::from_millis(20)).await;
        }
    })
    .await
    .unwrap()
}

async fn wait_for_observed_change(app: &Router, previous: &Value) -> Value {
    timeout(Duration::from_secs(5), async {
        loop {
            let response = app
                .clone()
                .oneshot(
                    Request::get("/api/v1/device/snapshot")
                        .body(Body::empty())
                        .unwrap(),
                )
                .await
                .unwrap();
            let snapshot: Value =
                serde_json::from_slice(&to_bytes(response.into_body(), 12 * 1024).await.unwrap())
                    .unwrap();
            if snapshot["targets"][0]["observed_at"] != *previous {
                return snapshot;
            }
            sleep(Duration::from_millis(20)).await;
        }
    })
    .await
    .unwrap()
}

#[tokio::test]
async fn two_definitive_checks_open_and_resolve_an_http_incident() {
    let response_status = Arc::new(AtomicU16::new(200));
    let status = response_status.clone();
    let response_delay_ms = Arc::new(AtomicU64::new(0));
    let delay = response_delay_ms.clone();
    let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
    let address = listener.local_addr().unwrap();
    let controlled_source = Router::new().route(
        "/health",
        get(move || {
            let status = status.clone();
            let delay = delay.clone();
            async move {
                sleep(Duration::from_millis(delay.load(Ordering::Relaxed))).await;
                StatusCode::from_u16(status.load(Ordering::Relaxed)).unwrap()
            }
        }),
    );
    let server =
        tokio::spawn(async move { axum::serve(listener, controlled_source).await.unwrap() });
    let directory = std::env::temp_dir().join(format!("opsglyph-live-{}", Uuid::new_v4()));
    std::fs::create_dir(&directory).unwrap();
    let path = directory.join("sources.json");
    let database = directory.join("settings.sqlite3");
    let settings = Some((database.as_path(), DashboardAccess::Loopback, false));
    std::fs::write(&path, json!({"http": [{
        "id": "fixture", "name": "Controlled service", "url": format!("http://{address}/health"),
        "approved_address": address.to_string(), "interval_s": 1, "timeout_s": 1,
    }]}).to_string()).unwrap();
    let (app, dashboard) = live_routers(&path, settings).unwrap();

    let healthy = wait_for_health(&app, "ok", 0).await;
    assert_eq!(healthy["summary"]["fresh"], 1);
    assert!(healthy["targets"][0]["metrics"]["latency_ms"].is_u64());
    let first_success = healthy["targets"][0]["metrics"]["last_success_at"]
        .as_str()
        .unwrap()
        .to_owned();
    assert!(first_success.ends_with('Z'));

    response_status.store(503, Ordering::Relaxed);
    wait_for_health(&app, "warning", 0).await;
    let opened = wait_for_health(&app, "critical", 1).await;
    assert_eq!(opened["incidents"][0]["target_id"], "fixture");
    assert!(opened["targets"][0]["metrics"]["latency_ms"].is_null());
    assert_eq!(
        opened["targets"][0]["metrics"]["last_success_at"],
        first_success
    );

    response_status.store(200, Ordering::Relaxed);
    response_delay_ms.store(1_500, Ordering::Relaxed);
    let timed_out = wait_for_observed_change(&app, &opened["targets"][0]["observed_at"]).await;
    assert_eq!(timed_out["targets"][0]["health"], "critical");
    assert!(timed_out["targets"][0]["metrics"]["latency_ms"].is_null());
    assert_eq!(
        timed_out["targets"][0]["metrics"]["last_success_at"],
        first_success
    );

    response_status.store(401, Ordering::Relaxed);
    response_delay_ms.store(0, Ordering::Relaxed);
    let unknown = wait_for_health(&app, "unknown", 1).await;
    assert_eq!(unknown["incidents"][0]["id"], opened["incidents"][0]["id"]);
    assert_eq!(
        unknown["targets"][0]["observed_at"],
        timed_out["targets"][0]["observed_at"]
    );
    assert_eq!(unknown["generation"], healthy["generation"]);
    assert_eq!(
        unknown["targets"][0]["metrics"]["last_success_at"],
        first_success
    );
    drop((app, dashboard));

    let (app, dashboard) = live_routers(&path, settings).unwrap();
    let restored = wait_for_health(&app, "unknown", 1).await;
    assert_eq!(restored["incidents"][0]["id"], opened["incidents"][0]["id"]);

    response_status.store(200, Ordering::Relaxed);
    wait_for_health(&app, "critical", 1).await;
    let recovered = wait_for_health(&app, "ok", 0).await;
    assert_eq!(recovered["incidents"], json!([]));
    assert_ne!(recovered["generation"], healthy["generation"]);
    assert_ne!(
        recovered["targets"][0]["metrics"]["last_success_at"],
        first_success
    );
    let history = rusqlite::Connection::open(database).unwrap();
    let resolved: bool = history
        .query_row(
            "SELECT resolved_at IS NOT NULL AND resolution_reason = 'recovered' FROM incidents",
            [],
            |row| row.get(0),
        )
        .unwrap();
    assert!(resolved);
    drop((app, dashboard, history));
    std::fs::remove_dir_all(directory).unwrap();
    server.abort();
}
