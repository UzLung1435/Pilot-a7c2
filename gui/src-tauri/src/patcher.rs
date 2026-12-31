use chrono::Local;
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::fs;
use std::io::{BufRead, BufReader};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::thread;
use tauri::{AppHandle, Emitter};

#[cfg(target_os = "windows")]
use std::os::windows::process::CommandExt;

#[cfg(target_os = "windows")]
const CREATE_NO_WINDOW: u32 = 0x08000000;

static PATCH_RUNNING: AtomicBool = AtomicBool::new(false);

struct RunningGuard;

impl RunningGuard {
    fn acquire() -> Result<Self, String> {
        if PATCH_RUNNING
            .compare_exchange(false, true, Ordering::SeqCst, Ordering::SeqCst)
            .is_err()
        {
            return Err("已有补丁任务正在执行，请等待当前任务完成".to_string());
        }
        Ok(Self)
    }
}

impl Drop for RunningGuard {
    fn drop(&mut self) {
        PATCH_RUNNING.store(false, Ordering::SeqCst);
    }
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct PilotModelProfile {
    pub id: String,
    pub camera: String,
    pub firmware: String,
    pub dso_soname: String,
    pub dso_path: String,
    pub module_model_symbol: String,
    pub has_patch_map: bool,
    pub has_pilot_dso: bool,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ApPatchInfo {
    pub ready: bool,
    pub model: String,
    pub firmware: String,
    pub dso_soname: String,
    pub dso_path: String,
    pub baseline_sha256_short: String,
    pub patched_sha256_short: String,
    pub writer_size: u64,
    pub pilot_size: u64,
    pub active_plan_dir: String,
    pub missing_files: Vec<String>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct UipcPatchInfo {
    pub ready: bool,
    pub patch_id: String,
    pub base_sha256_short: String,
    pub patched_sha256_short: String,
    pub writer_size: u64,
    pub windows_desc: String,
    pub missing_files: Vec<String>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct PatchOverview {
    pub workspace_root: String,
    pub vendor_root: String,
    pub python_bin: String,
    pub python_ok: bool,
    pub active_model_id: String,
    pub models: Vec<PilotModelProfile>,
    pub ap: ApPatchInfo,
    pub uipc: UipcPatchInfo,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct PatchLogEvent {
    pub target: String,
    pub stream: String,
    pub line: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct PatchRunResult {
    pub target: String,
    pub action: String,
    pub ok: bool,
    pub exit_code: i32,
    pub detected_state: String,
    pub can_write: bool,
    pub summary: String,
    pub output: String,
}

fn has_pilot_root_markers(dir: &Path) -> bool {
    dir.join("tools").join("pilot.py").is_file() && dir.join("models.json").is_file()
}

fn default_a6700_profile(vendor: Option<&Path>) -> PilotModelProfile {
    PilotModelProfile {
        id: "a6700".to_string(),
        camera: "Sony ILCE-6700".to_string(),
        firmware: "2.00".to_string(),
        dso_soname: "pilot.so".to_string(),
        dso_path: "/usr/lib/pilot.so".to_string(),
        module_model_symbol: "pilot_module_model_a6700".to_string(),
        has_patch_map: vendor
            .map(|v| v.join("targets/a6700/patch.json").is_file())
            .unwrap_or(false),
        has_pilot_dso: vendor
            .map(|v| v.join("build/pilot.so").is_file())
            .unwrap_or(false),
    }
}

fn load_model_profiles(vendor: &Path) -> (String, Vec<PilotModelProfile>) {
    let mut default_id = "a6700".to_string();
    let mut profiles = Vec::new();
    if let Ok(raw) = fs::read_to_string(vendor.join("models.json")) {
        let trimmed = raw.trim_start_matches('\u{feff}');
        if let Ok(doc) = serde_json::from_str::<serde_json::Value>(trimmed) {
            if let Some(def) = doc.get("default").and_then(|x| x.as_str()) {
                default_id = def.to_string();
            }
            if let Some(map) = doc.get("models").and_then(|x| x.as_object()) {
                for (id, entry) in map {
                    let camera = entry
                        .get("camera")
                        .and_then(|x| x.as_str())
                        .unwrap_or(id)
                        .to_string();
                    let firmware = entry
                        .get("firmware")
                        .and_then(|x| x.as_str())
                        .unwrap_or("-")
                        .to_string();
                    let dso_soname = entry
                        .get("dso_soname")
                        .and_then(|x| x.as_str())
                        .unwrap_or("pilot.so")
                        .to_string();
                    let dso_path = entry
                        .get("dso_path")
                        .and_then(|x| x.as_str())
                        .unwrap_or("/usr/lib/pilot.so")
                        .to_string();
                    let module_model_symbol = entry
                        .get("module_model_symbol")
                        .and_then(|x| x.as_str())
                        .unwrap_or("")
                        .to_string();
                    let has_patch_map = vendor.join("targets").join(id).join("patch.json").is_file();
                    let has_pilot_dso = vendor.join("build").join(&dso_soname).is_file();
                    profiles.push(PilotModelProfile {
                        id: id.clone(),
                        camera,
                        firmware,
                        dso_soname,
                        dso_path,
                        module_model_symbol,
                        has_patch_map,
                        has_pilot_dso,
                    });
                }
            }
        }
    }
    if profiles.is_empty() {
        profiles.push(default_a6700_profile(Some(vendor)));
    } else {
        profiles.sort_by(|a, b| {
            let a_def = a.id == default_id;
            let b_def = b.id == default_id;
            b_def.cmp(&a_def).then_with(|| a.id.cmp(&b.id))
        });
    }
    (default_id, profiles)
}

fn resolve_active_profile(vendor: &Path, requested: Option<&str>) -> (PilotModelProfile, Vec<PilotModelProfile>) {
    let (default_id, profiles) = load_model_profiles(vendor);
    let wanted = requested
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .unwrap_or(default_id.as_str());
    let active = profiles
        .iter()
        .find(|p| p.id == wanted)
        .or_else(|| profiles.iter().find(|p| p.id == default_id))
        .or_else(|| profiles.first())
        .cloned()
        .unwrap_or_else(|| default_a6700_profile(Some(vendor)));
    (active, profiles)
}

/// Best-effort USB device name -> Pilot model_id matching against `models.json`.
pub fn infer_model_from_usb_name(usb_name: &str) -> Option<String> {
    let name_up = usb_name.to_uppercase();
    let (vendor, _) = find_pilot_roots()?;
    let (_, profiles) = load_model_profiles(&vendor);
    for p in &profiles {
        let cam_up = p.camera.to_uppercase();
        let short_up = cam_up.strip_prefix("SONY ").unwrap_or(&cam_up);
        if (!short_up.is_empty() && name_up.contains(short_up)) || name_up.contains(&cam_up) {
            return Some(p.id.clone());
        }
    }
    None
}

/// Returns (pilot_root, data_root)
/// - Portable mode:   (<exe_dir>/runtime/pilot, <exe_dir>/data)
/// - Standalone repo: (<repo_root>, <repo_root>/build)
/// - Workspace repo:  (<workspace>/_vendor/Himpq-Pilot, <workspace>/Pilot/build)
fn find_pilot_roots() -> Option<(PathBuf, PathBuf)> {
    let check_dir = |d: &Path| -> Option<(PathBuf, PathBuf)> {
        if has_pilot_root_markers(d) {
            return Some((d.to_path_buf(), d.join("build")));
        }
        let vendor = d.join("_vendor").join("Himpq-Pilot");
        if has_pilot_root_markers(&vendor) {
            return Some((vendor, d.join("Pilot").join("build")));
        }
        None
    };

    if let Ok(exe) = std::env::current_exe() {
        if let Some(exe_dir) = exe.parent() {
            let portable_pilot = exe_dir.join("runtime").join("pilot");
            if has_pilot_root_markers(&portable_pilot) {
                return Some((portable_pilot, exe_dir.join("data")));
            }
            if let Some(contents_dir) = exe_dir.parent() {
                let mac_pilot = contents_dir.join("Resources").join("runtime").join("pilot");
                if has_pilot_root_markers(&mac_pilot) {
                    let data_dir = dirs_fallback_data_dir(&contents_dir);
                    return Some((mac_pilot, data_dir));
                }
            }
        }
        let mut cur = exe.parent();
        for _ in 0..8 {
            if let Some(d) = cur {
                if let Some(found) = check_dir(d) {
                    return Some(found);
                }
                cur = d.parent();
            } else {
                break;
            }
        }
    }
    if let Ok(cwd) = std::env::current_dir() {
        let mut cur: Option<&Path> = Some(cwd.as_path());
        for _ in 0..6 {
            if let Some(d) = cur {
                if let Some(found) = check_dir(d) {
                    return Some(found);
                }
                cur = d.parent();
            } else {
                break;
            }
        }
    }
    None
}

fn dirs_fallback_data_dir(contents_dir: &Path) -> PathBuf {
    if let Ok(home) = std::env::var("HOME") {
        let dir = PathBuf::from(home)
            .join("Library")
            .join("Application Support")
            .join("Pilot Manager");
        if std::fs::create_dir_all(&dir).is_ok() {
            return dir;
        }
    }
    contents_dir.join("Resources").join("data")
}

fn find_python_bin() -> (String, bool) {
    if let Ok(exe) = std::env::current_exe() {
        if let Some(exe_dir) = exe.parent() {
            let bundled = exe_dir.join("runtime").join("python").join("python.exe");
            if bundled.is_file() {
                return (bundled.to_string_lossy().to_string(), true);
            }
            if let Some(contents_dir) = exe_dir.parent() {
                let mac_bundled = contents_dir
                    .join("Resources")
                    .join("runtime")
                    .join("python")
                    .join("bin")
                    .join("python3");
                if mac_bundled.is_file() {
                    return (mac_bundled.to_string_lossy().to_string(), true);
                }
            }
        }
    }
    let candidates = ["python", "python3"];
    for cand in candidates {
        let mut cmd = Command::new(cand);
        cmd.arg("--version")
            .stdout(Stdio::null())
            .stderr(Stdio::null());
        #[cfg(target_os = "windows")]
        cmd.creation_flags(CREATE_NO_WINDOW);
        if let Ok(status) = cmd.status() {
            if status.success() {
                return (cand.to_string(), true);
            }
        }
    }
    ("python".to_string(), false)
}

fn short_hex(s: &str) -> String {
    if s.len() > 16 {
        s[..16].to_string()
    } else {
        s.to_string()
    }
}

fn ap_plans_root(data_root: &Path, model_id: &str) -> PathBuf {
    data_root.join("gui-ap-plans").join(model_id)
}

fn state_dir_path(data_root: &Path) -> PathBuf {
    data_root.join("gui-device-state")
}

fn scan_plans_in_dir(root: &Path, dso_soname: &str) -> Option<PathBuf> {
    let entries = fs::read_dir(root).ok()?;
    let mut dirs: Vec<PathBuf> = entries
        .filter_map(|e| e.ok().map(|x| x.path()))
        .filter(|p| {
            p.is_dir()
                && p.join("patch.json").is_file()
                && p.join("pilot_ap_flash.so").is_file()
                && p.join(dso_soname).is_file()
        })
        .collect();
    dirs.sort();
    dirs.pop()
}

fn find_latest_ap_plan(data_root: &Path, model_id: &str, dso_soname: &str) -> Option<PathBuf> {
    if let Some(p) = scan_plans_in_dir(&ap_plans_root(data_root, model_id), dso_soname) {
        return Some(p);
    }
    if model_id == "a6700" {
        return scan_plans_in_dir(&data_root.join("gui-ap-plans"), dso_soname);
    }
    None
}

pub fn get_patch_overview(model_id: Option<String>) -> PatchOverview {
    let (python_bin, python_ok) = find_python_bin();
    let (vendor, data_root) = match find_pilot_roots() {
        Some(r) => r,
        None => {
            let fallback = default_a6700_profile(None);
            return PatchOverview {
                workspace_root: String::new(),
                vendor_root: String::new(),
                python_bin,
                python_ok,
                active_model_id: fallback.id.clone(),
                models: vec![fallback.clone()],
                ap: ApPatchInfo {
                    ready: false,
                    model: "未知".to_string(),
                    firmware: "-".to_string(),
                    dso_soname: fallback.dso_soname,
                    dso_path: fallback.dso_path,
                    baseline_sha256_short: String::new(),
                    patched_sha256_short: String::new(),
                    writer_size: 0,
                    pilot_size: 0,
                    active_plan_dir: String::new(),
                    missing_files: vec!["runtime/pilot/tools/pilot.py".to_string()],
                },
                uipc: UipcPatchInfo {
                    ready: false,
                    patch_id: "a6700-cp-uipc-v4".to_string(),
                    base_sha256_short: String::new(),
                    patched_sha256_short: String::new(),
                    writer_size: 0,
                    windows_desc: String::new(),
                    missing_files: vec!["runtime/pilot/patch/pilot_cp_flash.so".to_string()],
                },
            };
        }
    };

    let (profile, models) = resolve_active_profile(&vendor, model_id.as_deref());
    let patch_map_rel = format!("targets/{}/patch.json", profile.id);
    let patch_map_path = vendor.join("targets").join(&profile.id).join("patch.json");
    let pilot_dso_rel = format!("build/{}", profile.dso_soname);
    let pilot_dso_path = vendor.join("build").join(&profile.dso_soname);

    let ap_required = [
        ("tools/pilot.py".to_string(), vendor.join("tools/pilot.py")),
        (patch_map_rel.clone(), patch_map_path.clone()),
        ("patch/pilot_ap_flash.so".to_string(), vendor.join("patch/pilot_ap_flash.so")),
        (pilot_dso_rel, pilot_dso_path.clone()),
        ("patch/cpload_run.py".to_string(), vendor.join("patch/cpload_run.py")),
    ];
    let mut ap_missing = Vec::new();
    for (label, path) in &ap_required {
        if !path.is_file() {
            ap_missing.push(label.clone());
        }
    }

    let uipc_required = [
        ("tools/pilot.py".to_string(), vendor.join("tools/pilot.py")),
        (patch_map_rel, patch_map_path.clone()),
        ("patch/pilot_cp_flash.so".to_string(), vendor.join("patch/pilot_cp_flash.so")),
        ("patch/cp_flash.py".to_string(), vendor.join("patch/cp_flash.py")),
        ("patch/cpload_run.py".to_string(), vendor.join("patch/cpload_run.py")),
    ];
    let mut uipc_missing = Vec::new();
    for (label, path) in &uipc_required {
        if !path.is_file() {
            uipc_missing.push(label.clone());
        }
    }

    let ap_writer_size = fs::metadata(vendor.join("patch/pilot_ap_flash.so"))
        .map(|m| m.len())
        .unwrap_or(0);
    let pilot_size = fs::metadata(&pilot_dso_path)
        .map(|m| m.len())
        .unwrap_or(0);
    let cp_writer_size = fs::metadata(vendor.join("patch/pilot_cp_flash.so"))
        .map(|m| m.len())
        .unwrap_or(0);

    let mut model = profile.camera.clone();
    let mut firmware = profile.firmware.clone();
    let mut ap_base_short = String::new();
    let mut ap_patched_short = String::new();
    let mut cp_id = format!("{}-cp-uipc-v4", profile.id);
    let mut cp_base_short = String::new();
    let mut cp_patched_short = String::new();
    let mut windows_desc = String::new();

    if let Ok(raw) = fs::read_to_string(&patch_map_path) {
        let trimmed = raw.trim_start_matches('\u{feff}');
        if let Ok(v) = serde_json::from_str::<serde_json::Value>(trimmed) {
            if let Some(t) = v.get("target") {
                if let Some(s) = t.get("model").and_then(|x| x.as_str()) {
                    model = s.to_string();
                }
                if let Some(s) = t.get("firmware").and_then(|x| x.as_str()) {
                    firmware = s.to_string();
                }
                if let Some(s) = t.get("binary_sha256").and_then(|x| x.as_str()) {
                    ap_base_short = short_hex(s);
                }
                if let Some(s) = t.get("patched_binary_sha256").and_then(|x| x.as_str()) {
                    ap_patched_short = short_hex(s);
                }
            }
            if let Some(cp_patch) = v.get("cp").and_then(|c| c.get("patch")) {
                if let Some(s) = cp_patch.get("id").and_then(|x| x.as_str()) {
                    cp_id = s.to_string();
                }
                if let Some(ct) = cp_patch.get("target") {
                    if let Some(s) = ct.get("sha256").and_then(|x| x.as_str()) {
                        cp_base_short = short_hex(s);
                    }
                    if let Some(s) = ct.get("patched_sha256").and_then(|x| x.as_str()) {
                        cp_patched_short = short_hex(s);
                    }
                }
                if let Some(arr) = cp_patch.get("patches").and_then(|x| x.as_array()) {
                    if arr.len() == 2 {
                        let w0 = arr[0]
                            .get("before")
                            .and_then(|x| x.as_str())
                            .map(|s| s.len() / 2)
                            .unwrap_or(4);
                        let w1 = arr[1]
                            .get("before")
                            .and_then(|x| x.as_str())
                            .map(|s| s.len() / 2)
                            .unwrap_or(568);
                        windows_desc = format!("2 个窗口 (Hook {}B + Handler {}B)", w0, w1);
                    }
                }
            }
        }
    }

    let active_plan_dir = find_latest_ap_plan(&data_root, &profile.id, &profile.dso_soname)
        .map(|p| p.to_string_lossy().to_string())
        .unwrap_or_default();

    PatchOverview {
        workspace_root: data_root.to_string_lossy().to_string(),
        vendor_root: vendor.to_string_lossy().to_string(),
        python_bin,
        python_ok,
        active_model_id: profile.id.clone(),
        models,
        ap: ApPatchInfo {
            ready: python_ok && ap_missing.is_empty(),
            model,
            firmware,
            dso_soname: profile.dso_soname,
            dso_path: profile.dso_path,
            baseline_sha256_short: ap_base_short,
            patched_sha256_short: ap_patched_short,
            writer_size: ap_writer_size,
            pilot_size,
            active_plan_dir,
            missing_files: ap_missing,
        },
        uipc: UipcPatchInfo {
            ready: python_ok && uipc_missing.is_empty(),
            patch_id: cp_id,
            base_sha256_short: cp_base_short,
            patched_sha256_short: cp_patched_short,
            writer_size: cp_writer_size,
            windows_desc,
            missing_files: uipc_missing,
        },
    }
}

#[cfg(target_os = "macos")]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum CameraUsb {
    Storage(u64),
    Msc,
    Service,
    Other,
    Absent,
}

#[cfg(target_os = "macos")]
impl CameraUsb {
    fn probe(helper: &Path) -> Result<Self, String> {
        let probe = Command::new(helper).arg("--probe").output()
            .map_err(|e| format!("USB 检查失败 {e}"))?;
        if !probe.status.success() {
            return Err(format!("USB 检查失败 {} {}", probe.status, String::from_utf8_lossy(&probe.stderr)));
        }
        match String::from_utf8_lossy(&probe.stdout).trim() {
            "msc" => Ok(Self::Msc),
            "service" => Ok(Self::Service),
            "other" => Ok(Self::Other),
            "absent" => Ok(Self::Absent),
            id => id.parse().map(Self::Storage).map_err(|_| "USB 设备标识无效".into()),
        }
    }

    fn message(self) -> &'static str {
        match self {
            Self::Storage(_) | Self::Msc => "已检测到 α6700 大容量存储模式 (0E76)",
            Self::Service => "仍检测到服务接口 (0336)，无法确认相机已退出服务模式",
            Self::Other => "检测到 Sony 设备，但没有可用的相机接口。请在相机上选择大容量存储 (MSC)",
            Self::Absent => "未检测到相机，请检查 USB 连接并选择大容量存储 (MSC)",
        }
    }
}

#[cfg(target_os = "macos")]
fn wait_camera_usb(after: bool, mut probe: impl FnMut() -> Result<CameraUsb, String>) -> Result<CameraUsb, String> {
    use CameraUsb::*;
    let mut last = probe()?;
    for _ in 0..12 {
        #[cfg(not(test))]
        thread::sleep(std::time::Duration::from_millis(250));
        let next = probe()?;
        // Wait through the brief disconnect when the camera changes USB identity.
        let ready = matches!(next, Storage(_) | Msc) || (!after && next == Service) || (after && next == Other);
        if ready && next == last {
            return Ok(next);
        }
        last = next;
    }
    if after {
        Ok(last)
    } else {
        Err(format!("USB 尚未就绪。{}", last.message()))
    }
}

#[cfg(target_os = "macos")]
fn prepare_camera_usb(helper: &Path) -> Result<(), String> {
    let CameraUsb::Storage(registry_id) = wait_camera_usb(false, || CameraUsb::probe(helper))? else {
        return Ok(());
    };
    let script = r#"on run argv
        set cmd to quoted form of (item 1 of argv) & " " & quoted form of (item 2 of argv)
        do shell script cmd with administrator privileges with prompt "Pilot Manager 需要安全卸载 α6700 已挂载的存储卷并临时接管 USB。完成后重新插线可恢复存储模式。"
    end run"#;
    let result = Command::new("/usr/bin/osascript")
        .args(["-e", script]).arg(helper).arg(registry_id.to_string())
        .output().map_err(|e| format!("USB 授权失败 {e}"))?;
    if !result.status.success() {
        return Err(format!("USB 接管未完成，请检查存储卷是否正在使用。{}",
                           String::from_utf8_lossy(&result.stderr)));
    }
    Ok(())
}

fn spawn_and_stream(
    app: &AppHandle,
    target: &str,
    action: &str,
    script: &Path,
    args: &[String],
    cwd: &Path,
    _model: &str,
) -> Result<(i32, String), String> {
    let (python_bin, python_ok) = find_python_bin();
    if !python_ok {
        return Err("未找到可用的 Python 3 解释器".to_string());
    }
    if !script.is_file() {
        return Err(format!("脚本不存在: {}", script.display()));
    }

    #[cfg(target_os = "macos")]
    let helper = cwd.with_file_name("pilot-usb");
    #[cfg(target_os = "macos")]
    let monitor_usb = _model == "a6700" && cwd.ends_with("Resources/runtime/pilot");
    #[cfg(target_os = "macos")]
    if monitor_usb {
        prepare_camera_usb(&helper)?;
    }

    let cmd_preview = format!(
        "> python -u {} {}",
        script.file_name().unwrap_or_default().to_string_lossy(),
        args.join(" ")
    );
    let _ = app.emit(
        "patch-log",
        PatchLogEvent {
            target: target.to_string(),
            stream: "info".to_string(),
            line: cmd_preview.clone(),
        },
    );

    let mut cmd = Command::new(&python_bin);
    cmd.arg("-u")
        .arg(script)
        .args(args)
        .current_dir(cwd)
        .env("PYTHONNOUSERSITE", "1")
        .env("PYTHONIOENCODING", "utf-8")
        .env("PYTHONUNBUFFERED", "1")
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());

    #[cfg(target_os = "macos")]
    if let Some(py_bin_dir) = Path::new(&python_bin).parent() {
        if let Some(py_root) = py_bin_dir.parent() {
            let lib_dir = py_root.join("lib");
            if lib_dir.is_dir() {
                cmd.env("DYLD_LIBRARY_PATH", lib_dir);
            }
        }
    }

    #[cfg(target_os = "windows")]
    cmd.creation_flags(CREATE_NO_WINDOW);

    let mut child = cmd
        .spawn()
        .map_err(|e| format!("启动 {} 失败 ({}): {}", action, python_bin, e))?;

    let stdout = child.stdout.take();
    let stderr = child.stderr.take();

    let app_out = app.clone();
    let target_out = target.to_string();
    let t_out = thread::spawn(move || {
        let mut collected = String::new();
        if let Some(out) = stdout {
            let reader = BufReader::new(out);
            for line in reader.lines().map_while(Result::ok) {
                let _ = app_out.emit(
                    "patch-log",
                    PatchLogEvent {
                        target: target_out.clone(),
                        stream: "stdout".to_string(),
                        line: line.clone(),
                    },
                );
                collected.push_str(&line);
                collected.push('\n');
            }
        }
        collected
    });

    let app_err = app.clone();
    let target_err = target.to_string();
    let t_err = thread::spawn(move || {
        let mut collected = String::new();
        if let Some(err) = stderr {
            let reader = BufReader::new(err);
            for line in reader.lines().map_while(Result::ok) {
                let _ = app_err.emit(
                    "patch-log",
                    PatchLogEvent {
                        target: target_err.clone(),
                        stream: "stderr".to_string(),
                        line: line.clone(),
                    },
                );
                collected.push_str(&line);
                collected.push('\n');
            }
        }
        collected
    });

    let status = child
        .wait()
        .map_err(|e| format!("等待脚本退出失败: {}", e))?;
    let out_str = t_out.join().unwrap_or_default();
    let err_str = t_err.join().unwrap_or_default();

    let mut full = String::new();
    full.push_str(&cmd_preview);
    full.push('\n');
    full.push_str(&out_str);
    if !err_str.is_empty() {
        if !full.ends_with('\n') {
            full.push('\n');
        }
        full.push_str(&err_str);
    }

    let code = status.code().unwrap_or(-1);
    let _ = app.emit(
        "patch-log",
        PatchLogEvent {
            target: target.to_string(),
            stream: if code == 0 { "info" } else { "stderr" }.to_string(),
            line: format!("[退出码: {}]", code),
        },
    );

    #[cfg(target_os = "macos")]
    if monitor_usb {
        let message = wait_camera_usb(true, || CameraUsb::probe(&helper))
            .map(|state| state.message().to_owned())
            .unwrap_or_else(|e| format!("无法确认操作后的 USB 状态。{e}"));
        let _ = app.emit("patch-log", PatchLogEvent {
            target: target.to_string(),
            stream: "usb-state".to_string(),
            line: format!("[USB] {message}"),
        });
    }
    Ok((code, full))
}

fn parse_common_flash_error(code: i32, out: &str) -> Option<(String, bool, String)> {
    if out.contains("Pilot flash staging files already exist")
        || out.contains("CP flash staging files already exist")
    {
        return Some((
            "staging_exists".to_string(),
            false,
            "检测到相机内有残留暂存文件，请点击「维护选项」→「清理暂存」后再试".to_string(),
        ));
    }
    if out.contains("--clean-foreign --yes")
        || out.contains("cp-clean-foreign --yes")
        || out.contains("contains an unrecognized file")
    {
        return Some((
            "foreign_staging".to_string(),
            false,
            "检测到无法识别来源的暂存文件，请核对日志中的大小与 SHA-256 后，在「维护选项」点击「备份并强制清理」（删除前会自动备份到本地）".to_string(),
        ));
    }
    if out.contains("/etc/ld.so.preload exists") {
        return Some((
            "preload_present".to_string(),
            false,
            "检测到相机存在 /etc/ld.so.preload（可能已安装其他工具），为防冲突已中止".to_string(),
        ));
    }
    if out.contains("timed out waiting for") {
        return Some((
            "timeout".to_string(),
            false,
            "等待相机响应超时，请检查相机状态或重新插拔 USB 后重试".to_string(),
        ));
    }
    if out.contains("visible Sony devices: 0") || out.contains("No Sony") {
        return Some((
            "no_device".to_string(),
            false,
            "未检测到可用的 Sony 相机，请检查 USB 连接、MSC 模式及 WinUSB 驱动".to_string(),
        ));
    }
    if code != 0 && out.contains("authentication") && !out.contains("round 2 authentication passed") {
        return Some((
            "auth_failed".to_string(),
            false,
            "相机 USB 服务认证失败，请重新插拔数据线或重启相机后再试".to_string(),
        ));
    }
    if out.contains("cannot read /usr/lib/appFw.so") || out.contains("cannot read /cp/cpapp-b.bin") {
        return Some((
            "read_failed".to_string(),
            false,
            "无法通过 Jiritsu 读取相机固件，请检查 USB 连接后重试".to_string(),
        ));
    }
    if out.contains("reason=remount_ro") || out.contains("remount_ro failed") {
        return Some((
            "remount_ro_busy".to_string(),
            false,
            "文件已写入，但 /usr 挂回只读被占用（旧 pilot.so 仍在运行）；请勿继续写入，拔电池重启后点「校验」确认".to_string(),
        ));
    }
    None
}

fn parse_ap_result(
    action: &str,
    code: i32,
    out: &str,
    profile: &PilotModelProfile,
) -> (String, bool, String) {
    if action == "prepare_ap" && code == 0 {
        if out.contains("already_installed") && out.contains("true")
            || out.contains("already installed")
        {
            return (
                "patched".to_string(),
                false,
                "只读预检完成：相机已安装 AP 补丁，无需重复写入".to_string(),
            );
        }
        return (
            "prepared".to_string(),
            true,
            "只读预检完成：已为本机生成匹配方案，可执行写入".to_string(),
        );
    }
    if out.contains("INSTALL OK") {
        return (
            "patched".to_string(),
            false,
            "AP 补丁写入成功，请拔电池彻底断电重启相机生效".to_string(),
        );
    }
    if out.contains("RESTORE OK") || out.contains("FULL UNINSTALL OK") {
        return (
            "baseline".to_string(),
            false,
            "AP 已恢复至基线，请拔电池彻底断电重启相机".to_string(),
        );
    }
    if out.contains("PILOT UPDATE OK") {
        return (
            "patched".to_string(),
            false,
            format!("{} 已更新，请拔电池彻底断电重启相机", profile.dso_path),
        );
    }
    if out.contains("install: appFw patch is already present") {
        return (
            "patched".to_string(),
            false,
            "相机已安装当前版本 AP 补丁，无需重复写入".to_string(),
        );
    }
    if out.contains("state: patched") {
        let missing_marker = format!("missing {}", profile.dso_path);
        if out.contains("persistent bootstrap: mismatch")
            || out.contains(&missing_marker)
            || out.contains("missing /usr/lib/pilot.so")
        {
            return (
                "patched_pilot_mismatch".to_string(),
                false,
                format!(
                    "AP 补丁已安装，但 {} 与本地不一致（可用维护项更新）",
                    profile.dso_path
                ),
            );
        }
        return (
            "patched".to_string(),
            false,
            format!("只读校验通过：已安装 AP 补丁且 {} 一致", profile.dso_soname),
        );
    }
    if out.contains("state: baseline") || out.contains("state: mixed") {
        return (
            "baseline".to_string(),
            true,
            "只读校验通过：当前可写入 AP 补丁".to_string(),
        );
    }
    if out.contains("state: unknown") {
        return (
            "unknown".to_string(),
            false,
            "校验结果：appFw.so 与当前配置不匹配，请先运行「1. 只读预检」".to_string(),
        );
    }
    if action == "writer_check" && code == 0 && out.contains("RESULT=OK") {
        return (
            "writer_ok".to_string(),
            false,
            "写入器只读自检通过".to_string(),
        );
    }
    if action == "clean" && code == 0 {
        let msg = if out.contains("removed ") {
            "已清理残留暂存文件"
        } else {
            "未发现残留暂存文件，无需清理"
        };
        return ("cleaned".to_string(), false, msg.to_string());
    }
    if action == "clean_foreign" && code == 0 {
        let msg = if !out.contains("removed ") {
            "未发现残留暂存文件，无需清理"
        } else if out.contains("backed up ") {
            "已备份并强制清理残留暂存文件（备份路径见日志）"
        } else {
            "已清理残留暂存文件"
        };
        return ("cleaned".to_string(), false, msg.to_string());
    }
    if code == 0 {
        return ("ok".to_string(), false, "操作完成".to_string());
    }
    if let Some(parsed) = parse_common_flash_error(code, out) {
        return parsed;
    }
    if out.contains("appFw size does not match") {
        return (
            "unknown".to_string(),
            false,
            format!(
                "相机 appFw.so 大小与目标固件（{} {}）不匹配，请勿写入",
                profile.camera, profile.firmware
            ),
        );
    }
    if out.contains("AP binary or patch windows do not match") {
        return (
            "unknown".to_string(),
            false,
            "appFw.so 与当前配置不匹配，请检查固件版本或先执行只读预检".to_string(),
        );
    }
    ("error".to_string(), false, format!("执行失败 (退出码 {})", code))
}

fn parse_uipc_result(
    action: &str,
    code: i32,
    out: &str,
    profile: &PilotModelProfile,
) -> (String, bool, String) {
    if out.contains("CP install VERIFIED OK") {
        return (
            "patched".to_string(),
            false,
            "UIPC v4 写入并回读验证通过，请拔电池至少 10 秒后冷启动".to_string(),
        );
    }
    if out.contains("CP restore VERIFIED OK") || out.contains("AUTO-REPAIR VERIFIED OK") {
        return (
            "baseline".to_string(),
            false,
            "UIPC v4 补丁已卸载，请拔电池冷启动".to_string(),
        );
    }
    if out.contains("CP state: baseline") {
        return (
            "baseline".to_string(),
            true,
            "CP 镜像为原厂基线，可执行写入".to_string(),
        );
    }
    if out.contains("CP state: mixed_safe") {
        return (
            "mixed_safe".to_string(),
            true,
            "CP 镜像处于安全中间态，可继续写入".to_string(),
        );
    }
    if out.contains("CP state: patched") {
        return (
            "patched".to_string(),
            false,
            "已安装 UIPC v4，无需重复写入".to_string(),
        );
    }
    if out.contains("CP state: mixed_danger_w0_only") || out.contains("CP state: corrupt_windows") {
        return (
            "danger".to_string(),
            false,
            "检测到异常写入状态，请勿断电并在维护选项中执行紧急修复".to_string(),
        );
    }
    if out.contains("CP state: unknown") || out.contains("Before restore: state=unknown") {
        return (
            "unknown".to_string(),
            false,
            "CP 镜像包含其他修改或版本不符，仅支持原厂 2.00 镜像安装/卸载 UIPC v4".to_string(),
        );
    }
    if action == "cp_writer_check" && code == 0 && out.contains("RESULT=OK") {
        return (
            "writer_ok".to_string(),
            false,
            "CP 写入器与文件系统自检通过".to_string(),
        );
    }
    if action == "cp_clean" && code == 0 {
        let msg = if out.contains("removed ") {
            "已清理 CP 暂存文件"
        } else {
            "未发现 CP 残留暂存文件，无需清理"
        };
        return ("cleaned".to_string(), false, msg.to_string());
    }
    if action == "cp_clean_foreign" && code == 0 {
        let msg = if !out.contains("removed ") {
            "未发现 CP 残留暂存文件，无需清理"
        } else if out.contains("backed up ") {
            "已备份并强制清理 CP 残留暂存文件（备份路径见日志）"
        } else {
            "已清理 CP 暂存文件"
        };
        return ("cleaned".to_string(), false, msg.to_string());
    }
    if code == 0 {
        return ("ok".to_string(), false, "操作完成".to_string());
    }
    if let Some(parsed) = parse_common_flash_error(code, out) {
        return parsed;
    }
    if out.contains("CP patch windows are corrupted") {
        return (
            "danger".to_string(),
            false,
            "检测到 CP 补丁窗口损坏，请在「维护选项」中执行紧急修复".to_string(),
        );
    }
    if out.contains("CP image is unrecognized") {
        return (
            "unknown".to_string(),
            false,
            format!(
                "CP 镜像与原厂 {} {} 不匹配，无法操作",
                profile.camera, profile.firmware
            ),
        );
    }
    ("error".to_string(), false, format!("执行失败 (退出码 {})", code))
}

pub fn run_ap_action(
    app: &AppHandle,
    action: &str,
    model_id: Option<String>,
) -> Result<PatchRunResult, String> {
    let _guard = RunningGuard::acquire()?;
    let (vendor, data_root) =
        find_pilot_roots().ok_or_else(|| "未定位到 Pilot 运行环境".to_string())?;
    let (profile, _) = resolve_active_profile(&vendor, model_id.as_deref());
    let cli = vendor.join("tools").join("pilot.py");
    let transport_root = vendor.join("patch");
    let state_dir = state_dir_path(&data_root);
    fs::create_dir_all(&state_dir).map_err(|e| format!("创建状态目录失败: {}", e))?;

    let default_map = vendor.join("targets").join(&profile.id).join("patch.json");
    let default_pilot = vendor.join("build").join(&profile.dso_soname);

    let mut args: Vec<String> = vec!["flash".to_string()];

    if action == "prepare_ap" {
        let plans = ap_plans_root(&data_root, &profile.id);
        fs::create_dir_all(&plans).map_err(|e| format!("创建方案目录失败: {}", e))?;
        let ts = Local::now().format("%Y%m%d_%H%M%S");
        let out_dir = plans.join(format!("plan-{}", ts));

        args.extend([
            "prepare-ap".to_string(),
            "--map".to_string(),
            default_map.to_string_lossy().to_string(),
            "--pilot".to_string(),
            default_pilot.to_string_lossy().to_string(),
            "--transport-root".to_string(),
            transport_root.to_string_lossy().to_string(),
            "--output-dir".to_string(),
            out_dir.to_string_lossy().to_string(),
        ]);
    } else {
        let (map_path, writer_path, pilot_path) =
            if let Some(plan) = find_latest_ap_plan(&data_root, &profile.id, &profile.dso_soname) {
                (
                    plan.join("patch.json"),
                    plan.join("pilot_ap_flash.so"),
                    plan.join(&profile.dso_soname),
                )
            } else {
                (
                    default_map,
                    vendor.join("patch/pilot_ap_flash.so"),
                    default_pilot,
                )
            };

        let (subcmd, need_yes) = match action {
            "check" => ("check", false),
            "writer_check" => ("writer-check", false),
            "install" => ("install", true),
            "restore" => ("restore", true),
            "update_pilot" => ("update-pilot", true),
            "full_uninstall" => ("full-uninstall", true),
            "clean" => ("clean", false),
            "clean_foreign" => ("clean-foreign", true),
            _ => return Err(format!("不支持的 AP 操作: {}", action)),
        };

        args.extend([
            subcmd.to_string(),
            "--map".to_string(),
            map_path.to_string_lossy().to_string(),
            "--writer".to_string(),
            writer_path.to_string_lossy().to_string(),
            "--pilot".to_string(),
            pilot_path.to_string_lossy().to_string(),
            "--transport-root".to_string(),
            transport_root.to_string_lossy().to_string(),
            "--state-dir".to_string(),
            state_dir.to_string_lossy().to_string(),
        ]);
        if need_yes {
            args.push("--yes".to_string());
        }
    }

    let (code, output) = spawn_and_stream(app, "ap_patch", action, &cli, &args, &vendor, &profile.id)?;
    if (action == "clean" || action == "clean_foreign") && code == 0 && !output.contains("removed ") {
        let _ = app.emit(
            "patch-log",
            PatchLogEvent {
                target: "ap_patch".to_string(),
                stream: "info".to_string(),
                line: "未发现残留暂存文件，状态干净".to_string(),
            },
        );
    }
    let (detected_state, can_write, summary) = parse_ap_result(action, code, &output, &profile);
    Ok(PatchRunResult {
        target: "ap_patch".to_string(),
        action: action.to_string(),
        ok: code == 0,
        exit_code: code,
        detected_state,
        can_write,
        summary,
        output,
    })
}

pub fn run_uipc_action(
    app: &AppHandle,
    action: &str,
    model_id: Option<String>,
) -> Result<PatchRunResult, String> {
    let _guard = RunningGuard::acquire()?;
    let (vendor, data_root) =
        find_pilot_roots().ok_or_else(|| "未定位到 Pilot 运行环境".to_string())?;
    let (profile, _) = resolve_active_profile(&vendor, model_id.as_deref());
    let cli = vendor.join("tools").join("pilot.py");
    let transport_root = vendor.join("patch");
    let state_dir = state_dir_path(&data_root);
    fs::create_dir_all(&state_dir).map_err(|e| format!("创建状态目录失败: {}", e))?;

    let (subcmd, need_yes) = match action {
        "cp_check" => ("cp-check", false),
        "cp_writer_check" => ("cp-writer-check", false),
        "cp_install" => ("cp-install", true),
        "cp_restore" => ("cp-restore", true),
        "cp_repair_restore" => ("cp-repair-restore", true),
        "cp_clean" => ("cp-clean", false),
        "cp_clean_foreign" => ("cp-clean-foreign", true),
        _ => return Err(format!("不支持的 UIPC 操作: {}", action)),
    };

    let map_path = vendor.join("targets").join(&profile.id).join("patch.json");
    let mut args = vec![
        "flash".to_string(),
        subcmd.to_string(),
        "--map".to_string(),
        map_path.to_string_lossy().to_string(),
        "--transport-root".to_string(),
        transport_root.to_string_lossy().to_string(),
        "--state-dir".to_string(),
        state_dir.to_string_lossy().to_string(),
    ];
    if need_yes {
        args.push("--yes".to_string());
    }

    let (code, output) = spawn_and_stream(app, "uipc", action, &cli, &args, &vendor, &profile.id)?;
    if (action == "cp_clean" || action == "cp_clean_foreign") && code == 0 && !output.contains("removed ") {
        let _ = app.emit(
            "patch-log",
            PatchLogEvent {
                target: "uipc".to_string(),
                stream: "info".to_string(),
                line: "未发现残留暂存文件，状态干净".to_string(),
            },
        );
    }
    let (detected_state, can_write, summary) = parse_uipc_result(action, code, &output, &profile);
    Ok(PatchRunResult {
        target: "uipc".to_string(),
        action: action.to_string(),
        ok: code == 0,
        exit_code: code,
        detected_state,
        can_write,
        summary,
        output,
    })
}

#[derive(Debug, Deserialize)]
struct PilotDsoManifest {
    #[serde(default)]
    version: String,
    #[serde(default)]
    release_tag: String,
    download_url: String,
    #[serde(default)]
    size_bytes: u64,
    sha256: String,
    #[serde(default)]
    notes: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct PilotDsoUpdateInfo {
    pub model_id: String,
    pub dso_soname: String,
    pub dso_path: String,
    pub has_update: bool,
    pub latest_version: String,
    pub release_tag: String,
    pub current_sha256: String,
    pub latest_sha256: String,
    pub size_bytes: u64,
    pub notes: String,
}

fn emit_ap_log(app: &AppHandle, stream: &str, line: &str) {
    let _ = app.emit(
        "patch-log",
        PatchLogEvent {
            target: "ap_patch".to_string(),
            stream: stream.to_string(),
            line: line.to_string(),
        },
    );
}

fn sha256_hex_bytes(data: &[u8]) -> String {
    let mut hasher = Sha256::new();
    hasher.update(data);
    format!("{:x}", hasher.finalize())
}

fn is_valid_aarch64_elf64(data: &[u8]) -> bool {
    data.len() >= 64
        && data.len() <= 1024 * 1024
        && &data[0..4] == b"\x7fELF"
        && data[4] == 2
        && data[5] == 1
        && data[18] == 0xb7
        && data[19] == 0x00
}

pub fn check_pilot_dso_update(model_id: Option<String>) -> Result<PilotDsoUpdateInfo, String> {
    let (vendor, _) =
        find_pilot_roots().ok_or_else(|| "未定位到 Pilot 运行环境".to_string())?;
    let (profile, _) = resolve_active_profile(&vendor, model_id.as_deref());
    let local_pilot = vendor.join("build").join(&profile.dso_soname);
    let manifest_url = format!(
        "https://raw.githubusercontent.com/Himpq/Pilot/main/targets/{}/pilot.json",
        profile.id
    );

    let out = run_curl(&[
        "-fsSL",
        "--connect-timeout",
        "8",
        "--max-time",
        "15",
        &manifest_url,
    ])?;
    if !out.status.success() {
        let err = String::from_utf8_lossy(&out.stderr).trim().to_string();
        return Err(format!("获取 {} 清单失败: {err}", profile.dso_soname));
    }
    let body = out.stdout.strip_prefix(b"\xEF\xBB\xBF").unwrap_or(&out.stdout);
    let manifest: PilotDsoManifest = serde_json::from_slice(body)
        .map_err(|e| format!("解析 {} 清单失败: {e}", profile.dso_soname))?;
    let expected_sha = manifest.sha256.trim().to_lowercase();
    if expected_sha.len() != 64 {
        return Err("远端 pilot.json 中的 sha256 无效".to_string());
    }

    let current_sha = fs::read(&local_pilot)
        .map(|b| sha256_hex_bytes(&b))
        .unwrap_or_default();
    let latest_version = if !manifest.version.is_empty() {
        manifest.version.clone()
    } else {
        manifest.release_tag.clone()
    };

    Ok(PilotDsoUpdateInfo {
        model_id: profile.id,
        dso_soname: profile.dso_soname,
        dso_path: profile.dso_path,
        has_update: current_sha != expected_sha,
        latest_version,
        release_tag: manifest.release_tag,
        current_sha256: current_sha,
        latest_sha256: expected_sha,
        size_bytes: manifest.size_bytes,
        notes: manifest.notes,
    })
}

fn run_curl(args: &[&str]) -> Result<std::process::Output, String> {
    #[cfg(target_os = "windows")]
    let curl_bin = "curl.exe";
    #[cfg(not(target_os = "windows"))]
    let curl_bin = "curl";
    let mut cmd = Command::new(curl_bin);
    cmd.args(args)
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    #[cfg(target_os = "windows")]
    cmd.creation_flags(CREATE_NO_WINDOW);
    cmd.output()
        .map_err(|e| format!("启动 curl.exe 失败: {e}"))
}

pub fn sync_latest_pilot_dso(
    app: &AppHandle,
    model_id: Option<String>,
) -> Result<PatchRunResult, String> {
    let _guard = RunningGuard::acquire()?;
    let (vendor, data_root) =
        find_pilot_roots().ok_or_else(|| "未定位到 Pilot 运行环境".to_string())?;
    let (profile, _) = resolve_active_profile(&vendor, model_id.as_deref());
    let local_pilot = vendor.join("build").join(&profile.dso_soname);
    let manifest_url = format!(
        "https://raw.githubusercontent.com/Himpq/Pilot/main/targets/{}/pilot.json",
        profile.id
    );

    let mut logs: Vec<String> = Vec::new();
    let mut log_line = |stream: &str, msg: String| {
        emit_ap_log(app, stream, &msg);
        logs.push(msg);
    };

    log_line(
        "info",
        format!("正在获取最新 {} 清单: {manifest_url}", profile.dso_soname),
    );
    let manifest_out = run_curl(&["-fsSL", "--connect-timeout", "10", "--max-time", "20", &manifest_url])?;
    if !manifest_out.status.success() {
        let err = String::from_utf8_lossy(&manifest_out.stderr).trim().to_string();
        return Err(format!("拉取 {} 清单失败: {err}", profile.dso_soname));
    }
    let manifest: PilotDsoManifest = serde_json::from_slice(&manifest_out.stdout)
        .map_err(|e| format!("解析 {} 清单失败: {e}", profile.dso_soname))?;
    let expected_sha = manifest.sha256.trim().to_lowercase();
    if expected_sha.len() != 64 {
        return Err("远端 pilot.json 中的 sha256 无效".to_string());
    }

    let current_sha = fs::read(&local_pilot).map(|b| sha256_hex_bytes(&b)).unwrap_or_default();
    let ver_label = if manifest.version.is_empty() {
        manifest.release_tag.as_str()
    } else {
        manifest.version.as_str()
    };
    if current_sha == expected_sha {
        log_line(
            "info",
            format!(
                "本地 {} 已是最新版本 ({ver_label}, sha256={current_sha})",
                profile.dso_soname
            ),
        );
        return Ok(PatchRunResult {
            target: "ap_patch".to_string(),
            action: "sync_pilot".to_string(),
            ok: true,
            exit_code: 0,
            detected_state: "ok".to_string(),
            can_write: false,
            summary: format!(
                "本地 {} 已是最新 ({ver_label})，可直接点击「更新 {}」刷入相机",
                profile.dso_soname, profile.dso_soname
            ),
            output: logs.join("\n"),
        });
    }

    log_line(
        "info",
        format!(
            "发现新版本 {} ({ver_label})，正在下载: {}",
            profile.dso_soname, manifest.download_url
        ),
    );
    let temp_dir = data_root.join("tmp");
    fs::create_dir_all(&temp_dir).map_err(|e| format!("创建临时目录失败: {e}"))?;
    let temp_file = temp_dir.join(format!("{}.download", profile.dso_soname));
    let temp_str = temp_file.to_string_lossy().to_string();

    let dl_out = run_curl(&[
        "-fsSL",
        "--connect-timeout",
        "10",
        "--max-time",
        "60",
        "-o",
        &temp_str,
        &manifest.download_url,
    ])?;
    if !dl_out.status.success() {
        let _ = fs::remove_file(&temp_file);
        let err = String::from_utf8_lossy(&dl_out.stderr).trim().to_string();
        return Err(format!("下载 {} 失败: {err}", profile.dso_soname));
    }

    let bytes = fs::read(&temp_file).map_err(|e| format!("读取下载文件失败: {e}"))?;
    let _ = fs::remove_file(&temp_file);
    if !is_valid_aarch64_elf64(&bytes) {
        return Err(format!("下载的 {} 不是有效的 AArch64 ELF64 模块", profile.dso_soname));
    }
    if manifest.size_bytes > 0 && bytes.len() as u64 != manifest.size_bytes {
        return Err(format!(
            "{} 大小不匹配: 期望 {} 字节，实际 {} 字节",
            profile.dso_soname,
            manifest.size_bytes,
            bytes.len()
        ));
    }
    let actual_sha = sha256_hex_bytes(&bytes);
    if actual_sha != expected_sha {
        return Err(format!(
            "{} SHA-256 校验失败: 期望 {expected_sha}，实际 {actual_sha}",
            profile.dso_soname
        ));
    }

    if let Some(parent) = local_pilot.parent() {
        fs::create_dir_all(parent).map_err(|e| format!("创建 build 目录失败: {e}"))?;
    }
    fs::write(&local_pilot, &bytes)
        .map_err(|e| format!("写入本地 {} 失败: {e}", profile.dso_soname))?;
    log_line(
        "info",
        format!(
            "已更新本地 {} ({} bytes, sha256={actual_sha})",
            profile.dso_soname,
            bytes.len()
        ),
    );

    if let Some(plan) = find_latest_ap_plan(&data_root, &profile.id, &profile.dso_soname) {
        let plan_pilot = plan.join(&profile.dso_soname);
        fs::write(&plan_pilot, &bytes)
            .map_err(|e| format!("同步 plan/{} 失败: {e}", profile.dso_soname))?;
        let plan_json_path = plan.join("patch.json");
        if let Ok(raw) = fs::read_to_string(&plan_json_path) {
            if let Ok(mut doc) = serde_json::from_str::<serde_json::Value>(&raw) {
                if let Some(obj) = doc.as_object_mut() {
                    obj.insert(
                        "pilot_dso".to_string(),
                        serde_json::json!({
                            "size_bytes": bytes.len(),
                            "sha256": actual_sha
                        }),
                    );
                    if let Ok(updated) = serde_json::to_string_pretty(&doc) {
                        let _ = fs::write(&plan_json_path, format!("{updated}\n"));
                    }
                }
            }
        }
        log_line("info", format!("已同步更新方案目录: {}", plan.display()));
    }

    Ok(PatchRunResult {
        target: "ap_patch".to_string(),
        action: "sync_pilot".to_string(),
        ok: true,
        exit_code: 0,
        detected_state: "ok".to_string(),
        can_write: false,
        summary: format!(
            "已拉取最新 {} ({ver_label})，请连接相机后点击「更新 {}」",
            profile.dso_soname, profile.dso_soname
        ),
        output: logs.join("\n"),
    })
}

#[cfg(all(test, target_os = "macos"))]
mod camera_usb_tests {
    use super::{wait_camera_usb, CameraUsb::{self, *}};

    fn poll(after: bool, sequence: &[CameraUsb]) -> Result<CameraUsb, String> {
        let mut states = sequence.iter().copied();
        wait_camera_usb(after, || Ok(states.next().unwrap_or(*sequence.last().unwrap())))
    }

    #[test]
    fn verify_then_clean_waits_for_reenumeration() {
        assert_eq!(poll(true, &[Service, Service, Absent, Storage(42), Storage(42)]), Ok(Storage(42)));
        assert_eq!(poll(false, &[Absent, Other, Msc, Msc]), Ok(Msc));
        assert_eq!(poll(false, &[Storage(1), Storage(2), Storage(2)]), Ok(Storage(2)));
    }

    #[test]
    fn clean_then_verify_checks_the_current_mode() {
        assert_eq!(poll(true, &[Service, Absent, Other]), Ok(Other));
        assert!(poll(false, &[Other]).is_err());
        assert!(poll(false, &[Absent]).is_err());
        assert_eq!(poll(false, &[Storage(3)]), Ok(Storage(3)));
        assert_eq!(poll(true, &[Service]), Ok(Service));
        assert_eq!(poll(true, &[Absent]), Ok(Absent));
    }

    #[test]
    fn probe_error_does_not_start_an_action() {
        assert_eq!(wait_camera_usb(false, || Err("probe failed".into())), Err("probe failed".into()));
    }
}
