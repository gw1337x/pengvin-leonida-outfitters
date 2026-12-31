//! First-launch pack builder using PengVIn ABI v1.4 `host.programs()`.
//!
//! Spawns `python3 -u scripts/build-pack.py` offline (`network = false`, using the bundled Linux
//! `bin/vicerpf` binary) inside `NativeMod::init`, waits synchronously with a native progress
//! dialog (`zenity --progress`, falling back to `notify-send`) so the very first launch boots
//! directly with Leonida Outfitters active (zero restart), and falls back gracefully to background
//! completion + restart toast if the user clicks "Continue in Background" or the wait times out.

use std::collections::VecDeque;
use std::fs::File;
use std::io::Read;
use std::os::fd::{AsFd, AsRawFd, FromRawFd, OwnedFd};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use pengvin_mod::{Host, LogLevel};

use crate::pack::{discover_built_pack, find_local_vicerpf, parse_build_step};

const POLL_TIMEOUT_MS: i32 = 200;
const MAX_QUEUED_LOGS: usize = 64;
const MAX_TAIL_LINES: usize = 12;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum WaitOutcome {
    /// Pack built and verified cleanly; caller can mount overlays in this same launch.
    Succeeded,
    /// Pack build failed; caller should log/toast and continue launching without the pack.
    Failed,
    /// User chose "Continue in Background" or wait timed out; keep `AutoBuilder` alive until done.
    ContinueInBackground,
}

struct SharedState {
    logs: VecDeque<(LogLevel, String)>,
    toasts: VecDeque<(String, u32)>,
    current_step: u32,
    current_title: String,
    done: bool,
    succeeded: bool,
}

impl SharedState {
    fn push_log(&mut self, level: LogLevel, msg: String) {
        if self.logs.len() >= MAX_QUEUED_LOGS {
            self.logs.pop_front();
        }
        self.logs.push_back((level, msg));
    }

    fn push_toast(&mut self, msg: String, duration_ms: u32) {
        self.toasts.push_back((msg, duration_ms));
    }
}

pub struct AutoBuilder {
    pid: u32,
    cancel: Arc<AtomicBool>,
    shared: Arc<(Mutex<SharedState>, Condvar)>,
    thread: Option<JoinHandle<()>>,
}

struct ProgressDialog {
    pid: u32,
    stdin_sock: OwnedFd,
    stdout_pipe: File,
    _stderr_pipe: File,
}

impl ProgressDialog {
    fn try_start(host: &Host) -> Option<Self> {
        let has_display = std::env::var_os("WAYLAND_DISPLAY").is_some_and(|v| !v.is_empty())
            || std::env::var_os("DISPLAY").is_some_and(|v| !v.is_empty());
        if !has_display {
            return None;
        }

        // Use a UNIX stream socketpair so `send(..., MSG_NOSIGNAL)` never raises SIGPIPE
        // inside a cdylib if the user closes the progress dialog.
        let mut sv = [-1i32; 2];
        // SAFETY: `sv` is a valid 2-element array for `socketpair`.
        if unsafe { libc::socketpair(libc::AF_UNIX, libc::SOCK_STREAM, 0, sv.as_mut_ptr()) } != 0 {
            return None;
        }
        // SAFETY: both descriptors are newly created and owned exclusively here.
        let parent_sock = unsafe { OwnedFd::from_raw_fd(sv[0]) };
        let child_sock = unsafe { OwnedFd::from_raw_fd(sv[1]) };

        let argv = [
            "zenity",
            "--progress",
            "--title=Leonida Outfitters",
            "--text=Preparing Leonida Outfitters (clothing pack, Decor District store, and vehicles). This happens once and takes a few minutes.",
            "--percentage=0",
            "--auto-close",
            "--cancel-label=Continue in Background",
        ];
        match host
            .programs()
            .start(&argv, Some(child_sock.as_fd()), 0, false)
        {
            Ok(started) => {
                drop(child_sock);
                set_nonblocking(started.output.as_raw_fd());
                Some(Self {
                    pid: started.pid,
                    stdin_sock: parent_sock,
                    stdout_pipe: started.output,
                    _stderr_pipe: started.errors,
                })
            }
            Err(_) => {
                drop(child_sock);
                drop(parent_sock);
                // Best-effort one-shot desktop notification if zenity is absent.
                let _ = host.programs().start(
                    &[
                        "notify-send",
                        "Leonida Outfitters",
                        "Preparing clothing pack and Decor District store (happens once, a few minutes)...",
                    ],
                    None,
                    0,
                    false,
                );
                None
            }
        }
    }

    /// Returns `false` if the dialog exited (e.g., user clicked "Continue in Background").
    fn send_progress(&self, pct: u32, text: Option<&str>) -> bool {
        if self.exited() {
            return false;
        }
        let mut payload = String::new();
        if let Some(t) = text {
            payload.push_str("# ");
            payload.push_str(&t.replace(['\r', '\n'], " "));
            payload.push('\n');
        }
        payload.push_str(&format!("{}\n", pct.min(100)));
        let bytes = payload.as_bytes();
        let mut written = 0;
        while written < bytes.len() {
            // SAFETY: valid socket fd and slice bounds; `MSG_NOSIGNAL` prevents SIGPIPE.
            let rc = unsafe {
                libc::send(
                    self.stdin_sock.as_raw_fd(),
                    bytes[written..].as_ptr().cast(),
                    bytes.len() - written,
                    libc::MSG_NOSIGNAL,
                )
            };
            if rc < 0 {
                let err = std::io::Error::last_os_error();
                if err.kind() == std::io::ErrorKind::Interrupted {
                    continue;
                }
                return false;
            }
            if rc == 0 {
                return false;
            }
            written += rc as usize;
        }
        true
    }

    fn exited(&self) -> bool {
        let mut pfd = libc::pollfd {
            fd: self.stdout_pipe.as_raw_fd(),
            events: libc::POLLIN,
            revents: 0,
        };
        // SAFETY: `pfd` is a valid single pollfd entry.
        let rc = unsafe { libc::poll(&raw mut pfd, 1, 0) };
        rc > 0 && (pfd.revents & (libc::POLLHUP | libc::POLLERR | libc::POLLNVAL)) != 0
    }

    fn close_now(self) {
        let already_exited = self.exited();
        let pid = self.pid;
        drop(self.stdin_sock);
        if pid > 1 && !already_exited {
            // SAFETY: `pid > 1` avoids signalling init or process group 0/-1.
            unsafe {
                let _ = libc::kill(pid as libc::pid_t, libc::SIGTERM);
            }
        }
    }
}

fn set_nonblocking(fd: i32) {
    // SAFETY: valid open pipe descriptor owned by caller.
    unsafe {
        let flags = libc::fcntl(fd, libc::F_GETFL);
        if flags >= 0 {
            let _ = libc::fcntl(fd, libc::F_SETFL, flags | libc::O_NONBLOCK);
        }
    }
}

fn drain_lines(buf: &mut Vec<u8>, chunk: &[u8], mut on_line: impl FnMut(&str)) {
    buf.extend_from_slice(chunk);
    while let Some(pos) = buf.iter().position(|&b| b == b'\n') {
        let raw: Vec<u8> = buf.drain(..=pos).collect();
        let line = String::from_utf8_lossy(&raw).trim_end_matches(['\r', '\n']).to_owned();
        if !line.is_empty() {
            on_line(&line);
        }
    }
}

fn flush_tail(buf: &mut Vec<u8>, mut on_line: impl FnMut(&str)) {
    if !buf.is_empty() {
        let raw = std::mem::take(buf);
        let line = String::from_utf8_lossy(&raw).trim_end_matches(['\r', '\n']).to_owned();
        if !line.is_empty() {
            on_line(&line);
        }
    }
}

fn read_nonblocking_pipe(file: &mut File, tmp: &mut [u8]) -> Option<usize> {
    match file.read(tmp) {
        Ok(0) => None, // EOF
        Ok(n) => Some(n),
        Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => Some(0),
        Err(e) if e.kind() == std::io::ErrorKind::Interrupted => Some(0),
        Err(_) => None,
    }
}

fn monitor_pipes(
    mut output: File,
    mut errors: File,
    cancel: &AtomicBool,
    shared: &(Mutex<SharedState>, Condvar),
    data_dir: &Path,
    mod_dir: &Path,
    edition: &str,
) {
    let (lock, cv) = shared;
    set_nonblocking(output.as_raw_fd());
    set_nonblocking(errors.as_raw_fd());

    let mut out_open = true;
    let mut err_open = true;
    let mut out_buf = Vec::with_capacity(512);
    let mut err_buf = Vec::with_capacity(512);
    let mut err_tail: VecDeque<String> = VecDeque::with_capacity(MAX_TAIL_LINES);
    let mut stores_toast_sent = false;
    let mut saw_ready = false;
    let mut tmp = [0u8; 4096];

    while (out_open || err_open) && !cancel.load(Ordering::Acquire) {
        let mut fds = [
            libc::pollfd {
                fd: if out_open { output.as_raw_fd() } else { -1 },
                events: libc::POLLIN,
                revents: 0,
            },
            libc::pollfd {
                fd: if err_open { errors.as_raw_fd() } else { -1 },
                events: libc::POLLIN,
                revents: 0,
            },
        ];
        // SAFETY: `fds` points to 2 valid `pollfd` entries.
        let rc = unsafe { libc::poll(fds.as_mut_ptr(), 2, POLL_TIMEOUT_MS) };
        if rc < 0 {
            let err = std::io::Error::last_os_error();
            if err.kind() == std::io::ErrorKind::Interrupted {
                continue;
            }
            break;
        }
        if rc == 0 {
            continue;
        }

        if out_open && (fds[0].revents & (libc::POLLIN | libc::POLLHUP | libc::POLLERR)) != 0 {
            loop {
                match read_nonblocking_pipe(&mut output, &mut tmp) {
                    None => {
                        out_open = false;
                        break;
                    }
                    Some(0) => break,
                    Some(n) => {
                        drain_lines(&mut out_buf, &tmp[..n], |line| {
                            if let Some((step, title)) = parse_build_step(line) {
                                if let Ok(mut st) = lock.lock() {
                                    st.current_step = step;
                                    st.current_title = title.to_owned();
                                    st.push_log(
                                        LogLevel::Info,
                                        format!("Leonida Outfitters [build {step}/16]: {title}"),
                                    );
                                    if step == 10 && !stores_toast_sent {
                                        stores_toast_sent = true;
                                        st.push_toast(
                                            "Leonida Outfitters: packing stores & wardrobes..."
                                                .to_owned(),
                                            5000,
                                        );
                                    }
                                    cv.notify_all();
                                }
                            } else if line.starts_with("BUILD DONE:")
                                || line.starts_with("Ready!")
                                || line.starts_with("STOPPED:")
                                || line.trim_start().starts_with("the store in Decor District")
                                || line.trim_start().starts_with("our vehicles:")
                            {
                                if line.starts_with("Ready!") {
                                    saw_ready = true;
                                }
                                if let Ok(mut st) = lock.lock() {
                                    if line.trim_start().starts_with("the store in Decor District is still being made") {
                                        st.current_title = "building the Decor District store (a few minutes)...".to_owned();
                                    }
                                    st.push_log(
                                        LogLevel::Info,
                                        format!("Leonida Outfitters [build]: {line}"),
                                    );
                                    cv.notify_all();
                                }
                            }
                        });
                    }
                }
            }
        }

        if err_open && (fds[1].revents & (libc::POLLIN | libc::POLLHUP | libc::POLLERR)) != 0 {
            loop {
                match read_nonblocking_pipe(&mut errors, &mut tmp) {
                    None => {
                        err_open = false;
                        break;
                    }
                    Some(0) => break,
                    Some(n) => {
                        drain_lines(&mut err_buf, &tmp[..n], |line| {
                            if err_tail.len() >= MAX_TAIL_LINES {
                                err_tail.pop_front();
                            }
                            err_tail.push_back(line.to_owned());
                        });
                    }
                }
            }
        }
    }

    flush_tail(&mut out_buf, |line| {
        if line.starts_with("Ready!") {
            saw_ready = true;
        }
        if let Ok(mut st) = lock.lock() {
            st.push_log(LogLevel::Info, format!("Leonida Outfitters [build]: {line}"));
        }
    });
    flush_tail(&mut err_buf, |line| {
        if err_tail.len() >= MAX_TAIL_LINES {
            err_tail.pop_front();
        }
        err_tail.push_back(line.to_owned());
    });

    if cancel.load(Ordering::Acquire) {
        if let Ok(mut st) = lock.lock() {
            st.done = true;
            cv.notify_all();
        }
        return;
    }

    match discover_built_pack(data_dir, mod_dir) {
        Ok(Some(built)) if saw_ready && built.meta.edition == edition => {
            if let Ok(mut st) = lock.lock() {
                st.push_log(
                    LogLevel::Info,
                    format!(
                        "Leonida Outfitters: automatic pack build succeeded (v{}, {}, {} overlay(s))",
                        built.meta.version,
                        built.meta.edition,
                        built.overlays.len()
                    ),
                );
                st.push_toast(
                    "Leonida Outfitters ready! Restart the title to activate.".to_owned(),
                    10000,
                );
                st.succeeded = true;
                st.done = true;
                cv.notify_all();
            }
        }
        other => {
            if let Ok(mut st) = lock.lock() {
                for line in &err_tail {
                    st.push_log(
                        LogLevel::Error,
                        format!("Leonida Outfitters [build stderr]: {line}"),
                    );
                }
                let reason = if !saw_ready {
                    if err_tail.is_empty() {
                        "builder exited before completing (it printed no error; see setup.log in the mod's data folder)".to_owned()
                    } else {
                        "builder exited before completing (see stderr above)".to_owned()
                    }
                } else {
                    match other {
                        Ok(Some(b)) => format!(
                            "built edition '{}' did not match requested '{edition}'",
                            b.meta.edition
                        ),
                        Ok(None) => "pack output directory was not produced".to_owned(),
                        Err(e) => e,
                    }
                };
                st.push_log(
                    LogLevel::Error,
                    format!("Leonida Outfitters: automatic pack build failed: {reason}"),
                );
                st.push_toast(
                    "Leonida Outfitters: pack build failed (check mod log)".to_owned(),
                    9000,
                );
                st.succeeded = false;
                st.done = true;
                cv.notify_all();
            }
        }
    }
}

impl AutoBuilder {
    /// Starts `scripts/build-pack.py` offline via `host.programs()` using the bundled/cached
    /// `vicerpf` binary. Must be called synchronously inside `NativeMod::init`.
    pub fn start(
        host: &Host,
        mod_dir: &Path,
        data_dir: &Path,
        edition: &str,
    ) -> Result<Self, String> {
        let title_dir = host.title_dir();
        if title_dir.is_empty() {
            return Err("host did not provide title_dir".to_owned());
        }
        let script = mod_dir.join("scripts").join("build-pack.py");
        if !script.is_file() {
            return Err(format!("missing builder script {}", script.display()));
        }
        let setup_py = mod_dir.join("setup").join("setup.py");
        if !setup_py.is_file() {
            return Err(format!("missing upstream setup assets {}", setup_py.display()));
        }
        if find_local_vicerpf(mod_dir, data_dir).is_none() {
            return Err("no bundled or cached Linux vicerpf binary found".to_owned());
        }

        let script_s = script.to_string_lossy().into_owned();
        let data_s = data_dir.to_string_lossy().into_owned();
        let bundled_py = mod_dir.join("bin").join("py").join("bin").join("python3");
        let py_s = bundled_py
            .is_file()
            .then(|| bundled_py.to_string_lossy().into_owned());
        let start_with = |python_exe: &str| {
            let argv = [
                python_exe,
                "-B",
                "-u",
                script_s.as_str(),
                "--title-dir",
                title_dir,
                "--data-dir",
                data_s.as_str(),
                "--edition",
                edition,
            ];
            host.programs().start(&argv, None, 0, false)
        };
        let started = if let Some(ref py_path) = py_s {
            start_with(py_path.as_str()).or_else(|_| start_with("python3"))
        } else {
            start_with("python3")
        }
        .map_err(|e| format!("failed to launch python3 pack builder: {e}"))?;

        let pid = started.pid;
        let cancel = Arc::new(AtomicBool::new(false));
        let shared = Arc::new((
            Mutex::new(SharedState {
                logs: VecDeque::new(),
                toasts: VecDeque::from([(
                    format!("Leonida Outfitters: building {edition} pack (a few minutes)..."),
                    8000,
                )]),
                current_step: 0,
                current_title: String::new(),
                done: false,
                succeeded: false,
            }),
            Condvar::new(),
        ));

        let cancel_bg = Arc::clone(&cancel);
        let shared_bg = Arc::clone(&shared);
        let data_bg: PathBuf = data_dir.to_path_buf();
        let mod_bg: PathBuf = mod_dir.to_path_buf();
        let edition_bg = edition.to_owned();

        let thread = std::thread::Builder::new()
            .name("lo-pack-build".to_owned())
            .spawn(move || {
                monitor_pipes(
                    started.output,
                    started.errors,
                    &cancel_bg,
                    &shared_bg,
                    &data_bg,
                    &mod_bg,
                    &edition_bg,
                );
            })
            .map_err(|e| format!("failed to spawn pack build monitor thread: {e}"))?;

        Ok(Self {
            pid,
            cancel,
            shared,
            thread: Some(thread),
        })
    }

    /// Waits synchronously inside `NativeMod::init` up to `timeout` while driving a lightweight
    /// progress window (`zenity --progress` with `notify-send` fallback).
    ///
    /// - Returns [`WaitOutcome::Succeeded`] if the pack finished and verified cleanly (the caller
    ///   can mount overlays immediately on this very first launch — zero restart).
    /// - Returns [`WaitOutcome::ContinueInBackground`] if the user clicks "Continue in Background"
    ///   or `timeout` elapses (the caller keeps `self` alive to finish in the background).
    /// - Returns [`WaitOutcome::Failed`] if the pack build failed.
    pub fn wait_with_progress(&self, host: &Host, timeout: Duration) -> WaitOutcome {
        let dialog = ProgressDialog::try_start(host);
        let deadline = Instant::now() + timeout;
        let (lock, cv) = &*self.shared;
        let mut last_step = 0u32;
        let mut last_title = String::new();

        let outcome = loop {
            let (done, succeeded, step, title, logs) = {
                let Ok(mut st) = lock.lock() else {
                    break WaitOutcome::Failed;
                };
                if !st.done
                    && st.current_step == last_step
                    && st.current_title == last_title
                    && st.logs.is_empty()
                {
                    let rem = deadline.saturating_duration_since(Instant::now());
                    if rem.is_zero() {
                        break WaitOutcome::ContinueInBackground;
                    }
                    let wait_for = rem.min(Duration::from_millis(200));
                    if let Ok((guard, _)) = cv.wait_timeout(st, wait_for) {
                        st = guard;
                    } else {
                        break WaitOutcome::Failed;
                    }
                }
                let logs: Vec<_> = st.logs.drain(..).collect();
                (
                    st.done,
                    st.succeeded,
                    st.current_step,
                    st.current_title.clone(),
                    logs,
                )
            };

            for (level, msg) in logs {
                host.log(level, &msg);
            }

            if done {
                if let Some(ref dlg) = dialog
                    && succeeded
                {
                    let _ = dlg.send_progress(100, Some("Leonida Outfitters ready!"));
                }
                break if succeeded {
                    WaitOutcome::Succeeded
                } else {
                    WaitOutcome::Failed
                };
            }

            let progress_changed = step != last_step || title != last_title;
            if progress_changed {
                last_step = step;
                last_title = title.clone();
            }

            if let Some(ref dlg) = dialog {
                if progress_changed {
                    let pct = ((step.min(16) * 95) / 16).max(1);
                    let label = format!("Preparing Leonida Outfitters ({step}/16): {title}");
                    if !dlg.send_progress(pct, Some(&label)) {
                        host.log(
                            LogLevel::Info,
                            "Leonida Outfitters: continuing pack build in background",
                        );
                        break WaitOutcome::ContinueInBackground;
                    }
                } else if dlg.exited() {
                    host.log(
                        LogLevel::Info,
                        "Leonida Outfitters: continuing pack build in background",
                    );
                    break WaitOutcome::ContinueInBackground;
                }
            }

            if Instant::now() >= deadline {
                host.log(
                    LogLevel::Warn,
                    "Leonida Outfitters: initial pack build wait timed out; continuing in background",
                );
                break WaitOutcome::ContinueInBackground;
            }
        };

        if let Some(dlg) = dialog
            && outcome != WaitOutcome::Succeeded
        {
            dlg.close_now();
        }
        // Clear pending background toasts when we completed synchronously so Launch 1 doesn't
        // show a stale "Restart the title to activate" toast after already mounting the pack.
        if outcome == WaitOutcome::Succeeded
            && let Ok(mut st) = lock.lock()
        {
            st.toasts.clear();
        }
        outcome
    }

    pub fn drain(&self, host: &Host, player_ready: bool, show_toasts: bool) {
        let (lock, _) = &*self.shared;
        let (logs, toasts) = {
            let Ok(mut st) = lock.lock() else {
                return;
            };
            let logs: Vec<_> = st.logs.drain(..).collect();
            let toasts: Vec<_> = if player_ready {
                st.toasts.drain(..).collect()
            } else {
                Vec::new()
            };
            (logs, toasts)
        };
        for (level, msg) in logs {
            host.log(level, &msg);
        }
        if show_toasts {
            for (msg, ms) in toasts {
                host.toast(&msg, ms);
            }
        }
    }

    pub fn stop(&mut self) {
        self.cancel.store(true, Ordering::Release);
        let (lock, cv) = &*self.shared;
        let still_running = lock.lock().map(|st| !st.done).unwrap_or(false);
        cv.notify_all();
        if still_running && self.pid > 1 {
            // Best-effort SIGTERM so build-pack.py runs cleanup_failed_staging() cleanly.
            // SAFETY: `pid > 1` avoids signalling init or process group 0/-1.
            unsafe {
                let _ = libc::kill(self.pid as libc::pid_t, libc::SIGTERM);
            }
        }
        if let Some(handle) = self.thread.take() {
            let _ = handle.join();
        }
    }
}

impl Drop for AutoBuilder {
    fn drop(&mut self) {
        self.stop();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    fn make_pipe() -> (File, File) {
        let mut fds = [-1i32; 2];
        assert_eq!(unsafe { libc::pipe(fds.as_mut_ptr()) }, 0);
        unsafe { (File::from_raw_fd(fds[0]), File::from_raw_fd(fds[1])) }
    }

    #[test]
    fn monitor_pipes_parses_steps_and_reports_clean_failure_when_pack_missing() {
        let (out_r, mut out_w) = make_pipe();
        let (err_r, mut err_w) = make_pipe();
        let cancel = Arc::new(AtomicBool::new(false));
        let shared = Arc::new((
            Mutex::new(SharedState {
                logs: VecDeque::new(),
                toasts: VecDeque::new(),
                current_step: 0,
                current_title: String::new(),
                done: false,
                succeeded: false,
            }),
            Condvar::new(),
        ));

        let tmp = std::env::temp_dir().join(format!("lo-ab-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&tmp);
        std::fs::create_dir_all(&tmp).unwrap();

        let writer = std::thread::spawn(move || {
            writeln!(out_w, "== 1. read the game files").unwrap();
            writeln!(out_w, "== 10. stores: racks, prices, names").unwrap();
            writeln!(err_w, "STOPPED: simulated test error").unwrap();
        });

        monitor_pipes(out_r, err_r, &cancel, &shared, &tmp, &tmp, "immersive-menu");
        writer.join().unwrap();
        let _ = std::fs::remove_dir_all(&tmp);

        let st = shared.0.lock().unwrap();
        assert!(st.done);
        assert!(!st.succeeded);
        assert_eq!(st.current_step, 10);
        assert!(st.logs.iter().any(|(_, m)| m.contains("[build 1/16]")));
        assert!(st.logs.iter().any(|(_, m)| m.contains("[build 10/16]")));
        assert!(st.logs.iter().any(|(_, m)| m.contains("simulated test error")));
        assert!(st.toasts.iter().any(|(m, _)| m.contains("packing stores")));
        assert!(st.toasts.iter().any(|(m, _)| m.contains("pack build failed")));
    }

    #[test]
    fn monitor_pipes_exits_promptly_when_cancelled() {
        let (out_r, _out_w) = make_pipe();
        let (err_r, _err_w) = make_pipe();
        let cancel = Arc::new(AtomicBool::new(false));
        let shared = Arc::new((
            Mutex::new(SharedState {
                logs: VecDeque::new(),
                toasts: VecDeque::new(),
                current_step: 0,
                current_title: String::new(),
                done: false,
                succeeded: false,
            }),
            Condvar::new(),
        ));
        let tmp = std::env::temp_dir();

        let cancel_bg = Arc::clone(&cancel);
        let shared_bg = Arc::clone(&shared);
        let h = std::thread::spawn(move || {
            monitor_pipes(out_r, err_r, &cancel_bg, &shared_bg, &tmp, &tmp, "immersive-menu");
        });

        std::thread::sleep(std::time::Duration::from_millis(50));
        let t0 = std::time::Instant::now();
        cancel.store(true, Ordering::Release);
        h.join().unwrap();
        assert!(t0.elapsed() < std::time::Duration::from_secs(2));
        assert!(shared.0.lock().unwrap().done);
    }
}
