use crate::state::Visual;
use axum::{
    Router,
    extract::{
        State, WebSocketUpgrade,
        ws::{CloseFrame, Message, WebSocket},
    },
    http::{HeaderMap, HeaderValue, StatusCode, header},
    response::{IntoResponse, Response},
    routing::get,
};
use hyper::server::conn::http1;
use hyper_util::{
    rt::{TokioIo, TokioTimer},
    service::TowerToHyperService,
};
use serde::Serialize;
use std::{
    io,
    net::{Ipv4Addr, TcpListener},
    sync::Arc,
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};
use subtle::ConstantTimeEq;
use tokio::sync::{Semaphore, oneshot, watch};

const HTML: &str = include_str!("../assets/obs/index.html");
const JS: &str = include_str!("../assets/obs/overlay.js");
const CSS: &str = include_str!("../assets/obs/overlay.css");
const SEND_TIMEOUT: Duration = Duration::from_secs(2);

#[derive(Default)]
pub struct Frame {
    pub stamped: Option<Instant>,
    pub geometry: u64,
    pub svg: Arc<str>,
    pub fps: u16,
    pub capturing: bool,
    pub states: Vec<Visual>,
}

#[derive(Serialize)]
struct Packet<'a> {
    #[serde(skip_serializing_if = "Option::is_none")]
    svg: Option<&'a str>,
    fps: u16,
    capturing: bool,
    states: &'a [Visual],
}

#[derive(Clone)]
struct Endpoint {
    host: Arc<str>,
    origin: Arc<str>,
    token: Arc<str>,
    clients: Arc<Semaphore>,
    frames: watch::Receiver<Arc<Frame>>,
}

pub struct Server {
    frames: watch::Sender<Arc<Frame>>,
    stop: Option<oneshot::Sender<()>>,
    worker: Option<JoinHandle<()>>,
}

impl Server {
    pub fn start(port: u16, token: &str, first: Frame) -> io::Result<Self> {
        if token.len() != 48 || !token.bytes().all(|b| b.is_ascii_hexdigit()) {
            return Err(io::Error::other("OBS access token is unavailable"));
        }
        let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, port))?;
        listener.set_nonblocking(true)?;
        let runtime = tokio::runtime::Builder::new_current_thread()
            .enable_all()
            .build()?;
        let listener = {
            let _guard = runtime.enter();
            tokio::net::TcpListener::from_std(listener)?
        };
        let (frames, rx) = watch::channel(Arc::new(first));
        let (stop, shutdown) = oneshot::channel();
        let host = format!("127.0.0.1:{port}");
        let endpoint = Endpoint {
            origin: format!("http://{host}").into(),
            host: host.into(),
            token: token.into(),
            clients: Arc::new(Semaphore::new(8)),
            frames: rx,
        };
        let router = Router::new()
            .route("/", get(index))
            .route("/overlay.js", get(script))
            .route("/overlay.css", get(stylesheet))
            .route("/live", get(upgrade))
            .with_state(endpoint);
        let worker = thread::Builder::new()
            .name("inputetch-obs".into())
            .spawn(move || {
                runtime.block_on(async {
                    tokio::select! {
                        _ = serve_http(listener, router) => {},
                        _ = shutdown => {},
                    }
                });
            })?;
        Ok(Self {
            frames,
            stop: Some(stop),
            worker: Some(worker),
        })
    }

    pub fn publish(&self, frame: Frame) {
        self.frames.send_replace(Arc::new(frame));
    }
}

impl Drop for Server {
    fn drop(&mut self) {
        if let Some(stop) = self.stop.take() {
            let _ = stop.send(());
        }
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

async fn serve_http(listener: tokio::net::TcpListener, router: Router) {
    // Upgraded sockets are limited separately and release their HTTP slot.
    let permits = Arc::new(Semaphore::new(16));
    loop {
        let Ok(permit) = permits.clone().acquire_owned().await else {
            return;
        };
        let (stream, peer) = match listener.accept().await {
            Ok(connection) => connection,
            Err(_) => {
                tokio::time::sleep(Duration::from_millis(100)).await;
                continue;
            }
        };
        if !peer.ip().is_loopback() {
            continue;
        }
        let _ = stream.set_nodelay(true);
        let service = TowerToHyperService::new(router.clone());
        tokio::spawn(async move {
            let _permit = permit;
            let _ = http1::Builder::new()
                .timer(TokioTimer::new())
                .header_read_timeout(SEND_TIMEOUT)
                .keep_alive(false)
                .max_buf_size(16 * 1024)
                .serve_connection(TokioIo::new(stream), service)
                .with_upgrades()
                .await;
        });
    }
}

fn valid(endpoint: &Endpoint, headers: &HeaderMap, strict: bool) -> bool {
    let host = headers.get(header::HOST).and_then(|h| h.to_str().ok());
    let origin = headers.get(header::ORIGIN).and_then(|h| h.to_str().ok());
    headers.get_all(header::HOST).iter().count() == 1
        && headers.get_all(header::ORIGIN).iter().count() <= 1
        && host == Some(&endpoint.host)
        && ((!strict && !headers.contains_key(header::ORIGIN)) || origin == Some(&endpoint.origin))
}

fn asset(
    endpoint: &Endpoint,
    headers: &HeaderMap,
    content_type: &'static str,
    body: &'static str,
) -> Response {
    if !valid(endpoint, headers, false) {
        return StatusCode::FORBIDDEN.into_response();
    }
    let mut response = ([(header::CONTENT_TYPE, content_type)], body).into_response();
    let headers = response.headers_mut();
    if let Ok(policy) = HeaderValue::from_str(&format!(
        "default-src 'none'; script-src 'self'; style-src 'self'; connect-src ws://{}; frame-ancestors 'none'",
        endpoint.host,
    )) {
        headers.insert(header::CONTENT_SECURITY_POLICY, policy);
    }
    headers.insert(header::CACHE_CONTROL, HeaderValue::from_static("no-store"));
    headers.insert(
        header::REFERRER_POLICY,
        HeaderValue::from_static("no-referrer"),
    );
    headers.insert(
        header::X_CONTENT_TYPE_OPTIONS,
        HeaderValue::from_static("nosniff"),
    );
    headers.insert(header::X_FRAME_OPTIONS, HeaderValue::from_static("DENY"));
    response
}

async fn index(State(endpoint): State<Endpoint>, headers: HeaderMap) -> Response {
    asset(&endpoint, &headers, "text/html; charset=utf-8", HTML)
}
async fn script(State(endpoint): State<Endpoint>, headers: HeaderMap) -> Response {
    asset(
        &endpoint,
        &headers,
        "application/javascript; charset=utf-8",
        JS,
    )
}
async fn stylesheet(State(endpoint): State<Endpoint>, headers: HeaderMap) -> Response {
    asset(&endpoint, &headers, "text/css; charset=utf-8", CSS)
}

async fn upgrade(
    State(endpoint): State<Endpoint>,
    headers: HeaderMap,
    upgrade: WebSocketUpgrade,
) -> Response {
    if !valid(&endpoint, &headers, true) {
        return StatusCode::FORBIDDEN.into_response();
    }
    let Ok(permit) = endpoint.clients.clone().try_acquire_owned() else {
        return StatusCode::SERVICE_UNAVAILABLE.into_response();
    };
    upgrade
        .max_message_size(128)
        .max_frame_size(128)
        .max_write_buffer_size(4 * 1024 * 1024)
        .on_upgrade(move |socket| async move {
            let _permit = permit;
            client(socket, endpoint).await;
        })
}

async fn client(mut socket: WebSocket, endpoint: Endpoint) {
    let authorized = match tokio::time::timeout(SEND_TIMEOUT, socket.recv()).await {
        Ok(Some(Ok(Message::Text(token)))) if token.len() == endpoint.token.len() => {
            bool::from(token.as_bytes().ct_eq(endpoint.token.as_bytes()))
        }
        _ => false,
    };
    if !authorized {
        let _ = tokio::time::timeout(
            SEND_TIMEOUT,
            socket.send(Message::Close(Some(CloseFrame {
                code: 1008,
                reason: "Invalid Input Etch access token".into(),
            }))),
        )
        .await;
        return;
    }

    let mut frames = endpoint.frames;
    let mut geometry = None;
    loop {
        let frame = frames.borrow_and_update().clone();
        let allow_flash = geometry.is_some();
        let svg = (geometry != Some(frame.geometry)).then_some(frame.svg.as_ref());
        geometry = Some(frame.geometry);
        let states = aged_states(&frame, Instant::now(), allow_flash);
        let packet = Packet {
            svg,
            fps: frame.fps,
            capturing: frame.capturing,
            states: &states,
        };
        let Ok(json) = serde_json::to_string(&packet) else {
            return;
        };
        if !matches!(
            tokio::time::timeout(SEND_TIMEOUT, socket.send(Message::Text(json.into()))).await,
            Ok(Ok(()))
        ) {
            return;
        }
        loop {
            tokio::select! {
                changed = frames.changed() => {
                    if changed.is_err() {return;}
                    break;
                }
                incoming = socket.recv() => match incoming {
                    Some(Ok(Message::Ping(_) | Message::Pong(_))) => {},
                    _ => return,
                }
            }
        }
    }
}

fn aged_states(frame: &Frame, now: Instant, allow_flash: bool) -> Vec<Visual> {
    let elapsed = frame
        .stamped
        .map_or(0, |stamp| now.saturating_duration_since(stamp).as_millis())
        .min(u128::from(u32::MAX)) as u32;
    frame
        .states
        .iter()
        .copied()
        .filter_map(|mut state| {
            state.flash &= allow_flash;
            if state.fade_ms > 0 {
                let fade_left = state
                    .fade_ms
                    .saturating_sub(elapsed.saturating_sub(state.wait_ms));
                state.level *= fade_left as f32 / state.fade_ms as f32;
                state.wait_ms = state.wait_ms.saturating_sub(elapsed);
                state.fade_ms = fade_left;
            }
            (state.level > 0. || state.flash).then_some(state)
        })
        .collect()
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    pub(crate) async fn connect(
        port: u16,
        origin: &str,
    ) -> Result<
        tokio_tungstenite::WebSocketStream<tokio::net::TcpStream>,
        tokio_tungstenite::tungstenite::Error,
    > {
        use tokio_tungstenite::tungstenite::client::IntoClientRequest;
        let mut request = format!("ws://127.0.0.1:{port}/live")
            .into_client_request()
            .unwrap();
        request
            .headers_mut()
            .insert(header::ORIGIN, HeaderValue::from_str(origin).unwrap());
        tokio_tungstenite::client_async(
            request,
            tokio::net::TcpStream::connect((Ipv4Addr::LOCALHOST, port)).await?,
        )
        .await
        .map(|(socket, _)| socket)
    }

    #[tokio::test]
    async fn browser_protocol_authenticates_and_clears_without_stale_replay() {
        use futures_util::{SinkExt, StreamExt};
        use tokio_tungstenite::tungstenite::Message as Ws;

        async fn packet(
            client: &mut tokio_tungstenite::WebSocketStream<tokio::net::TcpStream>,
        ) -> serde_json::Value {
            let message = tokio::time::timeout(Duration::from_secs(2), client.next())
                .await
                .unwrap()
                .unwrap()
                .unwrap();
            serde_json::from_str(message.to_text().unwrap()).unwrap()
        }

        let temporary_listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        let port = temporary_listener.local_addr().unwrap().port();
        drop(temporary_listener);
        let token = "6".repeat(48);
        let origin = format!("http://127.0.0.1:{port}");
        let svg: Arc<str> = "<svg/>".into();
        let server = Server::start(
            port,
            &token,
            Frame {
                geometry: 1,
                svg: svg.clone(),
                fps: 30,
                ..Frame::default()
            },
        )
        .unwrap();
        assert!(connect(port, "http://example.invalid").await.is_err());
        let mut untrusted = connect(port, &origin).await.unwrap();
        untrusted.send(Ws::Text("x".into())).await.unwrap();
        assert!(matches!(
            untrusted.next().await.unwrap().unwrap(),
            Ws::Close(_)
        ));

        let mut client = connect(port, &origin).await.unwrap();
        client.send(Ws::Text(token.clone().into())).await.unwrap();
        let first = packet(&mut client).await;
        assert_eq!(first["svg"], "<svg/>");
        assert_eq!(first["fps"], 30);
        assert!(!first["capturing"].as_bool().unwrap());
        assert!(
            tokio::time::timeout(Duration::from_millis(100), client.next())
                .await
                .is_err()
        );

        server.publish(Frame {
            stamped: Some(Instant::now()),
            geometry: 1,
            svg: svg.clone(),
            fps: 144,
            capturing: true,
            states: vec![Visual {
                id: 17,
                level: 1.,
                wait_ms: 0,
                fade_ms: 0,
                flash: false,
                fill: Some([204, 36, 29, 255]),
            }],
        });
        let active = packet(&mut client).await;
        assert!(active.get("svg").is_none());
        assert_eq!(active["fps"], 144);
        assert_eq!(active["states"][0]["id"], 17);
        assert_eq!(
            active["states"][0]["fill"],
            serde_json::json!([204, 36, 29, 255])
        );

        server.publish(Frame {
            stamped: Some(Instant::now() - Duration::from_secs(5)),
            geometry: 1,
            svg: svg.clone(),
            fps: 1,
            capturing: true,
            states: vec![Visual {
                id: 17,
                level: 1.,
                wait_ms: 0,
                fade_ms: 10,
                flash: true,
                fill: None,
            }],
        });
        assert_eq!(packet(&mut client).await["states"][0]["flash"], true);
        let mut newcomer = connect(port, &origin).await.unwrap();
        newcomer.send(Ws::Text(token.into())).await.unwrap();
        let initial = packet(&mut newcomer).await;
        assert_eq!(initial["states"], serde_json::json!([]));
        assert_eq!(initial["fps"], 1);

        server.publish(Frame {
            geometry: 1,
            svg,
            fps: 1,
            ..Frame::default()
        });
        assert_eq!(packet(&mut client).await["states"], serde_json::json!([]));
        assert_eq!(packet(&mut newcomer).await["capturing"], false);
        client
            .send(Ws::Text("unexpected message".into()))
            .await
            .unwrap();
        assert!(matches!(
            client.next().await,
            None | Some(Err(_)) | Some(Ok(Ws::Close(_)))
        ));
    }

    #[test]
    fn configured_host_and_origin_are_checked() {
        let (_, frames) = watch::channel(Arc::new(Frame::default()));
        let endpoint = Endpoint {
            host: "127.0.0.1:18564".into(),
            origin: "http://127.0.0.1:18564".into(),
            token: "".into(),
            clients: Arc::new(Semaphore::new(8)),
            frames,
        };
        let mut headers = HeaderMap::new();
        headers.insert(header::HOST, HeaderValue::from_static("127.0.0.1:18564"));
        assert!(valid(&endpoint, &headers, false));
        assert!(!valid(&endpoint, &headers, true));
        headers.insert(
            header::ORIGIN,
            HeaderValue::from_static("https://example.net"),
        );
        assert!(!valid(&endpoint, &headers, true));
        headers.insert(
            header::ORIGIN,
            HeaderValue::from_static("http://127.0.0.1:18564"),
        );
        assert!(valid(&endpoint, &headers, true));
        headers.append(header::HOST, HeaderValue::from_static("evil.invalid"));
        assert!(!valid(&endpoint, &headers, true));
    }
}
