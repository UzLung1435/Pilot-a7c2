mod camera;
mod community;
mod driver;
mod filters;
mod patcher;
mod sdcard;
mod updater;

use camera::{CameraDevice, SdCardInfo};
use community::CommunityCatalog;
use driver::ServiceDriverStatus;
use filters::{FilterCatalog, InstalledFilterItem};
use patcher::{PatchOverview, PatchRunResult};
use sdcard::PilotModuleItem;
use std::process::Command;
use updater::GuiUpdateInfo;

#[tauri::command]
async fn scan_sd_cards() -> Vec<SdCardInfo> {
    tauri::async_runtime::spawn_blocking(camera::scan_sd_cards)
        .await
        .unwrap_or_default()
}

#[tauri::command]
async fn scan_cameras() -> Vec<CameraDevice> {
    tauri::async_runtime::spawn_blocking(camera::scan_sony_cameras)
        .await
        .unwrap_or_default()
}

#[tauri::command]
async fn list_sd_modules(drive: String) -> Result<Vec<PilotModuleItem>, String> {
    tauri::async_runtime::spawn_blocking(move || sdcard::list_modules(&drive))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn toggle_module(drive: String, name: String, enabled: bool) -> Result<Vec<PilotModuleItem>, String> {
    tauri::async_runtime::spawn_blocking(move || sdcard::toggle_module(&drive, &name, enabled))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn remove_module(drive: String, name: String) -> Result<Vec<PilotModuleItem>, String> {
    tauri::async_runtime::spawn_blocking(move || sdcard::remove_module(&drive, &name))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn install_module(drive: String, src_path: String, enable: bool) -> Result<Vec<PilotModuleItem>, String> {
    tauri::async_runtime::spawn_blocking(move || sdcard::install_module(&drive, &src_path, enable))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn backup_modules_json(drive: String) -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || sdcard::backup_modules_json(&drive))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn read_log_tail(drive: String, module_name: Option<String>, lines: usize) -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || {
        sdcard::read_log_tail(&drive, module_name.as_deref(), lines)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
fn open_in_explorer(path: String) -> Result<(), String> {
    #[cfg(target_os = "windows")]
    {
        Command::new("explorer")
            .arg(&path)
            .spawn()
            .map_err(|e| format!("打开资源管理器失败: {e}"))?;
    }
    #[cfg(target_os = "macos")]
    {
        Command::new("open")
            .arg(&path)
            .spawn()
            .map_err(|e| format!("打开访达失败: {e}"))?;
    }
    #[cfg(all(not(target_os = "windows"), not(target_os = "macos")))]
    let _ = path;
    Ok(())
}

#[tauri::command]
async fn get_patch_overview(model_id: Option<String>) -> PatchOverview {
    tauri::async_runtime::spawn_blocking(move || patcher::get_patch_overview(model_id))
        .await
        .expect("patch overview task failed")
}

#[tauri::command]
async fn run_ap_action(
    app: tauri::AppHandle,
    action: String,
    model_id: Option<String>,
) -> Result<PatchRunResult, String> {
    tauri::async_runtime::spawn_blocking(move || patcher::run_ap_action(&app, &action, model_id))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn run_uipc_action(
    app: tauri::AppHandle,
    action: String,
    model_id: Option<String>,
) -> Result<PatchRunResult, String> {
    tauri::async_runtime::spawn_blocking(move || patcher::run_uipc_action(&app, &action, model_id))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn sync_latest_pilot_dso(
    app: tauri::AppHandle,
    model_id: Option<String>,
) -> Result<PatchRunResult, String> {
    tauri::async_runtime::spawn_blocking(move || patcher::sync_latest_pilot_dso(&app, model_id))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn check_pilot_dso_update(
    model_id: Option<String>,
) -> Result<patcher::PilotDsoUpdateInfo, String> {
    tauri::async_runtime::spawn_blocking(move || patcher::check_pilot_dso_update(model_id))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn fetch_global_announcement() -> Result<Option<updater::GlobalAnnouncement>, String> {
    tauri::async_runtime::spawn_blocking(updater::fetch_global_announcement)
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn fetch_release_notes(
    repo_url: String,
    release_tag: Option<String>,
    releases_url: Option<String>,
) -> Result<community::ReleaseNotesInfo, String> {
    tauri::async_runtime::spawn_blocking(move || {
        community::fetch_release_notes(
            &repo_url,
            release_tag.as_deref(),
            releases_url.as_deref(),
        )
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn fetch_community_catalog() -> CommunityCatalog {
    tauri::async_runtime::spawn_blocking(community::fetch_community_catalog)
        .await
        .expect("community catalog task failed")
}

#[tauri::command]
async fn fetch_filter_catalog() -> FilterCatalog {
    tauri::async_runtime::spawn_blocking(filters::fetch_filter_catalog)
        .await
        .expect("filter catalog task failed")
}

#[tauri::command]
async fn list_sd_filters(drive: String) -> Result<Vec<InstalledFilterItem>, String> {
    tauri::async_runtime::spawn_blocking(move || filters::list_sd_filters(&drive))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn install_filter(drive: String, filter_id: String) -> Result<Vec<InstalledFilterItem>, String> {
    tauri::async_runtime::spawn_blocking(move || filters::install_filter(&drive, &filter_id))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn remove_filter(drive: String, name: String) -> Result<Vec<InstalledFilterItem>, String> {
    tauri::async_runtime::spawn_blocking(move || filters::remove_filter(&drive, &name))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
fn open_external_url(url: String) -> Result<(), String> {
    community::open_external_url(&url)
}

#[tauri::command]
async fn download_and_install_module(
    drive: String,
    download_url: String,
    expected_sha256: String,
    file_name: Option<String>,
    version: Option<String>,
    module_id: Option<String>,
) -> Result<Vec<PilotModuleItem>, String> {
    tauri::async_runtime::spawn_blocking(move || {
        community::download_and_install_module(
            &drive,
            &download_url,
            &expected_sha256,
            file_name.as_deref(),
            version.as_deref(),
            module_id.as_deref(),
        )
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn check_service_driver() -> ServiceDriverStatus {
    tauri::async_runtime::spawn_blocking(driver::check_service_driver)
        .await
        .expect("driver check task failed")
}

#[tauri::command]
async fn install_winusb_driver() -> Result<ServiceDriverStatus, String> {
    tauri::async_runtime::spawn_blocking(driver::install_winusb_driver)
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn check_gui_update(current_version: String) -> Result<GuiUpdateInfo, String> {
    tauri::async_runtime::spawn_blocking(move || updater::check_gui_update(&current_version))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
async fn apply_gui_update(
    app: tauri::AppHandle,
    download_url: String,
    expected_sha256: String,
    expected_size: u64,
) -> Result<(), String> {
    tauri::async_runtime::spawn_blocking(move || {
        updater::apply_gui_update(&app, &download_url, &expected_sha256, expected_size)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[cfg_attr(mobile, tauri::mobile_entry_point)]
pub fn run() {
    tauri::Builder::default()
        .plugin(tauri_plugin_dialog::init())
        .invoke_handler(tauri::generate_handler![
            scan_sd_cards,
            scan_cameras,
            list_sd_modules,
            toggle_module,
            remove_module,
            install_module,
            backup_modules_json,
            read_log_tail,
            open_in_explorer,
            get_patch_overview,
            run_ap_action,
            run_uipc_action,
            sync_latest_pilot_dso,
            check_pilot_dso_update,
            fetch_global_announcement,
            fetch_release_notes,
            fetch_community_catalog,
            fetch_filter_catalog,
            list_sd_filters,
            install_filter,
            remove_filter,
            open_external_url,
            download_and_install_module,
            check_service_driver,
            install_winusb_driver,
            check_gui_update,
            apply_gui_update,
        ])
        .run(tauri::generate_context!())
        .expect("error while running Pilot Manager");
}
