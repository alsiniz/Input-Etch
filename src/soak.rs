use super::*;
use futures_util::{SinkExt, StreamExt};
use std::{
    net::{Ipv4Addr, TcpListener},
    sync::atomic::{AtomicBool, AtomicUsize, Ordering},
};
use tokio_tungstenite::tungstenite::Message;

#[test]
#[ignore = "hour-long synthetic compositor, renderer and loopback exercise"]
fn synthetic_soak() {
    let seconds = std::env::var("INPUTETCH_SOAK_SECONDS")
        .ok()
        .and_then(|s| s.parse().ok())
        .unwrap_or(3600_u64);
    let port = {
        let socket = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        socket.local_addr().unwrap().port()
    };
    let mut app = App::with_config_path(None).unwrap();
    let desktop = app.overlay.is_some();
    app.update("obs_port", port.into());
    app.update("obs", true.into());
    app.update("randomize_fill", true.into());
    assert!(app.obs.is_some());
    let token = app.config.token.clone();
    let cycle_done = Arc::new(AtomicUsize::new(0));
    let stop = Arc::new(AtomicBool::new(false));
    let client = {
        let (stop, cycle_done) = (stop.clone(), cycle_done.clone());
        thread::spawn(move || {
            let runtime = tokio::runtime::Builder::new_current_thread()
                .enable_all()
                .build()
                .unwrap();
            let origin = format!("http://127.0.0.1:{port}");
            runtime.block_on(async {
                while !stop.load(Ordering::Relaxed) {
                    let run = async {
                        let mut socket = obs::tests::connect(port, &origin).await.ok()?;
                        socket
                            .send(Message::Text(token.clone().into()))
                            .await
                            .ok()?;
                        for _ in 0..3 {
                            socket.next().await?.ok()?;
                        }
                        socket.close(None).await.ok()?;
                        Some(())
                    };
                    if matches!(
                        tokio::time::timeout(Duration::from_secs(1), run).await,
                        Ok(Some(()))
                    ) {
                        cycle_done.fetch_add(1, Ordering::Relaxed);
                    }
                    tokio::time::sleep(Duration::from_millis(250)).await;
                }
            });
        })
    };

    let start = Instant::now();
    let mut last_second = u64::MAX;
    let mut pulse = 0_u64;
    let mut worst_iteration = Duration::ZERO;
    while start.elapsed() < Duration::from_secs(seconds) {
        let now = Instant::now();
        let second = now.duration_since(start).as_secs();
        if second != last_second {
            last_second = second;
            if second.is_multiple_of(4) {
                let fps = [1, 30, 60, 144][(second as usize / 4) % 4];
                app.update("desktop_fps", json!(fps));
                app.update(
                    "obs_fps",
                    json!([60, 144, 1, 30][(second as usize / 4) % 4]),
                );
                app.update(
                    "mouse_scale",
                    json!([90, 100, 110][(second as usize / 4) % 3]),
                );
            }
            if second.is_multiple_of(12) {
                app.update("obs", false.into());
                app.update("obs", true.into());
                if desktop {
                    app.update("desktop", false.into());
                    app.update("desktop", true.into());
                }
                app.pause("Synthetic pause");
                assert!(
                    app.overlay
                        .as_ref()
                        .and_then(Overlay::current_size)
                        .is_none()
                );
                app.capture_ready = true;
                app.place();
                app.notify_obs();
            }
            if second.is_multiple_of(30) {
                let status = std::fs::read_to_string("/proc/self/status").unwrap();
                let counts: Vec<_> = status
                    .lines()
                    .filter(|line| {
                        line.starts_with("VmRSS:")
                            || line.starts_with("VmHWM:")
                            || line.starts_with("Threads:")
                    })
                    .collect();
                let fds = std::fs::read_dir("/proc/self/fd").unwrap().count();
                println!(
                    "t={second}s desktop={desktop} {} FDs={fds} reconnects={} max-work-us={}",
                    counts.join(" "),
                    cycle_done.load(Ordering::Relaxed),
                    worst_iteration.as_micros()
                );
            }
        }
        if let Some(overlay) = &app.overlay {
            let mut fd = libc::pollfd {
                fd: overlay.fd(),
                events: libc::POLLIN,
                revents: 0,
            };
            // SAFETY: one initialized pollfd lives until this nonblocking call returns.
            if unsafe { libc::poll(&mut fd, 1, 0) } > 0 {
                app.update_overlay();
            }
        }
        let keys = [17, 30, 31, 32, 42, 57, 0x110, 0x113];
        let key = keys[(pulse as usize / 2) % keys.len()];
        app.state
            .button(0, key, pulse.is_multiple_of(2), now, &app.config);
        if pulse.is_multiple_of(5) {
            app.state.wheel(pulse.is_multiple_of(10), now, &app.config);
        }
        app.tick(if second % 8 < 6 { 1024 } else { 0 }, 420);
        worst_iteration = worst_iteration.max(now.elapsed());
        pulse += 1;
        thread::sleep(Duration::from_millis(8));
    }
    stop.store(true, Ordering::Relaxed);
    client.join().unwrap();
    assert!(cycle_done.load(Ordering::Relaxed) > 0);
    assert!(app.capture.is_none());
    if desktop {
        assert!(app.overlay.is_some(), "{}", app.overlay_message);
    }
    println!(
        "Ran {pulse} synthetic batches, {} OBS reconnects; longest processing iteration {:?}",
        cycle_done.load(Ordering::Relaxed),
        worst_iteration
    );
}

#[test]
#[ignore = "wall clock presentation rate measurement under a compositor"]
fn presentation_rates() {
    let port = TcpListener::bind((Ipv4Addr::LOCALHOST, 0))
        .unwrap()
        .local_addr()
        .unwrap()
        .port();
    let mut app = App::with_config_path(None).unwrap();
    assert!(
        app.overlay.is_some(),
        "This measurement needs a native overlay backend"
    );
    app.update("obs_port", port.into());
    app.update("obs", true.into());
    assert!(app.obs.is_some());
    app.capture_ready = true;
    app.place();

    for rate in [30, 60, 1, 144] {
        app.update("desktop_fps", json!(rate));
        app.update("obs_fps", json!(rate));
        let start = Instant::now();
        let mut desktop = 0;
        let mut obs = 0;
        let mut down = false;
        while start.elapsed() < Duration::from_millis(2400) {
            if let Some(overlay) = &app.overlay {
                let mut fd = libc::pollfd {
                    fd: overlay.fd(),
                    events: libc::POLLIN,
                    revents: 0,
                };
                // SAFETY: fd points to one initialized pollfd for the duration of poll.
                if unsafe { libc::poll(&mut fd, 1, 0) } > 0 {
                    app.update_overlay();
                }
            }
            down = !down;
            app.state.button(0, 17, down, Instant::now(), &app.config);
            let d = app.desktop_view.last_presentation();
            let o = app.obs_view.last_presentation();
            app.tick(0, 0);
            desktop += usize::from(d != app.desktop_view.last_presentation());
            obs += usize::from(o != app.obs_view.last_presentation());
            thread::sleep(Duration::from_millis(2));
        }
        let window = start.elapsed().as_secs_f64();
        let upper = (window * f64::from(rate)).ceil() as usize + 1;
        assert!((1..=upper).contains(&desktop));
        assert!((1..=upper).contains(&obs));
        println!(
            "{rate} FPS cap, {window:.3}s: desktop {desktop} ({:.2}/s), OBS {obs} ({:.2}/s)",
            desktop as f64 / window,
            obs as f64 / window
        );
    }
}
