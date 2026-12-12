use axum::body::{Body, to_bytes};
use axum::extract::ConnectInfo;
use axum::http::{Method, Request, StatusCode};
use opsglyph_server::{DashboardAccess, live_routers};
use serde_json::{Value, json};
use std::fs;
use std::net::{Ipv4Addr, SocketAddr};
use std::path::PathBuf;
use std::sync::Arc;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::{Duration, Instant};
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpListener;
use tower::ServiceExt;
use uuid::Uuid;

fn temp(name: &str) -> PathBuf {
    std::env::temp_dir().join(format!("opsglyph-{name}-{}", Uuid::new_v4().simple()))
}

fn config(path: &PathBuf, approved: &[SocketAddr]) {
    fs::write(
        path,
        serde_json::to_vec(&json!({
            "approved_http_addresses": approved,
            "http": [],
            "host": null,
            "github": []
        }))
        .unwrap(),
    )
    .unwrap();
}

async fn mock_http(status: u16) -> (SocketAddr, Arc<AtomicUsize>) {
    let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
    let address = listener.local_addr().unwrap();
    let hits = Arc::new(AtomicUsize::new(0));
    let observed = hits.clone();
    tokio::spawn(async move {
        loop {
            let Ok((mut stream, _)) = listener.accept().await else {
                break;
            };
            let observed = observed.clone();
            tokio::spawn(async move {
                let mut request = [0; 1024];
                let _ = stream.read(&mut request).await;
                observed.fetch_add(1, Ordering::SeqCst);
                let reason = if status == 204 { "No Content" } else { "OK" };
                let response = format!(
                    "HTTP/1.1 {status} {reason}\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
                );
                let _ = stream.write_all(response.as_bytes()).await;
            });
        }
    });
    (address, hits)
}

async fn mock_slow_http(delay: Duration) -> (SocketAddr, Arc<AtomicUsize>) {
    let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
    let address = listener.local_addr().unwrap();
    let hits = Arc::new(AtomicUsize::new(0));
    let observed = hits.clone();
    tokio::spawn(async move {
        loop {
            let Ok((mut stream, _)) = listener.accept().await else {
                break;
            };
            let observed = observed.clone();
            tokio::spawn(async move {
                let mut request = [0; 1024];
                let _ = stream.read(&mut request).await;
                observed.fetch_add(1, Ordering::SeqCst);
                tokio::time::sleep(delay).await;
                let _ = stream
                    .write_all(b"HTTP/1.1 204 No Content\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                    .await;
            });
        }
    });
    (address, hits)
}

fn request(method: Method, path: &str, body: Value, intent: Option<&str>) -> Request<Body> {
    let mut builder = Request::builder()
        .method(method)
        .uri(path)
        .header("host", "127.0.0.1")
        .header("content-type", "application/json");
    if let Some(intent) = intent {
        builder = builder.header("x-opsglyph-intent", intent);
    }
    let mut request = builder.body(Body::from(body.to_string())).unwrap();
    request
        .extensions_mut()
        .insert(ConnectInfo(SocketAddr::from((Ipv4Addr::LOCALHOST, 40000))));
    request
}

async fn json_body(response: axum::response::Response) -> Value {
    serde_json::from_slice(&to_bytes(response.into_body(), 4096).await.unwrap()).unwrap()
}

async fn intent(app: &axum::Router) -> String {
    let response = app
        .clone()
        .oneshot(request(Method::GET, "/", json!(null), None))
        .await
        .unwrap();
    let html = String::from_utf8(
        to_bytes(response.into_body(), 64 * 1024)
            .await
            .unwrap()
            .to_vec(),
    )
    .unwrap();
    html.split("opsglyph-intent\" content=\"")
        .nth(1)
        .unwrap()
        .split('"')
        .next()
        .unwrap()
        .to_owned()
}

fn source(address: SocketAddr, id: &str) -> Value {
    json!({
        "id": id,
        "name": "Local health",
        "url": format!("http://localhost:{}/health", address.port()),
        "approved_address": address,
        "expected_status": 204,
        "interval_s": 30
    })
}

async fn mock_json_http() -> (SocketAddr, Arc<AtomicUsize>, tokio::task::JoinHandle<()>) {
    let listener = TcpListener::bind("127.0.0.1:0").await.unwrap();
    let address = listener.local_addr().unwrap();
    let state = Arc::new(AtomicUsize::new(0));
    let selected = state.clone();
    let fixture = tokio::spawn(async move {
        loop {
            let (mut socket, _) = listener.accept().await.unwrap();
            let index = selected.load(Ordering::Relaxed);
            tokio::spawn(async move {
                let mut request = [0; 2048];
                let _ = socket.read(&mut request).await.unwrap();
                let body = match index {
                    0 => r#"{"status":"unhealthy","debug":"PRIVATE_SAMPLE"}"#.to_owned(),
                    1 => r#"{"status":"healthy"}"#.to_owned(),
                    2 => r#"{"status":false}"#.to_owned(),
                    3 => r#"{"status":"false"}"#.to_owned(),
                    4 => r#"{"nested":{"status":false}}"#.to_owned(),
                    5 => r#"{"status":false"#.to_owned(),
                    6 => r#"{"status":false}"#.to_owned() + &" ".repeat(8192 - 16),
                    7 => r#"{"status":false}"#.to_owned() + &" ".repeat(8193 - 16),
                    8 => r#"{"status":true,"status":false}"#.to_owned(),
                    9 => r#"{"status":null}"#.to_owned(),
                    12 => r#"{"status":false} {}"#.to_owned(),
                    13 => r#"{"status":false,"invalid":}"#.to_owned(),
                    _ => r#"{"status":false}"#.to_owned(),
                };
                let (left, right) = body.split_at(5);
                let mut reply = format!(
                    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n5\r\n{left}\r\n{:x}\r\n{right}\r\n",
                    right.len()
                );
                if index == 14 {
                    reply = format!(
                        "HTTP/1.1 503 Service Unavailable\r\nContent-Length: {}\r\n\r\n{body}",
                        body.len()
                    );
                } else if index == 15 {
                    reply = format!(
                        "HTTP/1.1 200 OK\r\nContent-Length: 8193\r\n\r\n{body}{}",
                        " ".repeat(8193 - body.len())
                    );
                } else if !matches!(index, 10 | 11) {
                    reply.push_str("0\r\n\r\n");
                }
                let _ = socket.write_all(reply.as_bytes()).await;
                if index == 11 {
                    tokio::time::sleep(Duration::from_secs(2)).await;
                }
            });
        }
    });
    (address, state, fixture)
}

#[tokio::test]
async fn json_check_fits_escaped_source_fields_with_a_bounded_request() {
    let (address, _) = mock_http(200).await;
    let directory = temp("source-body-limit");
    fs::create_dir(&directory).unwrap();
    let path = directory.join("sources.json");
    let database = directory.join("dashboard.sqlite3");
    config(&path, &[address]);
    let (_, app) =
        live_routers(&path, Some((&database, DashboardAccess::Loopback, false))).unwrap();
    let app = app.unwrap();
    let proof = intent(&app).await;
    let collection = "/api/v1/admin/sources";
    let id = "a".repeat(64);
    let mut definition = source(address, &id);
    let base = format!("http://{address}/");
    definition["url"] = json!(base.clone() + &"x".repeat(512 - base.len()));
    definition["name"] = json!("DEMO".to_owned() + &"x".repeat(44));
    definition["json_check"] = json!({"field": "\"".repeat(64), "equals": "\"".repeat(128)});
    let encoded = definition.to_string();
    assert!(encoded.len() > 1024);
    let created = app
        .clone()
        .oneshot(request(
            Method::POST,
            collection,
            definition.clone(),
            Some(&proof),
        ))
        .await
        .unwrap();
    assert_eq!(created.status(), StatusCode::CREATED);
    for (limit, expected) in [
        (2048, StatusCode::OK),
        (2049, StatusCode::PAYLOAD_TOO_LARGE),
    ] {
        let mut req = request(
            Method::PATCH,
            &format!("{collection}/{id}"),
            Value::Null,
            Some(&proof),
        );
        *req.body_mut() = Body::from(format!("{encoded:limit$}"));
        let response = app.clone().oneshot(req).await.unwrap();
        assert_eq!(response.status(), expected);
    }
    drop(app);
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn json_check_is_typed_bounded_and_persisted_for_manual_and_scheduled_checks() {
    let (address, state, fixture) = mock_json_http().await;
    let directory = temp("source-json");
    fs::create_dir(&directory).unwrap();
    let path = directory.join("sources.json");
    let database = directory.join("dashboard.sqlite3");
    config(&path, &[address]);
    let settings = Some((database.as_path(), DashboardAccess::Loopback, false));
    let sources = "/api/v1/admin/sources";
    let edit = "/api/v1/admin/sources/web";
    let test = "/api/v1/admin/sources/web/test";
    let mut definition = source(address, "web");
    definition["expected_status"] = json!(200);
    definition["timeout_s"] = json!(1);
    definition["json_check"] = json!({"field":"status","equals":"healthy"});
    {
        let (_, app) = live_routers(&path, settings).unwrap();
        let app = app.unwrap();
        let proof = intent(&app).await;
        let created = app
            .clone()
            .oneshot(request(
                Method::POST,
                sources,
                definition.clone(),
                Some(&proof),
            ))
            .await
            .unwrap();
        assert_eq!(created.status(), StatusCode::CREATED);
        assert_eq!(json_body(created).await, definition);
    }
    let (_, app) = live_routers(&path, settings).unwrap();
    let app = app.unwrap();
    let proof = intent(&app).await;
    let call = |method, path: &str, body| {
        app.clone()
            .oneshot(request(method, path, body, Some(&proof)))
    };
    let listed = json_body(call(Method::GET, sources, Value::Null).await.unwrap()).await;
    assert_eq!(listed["sources"][0], definition);
    let snap = tokio::time::timeout(Duration::from_secs(2), async {
        loop {
            let req = request(Method::GET, "/api/v1/dashboard/snapshot", Value::Null, None);
            let data = json_body(app.clone().oneshot(req).await.unwrap()).await;
            if data["summary"]["fresh"] == 1 {
                break data;
            }
            tokio::time::sleep(Duration::from_millis(10)).await;
        }
    })
    .await
    .unwrap();
    assert_eq!(snap["targets"][0]["health"], "warning");
    assert_eq!(snap["targets"][0]["metrics"]["reason"], "content_mismatch");
    assert!(snap["targets"][0]["metrics"]["last_success_at"].is_null());
    assert!(!snap.to_string().contains("PRIVATE_SAMPLE"));
    let mismatch = json_body(call(Method::POST, test, Value::Null).await.unwrap()).await;
    assert_eq!(
        mismatch,
        json!({"outcome":"failed","reason":"content_mismatch"})
    );
    state.store(1, Ordering::Relaxed);
    assert_eq!(
        json_body(call(Method::POST, test, Value::Null).await.unwrap()).await["outcome"],
        "healthy"
    );
    let unchanged = json_body(
        call(Method::GET, "/api/v1/dashboard/snapshot", Value::Null)
            .await
            .unwrap(),
    )
    .await;
    assert_eq!(unchanged["targets"], snap["targets"]);
    assert_eq!(unchanged["summary"]["open_incidents"], 0);

    for invalid in [
        json!({"field":"","equals":true}),
        json!({"field":"  ","equals":true}),
        json!({"field":"é".repeat(33),"equals":true}),
        json!({"field":"status","equals":"text\n"}),
        json!({"field":"status","equals":""}),
        json!({"field":"status","equals":1}),
        json!({"field":"status","equals":null}),
        json!({"field":"status","equals":"x".repeat(129)}),
    ] {
        let mut bad = definition.clone();
        bad["json_check"] = invalid;
        assert_eq!(
            call(Method::PATCH, edit, bad).await.unwrap().status(),
            StatusCode::UNPROCESSABLE_ENTITY
        );
    }
    definition["json_check"]["equals"] = json!(false);
    assert_eq!(
        call(Method::PATCH, edit, definition.clone())
            .await
            .unwrap()
            .status(),
        StatusCode::OK
    );
    for (index, expected) in [
        (2, "healthy"),
        (3, "unknown"),
        (4, "unknown"),
        (5, "unknown"),
        (6, "healthy"),
        (7, "unknown"),
        (8, "unknown"),
        (9, "unknown"),
        (10, "unknown"),
        (11, "unknown"),
        (12, "unknown"),
        (13, "unknown"),
        (14, "failed"),
        (15, "unknown"),
    ] {
        state.store(index, Ordering::Relaxed);
        let result = json_body(call(Method::POST, test, Value::Null).await.unwrap()).await;
        assert_eq!(result["outcome"], expected, "case {index}");
        if expected == "unknown" {
            assert_eq!(result["reason"], "content_unavailable");
        } else {
            assert!(result.get("reason").is_none());
        }
    }
    definition.as_object_mut().unwrap().remove("json_check");
    state.store(11, Ordering::Relaxed);
    assert_eq!(
        call(Method::PATCH, edit, definition)
            .await
            .unwrap()
            .status(),
        StatusCode::OK
    );
    assert_eq!(
        json_body(call(Method::POST, test, Value::Null).await.unwrap()).await["outcome"],
        "healthy"
    );
    fixture.abort();
    drop(app);
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn deleting_and_recreating_a_failing_source_records_two_distinct_incidents() {
    let (address, _) = mock_http(503).await;
    let directory = temp("source-incident-lifecycle");
    fs::create_dir(&directory).unwrap();
    let database = directory.join("dashboard.sqlite3");
    let config_path = directory.join("sources.json");
    config(&config_path, &[address]);
    // A pre-upgrade journal with one recovery and one orphan from an earlier deletion.
    let old = rusqlite::Connection::open(&database).unwrap();
    old.execute_batch(
        "CREATE TABLE incidents(id TEXT PRIMARY KEY, source_id TEXT NOT NULL, opened_at TEXT NOT NULL, resolved_at TEXT) STRICT;
         INSERT INTO incidents VALUES ('prior-recovery', 'web', datetime('now'), datetime('now')),
                                      ('prior-removal', 'web', datetime('now'), NULL);",
    ).unwrap();
    drop(old);
    let (_, dashboard) = live_routers(
        &config_path,
        Some((&database, DashboardAccess::Loopback, false)),
    )
    .unwrap();
    let dashboard = dashboard.unwrap();
    let proof = intent(&dashboard).await;
    let mut definition = source(address, "web");
    definition["interval_s"] = json!(1);
    let sources = "/api/v1/admin/sources";
    let history = "/api/v1/admin/incidents";
    let call = |method, path: &str, body| {
        dashboard
            .clone()
            .oneshot(request(method, path, body, Some(&proof)))
    };

    let mut previous_id = None;
    for _ in 0..2 {
        assert_eq!(
            call(Method::POST, sources, definition.clone())
                .await
                .unwrap()
                .status(),
            StatusCode::CREATED
        );
        let id = tokio::time::timeout(Duration::from_secs(5), async {
            loop {
                let snapshot = json_body(
                    call(Method::GET, "/api/v1/dashboard/snapshot", Value::Null)
                        .await
                        .unwrap(),
                )
                .await;
                if let Some(id) = snapshot["incidents"][0]["id"].as_str() {
                    break id.to_owned();
                }
                tokio::time::sleep(Duration::from_millis(20)).await;
            }
        })
        .await
        .expect("a new failure should publish an incident");
        assert_ne!(previous_id.as_ref(), Some(&id));
        previous_id = Some(id.clone());
        assert_eq!(
            call(Method::DELETE, "/api/v1/admin/sources/web", Value::Null)
                .await
                .unwrap()
                .status(),
            StatusCode::NO_CONTENT
        );
        let records = json_body(call(Method::GET, history, Value::Null).await.unwrap()).await;
        let record = records
            .as_array()
            .unwrap()
            .iter()
            .find(|r| r["id"] == id)
            .unwrap();
        assert!(
            record["resolved_at"].is_string(),
            "source removal left an open incident"
        );
        assert_eq!(record["resolution_reason"], "source_removed");
    }
    let records = json_body(call(Method::GET, history, Value::Null).await.unwrap()).await;
    let records = records.as_array().unwrap();
    assert_eq!(records.len(), 4);
    for (id, reason) in [
        ("prior-recovery", "recovered"),
        ("prior-removal", "source_removed"),
    ] {
        assert_eq!(
            records.iter().find(|r| r["id"] == id).unwrap()["resolution_reason"],
            reason
        );
    }
    drop(dashboard);
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn resuming_a_paused_source_keeps_its_open_incident_until_verified_recovery() {
    let (failed, _) = mock_http(503).await;
    let (healthy, _) = mock_http(204).await;
    let directory = temp("source-resume");
    fs::create_dir(&directory).unwrap();
    let database = directory.join("dashboard.sqlite3");
    let path = directory.join("sources.json");
    let settings = Some((database.as_path(), DashboardAccess::Loopback, false));
    let mut definition = source(failed, "web");
    definition["interval_s"] = json!(1);
    fs::write(&path, json!({"http": [definition]}).to_string()).unwrap();

    async fn wait_for(app: &axum::Router, health: &str) -> Value {
        tokio::time::timeout(Duration::from_secs(5), async {
            loop {
                let snapshot = json_body(
                    app.clone()
                        .oneshot(request(
                            Method::GET,
                            "/api/v1/dashboard/snapshot",
                            Value::Null,
                            None,
                        ))
                        .await
                        .unwrap(),
                )
                .await;
                if snapshot["summary"]["health"] == health {
                    break snapshot;
                }
                tokio::time::sleep(Duration::from_millis(20)).await;
            }
        })
        .await
        .unwrap()
    }
    let (_, app) = live_routers(&path, settings).unwrap();
    let app = app.unwrap();
    let original = wait_for(&app, "critical").await["incidents"][0].clone();
    drop(app);

    config(&path, &[healthy]);
    let (_, app) = live_routers(&path, settings).unwrap();
    let app = app.unwrap();
    assert_eq!(wait_for(&app, "unknown").await["targets"], json!([]));
    let mut replacement = source(healthy, "web");
    replacement["interval_s"] = json!(1);
    let response = app
        .clone()
        .oneshot(request(
            Method::PATCH,
            "/api/v1/admin/sources/web",
            replacement,
            Some(&intent(&app).await),
        ))
        .await
        .unwrap();
    assert_eq!(response.status(), StatusCode::OK);
    let resumed = wait_for(&app, "critical").await;
    assert_eq!(resumed["incidents"][0], original);
    assert!(resumed["targets"][0]["metrics"]["last_success_at"].is_string());
    assert_eq!(wait_for(&app, "ok").await["summary"]["open_incidents"], 0);
    let records = json_body(
        app.oneshot(request(
            Method::GET,
            "/api/v1/admin/incidents",
            Value::Null,
            None,
        ))
        .await
        .unwrap(),
    )
    .await;
    assert_eq!(records.as_array().unwrap().len(), 1);
    assert_eq!(records[0]["id"], original["id"]);
    assert_eq!(records[0]["resolution_reason"], "recovered");
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn approved_source_is_persisted_and_can_be_tested() {
    let (address, hits) = mock_http(204).await;
    let directory = temp("sources-approved");
    fs::create_dir(&directory).unwrap();
    let config_path = directory.join("sources.json");
    let database = directory.join("dashboard.sqlite3");
    config(&config_path, &[address]);
    let (_, dashboard) = live_routers(
        &config_path,
        Some((&database, DashboardAccess::Loopback, false)),
    )
    .unwrap();
    let dashboard = dashboard.unwrap();
    let proof = intent(&dashboard).await;

    let created = dashboard
        .clone()
        .oneshot(request(
            Method::POST,
            "/api/v1/admin/sources",
            source(address, "web"),
            Some(&proof),
        ))
        .await
        .unwrap();
    assert_eq!(created.status(), StatusCode::CREATED);
    assert_eq!(json_body(created).await["id"], "web");

    let mut hot_applied = false;
    for _ in 0..20 {
        let snapshot = dashboard
            .clone()
            .oneshot(request(
                Method::GET,
                "/api/v1/dashboard/snapshot",
                json!(null),
                None,
            ))
            .await
            .unwrap();
        let body = json_body(snapshot).await;
        hot_applied = body["targets"].as_array().is_some_and(|targets| {
            targets
                .iter()
                .any(|target| target["id"] == "web" && target["health"] == "ok")
        });
        if hot_applied {
            break;
        }
        tokio::time::sleep(std::time::Duration::from_millis(20)).await;
    }
    assert!(
        hot_applied,
        "saved source was not hot-applied to the live snapshot"
    );

    let mut edited = source(address, "web");
    edited["name"] = json!("Edited health");
    let updated = dashboard
        .clone()
        .oneshot(request(
            Method::PATCH,
            "/api/v1/admin/sources/web",
            edited,
            Some(&proof),
        ))
        .await
        .unwrap();
    assert_eq!(updated.status(), StatusCode::OK);
    assert_eq!(json_body(updated).await["name"], "Edited health");

    let mut samples = Vec::with_capacity(40);
    for _ in 0..40 {
        let started = Instant::now();
        let response = dashboard
            .clone()
            .oneshot(request(
                Method::GET,
                "/api/v1/admin/sources",
                json!(null),
                None,
            ))
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::OK);
        samples.push(started.elapsed().as_secs_f64() * 1000.0);
    }
    samples.sort_by(f64::total_cmp);
    let p95 = samples[37];
    println!("sources list: 40 local SQLite samples, p95 {p95:.3} ms");
    assert!(
        p95 <= 100.0,
        "source list exceeded its 100 ms local response budget"
    );

    let tested = dashboard
        .clone()
        .oneshot(request(
            Method::POST,
            "/api/v1/admin/sources/web/test",
            json!(null),
            Some(&proof),
        ))
        .await
        .unwrap();
    assert_eq!(tested.status(), StatusCode::OK);
    assert_eq!(json_body(tested).await["outcome"], "healthy");
    assert!(hits.load(Ordering::SeqCst) >= 1);
    drop(dashboard);

    let (_, restarted) = live_routers(
        &config_path,
        Some((&database, DashboardAccess::Loopback, false)),
    )
    .unwrap();
    let listed = restarted
        .unwrap()
        .oneshot(request(
            Method::GET,
            "/api/v1/admin/sources",
            json!(null),
            None,
        ))
        .await
        .unwrap();
    let body = json_body(listed).await;
    assert_eq!(body["mode"], "live");
    assert_eq!(body["sources"][0]["name"], "Edited health");
    assert!(body.to_string().find("credential").is_none());

    config(&config_path, &[]);
    let (device, restarted) = live_routers(
        &config_path,
        Some((&database, DashboardAccess::Loopback, false)),
    )
    .unwrap();
    let restarted = restarted.unwrap();
    let snapshot = device
        .oneshot(request(
            Method::GET,
            "/api/v1/device/snapshot",
            json!(null),
            None,
        ))
        .await
        .unwrap();
    assert_eq!(json_body(snapshot).await["targets"], json!([]));

    let restarted_proof = intent(&restarted).await;
    let unavailable = restarted
        .clone()
        .oneshot(request(
            Method::POST,
            "/api/v1/admin/sources/web/test",
            json!(null),
            Some(&restarted_proof),
        ))
        .await
        .unwrap();
    assert_eq!(unavailable.status(), StatusCode::UNPROCESSABLE_ENTITY);

    let removed = restarted
        .clone()
        .oneshot(request(
            Method::DELETE,
            "/api/v1/admin/sources/web",
            json!(null),
            Some(&restarted_proof),
        ))
        .await
        .unwrap();
    assert_eq!(removed.status(), StatusCode::NO_CONTENT);
    let listed = restarted
        .oneshot(request(
            Method::GET,
            "/api/v1/admin/sources",
            json!(null),
            None,
        ))
        .await
        .unwrap();
    assert_eq!(json_body(listed).await["sources"], json!([]));
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn legacy_sources_migrate_to_three_second_timeout_and_edits_survive_restart() {
    let (address, _) = mock_http(204).await;
    let directory = temp("sources-timeout-migration");
    fs::create_dir(&directory).unwrap();
    let config_path = directory.join("sources.json");
    let database = directory.join("dashboard.sqlite3");
    config(&config_path, &[address]);
    let connection = rusqlite::Connection::open(&database).unwrap();
    connection
        .execute_batch(
            "CREATE TABLE http_sources (
                id TEXT PRIMARY KEY,
                name TEXT NOT NULL,
                url TEXT NOT NULL,
                approved_address TEXT NOT NULL,
                expected_status INTEGER NOT NULL,
                interval_s INTEGER NOT NULL
            ) STRICT;
            CREATE TABLE http_sources_state (
                id INTEGER PRIMARY KEY CHECK (id = 1),
                revision INTEGER NOT NULL
            ) STRICT;
            INSERT INTO http_sources_state (id, revision) VALUES (1, 0);",
        )
        .unwrap();
    connection
        .execute(
            "INSERT INTO http_sources
             (id, name, url, approved_address, expected_status, interval_s)
             VALUES ('legacy', 'Legacy health', ?1, ?2, 204, 30)",
            rusqlite::params![
                format!("http://localhost:{}/health", address.port()),
                address.to_string()
            ],
        )
        .unwrap();
    drop(connection);

    let (_, dashboard) = live_routers(
        &config_path,
        Some((&database, DashboardAccess::Loopback, false)),
    )
    .unwrap();
    let dashboard = dashboard.unwrap();
    let listed = dashboard
        .clone()
        .oneshot(request(
            Method::GET,
            "/api/v1/admin/sources",
            json!(null),
            None,
        ))
        .await
        .unwrap();
    let legacy = json_body(listed).await;
    assert_eq!(legacy["sources"][0]["timeout_s"], 3);
    assert!(legacy["sources"][0].get("json_check").is_none());
    assert!(legacy["sources"][0].get("fast_confirmation").is_none());

    let proof = intent(&dashboard).await;
    let mut edited = source(address, "legacy");
    edited["name"] = json!("Edited legacy health");
    edited["timeout_s"] = json!(5);
    edited["fast_confirmation"] = json!(true);
    assert_eq!(
        dashboard
            .clone()
            .oneshot(request(
                Method::PATCH,
                "/api/v1/admin/sources/legacy",
                edited,
                Some(&proof),
            ))
            .await
            .unwrap()
            .status(),
        StatusCode::OK
    );
    drop(dashboard);

    let (_, restarted) = live_routers(
        &config_path,
        Some((&database, DashboardAccess::Loopback, false)),
    )
    .unwrap();
    let listed = restarted
        .unwrap()
        .oneshot(request(
            Method::GET,
            "/api/v1/admin/sources",
            json!(null),
            None,
        ))
        .await
        .unwrap();
    let restored = json_body(listed).await;
    assert_eq!(restored["sources"][0]["timeout_s"], 5);
    assert_eq!(restored["sources"][0]["fast_confirmation"], true);
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn fast_confirmation_advances_only_the_next_scheduled_check_and_cancels_on_edit() {
    let (fast, fast_hits) = mock_http(503).await;
    let (edited, edited_hits) = mock_http(503).await;
    let directory = temp("fast-confirmation");
    fs::create_dir(&directory).unwrap();
    let path = directory.join("sources.json");
    let database = directory.join("dashboard.sqlite3");
    config(&path, &[fast, edited]);
    let (_, dashboard) =
        live_routers(&path, Some((&database, DashboardAccess::Loopback, false))).unwrap();
    let app = dashboard.unwrap();
    let proof = intent(&app).await;
    let call = |method, path: &str, body| {
        app.clone()
            .oneshot(request(method, path, body, Some(&proof)))
    };
    let sources = "/api/v1/admin/sources";
    let snapshot = "/api/v1/dashboard/snapshot";
    let mut invalid = source(fast, "invalid");
    invalid["fast_confirmation"] = json!("true");
    assert_eq!(
        call(Method::POST, sources, invalid).await.unwrap().status(),
        StatusCode::UNPROCESSABLE_ENTITY
    );
    let started = Instant::now();
    for (id, address) in [("fast", fast), ("edited", edited)] {
        let mut settings = source(address, id);
        settings["fast_confirmation"] = json!(true);
        let response = call(Method::POST, sources, settings).await.unwrap();
        assert_eq!(response.status(), StatusCode::CREATED);
        assert_eq!(json_body(response).await["fast_confirmation"], true);
    }
    tokio::time::timeout(Duration::from_secs(2), async {
        loop {
            let data = json_body(call(Method::GET, snapshot, Value::Null).await.unwrap()).await;
            if data["summary"]["fresh"] == 2 {
                assert_eq!(data["summary"]["health"], "warning");
                assert_eq!(data["summary"]["open_incidents"], 0);
                assert!(
                    data["targets"]
                        .as_array()
                        .unwrap()
                        .iter()
                        .all(|t| t["ttl_s"] == 90)
                );
                break;
            }
            tokio::time::sleep(Duration::from_millis(10)).await;
        }
    })
    .await
    .unwrap();
    let manual = call(Method::POST, "/api/v1/admin/sources/fast/test", Value::Null)
        .await
        .unwrap();
    assert_eq!(json_body(manual).await["outcome"], "failed");
    let reset = call(
        Method::PATCH,
        "/api/v1/admin/sources/edited",
        source(edited, "edited"),
    )
    .await
    .unwrap();
    assert_eq!(reset.status(), StatusCode::OK);
    assert!(json_body(reset).await.get("fast_confirmation").is_none());
    tokio::time::timeout(Duration::from_secs(8), async {
        while fast_hits.load(Ordering::SeqCst) < 3 {
            tokio::time::sleep(Duration::from_millis(20)).await;
        }
    })
    .await
    .unwrap();
    assert!(started.elapsed() >= Duration::from_secs(5));
    tokio::time::sleep(Duration::from_millis(250)).await;
    let data = json_body(call(Method::GET, snapshot, Value::Null).await.unwrap()).await;
    assert_eq!(data["summary"]["open_incidents"], 1);
    assert_eq!(data["incidents"][0]["target_id"], "fast");
    assert_eq!(fast_hits.load(Ordering::SeqCst), 3);
    assert_eq!(edited_hits.load(Ordering::SeqCst), 2);
    drop(app);
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn explicit_source_test_uses_the_saved_bounded_timeout() {
    let (address, hits) = mock_slow_http(Duration::from_secs(3)).await;
    let directory = temp("sources-timeout-test");
    fs::create_dir(&directory).unwrap();
    let config_path = directory.join("sources.json");
    let database = directory.join("dashboard.sqlite3");
    config(&config_path, &[address]);
    let (_, dashboard) = live_routers(
        &config_path,
        Some((&database, DashboardAccess::Loopback, false)),
    )
    .unwrap();
    let dashboard = dashboard.unwrap();
    let proof = intent(&dashboard).await;
    let mut value = source(address, "slow");
    value["timeout_s"] = json!(1);
    assert_eq!(
        dashboard
            .clone()
            .oneshot(request(
                Method::POST,
                "/api/v1/admin/sources",
                value,
                Some(&proof),
            ))
            .await
            .unwrap()
            .status(),
        StatusCode::CREATED
    );
    let started = Instant::now();
    let tested = dashboard
        .oneshot(request(
            Method::POST,
            "/api/v1/admin/sources/slow/test",
            json!(null),
            Some(&proof),
        ))
        .await
        .unwrap();
    assert_eq!(tested.status(), StatusCode::OK);
    assert_eq!(json_body(tested).await["outcome"], "failed");
    assert!(started.elapsed() < Duration::from_secs(2));
    assert!(hits.load(Ordering::SeqCst) >= 1);
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn editing_sources_only_invalidates_the_changed_http_check() {
    let (address, _) = mock_http(204).await;
    let directory = temp("sources-last-success-reset");
    fs::create_dir(&directory).unwrap();
    let config_path = directory.join("sources.json");
    let database = directory.join("dashboard.sqlite3");
    config(&config_path, &[address]);
    let (_, dashboard) = live_routers(
        &config_path,
        Some((&database, DashboardAccess::Loopback, false)),
    )
    .unwrap();
    let dashboard = dashboard.unwrap();
    let proof = intent(&dashboard).await;
    let value = source(address, "web");
    assert_eq!(
        dashboard
            .clone()
            .oneshot(request(
                Method::POST,
                "/api/v1/admin/sources",
                value.clone(),
                Some(&proof),
            ))
            .await
            .unwrap()
            .status(),
        StatusCode::CREATED
    );
    let previous = tokio::time::timeout(Duration::from_secs(2), async {
        loop {
            let snapshot = dashboard
                .clone()
                .oneshot(request(
                    Method::GET,
                    "/api/v1/dashboard/snapshot",
                    json!(null),
                    None,
                ))
                .await
                .unwrap();
            let body = json_body(snapshot).await;
            if body["targets"][0]["metrics"]["last_success_at"].is_string() {
                break body["targets"][0]["metrics"]["last_success_at"].clone();
            }
            tokio::time::sleep(Duration::from_millis(20)).await;
        }
    })
    .await
    .unwrap();

    let unchanged = || {
        dashboard.clone().oneshot(request(
            Method::GET,
            "/api/v1/dashboard/snapshot",
            json!(null),
            None,
        ))
    };
    for (method, path, body, expected) in [
        (
            Method::POST,
            "/api/v1/admin/sources",
            source(address, "z"),
            StatusCode::CREATED,
        ),
        (
            Method::PATCH,
            "/api/v1/admin/sources/web",
            value.clone(),
            StatusCode::OK,
        ),
        (
            Method::DELETE,
            "/api/v1/admin/sources/z",
            Value::Null,
            StatusCode::NO_CONTENT,
        ),
    ] {
        let response = dashboard
            .clone()
            .oneshot(request(method, path, body, Some(&proof)))
            .await
            .unwrap();
        assert_eq!(response.status(), expected);
        let snapshot = json_body(unchanged().await.unwrap()).await;
        let web = snapshot["targets"]
            .as_array()
            .unwrap()
            .iter()
            .find(|row| row["id"] == "web")
            .unwrap();
        assert_eq!(
            web["metrics"]["last_success_at"], previous,
            "an unchanged check lost its observation"
        );
    }

    let mut changed = value;
    changed["expected_status"] = json!(200);
    assert_eq!(
        dashboard
            .clone()
            .oneshot(request(
                Method::PATCH,
                "/api/v1/admin/sources/web",
                changed,
                Some(&proof),
            ))
            .await
            .unwrap()
            .status(),
        StatusCode::OK
    );
    let snapshot = dashboard
        .oneshot(request(
            Method::GET,
            "/api/v1/dashboard/snapshot",
            json!(null),
            None,
        ))
        .await
        .unwrap();
    let current = json_body(snapshot).await;
    assert_ne!(
        current["targets"][0]["metrics"]["last_success_at"],
        previous
    );
    assert!(current["targets"][0]["metrics"]["last_success_at"].is_null());
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn rejected_destination_never_reaches_the_network() {
    let (approved, approved_hits) = mock_http(204).await;
    let (rejected, rejected_hits) = mock_http(204).await;
    let directory = temp("sources-rejected");
    fs::create_dir(&directory).unwrap();
    let config_path = directory.join("sources.json");
    let database = directory.join("dashboard.sqlite3");
    fs::write(
        &config_path,
        json!({
            "approved_http_addresses": [approved],
            "host": {"id":"local","name":"Local runtime","mount":"/"}
        })
        .to_string(),
    )
    .unwrap();
    let (_, dashboard) = live_routers(
        &config_path,
        Some((&database, DashboardAccess::Loopback, false)),
    )
    .unwrap();
    let dashboard = dashboard.unwrap();
    let proof = intent(&dashboard).await;
    let response = dashboard
        .clone()
        .oneshot(request(
            Method::POST,
            "/api/v1/admin/sources",
            source(rejected, "blocked"),
            Some(&proof),
        ))
        .await
        .unwrap();
    assert_eq!(response.status(), StatusCode::UNPROCESSABLE_ENTITY);
    tokio::time::sleep(std::time::Duration::from_millis(50)).await;
    assert_eq!(rejected_hits.load(Ordering::SeqCst), 0);
    assert_eq!(approved_hits.load(Ordering::SeqCst), 0);

    let reserved_id = dashboard
        .clone()
        .oneshot(request(
            Method::POST,
            "/api/v1/admin/sources",
            source(approved, "local"),
            Some(&proof),
        ))
        .await
        .unwrap();
    assert_eq!(reserved_id.status(), StatusCode::UNPROCESSABLE_ENTITY);

    let mut credential = source(approved, "credential");
    credential["credential"] = json!("must-not-be-accepted");
    let response = dashboard
        .clone()
        .oneshot(request(
            Method::POST,
            "/api/v1/admin/sources",
            credential,
            Some(&proof),
        ))
        .await
        .unwrap();
    assert_eq!(response.status(), StatusCode::UNPROCESSABLE_ENTITY);
    assert_eq!(approved_hits.load(Ordering::SeqCst), 0);

    for (id, timeout_s) in [("timeout-zero", 0), ("timeout-large", 31)] {
        let mut invalid_timeout = source(approved, id);
        invalid_timeout["timeout_s"] = json!(timeout_s);
        let response = dashboard
            .clone()
            .oneshot(request(
                Method::POST,
                "/api/v1/admin/sources",
                invalid_timeout,
                Some(&proof),
            ))
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::UNPROCESSABLE_ENTITY);
    }
    assert_eq!(approved_hits.load(Ordering::SeqCst), 0);

    let mut query_secret = source(approved, "query-secret");
    query_secret["url"] = json!(format!(
        "http://localhost:{}/health?token=hidden",
        approved.port()
    ));
    let response = dashboard
        .oneshot(request(
            Method::POST,
            "/api/v1/admin/sources",
            query_secret,
            Some(&proof),
        ))
        .await
        .unwrap();
    assert_eq!(response.status(), StatusCode::UNPROCESSABLE_ENTITY);
    assert_eq!(approved_hits.load(Ordering::SeqCst), 0);
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn demo_sources_are_explicitly_read_only() {
    let directory = temp("sources-demo");
    fs::create_dir(&directory).unwrap();
    let database = directory.join("dashboard.sqlite3");
    let (_, dashboard) =
        opsglyph_server::demo_routers(&database, DashboardAccess::Loopback).unwrap();
    let listed = dashboard
        .clone()
        .oneshot(request(
            Method::GET,
            "/api/v1/admin/sources",
            json!(null),
            None,
        ))
        .await
        .unwrap();
    assert_eq!(
        json_body(listed).await,
        json!({"mode":"demo","editable":false,"approved_addresses":[],"sources":[]})
    );
    let proof = intent(&dashboard).await;
    let response = dashboard
        .oneshot(request(
            Method::POST,
            "/api/v1/admin/sources",
            source(
                SocketAddr::from((Ipv4Addr::LOCALHOST, 8080)),
                "demo-blocked",
            ),
            Some(&proof),
        ))
        .await
        .unwrap();
    assert_eq!(response.status(), StatusCode::CONFLICT);
    fs::remove_dir_all(directory).unwrap();
}
