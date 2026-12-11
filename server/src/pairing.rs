use crate::dashboard::Dashboard;
use axum::extract::{Path, Request, State};
use axum::http::{StatusCode, header};
use axum::middleware::Next;
use axum::response::Response;
use axum::routing::{delete, get};
use axum::{Json, Router};
use ring::digest::{SHA256, digest};
use ring::rand::{SecureRandom, SystemRandom};
use rusqlite::{OptionalExtension, TransactionBehavior, params};
use serde::{Deserialize, Serialize};
use std::fmt::Write;
use std::sync::Arc;
use subtle::ConstantTimeEq;
use uuid::Uuid;

type RouteError = (StatusCode, &'static str);

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct NewDevice {
    name: String,
}

#[derive(Serialize)]
struct Device {
    id: String,
    name: String,
}

#[derive(Serialize)]
struct Credentials {
    id: String,
    name: String,
    token: String,
}

pub(super) fn routes() -> Router<Arc<Dashboard>> {
    Router::new()
        .route("/api/v1/admin/devices", get(list).post(pair))
        .route("/api/v1/admin/devices/{id}", delete(revoke))
}

async fn list(State(dashboard): State<Arc<Dashboard>>) -> Result<Json<Vec<Device>>, RouteError> {
    dashboard
        .database(|database| {
            let mut query =
                database.prepare("SELECT id, name FROM paired_devices ORDER BY name, id")?;
            let rows = query.query_map([], |row| {
                Ok(Device {
                    id: row.get(0)?,
                    name: row.get(1)?,
                })
            })?;
            Ok(rows.collect::<rusqlite::Result<Vec<_>>>()?)
        })
        .await
        .map(Json)
}

async fn pair(
    State(dashboard): State<Arc<Dashboard>>,
    Json(device): Json<NewDevice>,
) -> Result<(StatusCode, Json<Credentials>), RouteError> {
    let name = device.name.trim().to_owned();
    if name.is_empty() || name.len() > 48 || name.chars().any(char::is_control) {
        return Err((
            StatusCode::UNPROCESSABLE_ENTITY,
            "Use a device name of 1 to 48 bytes.",
        ));
    }
    let mut random = [0; 32];
    SystemRandom::new().fill(&mut random).map_err(|_| {
        (
            StatusCode::SERVICE_UNAVAILABLE,
            "The device token could not be generated.",
        )
    })?;
    let mut token = String::with_capacity(64);
    for byte in random {
        write!(&mut token, "{byte:02x}").map_err(|_| {
            (
                StatusCode::SERVICE_UNAVAILABLE,
                "The device token could not be encoded.",
            )
        })?;
    }
    let credentials = Credentials {
        id: Uuid::new_v4().simple().to_string(),
        name,
        token,
    };
    let credentials = dashboard
        .database(move |database| {
            let transaction = database.transaction_with_behavior(TransactionBehavior::Immediate)?;
            let count: u32 =
                transaction
                    .query_row("SELECT count(*) FROM paired_devices", [], |row| row.get(0))?;
            if count >= 32 {
                return Ok(None);
            }
            let token_hash = digest(&SHA256, credentials.token.as_bytes());
            transaction.execute(
                "INSERT INTO paired_devices (id, name, token_hash) VALUES (?1, ?2, ?3)",
                params![credentials.id, credentials.name, token_hash.as_ref()],
            )?;
            transaction.commit()?;
            Ok(Some(credentials))
        })
        .await?
        .ok_or((
            StatusCode::CONFLICT,
            "Revoke a device before pairing another.",
        ))?;
    Ok((StatusCode::CREATED, Json(credentials)))
}

async fn revoke(
    State(dashboard): State<Arc<Dashboard>>,
    Path(id): Path<String>,
) -> Result<StatusCode, RouteError> {
    if !valid_hex(&id, 32) {
        return Err((StatusCode::NOT_FOUND, "Device not found."));
    }
    dashboard
        .database(move |database| {
            database.execute("DELETE FROM paired_devices WHERE id = ?1", [id])?;
            Ok(StatusCode::NO_CONTENT)
        })
        .await
}

pub(super) async fn require_device(
    State(dashboard): State<Arc<Dashboard>>,
    request: Request,
    next: Next,
) -> Result<Response, RouteError> {
    const UNAUTHORIZED: RouteError = (StatusCode::UNAUTHORIZED, "A paired device is required.");
    let device = request
        .headers()
        .get("x-opsglyph-device")
        .and_then(|value| value.to_str().ok())
        .filter(|id| valid_hex(id, 32))
        .ok_or(UNAUTHORIZED)?
        .to_owned();
    let (scheme, token) = request
        .headers()
        .get(header::AUTHORIZATION)
        .and_then(|value| value.to_str().ok())
        .and_then(|value| value.split_once(' '))
        .ok_or(UNAUTHORIZED)?;
    if !scheme.eq_ignore_ascii_case("bearer") || !valid_hex(token, 64) {
        return Err(UNAUTHORIZED);
    }
    let submitted = digest(&SHA256, token.as_bytes());
    let authorized = dashboard
        .database(move |database| {
            let expected = database
                .query_row(
                    "SELECT token_hash FROM paired_devices WHERE id = ?1",
                    [device],
                    |row| row.get::<_, Vec<u8>>(0),
                )
                .optional()?;
            Ok(expected
                .is_some_and(|expected| bool::from(expected.as_slice().ct_eq(submitted.as_ref()))))
        })
        .await?;
    if !authorized {
        return Err(UNAUTHORIZED);
    }
    Ok(next.run(request).await)
}

fn valid_hex(value: &str, length: usize) -> bool {
    value.len() == length && value.bytes().all(|byte| byte.is_ascii_hexdigit())
}
