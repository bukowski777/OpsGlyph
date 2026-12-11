use axum::Json;
use axum::extract::State;
use axum::http::StatusCode;
use rusqlite::{Connection, params};
use serde::Serialize;
use std::sync::Arc;

use crate::dashboard::Dashboard;

pub(super) fn initialize(database: &Connection) -> rusqlite::Result<()> {
    database.execute_batch(
        "CREATE TABLE IF NOT EXISTS incidents (
            id TEXT PRIMARY KEY,
            source_id TEXT NOT NULL,
            opened_at TEXT NOT NULL,
            resolved_at TEXT,
            resolution_reason TEXT
        ) STRICT;
        CREATE UNIQUE INDEX IF NOT EXISTS incident_open_by_source
            ON incidents (source_id) WHERE resolved_at IS NULL;
        CREATE INDEX IF NOT EXISTS incident_newest ON incidents (opened_at DESC);",
    )?;
    let has_reason: bool = database.query_row(
        "SELECT EXISTS(SELECT 1 FROM pragma_table_info('incidents') WHERE name = 'resolution_reason')",
        [],
        |row| row.get(0),
    )?;
    if !has_reason {
        database.execute(
            "ALTER TABLE incidents ADD COLUMN resolution_reason TEXT",
            [],
        )?;
    }
    Ok(())
}

#[derive(Serialize)]
pub(super) struct Record {
    pub id: String,
    pub source_id: String,
    pub opened_at: String,
    pub resolved_at: Option<String>,
    pub resolution_reason: Option<String>,
}

pub(super) fn open(database: &Connection, record: &Record) -> rusqlite::Result<()> {
    database.execute(
        "INSERT INTO incidents (id, source_id, opened_at) VALUES (?1, ?2, ?3)",
        params![record.id, record.source_id, record.opened_at],
    )?;
    Ok(())
}

pub(super) fn resolve(database: &Connection, id: &str, time: &str) -> rusqlite::Result<()> {
    let transaction = database.unchecked_transaction()?;
    transaction.execute(
        "UPDATE incidents SET resolved_at = ?2, resolution_reason = 'recovered' WHERE id = ?1 AND resolved_at IS NULL",
        params![id, time],
    )?;
    prune(&transaction)?;
    transaction.commit()
}

pub(super) fn end_tracking(
    transaction: &rusqlite::Transaction<'_>,
    source_id: &str,
) -> rusqlite::Result<()> {
    let count = transaction.execute(
        "UPDATE incidents SET resolved_at = strftime('%Y-%m-%dT%H:%M:%fZ','now'),
             resolution_reason = 'source_removed' WHERE source_id = ?1 AND resolved_at IS NULL",
        [source_id],
    )?;
    if count > 0 {
        prune(transaction)?;
    }
    Ok(())
}

fn prune(database: &Connection) -> rusqlite::Result<()> {
    database.execute(
        "DELETE FROM incidents WHERE resolved_at IS NOT NULL AND (
            julianday(resolved_at) < julianday('now', '-7 days') OR id NOT IN (
                SELECT id FROM incidents WHERE resolved_at IS NOT NULL ORDER BY resolved_at DESC LIMIT 1000
            )
        )",
        [],
    )?;
    Ok(())
}

pub(super) fn active(database: &Connection) -> rusqlite::Result<Vec<Record>> {
    let mut statement = database.prepare(
        "SELECT id, source_id, opened_at, resolved_at, resolution_reason FROM incidents WHERE resolved_at IS NULL",
    )?;
    statement.query_map([], row)?.collect()
}

fn row(row: &rusqlite::Row<'_>) -> rusqlite::Result<Record> {
    let resolved_at: Option<String> = row.get(3)?;
    let reason: Option<String> = row.get(4)?;
    Ok(Record {
        id: row.get(0)?,
        source_id: row.get(1)?,
        opened_at: row.get(2)?,
        resolution_reason: reason.or_else(|| resolved_at.as_ref().map(|_| "recovered".to_owned())),
        resolved_at,
    })
}

pub(super) async fn recent(
    State(dashboard): State<Arc<Dashboard>>,
) -> Result<Json<Vec<Record>>, (StatusCode, &'static str)> {
    dashboard.database(|database| {
        let mut statement = database.prepare(
            "SELECT id, source_id, opened_at, resolved_at, resolution_reason FROM incidents ORDER BY opened_at DESC LIMIT 100",
        )?;
        Ok(statement.query_map([], row)?.collect::<rusqlite::Result<Vec<_>>>()?)
    }).await.map(Json)
}
