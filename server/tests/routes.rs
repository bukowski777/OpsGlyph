use axum::Router;
use axum::body::{Body, to_bytes};
use axum::http::{Request, StatusCode, header};
use axum::response::Response;
use opsglyph_server::demo_router;
use serde_json::Value;
use std::time::Duration;
use tower::ServiceExt;

const SNAPSHOT: &str = "/api/v1/device/snapshot";
const DEVICE_LIMIT: usize = 12 * 1024;

async fn get(app: &Router, path: &str, validators: &[&str]) -> Response {
    let mut request = Request::get(path);
    for validator in validators {
        request = request.header(header::IF_NONE_MATCH, *validator);
    }
    app.clone()
        .oneshot(request.body(Body::empty()).unwrap())
        .await
        .unwrap()
}

async fn json_body(response: Response) -> Value {
    assert_eq!(response.status(), StatusCode::OK);
    assert_eq!(response.headers()[header::CONTENT_TYPE], "application/json");
    serde_json::from_slice(&to_bytes(response.into_body(), DEVICE_LIMIT).await.unwrap()).unwrap()
}

#[tokio::test]
async fn health_and_readiness_are_available() {
    let app = demo_router().unwrap();
    assert_eq!(
        json_body(get(&app, "/healthz", &[]).await).await["status"],
        "ok"
    );
    assert_eq!(
        json_body(get(&app, "/readyz", &[]).await).await["status"],
        "ready"
    );
}

#[tokio::test(start_paused = true)]
async fn snapshot_tracks_the_demo_replay_and_revalidates_unchanged_bytes() {
    let app = demo_router().unwrap();
    let initial = get(&app, SNAPSHOT, &[]).await;
    let initial_tag = initial.headers()[header::ETAG].to_str().unwrap().to_owned();
    assert_eq!(
        initial.headers()[header::CACHE_CONTROL],
        "private, no-cache"
    );
    let healthy = json_body(initial).await;
    assert_eq!(healthy["schema_version"], 1);
    assert_eq!(healthy["mode"], "demo");
    assert_eq!(healthy["summary"]["health"], "ok");
    assert_eq!(healthy["summary"]["open_incidents"], 0);

    for tag in [initial_tag.clone(), format!("W/{initial_tag}"), "*".into()] {
        let cached = get(&app, SNAPSHOT, &[&tag]).await;
        assert_eq!(cached.status(), StatusCode::NOT_MODIFIED);
        assert_eq!(cached.headers()[header::ETAG], initial_tag.as_str());
        assert_eq!(cached.headers()[header::CACHE_CONTROL], "private, no-cache");
        assert!(to_bytes(cached.into_body(), 0).await.unwrap().is_empty());
    }
    let weak = format!("W/{initial_tag}");
    let list = format!("\"unrelated\", {weak}");
    assert_eq!(
        get(&app, SNAPSHOT, &[&list]).await.status(),
        StatusCode::NOT_MODIFIED
    );
    assert_eq!(
        get(&app, SNAPSHOT, &["\"unrelated\"", &weak])
            .await
            .status(),
        StatusCode::NOT_MODIFIED
    );
    assert_eq!(
        get(&app, SNAPSHOT, &["\"unknown\""]).await.status(),
        StatusCode::OK
    );

    tokio::time::advance(Duration::from_secs(5)).await;
    let changed = get(&app, SNAPSHOT, &[&initial_tag]).await;
    let incident_tag = changed.headers()[header::ETAG].to_str().unwrap().to_owned();
    assert_ne!(incident_tag, initial_tag);
    let incident = json_body(changed).await;
    assert_eq!(incident["summary"]["health"], "critical");
    assert_eq!(incident["summary"]["open_incidents"], 1);
    assert_eq!(incident["generation"], healthy["generation"]);
    assert_eq!(incident["targets"][0]["metrics"]["latency_ms"], Value::Null);

    tokio::time::advance(Duration::from_secs(5)).await;
    let recovered = json_body(get(&app, SNAPSHOT, &[&incident_tag]).await).await;
    assert_eq!(recovered["summary"]["health"], "ok");
    assert_eq!(recovered["summary"]["open_incidents"], 0);
    assert_eq!(recovered["generation"], healthy["generation"]);
    assert_eq!(recovered["sequence"], 3);
}

#[tokio::test(start_paused = true)]
async fn restarting_invalidates_the_previous_generation() {
    let first = demo_router().unwrap();
    let original = get(&first, SNAPSHOT, &[]).await;
    let original_tag = original.headers()[header::ETAG]
        .to_str()
        .unwrap()
        .to_owned();
    let original_body = json_body(original).await;

    let restarted = demo_router().unwrap();
    let new = get(&restarted, SNAPSHOT, &[&original_tag]).await;
    assert_ne!(new.headers()[header::ETAG], original_tag.as_str());
    let new_body = json_body(new).await;
    assert_ne!(new_body["generation"], original_body["generation"]);
    assert_eq!(new_body["sequence"], original_body["sequence"]);
}
