import { invoke } from "@tauri-apps/api/core";
import { listen, type UnlistenFn } from "@tauri-apps/api/event";
import { getCurrentWebview } from "@tauri-apps/api/webview";
import { open } from "@tauri-apps/plugin-dialog";
import type {
  CameraDevice,
  CommunityCatalog,
  FilterCatalog,
  GlobalAnnouncement,
  GuiUpdateInfo,
  InstalledFilterItem,
  PatchLogEvent,
  PatchOverview,
  PatchRunResult,
  PilotDsoUpdateInfo,
  PilotModuleItem,
  ReleaseNotesInfo,
  SdCardInfo,
  ServiceDriverStatus,
} from "./types";

export function isTauriRuntime(): boolean {
  return typeof window !== "undefined" && "__TAURI_INTERNALS__" in window;
}

export async function scanSdCards(): Promise<SdCardInfo[]> {
  return invoke<SdCardInfo[]>("scan_sd_cards");
}

export async function scanCameras(): Promise<CameraDevice[]> {
  return invoke<CameraDevice[]>("scan_cameras");
}

export async function listSdModules(drive: string): Promise<PilotModuleItem[]> {
  return invoke<PilotModuleItem[]>("list_sd_modules", { drive });
}

export async function toggleModule(
  drive: string,
  name: string,
  enabled: boolean
): Promise<PilotModuleItem[]> {
  return invoke<PilotModuleItem[]>("toggle_module", { drive, name, enabled });
}

export async function removeModule(
  drive: string,
  name: string
): Promise<PilotModuleItem[]> {
  return invoke<PilotModuleItem[]>("remove_module", { drive, name });
}

export async function installModule(
  drive: string,
  srcPath: string,
  enable = true
): Promise<PilotModuleItem[]> {
  return invoke<PilotModuleItem[]>("install_module", { drive, srcPath, enable });
}

export async function backupModulesJson(drive: string): Promise<string> {
  return invoke<string>("backup_modules_json", { drive });
}

export async function readLogTail(
  drive: string,
  moduleName: string | null,
  lines = 200
): Promise<string> {
  return invoke<string>("read_log_tail", { drive, moduleName, lines });
}

export async function openInExplorer(path: string): Promise<void> {
  return invoke<void>("open_in_explorer", { path });
}

export async function pickSoFile(): Promise<string | null> {
  const selected = await open({
    multiple: false,
    filters: [{ name: "Pilot Module (.so)", extensions: ["so"] }],
  });
  return typeof selected === "string" ? selected : null;
}

export async function getPatchOverview(modelId?: string): Promise<PatchOverview> {
  return invoke<PatchOverview>("get_patch_overview", { modelId: modelId ?? null });
}

export type ApAction =
  | "prepare_ap"
  | "check"
  | "writer_check"
  | "install"
  | "restore"
  | "update_pilot"
  | "full_uninstall"
  | "clean"
  | "clean_foreign";

export type UipcAction =
  | "cp_check"
  | "cp_writer_check"
  | "cp_install"
  | "cp_restore"
  | "cp_repair_restore"
  | "cp_clean"
  | "cp_clean_foreign";

export async function runApAction(
  action: ApAction,
  modelId?: string
): Promise<PatchRunResult> {
  return invoke<PatchRunResult>("run_ap_action", { action, modelId: modelId ?? null });
}

export async function runUipcAction(
  action: UipcAction,
  modelId?: string
): Promise<PatchRunResult> {
  return invoke<PatchRunResult>("run_uipc_action", { action, modelId: modelId ?? null });
}

export async function syncLatestPilotDso(modelId?: string): Promise<PatchRunResult> {
  return invoke<PatchRunResult>("sync_latest_pilot_dso", { modelId: modelId ?? null });
}

export async function checkPilotDsoUpdate(modelId?: string): Promise<PilotDsoUpdateInfo> {
  return invoke<PilotDsoUpdateInfo>("check_pilot_dso_update", { modelId: modelId ?? null });
}

export async function fetchGlobalAnnouncement(): Promise<GlobalAnnouncement | null> {
  return invoke<GlobalAnnouncement | null>("fetch_global_announcement");
}

export async function fetchReleaseNotes(
  repoUrl: string,
  releaseTag?: string,
  releasesUrl?: string
): Promise<ReleaseNotesInfo> {
  return invoke<ReleaseNotesInfo>("fetch_release_notes", {
    repoUrl,
    releaseTag: releaseTag ?? null,
    releasesUrl: releasesUrl ?? null,
  });
}

export async function onPatchLog(
  handler: (event: PatchLogEvent) => void
): Promise<UnlistenFn> {
  return listen<PatchLogEvent>("patch-log", (e) => handler(e.payload));
}

export async function fetchCommunityCatalog(): Promise<CommunityCatalog> {
  return invoke<CommunityCatalog>("fetch_community_catalog");
}

export async function fetchFilterCatalog(): Promise<FilterCatalog> {
  return invoke<FilterCatalog>("fetch_filter_catalog");
}

export async function listSdFilters(drive: string): Promise<InstalledFilterItem[]> {
  return invoke<InstalledFilterItem[]>("list_sd_filters", { drive });
}

export async function installFilter(
  drive: string,
  filterId: string
): Promise<InstalledFilterItem[]> {
  return invoke<InstalledFilterItem[]>("install_filter", { drive, filterId });
}

export async function removeFilter(
  drive: string,
  name: string
): Promise<InstalledFilterItem[]> {
  return invoke<InstalledFilterItem[]>("remove_filter", { drive, name });
}

export async function openExternalUrl(url: string): Promise<void> {
  return invoke<void>("open_external_url", { url });
}

export async function downloadAndInstallModule(
  drive: string,
  downloadUrl: string,
  expectedSha256: string,
  fileName?: string,
  version?: string,
  moduleId?: string
): Promise<PilotModuleItem[]> {
  return invoke<PilotModuleItem[]>("download_and_install_module", {
    drive,
    downloadUrl,
    expectedSha256,
    fileName: fileName ?? null,
    version: version ?? null,
    moduleId: moduleId ?? null,
  });
}

export async function checkServiceDriver(): Promise<ServiceDriverStatus> {
  return invoke<ServiceDriverStatus>("check_service_driver");
}

export async function installWinusbDriver(): Promise<ServiceDriverStatus> {
  return invoke<ServiceDriverStatus>("install_winusb_driver");
}

export async function checkGuiUpdate(currentVersion: string): Promise<GuiUpdateInfo> {
  return invoke<GuiUpdateInfo>("check_gui_update", { currentVersion });
}

export async function applyGuiUpdate(
  downloadUrl: string,
  expectedSha256: string,
  expectedSize: number
): Promise<void> {
  return invoke<void>("apply_gui_update", {
    downloadUrl,
    expectedSha256,
    expectedSize,
  });
}

export async function onFileDrop(handlers: {
  onEnter?: () => void;
  onLeave?: () => void;
  onDrop: (paths: string[]) => void;
}): Promise<UnlistenFn> {
  return getCurrentWebview().onDragDropEvent((event) => {
    const p = event.payload;
    if (p.type === "enter" || p.type === "over") {
      handlers.onEnter?.();
    } else if (p.type === "leave") {
      handlers.onLeave?.();
    } else if (p.type === "drop") {
      handlers.onLeave?.();
      handlers.onDrop(p.paths);
    }
  });
}
