use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::collections::HashMap;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use tauri::AppHandle;

#[cfg(target_os = "windows")]
use std::os::windows::process::CommandExt;

#[cfg(target_os = "windows")]
const CREATE_NO_WINDOW: u32 = 0x08000000;

const GUI_VERSION_URL: &str =
    "https://raw.githubusercontent.com/Himpq/Pilot/main/gui/version.json";
const GLOBAL_ANNOUNCEMENT_URL: &str =
    "https://raw.githubusercontent.com/Himpq/Pilot/main/gui/announcement.json";
const GUI_RELEASES_URL: &str = "https://github.com/Himpq/Pilot/releases";

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct GlobalAnnouncement {
    #[serde(default)]
    pub id: String,
    #[serde(default)]
    pub enabled: bool,
    #[serde(default)]
    pub severity: String,
    #[serde(default = "default_dismissible")]
    pub dismissible: bool,
    #[serde(default)]
    pub title: HashMap<String, String>,
    #[serde(default)]
    pub body: HashMap<String, String>,
    #[serde(default)]
    pub url: String,
    #[serde(default, alias = "link_label")]
    pub link_label: HashMap<String, String>,
}

fn default_dismissible() -> bool {
    true
}

pub fn fetch_global_announcement() -> Result<Option<GlobalAnnouncement>, String> {
    let out = run_curl(&[
        "-fsSL",
        "--connect-timeout",
        "8",
        "--max-time",
        "15",
        GLOBAL_ANNOUNCEMENT_URL,
    ])?;
    if !out.status.success() {
        let err = String::from_utf8_lossy(&out.stderr).trim().to_string();
        return Err(format!("获取全局公告失败: {err}"));
    }
    let body = out.stdout.strip_prefix(b"\xEF\xBB\xBF").unwrap_or(&out.stdout);
    let ann: GlobalAnnouncement =
        serde_json::from_slice(body).map_err(|e| format!("解析 announcement.json 失败: {e}"))?;
    let has_body = ann.body.values().any(|v| !v.trim().is_empty());
    if !ann.enabled || ann.id.trim().is_empty() || !has_body {
        return Ok(None);
    }
    Ok(Some(ann))
}

#[derive(Debug, Deserialize)]
struct RemoteGuiManifest {
    version: String,
    #[serde(default)]
    release_tag: String,
    #[serde(default)]
    download_url: String,
    #[serde(default)]
    sha256: String,
    #[serde(default)]
    size_bytes: u64,
    #[serde(default)]
    notes: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct GuiUpdateInfo {
    pub current_version: String,
    pub latest_version: String,
    pub has_update: bool,
    pub release_tag: String,
    pub release_url: String,
    pub download_url: String,
    pub sha256: String,
    pub size_bytes: u64,
    pub notes: String,
    pub can_self_update: bool,
}

fn parse_semver(v: &str) -> (u64, u64, u64) {
    let clean = v.trim().trim_start_matches(['v', 'V']);
    let core = clean.split('-').next().unwrap_or(clean);
    let mut parts = core.split('.').map(|s| s.parse::<u64>().unwrap_or(0));
    (
        parts.next().unwrap_or(0),
        parts.next().unwrap_or(0),
        parts.next().unwrap_or(0),
    )
}

fn portable_exe_dir() -> Option<PathBuf> {
    let exe = std::env::current_exe().ok()?;
    let dir = exe.parent()?.to_path_buf();
    if dir.join("runtime").join("pilot").is_dir() {
        Some(dir)
    } else {
        None
    }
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
        .map_err(|e| format!("启动 {curl_bin} 失败: {e}"))
}

fn sha256_file(path: &Path) -> Result<(String, u64), String> {
    let bytes = fs::read(path).map_err(|e| format!("读取文件失败: {e}"))?;
    let mut hasher = Sha256::new();
    hasher.update(&bytes);
    Ok((format!("{:x}", hasher.finalize()), bytes.len() as u64))
}

fn find_extracted_root(dir: &Path) -> Option<PathBuf> {
    if dir.join("pilot-gui.exe").is_file() {
        return Some(dir.to_path_buf());
    }
    let entries = fs::read_dir(dir).ok()?;
    for entry in entries.flatten() {
        let sub = entry.path();
        if sub.is_dir() && sub.join("pilot-gui.exe").is_file() {
            return Some(sub);
        }
    }
    None
}

pub fn check_gui_update(current_version: &str) -> Result<GuiUpdateInfo, String> {
    let out = run_curl(&[
        "-fsSL",
        "--connect-timeout",
        "10",
        "--max-time",
        "20",
        GUI_VERSION_URL,
    ])?;
    if !out.status.success() {
        let err = String::from_utf8_lossy(&out.stderr).trim().to_string();
        return Err(format!("获取 GUI 版本信息失败: {err}"));
    }
    let body = out.stdout.strip_prefix(b"\xEF\xBB\xBF").unwrap_or(&out.stdout);
    let manifest: RemoteGuiManifest =
        serde_json::from_slice(body).map_err(|e| format!("解析 version.json 失败: {e}"))?;

    let has_update = parse_semver(&manifest.version) > parse_semver(current_version);
    let release_url = if manifest.release_tag.is_empty() {
        GUI_RELEASES_URL.to_string()
    } else {
        format!("{GUI_RELEASES_URL}/tag/{}", manifest.release_tag)
    };
    let can_self_update = portable_exe_dir().is_some()
        && !manifest.download_url.is_empty()
        && manifest.sha256.trim().len() == 64;

    Ok(GuiUpdateInfo {
        current_version: current_version.to_string(),
        latest_version: manifest.version,
        has_update,
        release_tag: manifest.release_tag,
        release_url,
        download_url: manifest.download_url,
        sha256: manifest.sha256.trim().to_lowercase(),
        size_bytes: manifest.size_bytes,
        notes: manifest.notes,
        can_self_update,
    })
}

pub fn apply_gui_update(
    app: &AppHandle,
    download_url: &str,
    expected_sha256: &str,
    expected_size: u64,
) -> Result<(), String> {
    #[cfg(not(target_os = "windows"))]
    {
        let _ = (app, download_url, expected_sha256, expected_size);
        return Err("macOS/Linux 版暂不支持应用内自动更新，请前往 GitHub Releases 手动下载最新 DMG。".to_string());
    }
    #[cfg(target_os = "windows")]
    {
    let exe_dir =
        portable_exe_dir().ok_or_else(|| "仅便携版支持原地自动更新，请从 Release 手动下载".to_string())?;
    let expected_sha = expected_sha256.trim().to_lowercase();
    if expected_sha.len() != 64 {
        return Err("缺少有效的 SHA-256 校验值".to_string());
    }

    let tmp_dir = exe_dir.join("data").join("tmp");
    fs::create_dir_all(&tmp_dir).map_err(|e| format!("创建临时目录失败: {e}"))?;
    let zip_part = tmp_dir.join("PilotManager-win64.zip.part");
    let zip_path = tmp_dir.join("PilotManager-win64.zip");
    let extract_dir = tmp_dir.join("gui-update");
    if extract_dir.exists() {
        let _ = fs::remove_dir_all(&extract_dir);
    }

    let part_str = zip_part.to_string_lossy().to_string();
    let dl = run_curl(&[
        "-fsSL",
        "--connect-timeout",
        "10",
        "--max-time",
        "120",
        "-o",
        &part_str,
        download_url,
    ])?;
    if !dl.status.success() {
        let _ = fs::remove_file(&zip_part);
        let err = String::from_utf8_lossy(&dl.stderr).trim().to_string();
        return Err(format!("下载更新包失败: {err}"));
    }

    let (actual_sha, actual_size) = sha256_file(&zip_part)?;
    if expected_size > 0 && actual_size != expected_size {
        let _ = fs::remove_file(&zip_part);
        return Err(format!(
            "更新包大小不匹配: 期望 {expected_size} 字节，实际 {actual_size} 字节"
        ));
    }
    if actual_sha != expected_sha {
        let _ = fs::remove_file(&zip_part);
        return Err(format!(
            "更新包 SHA-256 校验失败: 期望 {expected_sha}，实际 {actual_sha}"
        ));
    }

    if zip_path.exists() {
        let _ = fs::remove_file(&zip_path);
    }
    fs::rename(&zip_part, &zip_path).map_err(|e| format!("重命名更新包失败: {e}"))?;

    let ps_cmd = format!(
        "Expand-Archive -LiteralPath '{}' -DestinationPath '{}' -Force",
        zip_path.to_string_lossy().replace('\'', "''"),
        extract_dir.to_string_lossy().replace('\'', "''")
    );
    let mut expand = Command::new("powershell");
    expand
        .args(["-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", &ps_cmd])
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    #[cfg(target_os = "windows")]
    expand.creation_flags(CREATE_NO_WINDOW);
    let expand_out = expand
        .output()
        .map_err(|e| format!("解压更新包失败: {e}"))?;
    if !expand_out.status.success() {
        let err = String::from_utf8_lossy(&expand_out.stderr).trim().to_string();
        return Err(format!("解压更新包失败: {err}"));
    }

    let src_root = find_extracted_root(&extract_dir)
        .ok_or_else(|| "更新包内未找到 pilot-gui.exe".to_string())?;

    let script_path = tmp_dir.join("apply-update.cmd");
    let script_body = concat!(
        "@echo off\r\n",
        "setlocal\r\n",
        "set \"PID=%~1\"\r\n",
        "set \"SRC=%~2\"\r\n",
        "set \"DST=%~3\"\r\n",
        ":waitloop\r\n",
        "tasklist /FI \"PID eq %PID%\" 2>NUL | find /I \"%PID%\" >NUL\r\n",
        "if not errorlevel 1 (\r\n",
        "  timeout /t 1 /nobreak >NUL\r\n",
        "  goto waitloop\r\n",
        ")\r\n",
        "robocopy \"%SRC%\" \"%DST%\" /E /IS /IT /R:5 /W:1 /XD \"data\" >NUL\r\n",
        "start \"\" \"%DST%\\pilot-gui.exe\"\r\n",
        "rmdir /s /q \"%~dp0gui-update\" >NUL 2>&1\r\n",
        "del \"%~dp0PilotManager-win64.zip\" >NUL 2>&1\r\n",
        "del \"%~f0\" >NUL 2>&1\r\n",
    );
    fs::write(&script_path, script_body).map_err(|e| format!("写入更新脚本失败: {e}"))?;

    let pid = std::process::id().to_string();
    let mut spawn_cmd = Command::new("cmd");
    spawn_cmd
        .args([
            "/c",
            &script_path.to_string_lossy(),
            &pid,
            &src_root.to_string_lossy(),
            &exe_dir.to_string_lossy(),
        ])
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null());
    #[cfg(target_os = "windows")]
    spawn_cmd.creation_flags(CREATE_NO_WINDOW);
    spawn_cmd
        .spawn()
        .map_err(|e| format!("启动更新脚本失败: {e}"))?;

    app.exit(0);
    Ok(())
    }
}
