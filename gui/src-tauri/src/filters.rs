use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::collections::HashMap;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

#[cfg(target_os = "windows")]
use std::os::windows::process::CommandExt;

#[cfg(target_os = "windows")]
const CREATE_NO_WINDOW: u32 = 0x08000000;

const FILTERS_RAW_BASE: &str = "https://raw.githubusercontent.com/Himpq/Pilot/main/filters";
const FILTERS_CATALOG_URL: &str = "https://raw.githubusercontent.com/Himpq/Pilot/main/filters/catalog.json";
const FILTERS_RELEASE_API_URL: &str =
    "https://api.github.com/repos/Himpq/Pilot/releases/tags/filters-assets";
const FILTERS_RELEASE_DL_BASE: &str =
    "https://github.com/Himpq/Pilot/releases/download/filters-assets";

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct FilterI18nText {
    #[serde(default)]
    pub name: String,
    #[serde(default)]
    pub description: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct FilterFiles {
    #[serde(default)]
    pub unit01: String,
    #[serde(default)]
    pub unit0d: String,
    #[serde(default)]
    pub gamma: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct FilterCatalogEntry {
    pub id: String,
    pub name: String,
    #[serde(default)]
    pub author: String,
    #[serde(default)]
    pub devices: Vec<String>,
    #[serde(default)]
    pub tags: Vec<String>,
    #[serde(default)]
    pub preview: String,
    #[serde(default)]
    pub preview_data_url: String,
    pub files: FilterFiles,
    #[serde(default)]
    pub sha256: HashMap<String, String>,
    #[serde(default)]
    pub description: String,
    #[serde(default)]
    pub i18n: HashMap<String, FilterI18nText>,
    #[serde(default)]
    pub download_count: Option<u64>,
}

#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase")]
struct FilterCatalogDoc {
    #[serde(default)]
    base_preview: String,
    #[serde(default)]
    filters: Vec<FilterCatalogEntry>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct FilterCatalog {
    pub source: String,
    pub base_preview_data_url: String,
    pub filters: Vec<FilterCatalogEntry>,
    pub error: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct InstalledFilterItem {
    pub name: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub unit01: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub unit0d: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub gamma: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
struct SdFiltersDoc {
    #[serde(default)]
    filters: Vec<InstalledFilterItem>,
}

fn find_local_filters_dir() -> Option<PathBuf> {
    let mut seeds: Vec<PathBuf> = Vec::new();
    if let Ok(cwd) = std::env::current_dir() {
        seeds.push(cwd);
    }
    if let Ok(exe) = std::env::current_exe() {
        if let Some(p) = exe.parent() {
            seeds.push(p.to_path_buf());
        }
    }
    for seed in seeds {
        let mut cur: Option<&Path> = Some(seed.as_path());
        for _ in 0..8 {
            let Some(dir) = cur else { break };
            let candidate = dir.join("filters").join("catalog.json");
            if candidate.is_file() {
                return Some(dir.join("filters"));
            }
            cur = dir.parent();
        }
    }
    None
}

fn base64_encode(bytes: &[u8]) -> String {
    const TABLE: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity((bytes.len() + 2) / 3 * 4);
    for chunk in bytes.chunks(3) {
        let b0 = chunk[0] as u32;
        let b1 = if chunk.len() > 1 { chunk[1] as u32 } else { 0 };
        let b2 = if chunk.len() > 2 { chunk[2] as u32 } else { 0 };
        let n = (b0 << 16) | (b1 << 8) | b2;
        out.push(TABLE[((n >> 18) & 63) as usize] as char);
        out.push(TABLE[((n >> 12) & 63) as usize] as char);
        out.push(if chunk.len() > 1 { TABLE[((n >> 6) & 63) as usize] as char } else { '=' });
        out.push(if chunk.len() > 2 { TABLE[(n & 63) as usize] as char } else { '=' });
    }
    out
}

fn curl_get_bytes(url: &str) -> Result<Vec<u8>, String> {
    #[cfg(target_os = "windows")]
    let curl_bin = "curl.exe";
    #[cfg(not(target_os = "windows"))]
    let curl_bin = "curl";
    let mut cmd = Command::new(curl_bin);
    cmd.args([
        "-fsSL",
        "--connect-timeout",
        "6",
        "--max-time",
        "20",
        url,
    ])
    .stdout(Stdio::piped())
    .stderr(Stdio::piped());

    #[cfg(target_os = "windows")]
    cmd.creation_flags(CREATE_NO_WINDOW);

    let out = cmd.output().map_err(|e| format!("curl 启动失败: {e}"))?;
    if !out.status.success() {
        let err = String::from_utf8_lossy(&out.stderr).trim().to_string();
        return Err(if err.is_empty() {
            format!("HTTP 请求失败 ({})", out.status)
        } else {
            err
        });
    }
    Ok(out.stdout)
}

fn filter_cache_dir() -> PathBuf {
    std::env::temp_dir().join("pilot-gui-filters-cache")
}

#[derive(Debug, Deserialize)]
struct ReleaseAssetStat {
    name: String,
    #[serde(default)]
    download_count: u64,
}

#[derive(Debug, Deserialize)]
struct ReleaseStatsDoc {
    #[serde(default)]
    assets: Vec<ReleaseAssetStat>,
}

fn parse_release_counts(raw: &str) -> HashMap<String, u64> {
    let mut map = HashMap::new();
    if let Ok(doc) = serde_json::from_str::<ReleaseStatsDoc>(raw) {
        for a in doc.assets {
            if let Some(id) = a.name.strip_suffix(".zip") {
                map.insert(id.to_string(), a.download_count);
            }
        }
    }
    map
}

fn fetch_filter_download_counts() -> HashMap<String, u64> {
    let cache_path = filter_cache_dir().join("release_stats.json");
    if let Ok(meta) = fs::metadata(&cache_path) {
        if let Ok(modified) = meta.modified() {
            if let Ok(age) = std::time::SystemTime::now().duration_since(modified) {
                if age.as_secs() < 180 {
                    if let Ok(raw) = fs::read_to_string(&cache_path) {
                        let parsed = parse_release_counts(&raw);
                        if !parsed.is_empty() {
                            return parsed;
                        }
                    }
                }
            }
        }
    }

    #[cfg(target_os = "windows")]
    let curl_bin = "curl.exe";
    #[cfg(not(target_os = "windows"))]
    let curl_bin = "curl";
    let mut cmd = Command::new(curl_bin);
    cmd.args([
        "-fsSL",
        "--connect-timeout",
        "5",
        "--max-time",
        "10",
        "-H",
        "Accept: application/vnd.github+json",
        "-H",
        "User-Agent: PilotManager",
        FILTERS_RELEASE_API_URL,
    ])
    .stdout(Stdio::piped())
    .stderr(Stdio::piped());

    #[cfg(target_os = "windows")]
    cmd.creation_flags(CREATE_NO_WINDOW);

    if let Ok(out) = cmd.output() {
        if out.status.success() {
            if let Ok(raw) = String::from_utf8(out.stdout) {
                let parsed = parse_release_counts(&raw);
                if !parsed.is_empty() {
                    let _ = fs::create_dir_all(filter_cache_dir());
                    let _ = fs::write(&cache_path, &raw);
                    return parsed;
                }
            }
        }
    }

    if let Ok(raw) = fs::read_to_string(&cache_path) {
        return parse_release_counts(&raw);
    }
    HashMap::new()
}

fn load_preview_data_url(local_dir: Option<&Path>, rel: &str, remote_mode: bool) -> String {
    let clean = rel.trim().trim_start_matches('/');
    if clean.is_empty() {
        return String::new();
    }
    let bytes = if let Some(dir) = local_dir {
        let path = dir.join(clean);
        if let Ok(b) = fs::read(&path) {
            Some(b)
        } else if remote_mode {
            None
        } else {
            return String::new();
        }
    } else {
        None
    };

    let bytes = match bytes {
        Some(b) => b,
        None => {
            if !remote_mode {
                return String::new();
            }
            let cache_path = filter_cache_dir().join(clean.replace(['/', '\\'], "_"));
            if let Ok(cached) = fs::read(&cache_path) {
                cached
            } else {
                let url = format!("{FILTERS_RAW_BASE}/{clean}");
                let Ok(fetched) = curl_get_bytes(&url) else {
                    return String::new();
                };
                if let Some(parent) = cache_path.parent() {
                    let _ = fs::create_dir_all(parent);
                }
                let _ = fs::write(&cache_path, &fetched);
                fetched
            }
        }
    };

    let mime = match Path::new(clean)
        .extension()
        .and_then(|e| e.to_str())
        .map(|s| s.to_ascii_lowercase())
        .as_deref()
    {
        Some("jpg") | Some("jpeg") => "image/jpeg",
        Some("webp") => "image/webp",
        _ => "image/png",
    };
    format!("data:{mime};base64,{}", base64_encode(&bytes))
}

fn sha256_hex(bytes: &[u8]) -> String {
    let mut hasher = Sha256::new();
    hasher.update(bytes);
    let digest = hasher.finalize();
    digest.iter().map(|b| format!("{b:02x}")).collect()
}

fn sd_utils_dir(drive: &str) -> Result<PathBuf, String> {
    let root = crate::camera::resolve_drive_root(drive);
    if root.as_os_str().is_empty() {
        return Err("无效的盘符".into());
    }
    if !root.exists() {
        return Err(format!("存储卡 {} 不存在", root.display()));
    }
    Ok(root.join("pilot").join("modules").join("pilot_utils"))
}

pub fn fetch_filter_catalog() -> FilterCatalog {
    let local_dir = find_local_filters_dir();
    let (raw_res, source, remote_err) = match curl_get_bytes(FILTERS_CATALOG_URL) {
        Ok(bytes) => match String::from_utf8(bytes) {
            Ok(s) => (Ok(s), "remote".to_string(), None),
            Err(e) => (Err(format!("UTF-8 解码失败: {e}")), "none".to_string(), None),
        },
        Err(rerr) => {
            if let Some(ref dir) = local_dir {
                match fs::read_to_string(dir.join("catalog.json")) {
                    Ok(s) => (Ok(s), "local".to_string(), Some(rerr)),
                    Err(e) => (
                        Err(format!("远端拉取失败 ({rerr})，且读取本地 catalog.json 失败: {e}")),
                        "none".to_string(),
                        None,
                    ),
                }
            } else {
                (
                    Err(format!("远端拉取失败 ({rerr})，且未找到本地 filters/catalog.json")),
                    "none".to_string(),
                    None,
                )
            }
        }
    };

    let raw = match raw_res {
        Ok(s) => s,
        Err(err) => {
            return FilterCatalog {
                source,
                base_preview_data_url: String::new(),
                filters: Vec::new(),
                error: err,
            };
        }
    };

    match serde_json::from_str::<FilterCatalogDoc>(raw.trim_start_matches('\u{feff}')) {
        Ok(mut doc) => {
            let remote_mode = source == "remote";
            let local_ref = local_dir.as_deref();
            let base_rel = doc.base_preview.clone();
            let mut base_preview_data_url = String::new();
            let mut counts: HashMap<String, u64> = HashMap::new();
            std::thread::scope(|s| {
                let base_h = s.spawn(|| load_preview_data_url(local_ref, &base_rel, remote_mode));
                let stats_h = s.spawn(fetch_filter_download_counts);
                let entry_handles: Vec<_> = doc
                    .filters
                    .iter()
                    .map(|e| {
                        let need = e.preview_data_url.is_empty() && !e.preview.is_empty();
                        let rel = e.preview.clone();
                        s.spawn(move || {
                            if need {
                                load_preview_data_url(local_ref, &rel, remote_mode)
                            } else {
                                String::new()
                            }
                        })
                    })
                    .collect();
                base_preview_data_url = base_h.join().unwrap_or_default();
                counts = stats_h.join().unwrap_or_default();
                for (entry, h) in doc.filters.iter_mut().zip(entry_handles) {
                    if entry.preview_data_url.is_empty() {
                        entry.preview_data_url = h.join().unwrap_or_default();
                    }
                    if let Some(&cnt) = counts.get(&entry.id) {
                        entry.download_count = Some(cnt);
                    }
                }
            });
            FilterCatalog {
                source,
                base_preview_data_url,
                filters: doc.filters,
                error: remote_err.map(|e| format!("远端拉取失败，已回退本地 ({e})")).unwrap_or_default(),
            }
        }
        Err(e) => FilterCatalog {
            source,
            base_preview_data_url: String::new(),
            filters: Vec::new(),
            error: format!("解析 filters/catalog.json 失败: {e}"),
        },
    }
}

pub fn list_sd_filters(drive: &str) -> Result<Vec<InstalledFilterItem>, String> {
    let dir = sd_utils_dir(drive)?;
    let path = dir.join("filters.json");
    if !path.is_file() {
        return Ok(Vec::new());
    }
    let raw = fs::read_to_string(&path).map_err(|e| format!("读取 filters.json 失败: {e}"))?;
    let doc: SdFiltersDoc =
        serde_json::from_str(&raw).map_err(|e| format!("解析 filters.json 失败: {e}"))?;
    Ok(doc.filters)
}

fn sha256_matches(bytes: &[u8], expected_sha: Option<&String>) -> bool {
    let Some(exp) = expected_sha else {
        return true;
    };
    let exp_norm = exp.trim().to_ascii_lowercase();
    exp_norm.is_empty() || sha256_hex(bytes) == exp_norm
}

fn try_download_filter_zip(filter_id: &str) -> Option<PathBuf> {
    let url = format!("{FILTERS_RELEASE_DL_BASE}/{filter_id}.zip");
    let bytes = curl_get_bytes(&url).ok()?;
    let tmp_base = std::env::temp_dir().join(format!("pilot-filter-dl-{filter_id}"));
    let _ = fs::remove_dir_all(&tmp_base);
    fs::create_dir_all(&tmp_base).ok()?;
    let zip_path = tmp_base.join(format!("{filter_id}.zip"));
    fs::write(&zip_path, &bytes).ok()?;
    let extract_dir = tmp_base.join("extracted");
    fs::create_dir_all(&extract_dir).ok()?;

    #[cfg(target_os = "windows")]
    let out = {
        let ps_cmd = format!(
            "Expand-Archive -LiteralPath '{}' -DestinationPath '{}' -Force",
            zip_path.display().to_string().replace('\'', "''"),
            extract_dir.display().to_string().replace('\'', "''")
        );
        let mut cmd = Command::new("powershell");
        cmd.args(["-NoProfile", "-NonInteractive", "-Command", &ps_cmd])
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .creation_flags(CREATE_NO_WINDOW);
        cmd.output().ok()?
    };
    #[cfg(not(target_os = "windows"))]
    let out = {
        Command::new("unzip")
            .args([
                "-oq",
                zip_path.to_string_lossy().as_ref(),
                "-d",
                extract_dir.to_string_lossy().as_ref(),
            ])
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .output()
            .ok()?
    };
    if !out.status.success() {
        let _ = fs::remove_dir_all(&tmp_base);
        return None;
    }
    Some(tmp_base)
}

fn install_filter_asset(
    zip_extracted_dir: Option<&Path>,
    local_root: Option<&Path>,
    rel_src: &str,
    expected_sha: Option<&String>,
    utils_dir: &Path,
    filter_id: &str,
) -> Result<String, String> {
    let clean = rel_src.trim().trim_start_matches('/');
    if clean.is_empty() {
        return Ok(String::new());
    }
    let fname = Path::new(clean)
        .file_name()
        .and_then(|n| n.to_str())
        .ok_or_else(|| format!("无效文件名: {clean}"))?;

    let from_zip = zip_extracted_dir.and_then(|dir| {
        let b = fs::read(dir.join(fname)).ok()?;
        if sha256_matches(&b, expected_sha) {
            Some(b)
        } else {
            None
        }
    });

    let bytes = match from_zip {
        Some(b) => b,
        None => {
            let local_bytes = local_root.and_then(|root| {
                let p = root.join(clean);
                let b = fs::read(&p).ok()?;
                if sha256_matches(&b, expected_sha) {
                    Some(b)
                } else {
                    None
                }
            });
            match local_bytes {
                Some(b) => b,
                None => {
                    let url = format!("{FILTERS_RAW_BASE}/{clean}");
                    let b = curl_get_bytes(&url)
                        .map_err(|e| format!("下载滤镜文件失败 ({clean}): {e}"))?;
                    if let Some(exp) = expected_sha {
                        let exp_norm = exp.trim().to_ascii_lowercase();
                        if !exp_norm.is_empty() {
                            let actual = sha256_hex(&b);
                            if actual != exp_norm {
                                return Err(format!("SHA-256 校验失败 ({clean}): 期望 {exp_norm}，实际 {actual}"));
                            }
                        }
                    }
                    b
                }
            }
        }
    };

    // Pilot FileAPI valid_file_name() only allows [A-Za-z0-9_.-] (no '/' subdirs).
    let flat_name = format!("{filter_id}_{fname}");
    let dst_path = utils_dir.join(&flat_name);
    fs::write(&dst_path, &bytes).map_err(|e| format!("写入 {} 失败: {e}", dst_path.display()))?;
    Ok(flat_name)
}

pub fn install_filter(drive: &str, filter_id: &str) -> Result<Vec<InstalledFilterItem>, String> {
    let local_root = find_local_filters_dir();
    let cat = fetch_filter_catalog();
    if cat.filters.is_empty() && !cat.error.is_empty() {
        return Err(cat.error);
    }
    let entry = cat
        .filters
        .into_iter()
        .find(|f| f.id == filter_id)
        .ok_or_else(|| format!("未找到滤镜: {filter_id}"))?;

    let utils_dir = sd_utils_dir(drive)?;
    fs::create_dir_all(&utils_dir).map_err(|e| format!("创建 pilot_utils 目录失败: {e}"))?;

    let zip_tmp = try_download_filter_zip(&entry.id);
    let zip_extracted = zip_tmp.as_ref().map(|d| d.join("extracted"));

    let u01_res = install_filter_asset(
        zip_extracted.as_deref(),
        local_root.as_deref(),
        &entry.files.unit01,
        entry.sha256.get("unit01"),
        &utils_dir,
        &entry.id,
    );
    let u0d_res = u01_res.as_ref().ok().and_then(|_| {
        Some(install_filter_asset(
            zip_extracted.as_deref(),
            local_root.as_deref(),
            &entry.files.unit0d,
            entry.sha256.get("unit0d"),
            &utils_dir,
            &entry.id,
        ))
    });
    let gamma_res = u0d_res.as_ref().and_then(|r| r.as_ref().ok()).map(|_| {
        install_filter_asset(
            zip_extracted.as_deref(),
            local_root.as_deref(),
            &entry.files.gamma,
            entry.sha256.get("gamma"),
            &utils_dir,
            &entry.id,
        )
    });

    if let Some(ref tmp) = zip_tmp {
        let _ = fs::remove_dir_all(tmp);
    }

    let u01_rel = u01_res?;
    let u0d_rel = u0d_res.unwrap()?;
    let gamma_rel = gamma_res.unwrap()?;

    let mut items = list_sd_filters(drive).unwrap_or_default();
    let new_item = InstalledFilterItem {
        name: entry.name.clone(),
        unit01: u01_rel,
        unit0d: u0d_rel,
        gamma: gamma_rel,
    };
    if let Some(pos) = items.iter().position(|x| x.name == entry.name) {
        items[pos] = new_item;
    } else {
        items.push(new_item);
    }

    let doc = SdFiltersDoc { filters: items.clone() };
    let pretty = serde_json::to_string_pretty(&doc).map_err(|e| e.to_string())?;
    fs::write(utils_dir.join("filters.json"), pretty)
        .map_err(|e| format!("写入 filters.json 失败: {e}"))?;
    Ok(items)
}

pub fn remove_filter(drive: &str, name: &str) -> Result<Vec<InstalledFilterItem>, String> {
    let utils_dir = sd_utils_dir(drive)?;
    let mut items = list_sd_filters(drive)?;
    items.retain(|x| x.name != name);
    let doc = SdFiltersDoc { filters: items.clone() };
    let pretty = serde_json::to_string_pretty(&doc).map_err(|e| e.to_string())?;
    fs::write(utils_dir.join("filters.json"), pretty)
        .map_err(|e| format!("写入 filters.json 失败: {e}"))?;
    Ok(items)
}
