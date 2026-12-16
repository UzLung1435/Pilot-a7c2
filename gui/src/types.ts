export interface CameraDevice {
  name: string;
  pnpId: string;
  status: string;
  modeHint: string;
  matchedModelId?: string | null;
}

export interface SdCardInfo {
  drive: string;
  rootPath: string;
  label: string;
  fileSystem: string;
  totalBytes: number;
  freeBytes: number;
  hasPilot: boolean;
  hasModulesJson: boolean;
  hasDcim: boolean;
  pilotLogBytes: number;
  enabledCount: number;
  totalSoCount: number;
}

export interface DeviceScanResult {
  cameras: CameraDevice[];
  sdCards: SdCardInfo[];
  scannedAt: string;
}

export interface PilotModuleItem {
  name: string;
  enabled: boolean;
  inConfig: boolean;
  onDisk: boolean;
  sizeBytes: number;
  sha256: string;
  sha256Short: string;
  modifiedAt: string;
  hasModuleLog: boolean;
  moduleLogBytes: number;
}

export interface PilotModelProfile {
  id: string;
  camera: string;
  firmware: string;
  dsoSoname: string;
  dsoPath: string;
  moduleModelSymbol: string;
  hasPatchMap: boolean;
  hasPilotDso: boolean;
}

export interface ApPatchInfo {
  ready: boolean;
  model: string;
  firmware: string;
  dsoSoname: string;
  dsoPath: string;
  baselineSha256Short: string;
  patchedSha256Short: string;
  writerSize: number;
  pilotSize: number;
  activePlanDir: string;
  missingFiles: string[];
}

export interface UipcPatchInfo {
  ready: boolean;
  patchId: string;
  baseSha256Short: string;
  patchedSha256Short: string;
  writerSize: number;
  windowsDesc: string;
  missingFiles: string[];
}

export interface PatchOverview {
  workspaceRoot: string;
  vendorRoot: string;
  pythonBin: string;
  pythonOk: boolean;
  activeModelId: string;
  models: PilotModelProfile[];
  ap: ApPatchInfo;
  uipc: UipcPatchInfo;
}

export interface PatchLogEvent {
  target: "ap_patch" | "uipc" | string;
  stream: "info" | "stdout" | "stderr" | string;
  line: string;
}

export interface PatchRunResult {
  target: string;
  action: string;
  ok: boolean;
  exitCode: number;
  detectedState: string;
  canWrite: boolean;
  summary: string;
  output: string;
}

export interface ModuleI18nText {
  name?: string;
  description?: string;
}

export interface OfficialModuleEntry {
  id: string;
  name: string;
  version: string;
  releaseTag?: string;
  abi: number;
  devices: string[];
  modules: string[];
  artifacts?: Record<string, string>;
  requires: string[];
  repo: string;
  releases: string;
  downloadUrl?: string;
  sizeBytes?: number;
  sha256?: string;
  description: string;
  downloadCount?: number;
  previewUrl?: string;
  i18n?: Record<string, ModuleI18nText>;
}

export interface CommunityModuleEntry {
  id: string;
  name: string;
  author: string;
  version?: string;
  releaseTag?: string;
  repo: string;
  releases: string;
  downloadUrl?: string;
  sizeBytes?: number;
  sha256?: string;
  models: string[];
  firmware: string[];
  abi: number;
  requires: string[];
  status: string;
  description: string;
  notes: string;
}

export interface CommunityPortEntry {
  id: string;
  name: string;
  author: string;
  version?: string;
  releaseTag?: string;
  repo: string;
  releases?: string;
  downloadUrl?: string;
  modelId: string;
  camera: string;
  firmware: string[];
  abi: number;
  cpUipc: string;
  status: string;
  description: string;
}

export interface CommunityCatalog {
  officialSource: string;
  communitySource: string;
  officialModules: OfficialModuleEntry[];
  communityModules: CommunityModuleEntry[];
  ports: CommunityPortEntry[];
  error: string;
}

export interface ServiceDriverStatus {
  status: "ok" | "conflict" | "missing" | string;
  service: string;
  helperAvailable: boolean;
  detail: string;
}

export interface GuiUpdateInfo {
  currentVersion: string;
  latestVersion: string;
  hasUpdate: boolean;
  releaseTag: string;
  releaseUrl: string;
  downloadUrl: string;
  sha256: string;
  sizeBytes: number;
  notes: string;
  canSelfUpdate: boolean;
}

export interface FilterCatalogEntry {
  id: string;
  name: string;
  author: string;
  devices: string[];
  tags: string[];
  preview?: string;
  previewDataUrl?: string;
  files: {
    unit01?: string;
    unit0d?: string;
    gamma?: string;
  };
  sha256: Record<string, string>;
  description: string;
  downloadCount?: number;
  previewUrl?: string;
  i18n?: Record<string, ModuleI18nText>;
}

export interface FilterCatalog {
  source: string;
  basePreviewDataUrl?: string;
  filters: FilterCatalogEntry[];
  error: string;
}

export interface InstalledFilterItem {
  name: string;
  unit01?: string;
  unit0d?: string;
  gamma?: string;
}
