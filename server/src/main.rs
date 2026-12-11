use axum_server::Handle;
use axum_server::tls_rustls::{RustlsAcceptor, RustlsConfig};
use opsglyph_server::{
    DashboardAccess, demo_router, demo_routers, live_routers, paired_demo_routers,
};
use std::error::Error;
use std::net::{Ipv4Addr, SocketAddr, SocketAddrV4, TcpListener};
use std::path::PathBuf;
use std::time::Duration;
use tokio::signal::unix::{SignalKind, signal};

struct Config {
    bind: SocketAddrV4,
    certificate: PathBuf,
    key: PathBuf,
    dashboard: Option<DashboardConfig>,
    device_auth: bool,
}

struct DashboardConfig {
    access: DashboardAccess,
    bind: SocketAddrV4,
    database: PathBuf,
}

fn dashboard_access(mode: &str, bind: SocketAddrV4) -> Option<DashboardAccess> {
    match mode {
        "loopback" if *bind.ip() == Ipv4Addr::LOCALHOST => Some(DashboardAccess::Loopback),
        "ingress"
            if bind == SocketAddrV4::new(Ipv4Addr::UNSPECIFIED, 8099)
                || bind == SocketAddrV4::new(Ipv4Addr::new(172, 30, 32, 1), 8099) =>
        {
            Some(DashboardAccess::HomeAssistantIngress)
        }
        _ => None,
    }
}

impl Config {
    fn from_args() -> Result<Self, Box<dyn Error + Send + Sync>> {
        let arguments: Vec<_> = std::env::args_os().skip(1).collect();
        let [bind, certificate, key, dashboard @ ..] = arguments.as_slice() else {
            return Err("Usage: opsglyph-server 127.0.0.1:PORT CERTIFICATE_PEM KEY_PEM [loopback|ingress DASHBOARD_BIND SQLITE_PATH]".into());
        };
        let bind: SocketAddrV4 = bind.to_str().ok_or("invalid listen address")?.parse()?;
        let device_auth = match std::env::var("OPSGLYPH_DEVICE_AUTH").as_deref() {
            Ok("1") => true,
            Ok("0") | Err(std::env::VarError::NotPresent) => false,
            _ => return Err("OPSGLYPH_DEVICE_AUTH must be 0 or 1".into()),
        };
        if *bind.ip() != Ipv4Addr::LOCALHOST && !(device_auth && bind.ip().is_private()) {
            return Err("DEMO listener must use 127.0.0.1 or an explicit private address with device authentication".into());
        }
        let dashboard = match dashboard {
            [] => None,
            [mode, bind, database] => {
                let bind: SocketAddrV4 =
                    bind.to_str().ok_or("invalid dashboard address")?.parse()?;
                let access = dashboard_access(mode.to_str().unwrap_or_default(), bind).ok_or(
                    "Dashboard must use loopback, Home Assistant bridge ingress on 0.0.0.0:8099, or host-network ingress on 172.30.32.1:8099",
                )?;
                Some(DashboardConfig {
                    access,
                    bind,
                    database: database.into(),
                })
            }
            _ => return Err("Dashboard needs a mode, address and SQLite path".into()),
        };
        if device_auth && dashboard.is_none() {
            return Err("Device authentication requires a dashboard database".into());
        }
        Ok(Self {
            bind,
            certificate: certificate.into(),
            key: key.into(),
            dashboard,
            device_auth,
        })
    }
}

#[tokio::main(flavor = "current_thread")]
async fn main() -> Result<(), Box<dyn Error + Send + Sync>> {
    let config = Config::from_args()?;
    // Cargo enables one rustls provider, which the TLS builder selects.
    let tls = RustlsConfig::from_pem_file(&config.certificate, &config.key).await?;
    let listener = TcpListener::bind(config.bind)?;
    let port = listener.local_addr()?.port();
    let settings = config.dashboard.as_ref().map(|settings| {
        (
            settings.database.as_path(),
            settings.access,
            config.device_auth,
        )
    });
    let live_config = std::env::var_os("OPSGLYPH_LIVE_CONFIG").map(PathBuf::from);
    let (app, dashboard) = if let Some(path) = live_config.as_deref() {
        live_routers(path, settings)?
    } else if let Some((database, access, paired)) = settings {
        let (device, dashboard) = if paired {
            paired_demo_routers(database, access)?
        } else {
            demo_routers(database, access)?
        };
        (device, Some(dashboard))
    } else {
        (demo_router()?, None)
    };
    let dashboard = if let Some((config, router)) = config.dashboard.zip(dashboard) {
        let listener = TcpListener::bind(config.bind)?;
        println!(
            "OpsGlyph dashboard listening on http://{}",
            listener.local_addr()?
        );
        Some((listener, router))
    } else {
        None
    };

    let handle = Handle::new();
    let signal_handle = handle.clone();
    let mut terminate = signal(SignalKind::terminate())?;
    let mut interrupt = signal(SignalKind::interrupt())?;
    let signal_task = tokio::spawn(async move {
        tokio::select! {
            _ = terminate.recv() => {},
            _ = interrupt.recv() => {},
        }
        signal_handle.graceful_shutdown(Some(Duration::from_secs(5)));
    });

    let mut server = axum_server::from_tcp(listener)?
        .acceptor(RustlsAcceptor::new(tls).handshake_timeout(Duration::from_secs(5)))
        .first_request_timeout(Duration::from_secs(5))
        .handle(handle.clone());
    server
        .http_builder()
        .http1()
        .max_headers(32)
        .header_read_timeout(Duration::from_secs(5));

    let profile = if live_config.is_some() {
        "LIVE"
    } else {
        "DEMO"
    };
    let host = if *config.bind.ip() == Ipv4Addr::LOCALHOST {
        "localhost".to_owned()
    } else {
        config.bind.ip().to_string()
    };
    println!("OpsGlyph {profile} listening on https://{host}:{port}");
    let device = server.serve(app.into_make_service());
    let result = if let Some((listener, dashboard)) = dashboard {
        let mut web = axum_server::from_tcp(listener)?
            .first_request_timeout(Duration::from_secs(5))
            .handle(Handle::with_control(handle.control()));
        web.http_builder()
            .http1()
            .max_headers(32)
            .header_read_timeout(Duration::from_secs(5));
        tokio::try_join!(
            device,
            web.serve(dashboard.into_make_service_with_connect_info::<SocketAddr>())
        )
        .map(|_| ())
    } else {
        device.await
    };
    signal_task.abort();
    result?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn home_assistant_ingress_accepts_bridge_and_host_network_bindings() {
        for bind in ["0.0.0.0:8099", "172.30.32.1:8099"] {
            let bind = bind.parse().unwrap();
            assert!(matches!(
                dashboard_access("ingress", bind),
                Some(DashboardAccess::HomeAssistantIngress)
            ));
        }
    }

    #[test]
    fn home_assistant_ingress_rejects_other_bindings() {
        for bind in ["172.30.32.2:8099", "172.30.32.1:8100"] {
            assert!(dashboard_access("ingress", bind.parse().unwrap()).is_none());
        }
    }
}
