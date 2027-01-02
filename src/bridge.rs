//! Safe FFI bridge between PengVIn ABI v1.8 (`pengvin-mod`) and the compiled C++ `worldoutfits`
//! and `plugin` (Wardrobe Studio) runtimes.

use std::collections::VecDeque;
use std::ffi::{CStr, CString};
use std::panic::catch_unwind;
use std::path::Path;
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, OnceLock};

use pengvin_mod::detours::{DetourDesc, HOOK_OK};
use pengvin_mod::regions::MemoryRegion;
use pengvin_mod::input::{
    BLOCK_ALL_PAD, BLOCK_KEYBOARD, BLOCK_PAD_NAV, PAD_A, PAD_B, PAD_DPAD_DOWN, PAD_DPAD_LEFT,
    PAD_DPAD_RIGHT, PAD_DPAD_UP, PAD_LEFT_SHOULDER, PAD_LEFT_THUMB, PAD_MENU, PAD_RIGHT_SHOULDER,
    PAD_RIGHT_THUMB, PAD_VIEW, PAD_X, PAD_Y, Pad, PadVendor,
};
use pengvin_mod::{Host, LogLevel};

use crate::overlay;

static BRIDGE_HOST: OnceLock<Host> = OnceLock::new();

const STORY_HOST_ROOT_HASH: u32 = 0x5B5E_EFFE;
static STORY_ROOT: AtomicU64 = AtomicU64::new(0);
static STORY_SEEN_FRAME: AtomicU32 = AtomicU32::new(0);
static STORY_JOB_PENDING: AtomicBool = AtomicBool::new(false);

struct StoryJob {
    hash: u64,
    args: [u64; 16],
    argc: usize,
    pin_rva: u64,
    holder: [u64; 4],
    task: u64,
    ok: bool,
    done: bool,
}

static STORY_QUEUE: Mutex<VecDeque<Arc<Mutex<StoryJob>>>> = Mutex::new(VecDeque::new());

#[allow(non_camel_case_types)]
type libc_c_char = std::ffi::c_char;

type LoFiberEntryFn = unsafe extern "C" fn(user: usize);

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct LoPadState {
    pub buttons: u16,
    pub left_trigger: u8,
    pub right_trigger: u8,
    pub lx: i16,
    pub ly: i16,
    pub rx: i16,
    pub ry: i16,
}

#[repr(C)]
struct LoHostCallbacks {
    title_base: usize,
    title_image_size: u32,
    title_timestamp: u32,
    mod_dir: *const libc_c_char,
    data_dir: *const libc_c_char,
    built_dir: *const libc_c_char,
    places_path: *const libc_c_char,
    state_path: *const libc_c_char,
    edition: *const libc_c_char,

    log: extern "C" fn(level: u8, msg: *const libc_c_char, len: usize),
    native_exists: extern "C" fn(hash: u64) -> bool,
    native_invoke: extern "C" fn(
        hash: u64,
        args: *const u64,
        arg_count: usize,
        out: *mut u64,
        out_cap: usize,
    ) -> bool,
    mem_is_readable: extern "C" fn(addr: usize, len: usize) -> bool,
    mem_read: extern "C" fn(addr: usize, out: *mut u8, len: usize) -> bool,
    mem_call_win64: extern "C" fn(
        func: usize,
        args: *const u64,
        arg_count: usize,
        out_rax: *mut u64,
        out_signal: *mut u32,
    ) -> bool,
    title_tls_block: extern "C" fn() -> usize,
    original_bytes: extern "C" fn(target: usize, out: *mut u8, len: usize) -> bool,
    virtual_query: extern "C" fn(
        addr: usize,
        out_base: *mut usize,
        out_alloc_base: *mut usize,
        out_alloc_prot: *mut u32,
        out_region_size: *mut usize,
        out_state: *mut u32,
        out_prot: *mut u32,
        out_type: *mut u32,
    ) -> bool,
    alloc_near_stub: extern "C" fn(code: *const u8, len: usize) -> usize,
    story_root: extern "C" fn() -> u64,
    story_invoke_and_pin: extern "C" fn(
        hash: u64,
        args: *const u64,
        argc: usize,
        pin_rva: u64,
        out_holder: *mut u64,
        out_task: *mut u64,
    ) -> bool,

    menu_open: extern "C" fn() -> bool,
    is_key_down: extern "C" fn(vk: u8) -> bool,
    mouse_buttons: extern "C" fn() -> u32,
    is_window_focused: extern "C" fn() -> bool,
    block_input: extern "C" fn(mask: u32),
    block_key: extern "C" fn(vk: u8),
    pad_state: extern "C" fn(out: *mut LoPadState) -> bool,
    pad_kind: extern "C" fn() -> i32,

    fiber_spawn: extern "C" fn(entry: LoFiberEntryFn, user: usize) -> u64,
    fiber_cancel: extern "C" fn(handle: u64) -> bool,
    fiber_wait: extern "C" fn(ms: f64) -> bool,

    detour_install: extern "C" fn(
        target: usize,
        expected: *const u8,
        expected_len: usize,
        detour: usize,
        out_original: *mut usize,
        out_status: *mut u32,
    ) -> u64,
    detour_remove: extern "C" fn(handle: u64),
    detour_set_enabled: extern "C" fn(handle: u64, enabled: bool) -> bool,
    stage_patch: extern "C" fn(
        addr: usize,
        expected: *const u8,
        expected_len: usize,
        new_bytes: *const u8,
        new_len: usize,
    ) -> bool,

    ui_frame_commit: extern "C" fn(),
    ui_get_size: extern "C" fn(out_w: *mut i32, out_h: *mut i32),
    ui_measure_text: extern "C" fn(utf8: *const libc_c_char, size: f32) -> f32,
    ui_create_texture: extern "C" fn(path: *const libc_c_char) -> i32,
    ui_free_texture: extern "C" fn(tex: i32),
    ui_draw_rect: extern "C" fn(x: f32, y: f32, w: f32, h: f32, radius: f32, rgba: u32),
    ui_draw_outline:
        extern "C" fn(x: f32, y: f32, w: f32, h: f32, radius: f32, thickness: f32, rgba: u32),
    ui_draw_gradient:
        extern "C" fn(x: f32, y: f32, w: f32, h: f32, from_rgba: u32, to_rgba: u32, angle_deg: f32),
    ui_draw_circle: extern "C" fn(cx: f32, cy: f32, radius: f32, thickness: f32, rgba: u32),
    ui_draw_line: extern "C" fn(x1: f32, y1: f32, x2: f32, y2: f32, thickness: f32, rgba: u32),
    ui_draw_text:
        extern "C" fn(utf8: *const libc_c_char, x: f32, y: f32, size: f32, rgba: u32, align: i32),
    ui_draw_image: extern "C" fn(tex: i32, x: f32, y: f32, w: f32, h: f32, opacity: f32),
    ui_push_clip: extern "C" fn(x: f32, y: f32, w: f32, h: f32),
    ui_pop_clip: extern "C" fn(),
}

unsafe extern "C" {
    fn lo_runtime_init(cb: *const LoHostCallbacks) -> bool;
    fn lo_worldoutfits_start() -> bool;
    fn lo_worldoutfits_stop();
    fn lo_studio_start(enable_pages: bool) -> bool;
    fn lo_studio_stop();
    fn lo_studio_on_key(vk: u8, down: bool);
    fn lo_studio_trigger_choicebox();
    fn lo_studio_is_open() -> bool;
}

/// Converts a PengVIn [`Pad`] snapshot into XInput button/trigger/stick layout.
pub fn pad_to_xinput(pad: &Pad) -> LoPadState {
    let mut b = 0u16;
    if pad.buttons & PAD_DPAD_UP != 0 { b |= 0x0001; }
    if pad.buttons & PAD_DPAD_DOWN != 0 { b |= 0x0002; }
    if pad.buttons & PAD_DPAD_LEFT != 0 { b |= 0x0004; }
    if pad.buttons & PAD_DPAD_RIGHT != 0 { b |= 0x0008; }
    if pad.buttons & PAD_MENU != 0 { b |= 0x0010; }
    if pad.buttons & PAD_VIEW != 0 { b |= 0x0020; }
    if pad.buttons & PAD_LEFT_THUMB != 0 { b |= 0x0040; }
    if pad.buttons & PAD_RIGHT_THUMB != 0 { b |= 0x0080; }
    if pad.buttons & PAD_LEFT_SHOULDER != 0 { b |= 0x0100; }
    if pad.buttons & PAD_RIGHT_SHOULDER != 0 { b |= 0x0200; }
    if pad.buttons & PAD_A != 0 { b |= 0x1000; }
    if pad.buttons & PAD_B != 0 { b |= 0x2000; }
    if pad.buttons & PAD_X != 0 { b |= 0x4000; }
    if pad.buttons & PAD_Y != 0 { b |= 0x8000; }
    let to_u8 = |v: f32| (v.clamp(0.0, 1.0) * 255.0).round() as u8;
    let to_i16 = |v: f32| (v.clamp(-1.0, 1.0) * 32767.0).round() as i16;
    LoPadState {
        buttons: b,
        left_trigger: to_u8(pad.left_trigger),
        right_trigger: to_u8(pad.right_trigger),
        lx: to_i16(pad.left_x),
        ly: to_i16(pad.left_y),
        rx: to_i16(pad.right_x),
        ry: to_i16(pad.right_y),
    }
}

extern "C" fn cb_log(level: u8, msg: *const libc_c_char, len: usize) {
    let _ = catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else { return };
        if msg.is_null() || len == 0 {
            return;
        }
        let slice = unsafe { std::slice::from_raw_parts(msg.cast::<u8>(), len) };
        let text = String::from_utf8_lossy(slice);
        let lvl = match level {
            0 => LogLevel::Error,
            1 => LogLevel::Warn,
            3 => LogLevel::Debug,
            _ => LogLevel::Info,
        };
        host.log(lvl, &text);
    });
}

extern "C" fn cb_native_exists(hash: u64) -> bool {
    catch_unwind(|| BRIDGE_HOST.get().is_some_and(|h| h.natives().exists(hash))).unwrap_or(false)
}

extern "C" fn cb_native_invoke(
    hash: u64,
    args: *const u64,
    arg_count: usize,
    out: *mut u64,
    out_cap: usize,
) -> bool {
    catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else {
            return false;
        };
        let natives = host.natives();
        let raw = natives.raw();
        unsafe { (raw.invoke)(hash, args, arg_count, out, out_cap) }
    })
    .unwrap_or(false)
}

extern "C" fn cb_mem_is_readable(addr: usize, len: usize) -> bool {
    catch_unwind(|| BRIDGE_HOST.get().is_some_and(|h| h.memory().is_readable(addr, len)))
        .unwrap_or(false)
}

extern "C" fn cb_mem_read(addr: usize, out: *mut u8, len: usize) -> bool {
    catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else {
            return false;
        };
        if out.is_null() || len == 0 {
            return false;
        }
        let buf = unsafe { std::slice::from_raw_parts_mut(out, len) };
        host.memory().read(addr, buf)
    })
    .unwrap_or(false)
}

extern "C" fn cb_mem_call_win64(
    func: usize,
    args: *const u64,
    arg_count: usize,
    out_rax: *mut u64,
    out_signal: *mut u32,
) -> bool {
    catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else {
            return false;
        };
        let mem = host.memory();
        let raw = mem.raw();
        unsafe { (raw.call_win64)(func, args, arg_count, out_rax, out_signal) }
    })
    .unwrap_or(false)
}

extern "C" fn cb_title_tls_block() -> usize {
    catch_unwind(|| BRIDGE_HOST.get().map_or(0, |h| h.memory().title_tls_block())).unwrap_or(0)
}

extern "C" fn cb_original_bytes(target: usize, out: *mut u8, len: usize) -> bool {
    catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else {
            return false;
        };
        if out.is_null() || len == 0 {
            return false;
        }
        let dm = host.raw().detours_more;
        unsafe { (dm.original_bytes)(dm.ctx, target, out, len) }
    })
    .unwrap_or(false)
}

#[allow(clippy::too_many_arguments)]
extern "C" fn cb_virtual_query(
    addr: usize,
    out_base: *mut usize,
    out_alloc_base: *mut usize,
    out_alloc_prot: *mut u32,
    out_region_size: *mut usize,
    out_state: *mut u32,
    out_prot: *mut u32,
    out_type: *mut u32,
) -> bool {
    catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else {
            return false;
        };
        let mut r = MemoryRegion {
            size: MemoryRegion::SIZE_V1_6,
            ..Default::default()
        };
        let reg = host.raw().regions;
        if !unsafe { (reg.query)(reg.ctx, addr, &mut r) } {
            return false;
        }
        unsafe {
            if !out_base.is_null() { *out_base = r.base; }
            if !out_alloc_base.is_null() { *out_alloc_base = r.allocation_base; }
            if !out_alloc_prot.is_null() { *out_alloc_prot = r.allocation_protect; }
            if !out_region_size.is_null() { *out_region_size = r.region_size as usize; }
            if !out_state.is_null() { *out_state = r.state; }
            if !out_prot.is_null() { *out_prot = r.protect; }
            if !out_type.is_null() { *out_type = r.kind; }
        }
        true
    })
    .unwrap_or(false)
}

extern "C" fn cb_alloc_near_stub(code: *const u8, len: usize) -> usize {
    catch_unwind(|| {
        if code.is_null() || len == 0 {
            return 0;
        }
        let Some(host) = BRIDGE_HOST.get() else {
            return 0;
        };
        let bytes = unsafe { std::slice::from_raw_parts(code, len) };
        unsafe { host.hooks().alloc_near_stub(bytes) }.unwrap_or(0)
    })
    .unwrap_or(0)
}

extern "C" fn cb_story_root() -> u64 {
    STORY_ROOT.load(Ordering::Acquire)
}

unsafe extern "C" fn cb_script_observer(_user: usize, thread: usize, frame: u32) -> bool {
    catch_unwind(|| {
        let pending = STORY_JOB_PENDING.load(Ordering::Acquire);
        if !pending
            && STORY_ROOT.load(Ordering::Acquire) != 0
            && frame.wrapping_sub(STORY_SEEN_FRAME.load(Ordering::Relaxed)) < 60
        {
            return false;
        }
        let Some(host) = BRIDGE_HOST.get() else {
            return false;
        };
        if thread < 0x10000 {
            return true;
        }
        let mut root_bytes = [0u8; 8];
        if !host.memory().read(thread + 0x20, &mut root_bytes) {
            return true;
        }
        let root = u64::from_le_bytes(root_bytes);
        if root < 0x10000 {
            return true;
        }
        let mut name_bytes = [0u8; 4];
        if !host.memory().read((root as usize) + 0x10, &mut name_bytes) {
            return true;
        }
        let name = u32::from_le_bytes(name_bytes);
        if name != STORY_HOST_ROOT_HASH {
            return true;
        }

        STORY_ROOT.store(root, Ordering::Release);
        STORY_SEEN_FRAME.store(frame, Ordering::Relaxed);

        if pending {
            let drained: Vec<Arc<Mutex<StoryJob>>> = {
                match STORY_QUEUE.lock() {
                    Ok(mut q) => {
                        let items: Vec<_> = q.drain(..).collect();
                        STORY_JOB_PENDING.store(false, Ordering::Release);
                        items
                    }
                    Err(_) => Vec::new(),
                }
            };
            for job_arc in drained {
                let Ok(mut job) = job_arc.lock() else {
                    continue;
                };
                if job.done {
                    continue;
                }
                let mut ret = [0u64; 4];
                let invoked = unsafe {
                    host.natives()
                        .invoke(job.hash, &job.args[..job.argc], &mut ret)
                };
                let task = if invoked { ret[0] } else { 0 };
                let mut holder = [0u64; 4];
                let mut ok = false;
                if task >= 0x10000 && host.memory().is_readable(task as usize, 0x40) {
                    if job.pin_rva != 0 {
                        let pin_args = [holder.as_mut_ptr() as u64, task];
                        let pin_res = unsafe {
                            host.memory()
                                .call_win64(host.title_base() + (job.pin_rva as usize), &pin_args)
                        };
                        ok = pin_res.is_ok();
                    } else {
                        ok = true;
                    }
                }
                job.task = task;
                job.holder = holder;
                job.ok = ok;
                job.done = true;
            }
        }
        false
    })
    .unwrap_or(false)
}

extern "C" fn cb_story_invoke_and_pin(
    hash: u64,
    args: *const u64,
    argc: usize,
    pin_rva: u64,
    out_holder: *mut u64,
    out_task: *mut u64,
) -> bool {
    catch_unwind(|| {
        if argc > 16 || (argc > 0 && args.is_null()) || out_holder.is_null() || out_task.is_null() {
            return false;
        }
        let mut buf = [0u64; 16];
        if argc > 0 {
            let src = unsafe { std::slice::from_raw_parts(args, argc) };
            buf[..argc].copy_from_slice(src);
        }
        let job_arc = Arc::new(Mutex::new(StoryJob {
            hash,
            args: buf,
            argc,
            pin_rva,
            holder: [0u64; 4],
            task: 0,
            ok: false,
            done: false,
        }));
        {
            let Ok(mut q) = STORY_QUEUE.lock() else {
                return false;
            };
            q.push_back(Arc::clone(&job_arc));
            STORY_JOB_PENDING.store(true, Ordering::Release);
        }
        for _ in 0..60 {
            if !cb_fiber_wait(0.0) {
                break;
            }
            if job_arc.lock().is_ok_and(|j| j.done) {
                break;
            }
        }
        let Ok(job) = job_arc.lock() else {
            return false;
        };
        if !job.done {
            drop(job);
            if let Ok(mut q) = STORY_QUEUE.lock() {
                q.retain(|j| !Arc::ptr_eq(j, &job_arc));
                if q.is_empty() {
                    STORY_JOB_PENDING.store(false, Ordering::Release);
                }
            }
            return false;
        }
        if !job.ok {
            return false;
        }
        unsafe {
            std::ptr::copy_nonoverlapping(job.holder.as_ptr(), out_holder, 4);
            *out_task = job.task;
        }
        true
    })
    .unwrap_or(false)
}

extern "C" fn cb_menu_open() -> bool {
    catch_unwind(|| unsafe { lo_studio_is_open() }).unwrap_or(false)
}

extern "C" fn cb_is_key_down(vk: u8) -> bool {
    catch_unwind(|| BRIDGE_HOST.get().is_some_and(|h| h.input().is_key_down(vk))).unwrap_or(false)
}

extern "C" fn cb_mouse_buttons() -> u32 {
    catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else {
            return 0;
        };
        let im = host.raw().input_more;
        unsafe { (im.mouse_buttons)(im.ctx) }
    })
    .unwrap_or(0)
}

extern "C" fn cb_is_window_focused() -> bool {
    catch_unwind(|| BRIDGE_HOST.get().is_none_or(|h| h.input().window_focused())).unwrap_or(true)
}

extern "C" fn cb_block_input(mask: u32) {
    let _ = catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else { return };
        let mut host_mask = 0u32;
        if mask & 1 != 0 {
            host_mask |= BLOCK_KEYBOARD;
        }
        if mask & 2 != 0 {
            host_mask |= BLOCK_PAD_NAV;
        }
        if mask & 4 != 0 {
            host_mask |= BLOCK_ALL_PAD;
        }
        if host_mask != 0 {
            host.input().block_title(host_mask);
        }
    });
}

extern "C" fn cb_block_key(vk: u8) {
    let _ = catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else { return };
        host.input_ext().block_key(vk);
    });
}

extern "C" fn cb_pad_state(out: *mut LoPadState) -> bool {
    catch_unwind(|| {
        if out.is_null() {
            return false;
        }
        let Some(host) = BRIDGE_HOST.get() else {
            return false;
        };
        let mut merged = LoPadState::default();
        let mut any = false;
        for slot in 0..4u32 {
            if let Some(p) = host.input().pad_state(slot) {
                let x = pad_to_xinput(&p);
                any = true;
                merged.buttons |= x.buttons;
                merged.left_trigger = merged.left_trigger.max(x.left_trigger);
                merged.right_trigger = merged.right_trigger.max(x.right_trigger);
                if x.lx.abs() > merged.lx.abs() { merged.lx = x.lx; }
                if x.ly.abs() > merged.ly.abs() { merged.ly = x.ly; }
                if x.rx.abs() > merged.rx.abs() { merged.rx = x.rx; }
                if x.ry.abs() > merged.ry.abs() { merged.ry = x.ry; }
            }
        }
        if any {
            unsafe { *out = merged };
        }
        any
    })
    .unwrap_or(false)
}

extern "C" fn cb_pad_kind() -> i32 {
    catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else {
            return 0;
        };
        for slot in 0..4u32 {
            if host.input().pad_state(slot).is_some() {
                return match host.input().pad_vendor(slot) {
                    PadVendor::PlayStation => 2,
                    _ => 1,
                };
            }
        }
        0
    })
    .unwrap_or(0)
}

extern "C" fn cb_fiber_spawn(entry: LoFiberEntryFn, user: usize) -> u64 {
    catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else {
            return 0;
        };
        let fibers = host.raw().fibers;
        unsafe { (fibers.spawn)(fibers.ctx, entry, user) }
    })
    .unwrap_or(0)
}

extern "C" fn cb_fiber_cancel(handle: u64) -> bool {
    catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else {
            return false;
        };
        let fibers = host.raw().fibers;
        unsafe { (fibers.cancel)(fibers.ctx, handle) }
    })
    .unwrap_or(false)
}

extern "C" fn cb_fiber_wait(ms: f64) -> bool {
    catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else {
            return false;
        };
        let fibers = host.raw().fibers;
        unsafe { (fibers.wait)(fibers.ctx, ms) }
    })
    .unwrap_or(false)
}

extern "C" fn cb_detour_install(
    target: usize,
    expected: *const u8,
    expected_len: usize,
    detour: usize,
    out_original: *mut usize,
    out_status: *mut u32,
) -> u64 {
    catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else {
            if !out_status.is_null() {
                unsafe { *out_status = 1 };
            }
            return 0;
        };
        let mut handle = 0u64;
        let desc = DetourDesc {
            size: DetourDesc::SIZE_V1_6,
            flags: 0,
            target,
            expected,
            expected_len,
            detour,
            out_original,
        };
        let det = host.raw().detours;
        let st = unsafe { (det.install)(det.ctx, &desc, &mut handle) };
        if !out_status.is_null() {
            unsafe { *out_status = st };
        }
        if st == HOOK_OK { handle } else { 0 }
    })
    .unwrap_or(0)
}

extern "C" fn cb_detour_remove(handle: u64) {
    let _ = catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else { return };
        let det = host.raw().detours;
        let _ = unsafe { (det.remove)(det.ctx, handle) };
    });
}

extern "C" fn cb_detour_set_enabled(handle: u64, enabled: bool) -> bool {
    catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else {
            return false;
        };
        let det = host.raw().detours;
        unsafe { (det.set_enabled)(det.ctx, handle, enabled) == HOOK_OK }
    })
    .unwrap_or(false)
}

extern "C" fn cb_stage_patch(
    addr: usize,
    expected: *const u8,
    expected_len: usize,
    new_bytes: *const u8,
    new_len: usize,
) -> bool {
    catch_unwind(|| {
        let Some(host) = BRIDGE_HOST.get() else {
            return false;
        };
        if expected.is_null() || new_bytes.is_null() || expected_len == 0 || expected_len != new_len
        {
            return false;
        }
        let exp = unsafe { std::slice::from_raw_parts(expected, expected_len) };
        let rep = unsafe { std::slice::from_raw_parts(new_bytes, new_len) };
        unsafe { host.hooks().stage_patch(addr, exp, rep) }
    })
    .unwrap_or(false)
}

extern "C" fn cb_ui_frame_commit() {
    let _ = catch_unwind(overlay::commit_frame);
}

extern "C" fn cb_ui_get_size(out_w: *mut i32, out_h: *mut i32) {
    let _ = catch_unwind(|| {
        let (w, h) = overlay::get_size();
        if !out_w.is_null() {
            unsafe { *out_w = w };
        }
        if !out_h.is_null() {
            unsafe { *out_h = h };
        }
    });
}

extern "C" fn cb_ui_measure_text(utf8: *const libc_c_char, size: f32) -> f32 {
    catch_unwind(|| {
        if utf8.is_null() {
            return 0.0;
        }
        let s = unsafe { CStr::from_ptr(utf8) }.to_string_lossy();
        overlay::measure_text_norm(&s, size)
    })
    .unwrap_or(0.0)
}

extern "C" fn cb_ui_create_texture(path: *const libc_c_char) -> i32 {
    catch_unwind(|| {
        if path.is_null() {
            return -1;
        }
        let s = unsafe { CStr::from_ptr(path) }.to_string_lossy();
        overlay::create_texture(&s)
    })
    .unwrap_or(-1)
}

extern "C" fn cb_ui_free_texture(tex: i32) {
    let _ = catch_unwind(|| overlay::free_texture(tex));
}

extern "C" fn cb_ui_draw_rect(x: f32, y: f32, w: f32, h: f32, radius: f32, rgba: u32) {
    let _ = catch_unwind(|| overlay::draw_rect(x, y, w, h, radius, rgba));
}

extern "C" fn cb_ui_draw_outline(
    x: f32,
    y: f32,
    w: f32,
    h: f32,
    radius: f32,
    thickness: f32,
    rgba: u32,
) {
    let _ = catch_unwind(|| overlay::draw_outline(x, y, w, h, radius, thickness, rgba));
}

extern "C" fn cb_ui_draw_gradient(
    x: f32,
    y: f32,
    w: f32,
    h: f32,
    from_rgba: u32,
    to_rgba: u32,
    angle_deg: f32,
) {
    let _ = catch_unwind(|| overlay::draw_gradient(x, y, w, h, from_rgba, to_rgba, angle_deg));
}

extern "C" fn cb_ui_draw_circle(cx: f32, cy: f32, radius: f32, thickness: f32, rgba: u32) {
    let _ = catch_unwind(|| overlay::draw_circle(cx, cy, radius, thickness, rgba));
}

extern "C" fn cb_ui_draw_line(x1: f32, y1: f32, x2: f32, y2: f32, thickness: f32, rgba: u32) {
    let _ = catch_unwind(|| overlay::draw_line(x1, y1, x2, y2, thickness, rgba));
}

extern "C" fn cb_ui_draw_text(
    utf8: *const libc_c_char,
    x: f32,
    y: f32,
    size: f32,
    rgba: u32,
    align: i32,
) {
    let _ = catch_unwind(|| {
        if utf8.is_null() {
            return;
        }
        let s = unsafe { CStr::from_ptr(utf8) }.to_string_lossy();
        overlay::draw_text(&s, x, y, size, rgba, align);
    });
}

extern "C" fn cb_ui_draw_image(tex: i32, x: f32, y: f32, w: f32, h: f32, opacity: f32) {
    let _ = catch_unwind(|| overlay::draw_image(tex, x, y, w, h, opacity));
}

extern "C" fn cb_ui_push_clip(x: f32, y: f32, w: f32, h: f32) {
    let _ = catch_unwind(|| overlay::push_clip(x, y, w, h));
}

extern "C" fn cb_ui_pop_clip() {
    let _ = catch_unwind(overlay::pop_clip);
}

pub struct NativeBridge {
    world_outfits: bool,
    studio: bool,
    pages: bool,
    observer_handle: u64,
}

impl NativeBridge {
    #[allow(clippy::too_many_arguments)]
    pub fn init(
        host: &Host,
        mod_dir: &Path,
        data_dir: &Path,
        built_dir: &Path,
        places_path: Option<&Path>,
        state_path: &Path,
        edition: &str,
        start_world_outfits: bool,
        start_studio: bool,
        enable_pages: bool,
    ) -> Result<Self, String> {
        let _ = BRIDGE_HOST.set(*host);
        let cstr = |p: &str, label: &str| {
            CString::new(p.as_bytes()).map_err(|_| format!("{label} contains NUL byte"))
        };
        let mod_c = cstr(&mod_dir.to_string_lossy(), "mod_dir")?;
        let data_c = cstr(&data_dir.to_string_lossy(), "data_dir")?;
        let built_c = cstr(&built_dir.to_string_lossy(), "built_dir")?;
        let places_c = cstr(
            places_path.map_or("", |p| p.to_str().unwrap_or("")),
            "places_path",
        )?;
        let state_c = cstr(&state_path.to_string_lossy(), "state_path")?;
        let edition_c = cstr(edition, "edition")?;

        let cb = LoHostCallbacks {
            title_base: host.title_base(),
            title_image_size: host.title_image_size(),
            title_timestamp: host.title_timestamp(),
            mod_dir: mod_c.as_ptr(),
            data_dir: data_c.as_ptr(),
            built_dir: built_c.as_ptr(),
            places_path: places_c.as_ptr(),
            state_path: state_c.as_ptr(),
            edition: edition_c.as_ptr(),
            log: cb_log,
            native_exists: cb_native_exists,
            native_invoke: cb_native_invoke,
            mem_is_readable: cb_mem_is_readable,
            mem_read: cb_mem_read,
            mem_call_win64: cb_mem_call_win64,
            title_tls_block: cb_title_tls_block,
            original_bytes: cb_original_bytes,
            virtual_query: cb_virtual_query,
            alloc_near_stub: cb_alloc_near_stub,
            story_root: cb_story_root,
            story_invoke_and_pin: cb_story_invoke_and_pin,
            menu_open: cb_menu_open,
            is_key_down: cb_is_key_down,
            mouse_buttons: cb_mouse_buttons,
            is_window_focused: cb_is_window_focused,
            block_input: cb_block_input,
            block_key: cb_block_key,
            pad_state: cb_pad_state,
            pad_kind: cb_pad_kind,
            fiber_spawn: cb_fiber_spawn,
            fiber_cancel: cb_fiber_cancel,
            fiber_wait: cb_fiber_wait,
            detour_install: cb_detour_install,
            detour_remove: cb_detour_remove,
            detour_set_enabled: cb_detour_set_enabled,
            stage_patch: cb_stage_patch,
            ui_frame_commit: cb_ui_frame_commit,
            ui_get_size: cb_ui_get_size,
            ui_measure_text: cb_ui_measure_text,
            ui_create_texture: cb_ui_create_texture,
            ui_free_texture: cb_ui_free_texture,
            ui_draw_rect: cb_ui_draw_rect,
            ui_draw_outline: cb_ui_draw_outline,
            ui_draw_gradient: cb_ui_draw_gradient,
            ui_draw_circle: cb_ui_draw_circle,
            ui_draw_line: cb_ui_draw_line,
            ui_draw_text: cb_ui_draw_text,
            ui_draw_image: cb_ui_draw_image,
            ui_push_clip: cb_ui_push_clip,
            ui_pop_clip: cb_ui_pop_clip,
        };

        let observer_handle = {
            let mem_ext = host.raw().memory_ext;
            unsafe { (mem_ext.register_script_observer)(mem_ext.ctx, Some(cb_script_observer), 0) }
        };

        if !unsafe { lo_runtime_init(&cb) } {
            if observer_handle != 0 {
                let mem_ext = host.raw().memory_ext;
                unsafe { (mem_ext.unregister_script_observer)(mem_ext.ctx, observer_handle) };
            }
            return Err("lo_runtime_init failed".to_owned());
        }

        let mut world_outfits = false;
        if start_world_outfits {
            if unsafe { lo_worldoutfits_start() } {
                world_outfits = true;
            } else {
                host.log(LogLevel::Error, "Leonida Outfitters: WorldOutfits failed to start");
            }
        }

        let mut studio = false;
        let mut pages = false;
        if start_studio {
            if unsafe { lo_studio_start(enable_pages) } {
                studio = true;
                pages = enable_pages;
            } else {
                host.log(
                    LogLevel::Error,
                    "Leonida Outfitters: Wardrobe Studio plugin failed to start",
                );
            }
        }

        Ok(Self {
            world_outfits,
            studio,
            pages,
            observer_handle,
        })
    }

    pub fn world_outfits_active(&self) -> bool {
        self.world_outfits
    }

    pub fn studio_active(&self) -> bool {
        self.studio
    }

    pub fn pages_active(&self) -> bool {
        self.pages
    }

    pub fn on_key(&self, vk: u8, down: bool) {
        if self.studio {
            unsafe { lo_studio_on_key(vk, down) };
        }
    }

    pub fn shutdown(&mut self) {
        if self.studio {
            unsafe { lo_studio_stop() };
            self.studio = false;
            self.pages = false;
        }
        if self.world_outfits {
            unsafe { lo_worldoutfits_stop() };
            self.world_outfits = false;
        }
        if self.observer_handle != 0 {
            if let Some(host) = BRIDGE_HOST.get() {
                let mem_ext = host.raw().memory_ext;
                unsafe { (mem_ext.unregister_script_observer)(mem_ext.ctx, self.observer_handle) };
            }
            self.observer_handle = 0;
        }
        STORY_ROOT.store(0, Ordering::Release);
        STORY_JOB_PENDING.store(false, Ordering::Release);
        if let Ok(mut q) = STORY_QUEUE.lock() {
            q.clear();
        }
        overlay::clear();
    }
}

pub fn trigger_choicebox_global() {
    unsafe { lo_studio_trigger_choicebox() };
}

unsafe extern "C" {
    fn lo_tattoo_overlap_count() -> i32;
    fn lo_salon_looks_count() -> i32;
    fn lo_set_key_binds(text: *const libc_c_char);
}

/// Hands the bindings to the C++ side. Call it before [`NativeBridge::init`] starts the scripts.
pub fn set_key_binds(text: &str) {
    if let Ok(c) = CString::new(text) {
        unsafe { lo_set_key_binds(c.as_ptr()) };
    }
}

pub fn tattoo_overlap_count() -> i32 {
    unsafe { lo_tattoo_overlap_count() }
}

pub fn salon_looks_count() -> i32 {
    unsafe { lo_salon_looks_count() }
}

#[cfg(test)]
mod tests {
    use super::*;

    unsafe extern "C" {
        fn lo_utf8_to_utf16le(utf8: *const libc_c_char, out: *mut u16, cap: usize) -> usize;
    }

    #[test]
    fn utf8_to_utf16le_handles_ascii_bmp_surrogates_and_invalid() {
        let mut out = [0u16; 32];
        let s = CString::new("Café 😀").unwrap();
        let n = unsafe { lo_utf8_to_utf16le(s.as_ptr(), out.as_mut_ptr(), out.len()) };
        assert_eq!(n, 8);
        assert_eq!(
            &out[..n],
            &[b'C' as u16, b'a' as u16, b'f' as u16, 0x00E9, b' ' as u16, 0xD83D, 0xDE00, 0]
        );

        let bad: [u8; 3] = [0xC0, 0x80, 0];
        let n_bad = unsafe {
            lo_utf8_to_utf16le(bad.as_ptr().cast::<libc_c_char>(), out.as_mut_ptr(), out.len())
        };
        assert_eq!(n_bad, 0);
    }

    #[test]
    fn pad_to_xinput_maps_buttons_triggers_and_sticks() {
        let p = Pad {
            buttons: PAD_DPAD_UP | PAD_A | PAD_B | PAD_LEFT_SHOULDER,
            left_trigger: 0.5,
            right_trigger: 1.0,
            left_x: -1.0,
            left_y: 0.5,
            right_x: 0.0,
            right_y: 1.0,
        };
        let x = pad_to_xinput(&p);
        assert_eq!(x.buttons, 0x0001 | 0x1000 | 0x2000 | 0x0100);
        assert_eq!(x.left_trigger, 128);
        assert_eq!(x.right_trigger, 255);
        assert_eq!(x.lx, -32767);
        assert_eq!(x.ly, 16384);
        assert_eq!(x.ry, 32767);
    }

    #[test]
    fn tattoo_overlap_table_matches_build_mode() {
        let count = tattoo_overlap_count();
        let has_private = std::env::var_os("LEONIDA_TATTOOOVERLAP_INC")
            .is_some_and(|v| !v.is_empty());
        if has_private {
            assert!(
                count >= 2000,
                "expected full private tattoo overlap table (>= 2000), got {count}"
            );
        } else {
            assert_eq!(count, 1, "public source build must use 4-line stub (kTattoos == 1)");
        }
    }

    #[test]
    fn salon_looks_table_matches_build_mode() {
        let count = salon_looks_count();
        let has_private = std::env::var_os("LEONIDA_SALONLOOKS_INC")
            .is_some_and(|v| !v.is_empty());
        if has_private {
            assert!(
                count >= 1000,
                "expected full private salon looks table (>= 1000), got {count}"
            );
        } else {
            assert_eq!(count, 1, "public source build must use 2-line stub (kSalonLooks len == 1)");
        }
    }

    #[test]
    fn story_queue_handles_six_concurrent_helpers() {
        // Clear any leftover state and enqueue 6 concurrent StoryJobs (matching room::kHelpers).
        if let Ok(mut q) = STORY_QUEUE.lock() {
            q.clear();
        }
        let mut handles = Vec::new();
        for i in 0..6u64 {
            let job = Arc::new(Mutex::new(StoryJob {
                hash: 0xB5D9_3148_0F97_5EE7,
                args: [i + 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0],
                argc: 11,
                pin_rva: 0,
                holder: [0; 4],
                task: 0,
                ok: false,
                done: false,
            }));
            STORY_QUEUE.lock().unwrap().push_back(Arc::clone(&job));
            handles.push(job);
        }
        STORY_JOB_PENDING.store(true, Ordering::Release);

        // Simulate story000 draining all 6 jobs on a single tick.
        let drained: Vec<_> = STORY_QUEUE.lock().unwrap().drain(..).collect();
        STORY_JOB_PENDING.store(false, Ordering::Release);
        assert_eq!(drained.len(), 6);
        for (idx, job_arc) in drained.into_iter().enumerate() {
            let mut job = job_arc.lock().unwrap();
            job.task = 0x10_0000 + (idx as u64) * 0x40;
            job.holder[0] = (idx as u64) + 100;
            job.ok = true;
            job.done = true;
        }
        for (idx, job_arc) in handles.iter().enumerate() {
            let job = job_arc.lock().unwrap();
            assert!(job.done && job.ok);
            assert_eq!(job.task, 0x10_0000 + (idx as u64) * 0x40);
            assert_eq!(job.holder[0], (idx as u64) + 100);
        }
    }

    #[test]
    fn script_wait_preserves_fiber_identity_and_overlay_commits_across_interleaved_fibers() {
        use std::cell::RefCell;
        use std::sync::atomic::AtomicUsize;

        static RUNTIME_TEST_LOCK: Mutex<()> = Mutex::new(());
        let _guard = RUNTIME_TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());

        unsafe extern "C" {
            fn lo_register_group_fiber(entry: extern "C" fn(), group: i32);
            fn lo_current_fiber() -> *mut std::ffi::c_void;
            fn lo_is_studio_main_fiber() -> bool;
            fn lo_story_invoke_and_pin(
                hash: u64,
                args: *const u64,
                argc: usize,
                pin_rva: u64,
                out_holder: *mut u64,
                out_task: *mut u64,
            ) -> bool;
            fn scriptWait(ms: u32);
            fn uiFrame();
        }

        static COMMITS: AtomicUsize = AtomicUsize::new(0);
        static TITLE_STACK_NULL_CHECKS: AtomicUsize = AtomicUsize::new(0);
        static MAIN_FIBER_ID: AtomicUsize = AtomicUsize::new(0);
        static HELPER1_RUNS: AtomicUsize = AtomicUsize::new(0);
        static HELPER2_RUNS: AtomicUsize = AtomicUsize::new(0);

        thread_local! {
            static SPAWNED: RefCell<Vec<(LoFiberEntryFn, usize)>> = const { RefCell::new(Vec::new()) };
            static IN_WAIT: RefCell<bool> = const { RefCell::new(false) };
        }

        extern "C" fn test_spawn(entry: LoFiberEntryFn, user: usize) -> u64 {
            SPAWNED.with(|s| {
                let mut v = s.borrow_mut();
                v.push((entry, user));
                v.len() as u64
            })
        }
        extern "C" fn test_cancel(_: u64) -> bool { true }
        extern "C" fn test_wait(_ms: f64) -> bool {
            // Must appear as title stack (null fiber, not studio main) while yielded.
            assert!(unsafe { lo_current_fiber() }.is_null());
            assert!(!unsafe { lo_is_studio_main_fiber() });
            TITLE_STACK_NULL_CHECKS.fetch_add(1, Ordering::Relaxed);

            // Simulate sibling fibers running on the same OS thread during the yield.
            let nested = IN_WAIT.with(|w| {
                let was = *w.borrow();
                *w.borrow_mut() = true;
                was
            });
            if !nested {
                let siblings: Vec<(LoFiberEntryFn, usize)> = SPAWNED.with(|s| {
                    let v = s.borrow();
                    if v.len() > 1 { v[1..].to_vec() } else { Vec::new() }
                });
                for (entry, user) in siblings {
                    unsafe { entry(user) };
                    assert!(unsafe { lo_current_fiber() }.is_null());
                    assert!(!unsafe { lo_is_studio_main_fiber() });
                }
                IN_WAIT.with(|w| *w.borrow_mut() = false);
            }
            true
        }
        extern "C" fn test_commit() {
            COMMITS.fetch_add(1, Ordering::Relaxed);
        }

        extern "C" fn fiber_studio_main() {
            let initial = unsafe { lo_current_fiber() } as usize;
            assert_ne!(initial, 0);
            assert!(unsafe { lo_is_studio_main_fiber() });
            MAIN_FIBER_ID.store(initial, Ordering::Relaxed);
            // A different OS thread must see null/false even while this fiber is active.
            let other = std::thread::spawn(|| {
                (
                    unsafe { lo_current_fiber() }.is_null(),
                    unsafe { lo_is_studio_main_fiber() },
                )
            })
            .join()
            .unwrap();
            assert_eq!(other, (true, false));
            for _ in 0..10 {
                assert_eq!(unsafe { lo_current_fiber() } as usize, initial);
                assert!(unsafe { lo_is_studio_main_fiber() });
                unsafe { uiFrame() };
                unsafe { scriptWait(0) };
            }
            assert_eq!(unsafe { lo_current_fiber() } as usize, initial);
            assert!(unsafe { lo_is_studio_main_fiber() });
        }

        extern "C" fn fiber_helper_1() {
            let id = unsafe { lo_current_fiber() } as usize;
            assert_ne!(id, 0);
            assert_ne!(id, MAIN_FIBER_ID.load(Ordering::Relaxed));
            assert!(!unsafe { lo_is_studio_main_fiber() });
            unsafe { uiFrame() }; // must NOT commit overlay
            unsafe { scriptWait(0) };
            assert_eq!(unsafe { lo_current_fiber() } as usize, id);
            assert!(!unsafe { lo_is_studio_main_fiber() });
            HELPER1_RUNS.fetch_add(1, Ordering::Relaxed);
        }

        extern "C" fn fiber_helper_2() {
            let id = unsafe { lo_current_fiber() } as usize;
            assert_ne!(id, 0);
            assert_ne!(id, MAIN_FIBER_ID.load(Ordering::Relaxed));
            assert!(!unsafe { lo_is_studio_main_fiber() });
            unsafe { uiFrame() }; // must NOT commit overlay
            HELPER2_RUNS.fetch_add(1, Ordering::Relaxed);
        }

        let empty = CString::new("").unwrap();
        let cb = LoHostCallbacks {
            title_base: 0,
            title_image_size: 0,
            title_timestamp: 0,
            mod_dir: empty.as_ptr(),
            data_dir: empty.as_ptr(),
            built_dir: empty.as_ptr(),
            places_path: empty.as_ptr(),
            state_path: empty.as_ptr(),
            edition: empty.as_ptr(),
            log: cb_log,
            native_exists: cb_native_exists,
            native_invoke: cb_native_invoke,
            mem_is_readable: cb_mem_is_readable,
            mem_read: cb_mem_read,
            mem_call_win64: cb_mem_call_win64,
            title_tls_block: cb_title_tls_block,
            original_bytes: cb_original_bytes,
            virtual_query: cb_virtual_query,
            alloc_near_stub: cb_alloc_near_stub,
            story_root: cb_story_root,
            story_invoke_and_pin: cb_story_invoke_and_pin,
            menu_open: cb_menu_open,
            is_key_down: cb_is_key_down,
            mouse_buttons: cb_mouse_buttons,
            is_window_focused: cb_is_window_focused,
            block_input: cb_block_input,
            block_key: cb_block_key,
            pad_state: cb_pad_state,
            pad_kind: cb_pad_kind,
            fiber_spawn: test_spawn,
            fiber_cancel: test_cancel,
            fiber_wait: test_wait,
            detour_install: cb_detour_install,
            detour_remove: cb_detour_remove,
            detour_set_enabled: cb_detour_set_enabled,
            stage_patch: cb_stage_patch,
            ui_frame_commit: test_commit,
            ui_get_size: cb_ui_get_size,
            ui_measure_text: cb_ui_measure_text,
            ui_create_texture: cb_ui_create_texture,
            ui_free_texture: cb_ui_free_texture,
            ui_draw_rect: cb_ui_draw_rect,
            ui_draw_outline: cb_ui_draw_outline,
            ui_draw_gradient: cb_ui_draw_gradient,
            ui_draw_circle: cb_ui_draw_circle,
            ui_draw_line: cb_ui_draw_line,
            ui_draw_text: cb_ui_draw_text,
            ui_draw_image: cb_ui_draw_image,
            ui_push_clip: cb_ui_push_clip,
            ui_pop_clip: cb_ui_pop_clip,
        };
        assert!(unsafe { lo_runtime_init(&cb) });
        unsafe {
            lo_register_group_fiber(fiber_studio_main, 2);
            lo_register_group_fiber(fiber_helper_1, 2);
            lo_register_group_fiber(fiber_helper_2, 2);
        }
        let (main_entry, main_user) = SPAWNED.with(|s| s.borrow()[0]);
        unsafe { main_entry(main_user) };

        assert!(unsafe { lo_current_fiber() }.is_null());
        assert!(!unsafe { lo_is_studio_main_fiber() });
        assert_eq!(COMMITS.load(Ordering::Relaxed), 10);
        assert_eq!(HELPER1_RUNS.load(Ordering::Relaxed), 10);
        assert_eq!(HELPER2_RUNS.load(Ordering::Relaxed), 10);
        assert!(TITLE_STACK_NULL_CHECKS.load(Ordering::Relaxed) >= 20);

        // Also verify yielding through lo_story_invoke_and_pin (used by job worker & room helpers)
        // clears fiber identity during the wait and restores it afterward even when a sibling runs.
        static STORY_YIELD_NULL_SEEN: AtomicUsize = AtomicUsize::new(0);
        static STORY_SIBLING_RAN: AtomicUsize = AtomicUsize::new(0);
        static STORY_WORKER_DONE: AtomicUsize = AtomicUsize::new(0);

        thread_local! {
            static STORY_SPAWNED: RefCell<Vec<(LoFiberEntryFn, usize)>> = const { RefCell::new(Vec::new()) };
        }
        extern "C" fn story_test_spawn(entry: LoFiberEntryFn, user: usize) -> u64 {
            STORY_SPAWNED.with(|s| {
                let mut v = s.borrow_mut();
                v.push((entry, user));
                v.len() as u64
            })
        }
        extern "C" fn story_test_wait(_ms: f64) -> bool {
            assert!(unsafe { lo_current_fiber() }.is_null());
            assert!(!unsafe { lo_is_studio_main_fiber() });
            true
        }
        extern "C" fn story_test_invoke_and_pin(
            _hash: u64,
            _args: *const u64,
            _argc: usize,
            _pin_rva: u64,
            out_holder: *mut u64,
            out_task: *mut u64,
        ) -> bool {
            // While waiting on story000, fiber identity must be cleared.
            assert!(unsafe { lo_current_fiber() }.is_null());
            assert!(!unsafe { lo_is_studio_main_fiber() });
            STORY_YIELD_NULL_SEEN.fetch_add(1, Ordering::Relaxed);
            // Run sibling fiber during the story wait (this clears g_active_* on exit).
            let sibling = STORY_SPAWNED.with(|s| s.borrow().get(1).copied());
            if let Some((entry, user)) = sibling {
                unsafe { entry(user) };
                assert!(unsafe { lo_current_fiber() }.is_null());
            }
            if !out_holder.is_null() {
                unsafe { std::ptr::write_bytes(out_holder, 0, 4) };
            }
            if !out_task.is_null() {
                unsafe { *out_task = 0xCAFE };
            }
            true
        }
        extern "C" fn story_worker_fiber() {
            let before = unsafe { lo_current_fiber() } as usize;
            assert_ne!(before, 0);
            let mut holder = [0u64; 4];
            let mut task = 0u64;
            let ok = unsafe {
                lo_story_invoke_and_pin(
                    0x1234,
                    std::ptr::null(),
                    0,
                    0,
                    holder.as_mut_ptr(),
                    &raw mut task,
                )
            };
            assert!(ok);
            assert_eq!(task, 0xCAFE);
            // Must still hold its original fiber ID after returning from story yield.
            assert_eq!(unsafe { lo_current_fiber() } as usize, before);
            // And a subsequent scriptWait must also keep preserving it.
            unsafe { scriptWait(0) };
            assert_eq!(unsafe { lo_current_fiber() } as usize, before);
            STORY_WORKER_DONE.fetch_add(1, Ordering::Relaxed);
        }
        extern "C" fn story_sibling_fiber() {
            assert!(!unsafe { lo_current_fiber() }.is_null());
            STORY_SIBLING_RAN.fetch_add(1, Ordering::Relaxed);
        }

        let story_cb = LoHostCallbacks {
            fiber_spawn: story_test_spawn,
            fiber_wait: story_test_wait,
            story_invoke_and_pin: story_test_invoke_and_pin,
            ..cb
        };
        assert!(unsafe { lo_runtime_init(&story_cb) });
        unsafe {
            lo_register_group_fiber(story_worker_fiber, 2);
            lo_register_group_fiber(story_sibling_fiber, 2);
        }
        let (w_entry, w_user) = STORY_SPAWNED.with(|s| s.borrow()[0]);
        unsafe { w_entry(w_user) };
        assert!(unsafe { lo_current_fiber() }.is_null());
        assert_eq!(STORY_YIELD_NULL_SEEN.load(Ordering::Relaxed), 1);
        assert_eq!(STORY_SIBLING_RAN.load(Ordering::Relaxed), 1);
        assert_eq!(STORY_WORKER_DONE.load(Ordering::Relaxed), 1);
    }

    #[test]
    fn pause_item_name_matches_stock_and_vise_renamed_clones() {
        unsafe extern "C" {
            fn lo_pause_item_name_matches(bytes: *const u8, len: usize) -> bool;
        }
        let check = |s: &[u8]| unsafe { lo_pause_item_name_matches(s.as_ptr(), s.len()) };
        assert!(check(b"PREFAB_List_Item_Settings"));
        assert!(check(b"PREFAB_List_Item_Custom"));
        assert!(check(b"00000001ist_Item_Settings"));
        assert!(check(b"DEADBEEFist_Item_Map"));
        assert!(check(b"deadbeefist_Item_Help"));
        assert!(!check(b"StackPanel"));
        assert!(!check(b"0000000Gist_Item_Settings"));
        assert!(!check(b"00000001ist_Item"));
        assert!(!check(b"PREFAB_List_Item"));
        assert!(!check(b""));
    }
}
