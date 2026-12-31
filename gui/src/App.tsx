import { modulePreviews } from "./modulePreviews";
import { MarkdownView } from "./MarkdownView";
import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import {
  type ApAction,
  type UipcAction,
  applyGuiUpdate,
  backupModulesJson,
  checkGuiUpdate,
  checkPilotDsoUpdate,
  checkServiceDriver,
  downloadAndInstallModule,
  fetchCommunityCatalog,
  fetchFilterCatalog,
  fetchGlobalAnnouncement,
  fetchReleaseNotes,
  getPatchOverview,
  installFilter,
  installModule,
  installWinusbDriver,
  isTauriRuntime,
  listSdFilters,
  listSdModules,
  onFileDrop,
  onPatchLog,
  openExternalUrl,
  openInExplorer,
  pickSoFile,
  readLogTail,
  removeFilter,
  removeModule,
  runApAction,
  runUipcAction,
  scanCameras,
  scanSdCards,
  syncLatestPilotDso,
  toggleModule,
} from "./api";
import { type Lang, MESSAGES, loadInitialLang } from "./i18n";
import { catalogText } from "./catalogI18n";
import {
  type CompatCheckResult,
  type CompatIssue,
  type ModuleVersionState,
  checkInstallCompat,
  collectUpdatableModules,
  planModuleUpdates,
  findLocalForOfficial,
  getEntryDisplayName,
  getTargetSoName,
  isOfficialModelSupported,
  resolveModuleVersionState,
  scanInstalledIssues,
} from "./moduleCompat";
import type {
  CameraDevice,
  CommunityCatalog,
  FilterCatalog,
  FilterCatalogEntry,
  GlobalAnnouncement,
  GuiUpdateInfo,
  InstalledFilterItem,
  OfficialModuleEntry,
  PatchOverview,
  PatchRunResult,
  PilotDsoUpdateInfo,
  PilotModuleItem,
  ReleaseNotesInfo,
  SdCardInfo,
  ServiceDriverStatus,
} from "./types";

type PageId =
  | "devices"
  | "modules"
  | "community"
  | "filters"
  | "logs"
  | "ap_patch"
  | "pilot_dso"
  | "uipc"
  | "settings";
type CommunityTab = "official" | "community" | "ports";

const APP_VERSION = "0.1.6";
const PILOT_REPO_URL = "https://github.com/Himpq/Pilot";

const BUILD_STACK = [
  { name: "Tauri v2", desc: "Desktop application shell & WebView2 runtime", descDe: "Desktop-Framework und WebView2-Laufzeitumgebung", url: "https://tauri.app" },
  { name: "React 18 + TypeScript + Vite", desc: "Frontend user interface", descDe: "Benutzeroberfläche", url: "https://react.dev" },
  { name: "Rust", desc: "Native Win32 disk/USB scanning, SHA-256 & process bridge", descDe: "Native Win32-Datenträger- und USB-Erkennung, SHA-256 und Prozessschnittstelle", url: "https://www.rust-lang.org" },
  { name: "Python 3.13 Embeddable", desc: "Portable runtime for official Pilot flash toolchain", descDe: "Portable Python-Laufzeitumgebung für die offiziellen Pilot-Schreibwerkzeuge", url: "https://www.python.org" },
  { name: "Sony-PMCA-RE + pyusb + libusb", desc: "USB MSC / service mode authentication & Jiritsu transport", descDe: "USB-Massenspeicher-/Service-Modus-Authentifizierung und Jiritsu-Transport", url: "https://github.com/ma1co/Sony-PMCA-RE" },
  { name: "libwdi", desc: "Built-in Windows WinUSB driver installer (LGPL)", descDe: "Integriertes Installationsprogramm für Windows-WinUSB-Treiber (LGPL)", url: "https://github.com/pbatard/libwdi" },
];

function fmtSize(bytes: number): string {
  if (bytes <= 0) return "0 B";
  const u = ["B", "KB", "MB", "GB"];
  let i = 0;
  let v = bytes;
  while (v >= 1024 && i < u.length - 1) {
    v /= 1024;
    i++;
  }
  return `${v.toFixed(i >= 2 ? 1 : 0)} ${u[i]}`;
}

function CatalogRefresh({ label, disabled, onRefresh }: {
  label: string;
  disabled: boolean;
  onRefresh: () => void;
}) {
  return (
    <button type="button" className="btn catalog-refresh" title={label}
      aria-label={label} disabled={disabled} onClick={onRefresh}>
      <svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor"
        strokeWidth="1.8" strokeLinecap="round" strokeLinejoin="round" aria-hidden="true">
        <path d="M20 10a8 8 0 1 0-.8 6M20 4v6h-6" />
      </svg>
    </button>
  );
}

function FilterCompare({
  beforeSrc,
  afterSrc,
  alt,
  labelRight,
  photographer,
  license,
  lang = "en",
  showLabels = false,
  onZoom,
}: {
  beforeSrc?: string;
  afterSrc?: string;
  alt: string;
  labelRight: string;
  photographer?: string;
  license?: string;
  lang?: Lang;
  showLabels?: boolean;
  onZoom?: () => void;
}) {
  const creditName = photographer?.trim().replace(/^[@©\s]+/, "");
  const t = MESSAGES[lang];
  const creditTitle = [
    t.filterPhotographer + creditName,
    license?.trim() && t.filterLicense + license.trim(),
  ].filter(Boolean).join("\n");
  const [pct, setPct] = useState(50);
  const boxRef = useRef<HTMLDivElement | null>(null);
  const draggingRef = useRef(false);
  const movedRef = useRef(false);
  const startXRef = useRef(0);

  const updatePct = (clientX: number) => {
    const el = boxRef.current;
    if (!el) return;
    const rect = el.getBoundingClientRect();
    if (rect.width <= 0) return;
    const next = Math.max(4, Math.min(96, ((clientX - rect.left) / rect.width) * 100));
    setPct(next);
  };

  if (!beforeSrc || !afterSrc) {
    return afterSrc ? (
      <img
        className="filter-preview-img"
        src={afterSrc}
        alt={alt}
        style={onZoom ? { cursor: "zoom-in" } : undefined}
        onClick={onZoom}
      />
    ) : (
      <div className="filter-preview-placeholder">{alt}</div>
    );
  }

  return (
    <div
      ref={boxRef}
      className={`compare-box ${onZoom ? "zoomable" : ""}`}
      onPointerDown={(e) => {
        const target = e.target as HTMLElement;
        const onHandle = target.closest(".compare-handle") !== null;
        draggingRef.current = onHandle || !onZoom;
        movedRef.current = false;
        startXRef.current = e.clientX;
        if (draggingRef.current) {
          e.currentTarget.setPointerCapture(e.pointerId);
          updatePct(e.clientX);
        }
      }}
      onPointerMove={(e) => {
        if (!draggingRef.current) return;
        if (Math.abs(e.clientX - startXRef.current) > 3) {
          movedRef.current = true;
        }
        updatePct(e.clientX);
      }}
      onPointerUp={(e) => {
        if (draggingRef.current) {
          draggingRef.current = false;
          try {
            e.currentTarget.releasePointerCapture(e.pointerId);
          } catch {
            // ignore
          }
          if (!movedRef.current && onZoom) {
            onZoom();
          }
        } else if (onZoom && !movedRef.current) {
          onZoom();
        }
      }}
    >
      <img className="compare-img" src={beforeSrc} alt={`${alt} (${t.filterStock})`} />
      <img
        className="compare-img"
        src={afterSrc}
        alt={alt}
        style={{ clipPath: `inset(0 0 0 ${pct}%)` }}
      />
      <div className="compare-divider" style={{ left: `${pct}%` }}>
        <div className="compare-handle" title={t.filterDragCompare}>
          ↔
        </div>
      </div>
      {showLabels && (
        <>
          <span className="compare-label left">{t.filterStock}</span>
          <span className="compare-label right">{labelRight}</span>
        </>
      )}
      {creditName && (
        <span className="compare-credit" title={creditTitle}>
          © {creditName}
        </span>
      )}
    </div>
  );
}

export function App() {
  const inTauri = isTauriRuntime();
  const [lang, setLang] = useState<Lang>(loadInitialLang);
  const t = MESSAGES[lang];

  const changeLang = (next: Lang) => {
    setLang(next);
    try {
      localStorage.setItem("pilot-gui-lang", next);
    } catch {
      // ignore
    }
  };

  const [page, setPage] = useState<PageId>(import.meta.env.VITE_LOCAL_MARKET ? "filters" : "modules");
  const [sdCards, setSdCards] = useState<SdCardInfo[]>([]);
  const [cameras, setCameras] = useState<CameraDevice[]>([]);
  const [camLoading, setCamLoading] = useState(false);
  const [drive, setDrive] = useState<string>("");
  const [modules, setModules] = useState<PilotModuleItem[]>([]);
  const [logSource, setLogSource] = useState("__main__");
  const [logFilter, setLogFilter] = useState("");
  const [logText, setLogText] = useState("");
  const [busy, setBusy] = useState(false);
  const [filterCatalog, setFilterCatalog] = useState<FilterCatalog | null>(null);
  const [filterLoading, setFilterLoading] = useState(false);
  const [featuredMode, setFeaturedMode] = useState(true);
  const previewPair = (entry: FilterCatalogEntry) =>
    (featuredMode && entry.featuredPreview) || {
      photographer: filterCatalog?.basePhotographer, license: filterCatalog?.baseLicense,
      beforeDataUrl: filterCatalog?.basePreviewDataUrl, afterDataUrl: entry.previewDataUrl,
    };
  const [series, setSeries] = useState("");
  const seriesCounts = useMemo(() => {
    const counts = new Map<string, number>();
    for (const item of filterCatalog?.filters ?? []) {
      const key = item.series?.trim() || "";
      counts.set(key, (counts.get(key) ?? 0) + 1);
    }
    return counts;
  }, [filterCatalog]);
  const [filterQuery, setFilterQuery] = useState("");
  const [installedFilters, setInstalledFilters] = useState<InstalledFilterItem[]>([]);
  const [filterBusyId, setFilterBusyId] = useState<string | null>(null);
  const [zoomedFilter, setZoomedFilter] = useState<FilterCatalogEntry | null>(null);
  const [zoomedImg, setZoomedImg] = useState<{ title: string; url: string } | null>(null);

  useEffect(() => {
    if (!zoomedFilter && !zoomedImg) return;
    const onKey = (e: KeyboardEvent) => {
      if (e.key === "Escape") {
        setZoomedFilter(null);
        setZoomedImg(null);
      }
    };
    window.addEventListener("keydown", onKey);
    return () => window.removeEventListener("keydown", onKey);
  }, [zoomedFilter, zoomedImg]);
  const [statusMsg, setStatusMsg] = useState<{ err?: boolean; text: string }>({
    text: MESSAGES[loadInitialLang()].ready,
  });

  // Patcher state
  const [selectedModelId, setSelectedModelId] = useState<string>(() => {
    try {
      return localStorage.getItem("pilot-gui-model") || "a6700";
    } catch {
      return "a6700";
    }
  });
  const [patchInfo, setPatchInfo] = useState<PatchOverview | null>(null);
  const [patchBusy, setPatchBusy] = useState<string | null>(null);
  const [apResult, setApResult] = useState<PatchRunResult | null>(null);
  const [uipcResult, setUipcResult] = useState<PatchRunResult | null>(null);
  const [apLog, setApLog] = useState<string>("");
  const [uipcLog, setUipcLog] = useState<string>("");
  const [apAdvOpen, setApAdvOpen] = useState(false);
  const [uipcAdvOpen, setUipcAdvOpen] = useState(false);
  const [guiUpdate, setGuiUpdate] = useState<GuiUpdateInfo | null>(null);
  const [guiUpdateChecking, setGuiUpdateChecking] = useState(false);
  const [guiUpdating, setGuiUpdating] = useState(false);
  const [dsoUpdate, setDsoUpdate] = useState<PilotDsoUpdateInfo | null>(null);
  const [dsoAutoSynced, setDsoAutoSynced] = useState<{
    soname: string;
    version: string;
    notes: string;
  } | null>(null);
  const [dsoBannerDismissed, setDsoBannerDismissed] = useState(false);
  const [announcement, setAnnouncement] = useState<GlobalAnnouncement | null>(null);
  const [releaseModal, setReleaseModal] = useState<{
    id?: string;
    name: string;
    version?: string;
    preview?: string;
    soName?: string;
    models?: string[];
    requires?: string[];
    author?: string;
    notes?: string;
    fallbackDesc?: string;
    releasesUrl?: string;
    loading: boolean;
    error?: string;
    info?: ReleaseNotesInfo;
  } | null>(null);
  const releaseCacheRef = useRef<Map<string, ReleaseNotesInfo>>(new Map());
  const [confirmModal, setConfirmModal] = useState<{
    title: string;
    message: string;
    danger?: boolean;
    onConfirm: () => void;
  } | null>(null);
  const apLogRef = useRef<HTMLPreElement | null>(null);
  const uipcLogRef = useRef<HTMLPreElement | null>(null);

  // Community catalog state
  const [catalog, setCatalog] = useState<CommunityCatalog | null>(null);
  const [commLoading, setCommLoading] = useState(false);
  const [commTab, setCommTab] = useState<CommunityTab>("official");
  const [commQuery, setCommQuery] = useState("");
  const [downloadingId, setDownloadingId] = useState<string | null>(null);
  const [compatModal, setCompatModal] = useState<{
    target: OfficialModuleEntry;
    targetDisplayName: string;
    targetSo?: string;
    compat: CompatCheckResult;
  } | null>(null);
  const [replaceModal, setReplaceModal] = useState<{
    fileName: string;
    localVersion: string;
    localSource: string;
    localSha: string;
    remoteVersion: string;
    remoteSha: string;
    isDowngrade: boolean;
    onConfirm: () => void;
  } | null>(null);
  const [dragHover, setDragHover] = useState(false);
  const [driverStatus, setDriverStatus] = useState<ServiceDriverStatus | null>(null);
  const [driverBusy, setDriverBusy] = useState(false);

  const activeSd = useMemo(
    () => sdCards.find((s) => s.drive === drive) ?? sdCards[0],
    [sdCards, drive]
  );

  const refreshAll = useCallback(async () => {
    if (!inTauri) return;
    setBusy(true);
    try {
      const cards = await scanSdCards();
      setSdCards(cards);
      if (cards.length > 0) {
        const pick =
          cards.find((c) => c.drive === drive) ??
          cards.find((c) => c.hasPilot) ??
          cards[0];
        setDrive(pick.drive);
        if (pick.hasPilot) {
          setModules(await listSdModules(pick.drive));
        } else {
          setModules([]);
        }
        setStatusMsg({ text: t.connectedDrive(pick.drive, pick.label) });
      } else {
        setDrive("");
        setModules([]);
        setStatusMsg({ text: t.noSdCard });
      }
    } catch (e) {
      setStatusMsg({ err: true, text: String(e) });
    } finally {
      setBusy(false);
    }

    setCamLoading(true);
    scanCameras()
      .then((cams) => setCameras(cams))
      .catch(() => setCameras([]))
      .finally(() => setCamLoading(false));

    checkServiceDriver()
      .then((st) => setDriverStatus(st))
      .catch(() => setDriverStatus(null));
  }, [inTauri, drive, t]);

  const loadPatchOverview = useCallback(
    async (modelOverride?: string) => {
      if (!inTauri) return;
      const targetModel = modelOverride ?? selectedModelId;
      try {
        const info = await getPatchOverview(targetModel);
        setPatchInfo(info);
        if (info.activeModelId && info.activeModelId !== targetModel) {
          setSelectedModelId(info.activeModelId);
        }
      } catch (e) {
        setStatusMsg({ err: true, text: String(e) });
      }
    },
    [inTauri, selectedModelId]
  );

  const changeTargetModel = useCallback(
    (nextId: string) => {
      setSelectedModelId(nextId);
      setApResult(null);
      setUipcResult(null);
      setApLog("");
      setUipcLog("");
      try {
        localStorage.setItem("pilot-gui-model", nextId);
      } catch {
        // ignore
      }
      void loadPatchOverview(nextId);
    },
    [loadPatchOverview]
  );

  const detectedUsbCam = useMemo(
    () => cameras.find((c) => !!c.matchedModelId) ?? null,
    [cameras]
  );
  const detectedUsbProfile = useMemo(() => {
    if (!detectedUsbCam?.matchedModelId) return null;
    return (
      patchInfo?.models.find((m) => m.id === detectedUsbCam.matchedModelId) ?? null
    );
  }, [detectedUsbCam, patchInfo]);
  const usbModelMismatch = useMemo(() => {
    if (!detectedUsbCam?.matchedModelId) return false;
    return detectedUsbCam.matchedModelId !== selectedModelId;
  }, [detectedUsbCam, selectedModelId]);
  const activeDsoSoname = patchInfo?.ap.dsoSoname || "pilot.so";
  const activeDsoPath = patchInfo?.ap.dsoPath || "/usr/lib/pilot.so";
  const activeModelLabel = patchInfo?.ap.model || selectedModelId.toUpperCase();

  const loadCommunity = useCallback(async () => {
    if (!inTauri) return;
    setCommLoading(true);
    try {
      const data = await fetchCommunityCatalog();
      setCatalog(data);
    } catch (e) {
      setStatusMsg({ err: true, text: String(e) });
    } finally {
      setCommLoading(false);
    }
  }, [inTauri]);

  useEffect(() => {
    if ((page === "community" || page === "modules") && !catalog && !commLoading) {
      void loadCommunity();
    }
  }, [page, catalog, commLoading, loadCommunity]);

  const loadFilters = useCallback(async () => {
    if (!inTauri) return;
    setFilterLoading(true);
    try {
      const data = await fetchFilterCatalog();
      setFilterCatalog(data);
      setSeries("");
      if (activeSd?.drive) {
        const inst = await listSdFilters(activeSd.drive);
        setInstalledFilters(inst);
      } else {
        setInstalledFilters([]);
      }
    } catch (e) {
      setStatusMsg({ err: true, text: String(e) });
    } finally {
      setFilterLoading(false);
    }
  }, [inTauri, activeSd?.drive]);

  useEffect(() => {
    if (page === "filters" && !filterCatalog && !filterLoading) {
      void loadFilters();
    }
  }, [page, filterCatalog, filterLoading, loadFilters]);

  useEffect(() => {
    if (page === "filters" && inTauri && activeSd?.drive) {
      listSdFilters(activeSd.drive)
        .then(setInstalledFilters)
        .catch(() => setInstalledFilters([]));
    } else if (!activeSd?.drive) {
      setInstalledFilters([]);
    }
  }, [page, inTauri, activeSd?.drive]);

  const handleInstallFilter = async (entry: FilterCatalogEntry) => {
    if (!activeSd?.drive) return;
    setFilterBusyId(entry.id);
    try {
      const next = await installFilter(activeSd.drive, entry.id);
      setInstalledFilters(next);
      setStatusMsg({ text: t.filterInstalledToast(entry.name, activeSd.drive) });
    } catch (e) {
      setStatusMsg({ err: true, text: String(e) });
    } finally {
      setFilterBusyId(null);
    }
  };

  const handleRemoveFilter = async (entry: FilterCatalogEntry) => {
    if (!activeSd?.drive) return;
    setFilterBusyId(entry.id);
    try {
      const next = await removeFilter(activeSd.drive, entry.name);
      setInstalledFilters(next);
      setStatusMsg({ text: t.filterRemovedToast(entry.name) });
    } catch (e) {
      setStatusMsg({ err: true, text: String(e) });
    } finally {
      setFilterBusyId(null);
    }
  };

  const activeDriveRef = useRef<string>("");
  const pageRef = useRef<PageId>(page);
  const tRef = useRef(t);
  useEffect(() => {
    activeDriveRef.current = activeSd?.drive ?? "";
  }, [activeSd]);
  useEffect(() => {
    pageRef.current = page;
  }, [page]);
  useEffect(() => {
    tRef.current = t;
  }, [t]);

  useEffect(() => {
    if (!inTauri) return;
    let alive = true;
    let unlisten: (() => void) | null = null;
    onFileDrop({
      onEnter: () => {
        if (alive && pageRef.current === "modules" && activeDriveRef.current) {
          setDragHover(true);
        }
      },
      onLeave: () => {
        if (alive) setDragHover(false);
      },
      onDrop: async (paths) => {
        if (!alive) return;
        setDragHover(false);
        if (pageRef.current !== "modules") return;
        const targetDrive = activeDriveRef.current;
        if (!targetDrive) {
          setStatusMsg({ err: true, text: tRef.current.dropNoSd });
          return;
        }
        const soFiles = paths.filter((p) => p.toLowerCase().endsWith(".so"));
        if (soFiles.length === 0) {
          setStatusMsg({ err: true, text: tRef.current.dropOnlySo });
          return;
        }
        setBusy(true);
        try {
          let updated: PilotModuleItem[] = [];
          for (const f of soFiles) {
            updated = await installModule(targetDrive, f, true);
          }
          setModules(updated);
          const label =
            soFiles.length === 1
              ? soFiles[0].split(/[\\/]/).pop() ?? ""
              : tRef.current.droppedCount(soFiles.length);
          setStatusMsg({ text: tRef.current.droppedMod(label) });
        } catch (e) {
          setStatusMsg({ err: true, text: String(e) });
        } finally {
          setBusy(false);
        }
      },
    }).then((fn) => {
      if (alive) unlisten = fn;
      else fn();
    });
    return () => {
      alive = false;
      if (unlisten) unlisten();
    };
  }, [inTauri]);

  useEffect(() => {
    refreshAll();
    loadPatchOverview();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  useEffect(() => {
    if (!inTauri) return;
    let active = true;
    let unlisten: (() => void) | null = null;
    onPatchLog((ev) => {
      if (!active) return;
      if (ev.stream === "usb-state") {
        void scanCameras().then(
          (cams) => { if (active) setCameras(cams); },
          () => { if (active) setCameras([]); }
        );
      }
      if (ev.target === "ap_patch") {
        setApLog((prev) => (prev ? `${prev}\n${ev.line}` : ev.line));
      } else if (ev.target === "uipc") {
        setUipcLog((prev) => (prev ? `${prev}\n${ev.line}` : ev.line));
      }
    }).then((fn) => {
      if (active) unlisten = fn;
      else fn();
    });
    return () => {
      active = false;
      if (unlisten) unlisten();
    };
  }, [inTauri]);

  useEffect(() => {
    if (apLogRef.current) {
      apLogRef.current.scrollTop = apLogRef.current.scrollHeight;
    }
  }, [apLog]);

  useEffect(() => {
    if (uipcLogRef.current) {
      uipcLogRef.current.scrollTop = uipcLogRef.current.scrollHeight;
    }
  }, [uipcLog]);

  const selectDrive = async (nextDrive: string) => {
    setDrive(nextDrive);
    const card = sdCards.find((c) => c.drive === nextDrive);
    if (card?.hasPilot) {
      try {
        setModules(await listSdModules(nextDrive));
        setStatusMsg({ text: t.switchedDrive(nextDrive) });
      } catch (e) {
        setModules([]);
        setStatusMsg({ err: true, text: String(e) });
      }
    } else {
      setModules([]);
    }
  };

  const loadLog = useCallback(
    async (d: string, src: string) => {
      if (!inTauri || !d) return;
      try {
        setLogText(await readLogTail(d, src === "__main__" ? null : src, 250));
      } catch (e) {
        setLogText(String(e));
      }
    },
    [inTauri]
  );

  useEffect(() => {
    if (page === "logs" && activeSd?.hasPilot) {
      loadLog(activeSd.drive, logSource);
    }
  }, [page, activeSd, logSource, loadLog]);

  const onToggle = async (m: PilotModuleItem) => {
    if (!activeSd) return;
    setBusy(true);
    try {
      const updated = await toggleModule(activeSd.drive, m.name, !m.enabled);
      setModules(updated);
      setStatusMsg({
        text: !m.enabled ? t.toggledOn(m.name) : t.toggledOff(m.name),
      });
    } catch (e) {
      setStatusMsg({ err: true, text: String(e) });
    } finally {
      setBusy(false);
    }
  };

  const onRemove = (m: PilotModuleItem) => {
    if (!activeSd || busy) return;
    const targetDrive = activeSd.drive;
    setConfirmModal({
      title: t.deleteTitle,
      message: t.deleteConfirm(targetDrive, m.name),
      danger: true,
      onConfirm: async () => {
        setConfirmModal(null);
        setBusy(true);
        try {
          const updated = await removeModule(targetDrive, m.name);
          setModules(updated);
          setStatusMsg({ text: t.deletedMod(m.name) });
        } catch (e) {
          setStatusMsg({ err: true, text: String(e) });
        } finally {
          setBusy(false);
        }
      },
    });
  };

  const onInstall = async () => {
    if (!activeSd) return;
    try {
      const src = await pickSoFile();
      if (!src) return;
      setBusy(true);
      const updated = await installModule(activeSd.drive, src, true);
      setModules(updated);
      setStatusMsg({ text: t.importedMod(src.split(/[\\/]/).pop() ?? src) });
    } catch (e) {
      setStatusMsg({ err: true, text: String(e) });
    } finally {
      setBusy(false);
    }
  };

  const onBackup = async () => {
    if (!activeSd) return;
    try {
      const p = await backupModulesJson(activeSd.drive);
      setStatusMsg({ text: t.backedUp(p) });
    } catch (e) {
      setStatusMsg({ err: true, text: String(e) });
    }
  };

  const extractForeignStagingDetails = (output?: string): string[] => {
    if (!output) return [];
    const items: string[] = [];
    const re = /(\/tmp\/jiritsu\/[^\s;]+)\s+contains an unrecognized file\s*\(([^)]+)\)/g;
    let m: RegExpExecArray | null;
    while ((m = re.exec(output)) !== null) {
      items.push(`${m[1]} (${m[2]})`);
    }
    return items;
  };

  const runApNow = async (action: ApAction) => {
    if (!inTauri || patchBusy) return;
    setPatchBusy(`ap:${action}`);
    setApLog("");
    setStatusMsg({ text: t.runningAp(action) });
    try {
      const res = await runApAction(action, selectedModelId);
      setApResult(res);
      setStatusMsg({ err: !res.ok, text: res.summary });
      if (res.detectedState === "staging_exists" || res.detectedState === "foreign_staging") {
        setApAdvOpen(true);
      }
      if (action === "prepare_ap") {
        void loadPatchOverview();
      }
    } catch (e) {
      setStatusMsg({ err: true, text: String(e) });
      setApLog((prev) => (prev ? `${prev}\nERROR: ${String(e)}` : `ERROR: ${String(e)}`));
    } finally {
      setPatchBusy(null);
    }
  };

  const execAp = (action: ApAction, confirmText?: string) => {
    if (!inTauri || patchBusy) return;
    const isWriteAction =
      action === "install" ||
      action === "restore" ||
      action === "update_pilot" ||
      action === "full_uninstall";
    if (isWriteAction && usbModelMismatch && detectedUsbCam) {
      setStatusMsg({
        err: true,
        text: t.usbMismatchBlocked(
          detectedUsbProfile?.camera ?? detectedUsbCam.name,
          activeModelLabel
        ),
      });
      return;
    }
    if (confirmText) {
      setConfirmModal({
        title: t.confirmApTitle,
        message: confirmText,
        danger: true,
        onConfirm: () => {
          setConfirmModal(null);
          void runApNow(action);
        },
      });
      return;
    }
    void runApNow(action);
  };

  const runCheckGuiUpdate = async (silent = false) => {
    if (!inTauri || guiUpdateChecking) return;
    setGuiUpdateChecking(true);
    try {
      const info = await checkGuiUpdate(APP_VERSION);
      setGuiUpdate(info);
      if (!silent) {
        setStatusMsg({
          text: info.hasUpdate ? t.guiUpdateAvailable(info.latestVersion) : t.guiUpToDate,
        });
      }
    } catch (e) {
      if (!silent) {
        setStatusMsg({ err: true, text: String(e) });
      }
    } finally {
      setGuiUpdateChecking(false);
    }
  };

  const runApplyGuiUpdate = async () => {
    if (!inTauri || !guiUpdate || guiUpdating) return;
    setGuiUpdating(true);
    setStatusMsg({ text: t.applyingGuiUpdate });
    try {
      await applyGuiUpdate(guiUpdate.downloadUrl, guiUpdate.sha256, guiUpdate.sizeBytes);
    } catch (e) {
      setStatusMsg({ err: true, text: String(e) });
      setGuiUpdating(false);
    }
  };

  useEffect(() => {
    if (!inTauri) return;
    void runCheckGuiUpdate(true);
    void (async () => {
      try {
        const ann = await fetchGlobalAnnouncement();
        if (!ann) return;
        const dismissedId = localStorage.getItem("pilot_dismissed_announcement_id");
        if (!ann.dismissible || dismissedId !== ann.id) {
          setAnnouncement(ann);
        }
      } catch {
        // Offline or missing announcement.json — ignore silently.
      }
    })();
  }, []);

  useEffect(() => {
    if (!inTauri || !selectedModelId) return;
    let cancelled = false;
    setDsoUpdate(null);
    setDsoAutoSynced(null);
    setDsoBannerDismissed(false);
    void (async () => {
      try {
        const info = await checkPilotDsoUpdate(selectedModelId);
        if (cancelled) return;
        setDsoUpdate(info);
        if (info.hasUpdate) {
          try {
            const syncRes = await syncLatestPilotDso(selectedModelId);
            if (cancelled) return;
            if (syncRes.ok) {
              setDsoAutoSynced({
                soname: info.dsoSoname,
                version: info.latestVersion || info.releaseTag,
                notes: info.notes,
              });
              setDsoUpdate({ ...info, hasUpdate: false, currentSha256: info.latestSha256 });
              void loadPatchOverview();
            }
          } catch {
            // Keep dsoUpdate.hasUpdate = true so user can retry manually from banner.
          }
        }
      } catch {
        // Offline or no pilot.json for this model — ignore silently.
      }
    })();
    return () => {
      cancelled = true;
    };
  }, [selectedModelId]);

  const openReleaseModal = (opts: {
    id?: string;
    name: string;
    version?: string;
    preview?: string;
    soName?: string;
    models?: string[];
    requires?: string[];
    author?: string;
    notes?: string;
    repoUrl?: string;
    releaseTag?: string;
    releasesUrl?: string;
    fallbackDesc?: string;
  }) => {
    const repoOrRel = opts.repoUrl || opts.releasesUrl || "";
    const cacheKey = `${repoOrRel}#${opts.releaseTag || opts.releasesUrl || "latest"}`;
    const cached = releaseCacheRef.current.get(cacheKey);
    if (cached) {
      setReleaseModal({
        id: opts.id,
        name: opts.name,
        version: opts.version,
        preview: opts.preview,
        soName: opts.soName,
        models: opts.models,
        requires: opts.requires,
        author: opts.author,
        notes: opts.notes,
        fallbackDesc: opts.fallbackDesc,
        releasesUrl: cached.htmlUrl || opts.releasesUrl || opts.repoUrl,
        loading: false,
        info: cached,
      });
      return;
    }
    setReleaseModal({
      id: opts.id,
      name: opts.name,
      version: opts.version,
      preview: opts.preview,
      soName: opts.soName,
      models: opts.models,
      requires: opts.requires,
      author: opts.author,
      notes: opts.notes,
      fallbackDesc: opts.fallbackDesc,
      releasesUrl: opts.releasesUrl || opts.repoUrl,
      loading: !!inTauri && !!repoOrRel,
      error: undefined,
    });
    if (!inTauri || !repoOrRel) return;
    void (async () => {
      try {
        const info = await fetchReleaseNotes(repoOrRel, opts.releaseTag, opts.releasesUrl);
        releaseCacheRef.current.set(cacheKey, info);
        setReleaseModal((prev) =>
          prev && prev.name === opts.name
            ? {
                ...prev,
                loading: false,
                releasesUrl: info.htmlUrl || prev.releasesUrl,
                info,
              }
            : prev
        );
      } catch (e) {
        setReleaseModal((prev) =>
          prev && prev.name === opts.name
            ? { ...prev, loading: false, error: String(e) }
            : prev
        );
      }
    })();
  };

  const syncPilotNow = async () => {
    if (!inTauri || patchBusy) return;
    setPatchBusy("ap:sync_pilot");
    setApLog("");
    setStatusMsg({ text: t.btnSyncPilotDso(activeDsoSoname) });
    try {
      const res = await syncLatestPilotDso(selectedModelId);
      setStatusMsg({ err: !res.ok, text: res.summary });
      if (res.ok && dsoUpdate?.hasUpdate) {
        setDsoAutoSynced({
          soname: dsoUpdate.dsoSoname,
          version: dsoUpdate.latestVersion || dsoUpdate.releaseTag,
          notes: dsoUpdate.notes,
        });
        setDsoUpdate({ ...dsoUpdate, hasUpdate: false, currentSha256: dsoUpdate.latestSha256 });
      }
      void loadPatchOverview();
    } catch (e) {
      setStatusMsg({ err: true, text: String(e) });
      setApLog((prev) => (prev ? `${prev}\nERROR: ${String(e)}` : `ERROR: ${String(e)}`));
    } finally {
      setPatchBusy(null);
    }
  };

  const runUipcNow = async (action: UipcAction) => {
    if (!inTauri || patchBusy) return;
    setPatchBusy(`uipc:${action}`);
    setUipcLog("");
    setStatusMsg({ text: t.runningCp(action) });
    try {
      const res = await runUipcAction(action, selectedModelId);
      setUipcResult(res);
      setStatusMsg({ err: !res.ok, text: res.summary });
      if (
        res.detectedState === "staging_exists" ||
        res.detectedState === "foreign_staging" ||
        res.detectedState === "danger"
      ) {
        setUipcAdvOpen(true);
      }
    } catch (e) {
      setStatusMsg({ err: true, text: String(e) });
      setUipcLog((prev) => (prev ? `${prev}\nERROR: ${String(e)}` : `ERROR: ${String(e)}`));
    } finally {
      setPatchBusy(null);
    }
  };

  const execUipc = (action: UipcAction, confirmText?: string) => {
    if (!inTauri || patchBusy) return;
    const isWriteAction =
      action === "cp_install" ||
      action === "cp_restore" ||
      action === "cp_repair_restore";
    if (isWriteAction && usbModelMismatch && detectedUsbCam) {
      setStatusMsg({
        err: true,
        text: t.usbMismatchBlocked(
          detectedUsbProfile?.camera ?? detectedUsbCam.name,
          activeModelLabel
        ),
      });
      return;
    }
    if (confirmText) {
      setConfirmModal({
        title: t.confirmCpTitle,
        message: confirmText,
        danger: true,
        onConfirm: () => {
          setConfirmModal(null);
          void runUipcNow(action);
        },
      });
      return;
    }
    void runUipcNow(action);
  };

  const apBadge = useMemo(() => {
    const st = apResult?.detectedState;
    if (!st) return { cls: "muted", text: t.bUnchecked };
    if (st === "patched") return { cls: "ok", text: t.bInstalled };
    if (st === "prepared" || st === "baseline") return { cls: "ok", text: t.bWritable };
    if (st === "patched_pilot_mismatch") return { cls: "warn", text: t.bPilotMismatch };
    if (st === "writer_ok") return { cls: "ok", text: t.bSelfTestOk };
    if (st === "unknown") return { cls: "danger", text: t.bMismatch };
    if (st === "cleaned") return { cls: "muted", text: t.bCleaned };
    return { cls: "danger", text: t.bError };
  }, [apResult, t]);

  const uipcBadge = useMemo(() => {
    const st = uipcResult?.detectedState;
    if (!st) return { cls: "muted", text: t.bUnchecked };
    if (st === "patched") return { cls: "ok", text: t.bInstalled };
    if (st === "baseline" || st === "mixed_safe") return { cls: "ok", text: t.bWritable };
    if (st === "writer_ok") return { cls: "ok", text: t.bSelfTestOk };
    if (st === "danger") return { cls: "danger", text: t.bNeedRepair };
    if (st === "unknown") return { cls: "danger", text: t.bMismatch };
    if (st === "cleaned") return { cls: "muted", text: t.bCleaned };
    return { cls: "danger", text: t.bError };
  }, [uipcResult, t]);

  const filteredLog = useMemo(() => {
    if (!logFilter.trim()) return logText;
    const kw = logFilter.trim().toLowerCase();
    return logText
      .split("\n")
      .filter((l) => l.toLowerCase().includes(kw))
      .join("\n");
  }, [logText, logFilter]);

  const enabledCount = modules.filter((m) => m.enabled).length;
  const installedShaMap = useMemo(() => {
    const map = new Map<string, string>();
    for (const m of modules) {
      if (m.onDisk) {
        map.set(m.name, (m.sha256 || "").toLowerCase());
      }
    }
    return map;
  }, [modules]);
  const installedByFile = useMemo(() => {
    const map = new Map<string, PilotModuleItem>();
    for (const m of modules) {
      map.set(m.name, m);
    }
    return map;
  }, [modules]);
  const installedIssues = useMemo(() => {
    if (!activeSd || !catalog?.officialModules) {
      return { issues: [], actionQueue: [], enableFiles: [] };
    }
    return scanInstalledIssues(
      modules,
      catalog.officialModules,
      selectedModelId,
      lang
    );
  }, [activeSd, catalog, modules, selectedModelId, lang]);
  const updatableModules = useMemo(() => {
    if (!activeSd || !catalog?.officialModules) return [];
    return collectUpdatableModules(
      modules,
      catalog.officialModules,
      selectedModelId
    );
  }, [activeSd, catalog, modules, selectedModelId]);

  const formatCompatIssue = (issue: CompatIssue): string => {
    switch (issue.kind) {
      case "missing_dep":
        return t.compatMissingDep(
          issue.sourceName,
          issue.targetLabel,
          issue.requiredVersion
        );
      case "disabled_dep":
        return t.compatDisabledDep(issue.sourceName, issue.targetLabel);
      case "compat_outdated":
        return t.compatOutdated(
          issue.sourceName,
          issue.targetLabel,
          issue.currentVersion || "?",
          issue.requiredVersion || "?",
          issue.reason
        );
      case "compat_unknown":
        return t.compatUnknown(
          issue.sourceName,
          issue.targetLabel,
          issue.requiredVersion || "?",
          issue.reason
        );
      case "reverse_compat":
        return t.compatReverse(
          issue.sourceName,
          issue.targetLabel,
          issue.currentVersion || "?",
          issue.requiredVersion || "?",
          issue.reason
        );
    }
  };

  const openUrl = (url: string) => {
    if (!url) return;
    openExternalUrl(url).catch((e) => setStatusMsg({ err: true, text: String(e) }));
  };

  const onDirectInstall = async (
    id: string,
    label: string,
    downloadUrl: string,
    sha256?: string,
    fileName?: string,
    version?: string,
    moduleId?: string
  ) => {
    if (!activeSd || downloadingId) return;
    setDownloadingId(id);
    setStatusMsg({ text: t.downloadingMsg(label) });
    try {
      const updated = await downloadAndInstallModule(
        activeSd.drive,
        downloadUrl,
        sha256 ?? "",
        fileName,
        version,
        moduleId
      );
      setModules(updated);
      setStatusMsg({ text: t.installedMsg(label, activeSd.drive) });
    } catch (e) {
      setStatusMsg({ err: true, text: String(e) });
    } finally {
      setDownloadingId(null);
    }
  };

  const runModuleQueue = async (
    entries: OfficialModuleEntry[],
    enableFiles: string[],
    startMsg?: string
  ) => {
    if (!activeSd || downloadingId) return;
    const total = entries.length + enableFiles.length;
    if (total === 0) return;
    setDownloadingId(entries[0]?.id ?? "__batch__");
    if (startMsg) setStatusMsg({ text: startMsg });
    try {
      let latestModules = modules;
      for (const so of enableFiles) {
        latestModules = await toggleModule(activeSd.drive, so, true);
        setModules(latestModules);
      }
      let idx = 0;
      for (const entry of entries) {
        idx += 1;
        const name = getEntryDisplayName(entry, lang);
        const targetSo = getTargetSoName(entry, selectedModelId);
        setStatusMsg({ text: t.updatingAllMsg(idx, entries.length, name) });
        latestModules = await downloadAndInstallModule(
          activeSd.drive,
          entry.downloadUrl!,
          entry.sha256 ?? "",
          targetSo,
          entry.version,
          entry.id
        );
        setModules(latestModules);
      }
      setStatusMsg({
        text:
          entries.length === 1 && enableFiles.length === 0
            ? t.installedMsg(getEntryDisplayName(entries[0], lang), activeSd.drive)
            : t.updatedAllDone(entries.length + enableFiles.length),
      });
    } catch (e) {
      setStatusMsg({ err: true, text: String(e) });
    } finally {
      setDownloadingId(null);
    }
  };

  const onUpdateAll = () => {
    if (!activeSd || downloadingId || !catalog) return;
    const plan = planModuleUpdates(updatableModules, modules, catalog.officialModules, selectedModelId, lang);
    const details = plan.issues.map(formatCompatIssue);
    if (plan.blocked.length) {
      setStatusMsg({ err: true, text: [t.batchBlocked(plan.blocked.join(", ")), ...details].join("\n") });
      return;
    }
    const run = () => void runModuleQueue(plan.actionQueue, plan.enableFiles);
    if (!details.length) return run();
    setConfirmModal({
      title: t.compatModalTitle,
      message: [...details, "", t.batchPlan, ...plan.actionQueue.map(m =>
        getEntryDisplayName(m, lang) + " " + m.version)].join("\n"),
      onConfirm: () => { setConfirmModal(null); run(); },
    });
  };

  const onOfficialInstallClick = (
    m: OfficialModuleEntry,
    displayName: string,
    targetSo: string | undefined,
    localItem: PilotModuleItem | undefined,
    verState: ModuleVersionState
  ) => {
    if (!activeSd || downloadingId) return;
    const proceed = () => {
      const compat = checkInstallCompat(
        m,
        modules,
        catalog?.officialModules ?? [],
        selectedModelId,
        lang
      );
      if (compat.issues.length === 0) {
        void onDirectInstall(
          m.id,
          displayName,
          m.downloadUrl!,
          m.sha256,
          targetSo,
          m.version,
          m.id
        );
        return;
      }
      setCompatModal({
        target: m,
        targetDisplayName: displayName,
        targetSo,
        compat,
      });
    };

    if (
      localItem &&
      localItem.onDisk &&
      (verState.status === "local_newer" ||
        verState.status === "local_same_custom" ||
        verState.status === "local_unknown")
    ) {
      setReplaceModal({
        fileName: targetSo || localItem.name,
        localVersion: verState.localVersion,
        localSource: localItem.versionSource,
        localSha: (localItem.sha256 || "").toLowerCase(),
        remoteVersion: m.version,
        remoteSha: (m.sha256 || "").toLowerCase(),
        isDowngrade: verState.status === "local_newer",
        onConfirm: () => {
          setReplaceModal(null);
          proceed();
        },
      });
      return;
    }

    proceed();
  };

  const onInstallWinusb = () => {
    if (!inTauri || driverBusy) return;
    setConfirmModal({
      title: t.driverConfirmTitle,
      message: t.driverConfirmMsg,
      onConfirm: async () => {
        setConfirmModal(null);
        setDriverBusy(true);
        setStatusMsg({ text: t.driverInstalling });
        try {
          const st = await installWinusbDriver();
          setDriverStatus(st);
          setStatusMsg({ text: st.status === "ok" ? t.driverInstallDone : t.driverUnconfirmed });
        } catch (e) {
          setStatusMsg({ err: true, text: String(e) });
        } finally {
          setDriverBusy(false);
        }
      },
    });
  };

  return (
    <div className="shell" lang={lang}>
      {/* Left navigation */}
      <aside className="nav">
        <div className="nav-brand">
          <span>
            <em>Pilot</em> Manager
          </span>
        </div>

        <div style={{ padding: "0 12px 10px" }}>
          <div className="nav-group" style={{ padding: "0 0 4px" }}>
            {t.targetModelLabel}
          </div>
          <select
            className="select"
            style={{ width: "100%", fontSize: 12 }}
            value={selectedModelId}
            disabled={!!patchBusy}
            onChange={(e) => changeTargetModel(e.target.value)}
          >
            {(patchInfo?.models.length
              ? patchInfo.models
              : [
                  {
                    id: "a6700",
                    camera: "Sony ILCE-6700",
                    firmware: "2.00",
                  },
                ]
            ).map((m) => (
              <option key={m.id} value={m.id}>
                {m.camera.replace(/^Sony\s+/, "")} ({m.firmware})
              </option>
            ))}
          </select>
        </div>

        <div className="nav-group">{t.navGeneral}</div>
        <button
          className={`nav-item ${page === "devices" ? "active" : ""}`}
          onClick={() => setPage("devices")}
        >
          <span>{t.navDevices}</span>
          <span className="nav-pill">{sdCards.length}</span>
        </button>
        <button
          className={`nav-item ${page === "modules" ? "active" : ""}`}
          onClick={() => setPage("modules")}
        >
          <span>{t.navModules}</span>
          <span className="nav-pill">
            {enabledCount}/{modules.length}
          </span>
        </button>
        <button
          className={`nav-item ${page === "community" ? "active" : ""}`}
          onClick={() => setPage("community")}
        >
          <span>{t.navCommunity}</span>
        </button>
        <button
          className={`nav-item ${page === "filters" ? "active" : ""}`}
          onClick={() => setPage("filters")}
        >
          <span>{t.navFilters}</span>
          {filterCatalog && (
            <span className="nav-pill">{filterCatalog.filters.length}</span>
          )}
        </button>
        <button
          className={`nav-item ${page === "logs" ? "active" : ""}`}
          onClick={() => setPage("logs")}
        >
          <span>{t.navLogs}</span>
        </button>

        <div className="nav-group">{t.navFirmware}</div>
        <button
          className={`nav-item ${page === "ap_patch" ? "active" : ""}`}
          onClick={() => setPage("ap_patch")}
        >
          <span>{t.navAp}</span>
          {apResult && <span className="nav-pill">{apBadge.text}</span>}
        </button>
        <button
          className={`nav-item ${page === "pilot_dso" ? "active" : ""}`}
          onClick={() => setPage("pilot_dso")}
        >
          <span>{t.navPilotDso}</span>
          {(dsoUpdate?.hasUpdate || dsoAutoSynced) && (
            <span className="nav-pill nav-version">{t.updateBadge}</span>
          )}
        </button>
        <button
          className={`nav-item ${page === "uipc" ? "active" : ""}`}
          onClick={() => setPage("uipc")}
        >
          <span>{t.navUipc}</span>
          {uipcResult && <span className="nav-pill">{uipcBadge.text}</span>}
        </button>

        <div className="nav-bottom">
          <button
            className={`nav-item ${page === "settings" ? "active" : ""}`}
            onClick={() => setPage("settings")}
          >
            <span>{t.navSettings}</span>
            <span className="nav-pill nav-version">
              {guiUpdate?.hasUpdate ? t.updateBadge : `v${APP_VERSION}`}
            </span>
          </button>
        </div>
      </aside>

      {/* Right content area */}
      <main className="main">
        {(dsoUpdate?.hasUpdate || dsoAutoSynced) && !dsoBannerDismissed && (
          <div
            className="meta-strip"
            style={{
              margin: "10px 20px 0",
              padding: "8px 12px",
              borderRadius: 8,
              border: "1px solid var(--accent)",
              background: "rgba(59, 130, 246, 0.12)",
              color: "#dbeafe",
              justifyContent: "space-between",
              alignItems: "center",
              gap: 10,
            }}
          >
            <div style={{ minWidth: 0 }}>
              <div style={{ fontWeight: 600 }}>
                {dsoAutoSynced
                  ? t.dsoAutoSyncedBanner(dsoAutoSynced.soname, dsoAutoSynced.version)
                  : t.dsoUpdateBannerTitle(
                      dsoUpdate!.dsoSoname,
                      dsoUpdate!.latestVersion || dsoUpdate!.releaseTag
                    )}
              </div>
              {(dsoAutoSynced?.notes || dsoUpdate?.notes) && (
                <div style={{ fontSize: 12, opacity: 0.85, marginTop: 2 }}>
                  {dsoAutoSynced?.notes || dsoUpdate?.notes}
                </div>
              )}
            </div>
            <div style={{ display: "flex", gap: 6, flexShrink: 0 }}>
              {dsoUpdate?.hasUpdate && !dsoAutoSynced && (
                <button
                  className="btn primary"
                  disabled={!!patchBusy}
                  onClick={() => void syncPilotNow()}
                >
                  {t.btnSyncPilotDso(dsoUpdate.dsoSoname)}
                </button>
              )}
              {page !== "pilot_dso" && (
                <button
                  className="btn primary"
                  onClick={() => setPage("pilot_dso")}
                >
                  {t.dsoGoUpdateBtn}
                </button>
              )}
              <button
                className="btn ghost"
                onClick={() => setDsoBannerDismissed(true)}
              >
                {t.dsoDismissBtn}
              </button>
            </div>
          </div>
        )}
        {usbModelMismatch && detectedUsbCam?.matchedModelId && (
          <div
            className="meta-strip"
            style={{
              margin: "10px 20px 0",
              padding: "8px 12px",
              borderRadius: 8,
              border: "1px solid var(--warn)",
              background: "rgba(245, 158, 11, 0.12)",
              color: "var(--warn)",
              justifyContent: "space-between",
              alignItems: "center",
              gap: 10,
            }}
          >
            <span>
              {t.usbMismatchBanner(
                detectedUsbProfile?.camera ?? detectedUsbCam.name,
                activeModelLabel
              )}
            </span>
            <button
              className="btn"
              disabled={!!patchBusy}
              onClick={() => changeTargetModel(detectedUsbCam.matchedModelId!)}
            >
              {t.btnSwitchToDetected(detectedUsbCam.matchedModelId)}
            </button>
          </div>
        )}
        {page === "devices" && (
          <>
            <header className="page-header">
              <div className="page-title">{t.navDevices}</div>
              <div className="header-actions">
                <button className="btn" onClick={refreshAll} disabled={busy || !inTauri}>
                  {busy ? t.refreshing : t.rescan}
                </button>
              </div>
            </header>
            <div className="page-body">
              <div className="group-box">
                <div className="group-head">
                  <span>{t.usbSonyCameras}</span>
                  <span className="mono">
                    {camLoading ? t.detecting : t.unitCount(cameras.length)}
                  </span>
                </div>
                {cameras.length === 0 ? (
                  <div className="info-row">
                    <div>
                      <div className="muted">{t.noUsbCamera}</div>
                      <div className="info-sub">{t.noUsbCameraHint}</div>
                    </div>
                    <span className="tag muted">{t.offline}</span>
                  </div>
                ) : (
                  cameras.map((cam) => (
                    <div className="info-row" key={cam.pnpId}>
                      <div>
                        <div>{cam.name}</div>
                        <div className="info-sub mono">{cam.pnpId}</div>
                      </div>
                      <span className="tag ok">{cam.modeHint}</span>
                    </div>
                  ))
                )}
              </div>

              <div className="group-box">
                <div className="group-head">
                  <span>{t.driverGroup}</span>
                  <span
                    className={`tag ${
                      driverStatus?.status === "ok"
                        ? "ok"
                        : driverStatus?.status === "conflict"
                          ? "danger"
                          : "warn"
                    }`}
                  >
                    {driverStatus?.status === "ok" ? t.driverOk(driverStatus.service)
                      : driverStatus?.status === "absent" ? t.driverAbsent
                      : driverStatus?.status === "missing" ? t.driverMissing
                      : driverStatus?.status === "conflict" ? t.driverConflict
                      : driverStatus?.status === "deviceError" ? t.driverProblem
                      : driverStatus?.status === "mixed" ? t.driverMixed
                      : t.driverUnknown}
                  </span>
                </div>
                <div className="info-row">
                  <div>
                    <div className="mono">USB\VID_054C&amp;PID_0336</div>
                    <div className="info-sub">
                      {driverStatus?.service || driverStatus?.detail || "-"}
                    </div>
                    {driverStatus?.service !== "libusb" && <>
                      <div className="info-sub">{t.driverPkg}: {driverStatus?.packageInstalled == null ? t.driverUnknown : driverStatus.packageInstalled ? t.driverPkgYes : t.driverPkgNo}</div>
                      <div className="info-sub">{t.driverMsc}: {driverStatus?.mscPresent == null ? t.driverUnknown : driverStatus.mscPresent ? (driverStatus.mscService || t.driverMscYes) : t.driverMscNo}</div>
                      {driverStatus?.mscPresent && driverStatus.mscService.toLowerCase().includes("usbstor") && <div className="info-sub">{t.driverMscHint}</div>}
                    </>}

                  </div>
                  <button
                    className={driverStatus?.status === "ok" ? "btn" : "btn primary"}
                    disabled={!driverStatus?.helperAvailable || driverBusy || !inTauri}
                    onClick={onInstallWinusb}
                  >
                    {driverBusy
                      ? t.driverInstalling
                      : driverStatus?.status === "ok"
                        ? t.driverReinstallBtn
                        : t.driverInstallBtn}
                  </button>
                </div>
              </div>

              <div className="group-box">
                <div className="group-head">
                  <span>{t.sdCardsTitle}</span>
                  <span className="mono">{t.cardCount(sdCards.length)}</span>
                </div>
                {sdCards.length === 0 ? (
                  <div className="info-row">
                    <div>
                      <div className="muted">{t.noSdCard}</div>
                      <div className="info-sub">{t.noSdHint}</div>
                    </div>
                  </div>
                ) : (
                  sdCards.map((sd) => (
                    <div
                      key={sd.drive}
                      className={`info-row selectable ${activeSd?.drive === sd.drive ? "selected" : ""}`}
                      onClick={() => selectDrive(sd.drive)}
                    >
                      <div>
                        <div>
                          <strong>{sd.drive}</strong> {sd.label}{" "}
                          <span className="tag muted" style={{ marginLeft: 4 }}>
                            {sd.fileSystem}
                          </span>
                        </div>
                        <div className="info-sub mono">
                          {t.spaceSummary(fmtSize(sd.freeBytes), fmtSize(sd.totalBytes))} ·{" "}
                          {sd.hasPilot
                            ? t.enabledSummary(sd.enabledCount, sd.totalSoCount)
                            : t.noPilotDir}
                        </div>
                      </div>
                      <div style={{ display: "flex", alignItems: "center", gap: 8 }}>
                        <span className={`tag ${sd.hasPilot ? "ok" : "warn"}`}>
                          {sd.hasPilot ? t.pilotReady : t.notInstalled}
                        </span>
                        <button
                          className="btn"
                          onClick={(e) => {
                            e.stopPropagation();
                            openInExplorer(`${sd.drive}\\pilot`);
                          }}
                        >
                          {t.openDir}
                        </button>
                      </div>
                    </div>
                  ))
                )}
              </div>
            </div>
          </>
        )}

        {page === "modules" && (
          <>
            <header className="page-header">
              <div className="page-title">
                {t.navModules}{" "}
                {activeSd && (
                  <span className="muted" style={{ fontWeight: 400, fontSize: 12 }}>
                    · {activeSd.drive}\pilot
                  </span>
                )}
              </div>
              <div className="header-actions">
                <button className="btn" onClick={refreshAll} disabled={busy || !inTauri}>
                  {t.refresh}
                </button>
                <button
                  className="btn"
                  disabled={!activeSd?.hasPilot || !inTauri}
                  onClick={onBackup}
                >
                  {t.backupConfig}
                </button>
                <button
                  className="btn primary"
                  disabled={!activeSd || busy || !inTauri}
                  onClick={onInstall}
                >
                  {t.importSo}
                </button>
              </div>
            </header>
            <div className="page-body">
              {!activeSd ? (
                <div className="placeholder">
                  <h3>{t.noSdTitle}</h3>
                  <p>{t.noSdDesc}</p>
                </div>
              ) : modules.length === 0 ? (
                <div className="placeholder">
                  <h3>{t.noModulesTitle}</h3>
                  <p>{t.noModulesDesc}</p>
                </div>
              ) : (
                <>
                  {installedIssues.issues.length > 0 && (
                    <div
                      className="meta-strip"
                      style={{
                        border: "1px solid var(--warn)",
                        background: "rgba(210, 153, 34, 0.12)",
                        borderRadius: 8,
                        padding: "9px 12px",
                        justifyContent: "space-between",
                        alignItems: "center",
                        gap: 12,
                      }}
                    >
                      <div style={{ minWidth: 0 }}>
                        <div style={{ color: "var(--warn)", fontWeight: 600, marginBottom: 3 }}>
                          {t.sdCompatBannerTitle(installedIssues.issues.length)}
                        </div>
                        <div style={{ fontSize: 12, color: "#d5d8e0", whiteSpace: "pre-line" }}>
                          {installedIssues.issues.map(formatCompatIssue).join("\n")}
                        </div>
                      </div>
                      {(installedIssues.actionQueue.length > 0 ||
                        installedIssues.enableFiles.length > 0) && (
                        <button
                          className="btn primary"
                          disabled={!!downloadingId || busy || !inTauri}
                          onClick={() =>
                            void runModuleQueue(
                              installedIssues.actionQueue,
                              installedIssues.enableFiles,
                              t.fixingCompatMsg
                            )
                          }
                        >
                          {downloadingId ? t.btnInstalling : t.btnFixAll}
                        </button>
                      )}
                    </div>
                  )}
                  <div className="group-box">
                  <table>
                    <thead>
                      <tr>
                        <th style={{ width: 44 }}>{t.colEnable}</th>
                        <th>{t.colFile}</th>
                        <th style={{ width: 72 }}>{t.colStatus}</th>
                        <th style={{ width: 72 }}>{t.colSize}</th>
                        <th style={{ width: 92 }}>{t.colModified}</th>
                        <th style={{ width: 112 }}>{t.colActions}</th>
                      </tr>
                    </thead>
                    <tbody>
                      {modules.map((m) => (
                        <tr key={m.name}>
                          <td>
                            <input
                              type="checkbox"
                              checked={m.enabled}
                              disabled={busy || !m.onDisk}
                              onChange={() => onToggle(m)}
                            />
                          </td>
                          <td className="mono" title={m.name}>
                            <span>{m.name}</span>
                            {m.version && (
                              <span
                                className="tag muted mono"
                                style={{ marginLeft: 6 }}
                                title={
                                  m.metaCaps
                                    ? `${m.versionSource}: ${m.metaCaps}`
                                    : m.versionSource
                                }
                              >
                                v{m.version}
                              </span>
                            )}
                          </td>
                          <td>
                            {!m.onDisk ? (
                              <span className="tag danger">{t.tagMissing}</span>
                            ) : !m.inConfig ? (
                              <span className="tag warn">{t.tagUnregistered}</span>
                            ) : m.enabled ? (
                              <span className="tag ok">{t.tagEnabled}</span>
                            ) : (
                              <span className="tag muted">{t.tagDisabled}</span>
                            )}
                          </td>
                          <td className="mono muted">
                            {m.onDisk ? fmtSize(m.sizeBytes) : "-"}
                          </td>
                          <td className="mono muted">{m.modifiedAt || "-"}</td>
                          <td style={{ overflow: "visible", textOverflow: "clip" }}>
                            <button
                              className="btn ghost"
                              disabled={!m.hasModuleLog}
                              onClick={() => {
                                setLogSource(m.name);
                                setPage("logs");
                              }}
                            >
                              {t.btnLog}
                            </button>
                            <button
                              className="btn ghost danger"
                              disabled={busy}
                              onClick={() => onRemove(m)}
                            >
                              {t.btnDelete}
                            </button>
                          </td>
                        </tr>
                      ))}
                    </tbody>
                  </table>
                </div>
                </>
              )}
            </div>
          </>
        )}

        {page === "community" && (
          <>
            <div className="catalog-toolbar" role="region" aria-label={t.navCommunity}>
              <div className="log-controls" style={{ alignItems: "center" }}>
                <div className="seg-tabs">
                  <button
                    className={`seg-tab ${commTab === "official" ? "active" : ""}`}
                    onClick={() => setCommTab("official")}
                  >
                    {t.tabOfficial(catalog?.officialModules.length ?? 0)}
                  </button>
                  <button
                    className={`seg-tab ${commTab === "community" ? "active" : ""}`}
                    onClick={() => setCommTab("community")}
                  >
                    {t.tabCommunity(catalog?.communityModules.length ?? 0)}
                  </button>
                  <button
                    className={`seg-tab ${commTab === "ports" ? "active" : ""}`}
                    onClick={() => setCommTab("ports")}
                  >
                    {t.tabPorts(catalog?.ports.length ?? 0)}
                  </button>
                </div>
                <input
                  className="input"
                  style={{ flex: 1 }}
                  placeholder={t.searchPlaceholder}
                  value={commQuery}
                  onChange={(e) => setCommQuery(e.target.value)}
                />
                {commTab === "official" && activeSd && updatableModules.length > 0 && (
                  <button
                    className="btn primary"
                    disabled={!!downloadingId || !inTauri}
                    onClick={onUpdateAll}
                  >
                    {downloadingId ? t.btnInstalling : t.btnUpdateAll(updatableModules.length)}
                  </button>
                )}
                <CatalogRefresh label={commLoading ? t.refreshing : t.refresh}
                  disabled={commLoading || !inTauri} onRefresh={loadCommunity} />
              </div>
            </div>
            <div className="page-body catalog-results" key={commTab + commQuery}>
              {commLoading && !catalog ? (
                <div className="placeholder">
                  <h3>{t.loadingIndex}</h3>
                </div>
              ) : (
                <div className="group-box">
                  {commTab === "official" && (() => {
                    const q = commQuery.trim().toLowerCase();
                    const list = (catalog?.officialModules ?? []).filter((m) => {
                      if (!isOfficialModelSupported(m, selectedModelId)) return false;
                      const zh = m.i18n?.["zh-CN"];
                      const de = m.i18n?.de;
                      const hay = [
                        m.name,
                        m.id,
                        m.description,
                        zh?.name ?? "",
                        zh?.description ?? "",
                        de?.name ?? "",
                        catalogText(m.description, "de", de?.description),
                        ...m.modules,
                      ]
                        .join(" ")
                        .toLowerCase();
                      return !q || hay.includes(q);
                    });
                    if (list.length === 0) {
                      return <div className="info-row muted">{t.noOfficialMatch}</div>;
                    }
                    return list.map((m) => {
                      const targetSo = getTargetSoName(m, selectedModelId);
                      const modelSupported = isOfficialModelSupported(m, selectedModelId);
                      const localItem = findLocalForOfficial(
                        m,
                        installedByFile,
                        selectedModelId
                      );
                      const verState = resolveModuleVersionState(m, localItem);
                      const upToDate = verState.status === "up_to_date";
                      const updateAvail = verState.status === "update_available";
                      const loc = m.i18n?.[lang];
                      const displayName = loc?.name || m.name;
                      const preview = m.previewUrl || modulePreviews[m.id];
                      const displayDesc = catalogText(m.description, lang, loc?.description);
                      return (
                        <div className="comm-row" key={m.id}>
                          <div style={{ display: "flex", gap: 12, minWidth: 0, alignItems: "flex-start" }}>
                            {preview ? (
                              <img
                                src={preview}
                                alt={displayName}
                                title={t.releaseClickHint}
                                onClick={() =>
                                  openReleaseModal({
                                    id: m.id,
                                    name: displayName,
                                    version: m.version,
                                    preview,
                                    soName: targetSo || m.modules.join(", "),
                                    models: m.devices,
                                    requires: m.requires,
                                    repoUrl: m.repo,
                                    releaseTag: m.releaseTag,
                                    releasesUrl: m.releases,
                                    fallbackDesc: displayDesc,
                                  })
                                }
                                style={{
                                  width: 112,
                                  height: 63,
                                  objectFit: "cover",
                                  borderRadius: 6,
                                  border: "1px solid var(--border)",
                                  flexShrink: 0,
                                  cursor: "pointer",
                                  background: "#141518",
                                }}
                              />
                            ) : (
                              <div
                                title={t.releaseClickHint}
                                onClick={() =>
                                  openReleaseModal({
                                    id: m.id,
                                    name: displayName,
                                    version: m.version,
                                    preview,
                                    soName: targetSo || m.modules.join(", "),
                                    models: m.devices,
                                    requires: m.requires,
                                    repoUrl: m.repo,
                                    releaseTag: m.releaseTag,
                                    releasesUrl: m.releases,
                                    fallbackDesc: displayDesc,
                                  })
                                }
                                style={{
                                  width: 112,
                                  height: 63,
                                  borderRadius: 6,
                                  border: "1px solid var(--border)",
                                  flexShrink: 0,
                                  cursor: "pointer",
                                  background: "#181a1e",
                                  color: "var(--muted)",
                                  fontSize: 11,
                                  fontFamily: "var(--mono)",
                                  display: "flex",
                                  alignItems: "center",
                                  justifyContent: "center",
                                  letterSpacing: "0.4px",
                                  opacity: 0.7,
                                }}
                              >
                                {m.id.toUpperCase()}
                              </div>
                            )}
                            <div
                              style={{ minWidth: 0, cursor: "pointer" }}
                              title={t.releaseClickHint}
                              onClick={() =>
                                openReleaseModal({
                                  id: m.id,
                                  name: displayName,
                                  version: m.version,
                                  preview,
                                  soName: targetSo || m.modules.join(", "),
                                  models: m.devices,
                                  requires: m.requires,
                                  repoUrl: m.repo,
                                  releaseTag: m.releaseTag,
                                  releasesUrl: m.releases,
                                  fallbackDesc: displayDesc,
                                })
                              }
                            >
                            <div className="comm-title">
                              <strong>{displayName}</strong>
                              <span className="tag muted mono">v{m.version}</span>
                              {!modelSupported && (
                                <span className="tag danger">
                                  {t.modelUnsupportedBadge(selectedModelId)}
                                </span>
                              )}
                              {verState.status === "up_to_date" ? (
                                <span className="tag ok">{t.tagUpToDate}</span>
                              ) : verState.status === "update_available" ? (
                                <span
                                  className="tag warn"
                                  title={`v${verState.localVersion} → v${m.version}`}
                                >
                                  {t.tagUpdateAvail} (v{verState.localVersion})
                                </span>
                              ) : verState.status === "local_newer" ? (
                                <span
                                  className="tag ok"
                                  title={t.tipLocalNewer(verState.localVersion)}
                                >
                                  {t.tagLocalNewer(verState.localVersion)}
                                </span>
                              ) : verState.status === "local_same_custom" ? (
                                <span
                                  className="tag muted"
                                  title={t.tipLocalNewer(verState.localVersion)}
                                >
                                  {t.tagLocalSameCustom(verState.localVersion)}
                                </span>
                              ) : verState.status === "local_unknown" ? (
                                <span className="tag muted">{t.tagLocalCustom}</span>
                              ) : null}
                            </div>
                            <div className="comm-desc">{displayDesc}</div>
                            <div className="comm-meta mono">
                              <span>{targetSo || m.modules.join(", ")}</span>
                              <span>
                                {t.labelModel}: {m.devices.join(", ")}
                              </span>
                              {m.requires.length > 0 && (
                                <span>
                                  {t.labelDeps}: {m.requires.join(", ")}
                                </span>
                              )}
                            </div>
                            </div>
                          </div>
                          <div className="action-btns">
                            {(m.releases || m.repo) && (
                              <button
                                className="btn ghost"
                                onClick={() =>
                                  openReleaseModal({
                                    id: m.id,
                                    name: displayName,
                                    version: m.version,
                                    preview,
                                    soName: targetSo || m.modules.join(", "),
                                    models: m.devices,
                                    requires: m.requires,
                                    repoUrl: m.repo,
                                    releaseTag: m.releaseTag,
                                    releasesUrl: m.releases,
                                    fallbackDesc: displayDesc,
                                  })
                                }
                              >
                                {t.btnReleaseNotes}
                              </button>
                            )}
                            {m.downloadUrl && m.downloadUrl.toLowerCase().endsWith(".so") ? (
                              <button
                                className={
                                  upToDate
                                    ? "btn"
                                    : verState.status === "not_installed" || updateAvail
                                      ? "btn primary"
                                      : "btn"
                                }
                                disabled={
                                  !activeSd ||
                                  !!downloadingId ||
                                  !inTauri ||
                                  upToDate ||
                                  !modelSupported
                                }
                                title={
                                  upToDate
                                    ? t.tipUpToDate
                                    : activeSd
                                      ? t.tipInstallTo(activeSd.drive)
                                      : t.tipInsertSd
                                }
                                onClick={() =>
                                  onOfficialInstallClick(
                                    m,
                                    displayName,
                                    targetSo,
                                    localItem,
                                    verState
                                  )
                                }
                              >
                                {downloadingId === m.id
                                  ? t.btnInstalling
                                  : upToDate
                                    ? t.btnUpToDate
                                    : updateAvail
                                      ? t.btnUpdate
                                      : verState.status === "not_installed"
                                        ? t.btnInstall
                                        : t.btnReplace}
                              </button>
                            ) : (
                              m.repo && (
                                <button className="btn" onClick={() => openUrl(m.repo)}>
                                  {t.btnSource}
                                </button>
                              )
                            )}
                          </div>
                        </div>
                      );
                    });
                  })()}

                  {commTab === "community" && (() => {
                    const q = commQuery.trim().toLowerCase();
                    const list = (catalog?.communityModules ?? []).filter(
                      (m) =>
                        !q ||
                        m.name.toLowerCase().includes(q) ||
                        m.author.toLowerCase().includes(q) ||
                        m.description.toLowerCase().includes(q) ||
                        catalogText(m.description, "de").toLowerCase().includes(q) ||
                        catalogText(m.notes ?? "", "de").toLowerCase().includes(q) ||
                        m.models.some((x) => x.toLowerCase().includes(q))
                    );
                    if (list.length === 0) {
                      return <div className="info-row muted">{t.noCommunityMatch}</div>;
                    }
                    return list.map((m) => {
                      const isDirectSo =
                        !!m.downloadUrl && m.downloadUrl.toLowerCase().endsWith(".so");
                      const soName = isDirectSo
                        ? m.downloadUrl!.split("/").pop()?.split("?")[0]
                        : undefined;
                      const localSha = soName ? installedShaMap.get(soName) : undefined;
                      const installed = localSha !== undefined;
                      const upToDate =
                        installed &&
                        !!m.sha256 &&
                        localSha === m.sha256.toLowerCase();
                      return (
                        <div className="comm-row" key={m.id}>
                          <div
                            style={{ minWidth: 0, cursor: "pointer" }}
                            title={t.releaseClickHint}
                            onClick={() =>
                              openReleaseModal({
                                id: m.id,
                                name: m.name,
                                version: m.version,
                                soName,
                                models: m.models,
                                requires: m.requires,
                                author: m.author,
                                notes: m.notes ? catalogText(m.notes, lang) : undefined,
                                repoUrl: m.repo,
                                releaseTag: m.releaseTag,
                                releasesUrl: m.releases,
                                fallbackDesc: catalogText(m.description, lang),
                              })
                            }
                          >
                            <div className="comm-title">
                              <strong>{m.name}</strong>
                              <span className="tag muted">@{m.author}</span>
                              {m.status && <span className="tag warn">{catalogText(m.status, lang)}</span>}
                              {upToDate ? (
                                <span className="tag ok">{t.tagUpToDate}</span>
                              ) : installed ? (
                                <span className="tag warn">{t.tagUpdateAvail}</span>
                              ) : null}
                            </div>
                            <div className="comm-desc">{catalogText(m.description, lang)}</div>
                            {m.notes && (
                              <div className="comm-desc" style={{ color: "var(--warn)" }}>
                                {t.labelNote}: {catalogText(m.notes, lang)}
                              </div>
                            )}
                            <div className="comm-meta mono">
                              <span>
                                {t.labelModel}: {m.models.join(", ")}
                              </span>
                              <span>FW: {m.firmware.join(", ")}</span>
                              {m.requires.length > 0 && (
                                <span>
                                  {t.labelDeps}: {m.requires.join(", ")}
                                </span>
                              )}
                            </div>
                          </div>
                          <div className="action-btns">
                            {(m.releases || m.repo) && (
                              <button
                                className="btn ghost"
                                onClick={() =>
                                  openReleaseModal({
                                    id: m.id,
                                    name: m.name,
                                    version: m.version,
                                    soName,
                                    models: m.models,
                                    requires: m.requires,
                                    author: m.author,
                                    notes: m.notes ? catalogText(m.notes, lang) : undefined,
                                    repoUrl: m.repo,
                                    releaseTag: m.releaseTag,
                                    releasesUrl: m.releases,
                                    fallbackDesc: catalogText(m.description, lang),
                                  })
                                }
                              >
                                {t.btnReleaseNotes}
                              </button>
                            )}
                            {m.repo && (
                              <button className="btn ghost" onClick={() => openUrl(m.repo)}>
                                {t.btnRepo}
                              </button>
                            )}
                            {isDirectSo ? (
                              <button
                                className={upToDate ? "btn" : "btn primary"}
                                disabled={!activeSd || !!downloadingId || !inTauri || upToDate}
                                title={
                                  upToDate
                                    ? t.tipUpToDate
                                    : activeSd
                                      ? t.tipInstallTo(activeSd.drive)
                                      : t.tipInsertSd
                                }
                                onClick={() => {
                                  const localItem = soName
                                    ? installedByFile.get(soName)
                                    : undefined;
                                  if (localItem && localItem.onDisk && !upToDate) {
                                    setReplaceModal({
                                      fileName: soName || localItem.name,
                                      localVersion: localItem.version,
                                      localSource: localItem.versionSource,
                                      localSha: (localItem.sha256 || "").toLowerCase(),
                                      remoteVersion: m.version || "",
                                      remoteSha: (m.sha256 || "").toLowerCase(),
                                      isDowngrade: false,
                                      onConfirm: () => {
                                        setReplaceModal(null);
                                        void onDirectInstall(
                                          m.id,
                                          m.name,
                                          m.downloadUrl!,
                                          m.sha256,
                                          soName,
                                          m.version,
                                          m.id
                                        );
                                      },
                                    });
                                    return;
                                  }
                                  void onDirectInstall(
                                    m.id,
                                    m.name,
                                    m.downloadUrl!,
                                    m.sha256,
                                    soName,
                                    m.version,
                                    m.id
                                  );
                                }}
                              >
                                {downloadingId === m.id
                                  ? t.btnInstalling
                                  : upToDate
                                    ? t.btnUpToDate
                                    : installed
                                      ? t.btnUpdate
                                      : t.btnInstall}
                              </button>
                            ) : (
                              m.releases && (
                                <button className="btn" onClick={() => openUrl(m.releases)}>
                                  {t.btnDownload}
                                </button>
                              )
                            )}
                          </div>
                        </div>
                      );
                    });
                  })()}

                  {commTab === "ports" && (() => {
                    const q = commQuery.trim().toLowerCase();
                    const list = (catalog?.ports ?? []).filter(
                      (p) =>
                        !q ||
                        p.name.toLowerCase().includes(q) ||
                        p.camera.toLowerCase().includes(q) ||
                        p.author.toLowerCase().includes(q) ||
                        p.description.toLowerCase().includes(q) ||
                        catalogText(p.description, "de").toLowerCase().includes(q)
                    );
                    if (list.length === 0) {
                      return <div className="info-row muted">{t.noPortsMatch}</div>;
                    }
                    return list.map((p) => (
                      <div className="comm-row" key={p.id}>
                        <div style={{ minWidth: 0 }}>
                          <div className="comm-title">
                            <strong>{p.name}</strong>
                            <span className="tag muted">@{p.author}</span>
                            {p.status && <span className="tag warn">{catalogText(p.status, lang)}</span>}
                          </div>
                          <div className="comm-desc">{catalogText(p.description, lang)}</div>
                          <div className="comm-meta mono">
                            <span>{p.camera}</span>
                            <span>FW: {p.firmware.join(", ")}</span>
                            {p.cpUipc && <span>UIPC: {p.cpUipc}</span>}
                          </div>
                        </div>
                        <div className="action-btns">
                          {p.repo && (
                            <button className="btn" onClick={() => openUrl(p.repo)}>
                              {t.btnRepo}
                            </button>
                          )}
                        </div>
                      </div>
                    ));
                  })()}
                </div>
              )}
            </div>
          </>
        )}

        {page === "filters" && (
          <>
            <div className="catalog-toolbar" role="region" aria-label={t.navFilters}>
              <div className="log-controls" style={{ alignItems: "center" }}>
                <input
                  className="input"
                  style={{ flex: 1 }}
                  placeholder={t.filterSearchPlaceholder}
                  value={filterQuery}
                  onChange={(e) => setFilterQuery(e.target.value)}
                />
                {filterCatalog?.filters.some(f => f.featuredPreview) && (
                  <div className="seg-tabs">
                    {[true, false].map(featured => (
                      <button key={String(featured)} type="button" aria-pressed={featuredMode === featured}
                        className={featuredMode === featured ? "seg-tab active" : "seg-tab"}
                        onClick={() => setFeaturedMode(featured)}>
                        {featured ? t.filterFeatured : t.filterCompare}
                      </button>
                    ))}
                  </div>
                )}
                <CatalogRefresh label={filterLoading ? t.refreshing : t.refresh}
                  disabled={filterLoading || !inTauri} onRefresh={loadFilters} />
              </div>
              {seriesCounts.size > 1 && (
                <div className="seg-tabs" style={{ flexWrap: "wrap" }}>
                  <button type="button" className={series === "" ? "seg-tab active" : "seg-tab"}
                    aria-pressed={series === ""} onClick={() => setSeries("")}>
                    {t.filterAll} · {filterCatalog?.filters.length}
                  </button>
                  {Array.from(seriesCounts, ([key, count]) => {
                    const value = key || " ";
                    return <button key={value} type="button" aria-pressed={series === value}
                      className={series === value ? "seg-tab active" : "seg-tab"}
                      onClick={() => setSeries(value)}>
                      {key || t.filterOther} · {count}
                    </button>;
                  })}
                </div>
              )}
            </div>
            <div className="page-body catalog-results" key={series + filterQuery}>
              {filterCatalog?.error && (
                <div className="banner danger" style={{ marginBottom: 12 }}>
                  {filterCatalog.error}
                </div>
              )}
              {filterLoading && !filterCatalog ? (
                <div className="placeholder">
                  <h3>{t.loadingFilterCatalog}</h3>
                </div>
              ) : (() => {
                const q = filterQuery.trim().toLowerCase();
                const list = (filterCatalog?.filters ?? []).filter((f) => {
                  if (series && series !== (f.series?.trim() || " ")) return false;
                  const zh = f.i18n?.["zh-CN"];
                  const de = f.i18n?.de;
                  const hay = [
                    f.name,
                    f.id,
                    f.author,
                    f.description,
                    zh?.name ?? "",
                    zh?.description ?? "",
                    de?.name ?? "",
                    catalogText(f.description, "de", de?.description),
                    f.series ?? "",
                    ...f.tags,
                    ...f.tags.map((tag) => catalogText(tag, "de")),
                  ]
                    .join(" ")
                    .toLowerCase();
                  return !q || hay.includes(q);
                });
                if (list.length === 0) {
                  return (
                    <div className="group-box">
                      <div className="info-row muted">{t.noFilterMatch}</div>
                    </div>
                  );
                }
                return (
                  <div className="filter-grid">
                    {list.map((f) => {
                      const loc = f.i18n?.[lang];
                      const displayName = loc?.name || f.name;
                      const displayDesc = catalogText(f.description, lang, loc?.description);
                      const isInstalled = installedFilters.some((x) => x.name === f.name);
                      const isBusy = filterBusyId === f.id;
                      const pair = previewPair(f);
                      const byline = [f.author?.trim() && "@" + f.author.trim().replace(/^@+/, ""), f.series?.trim()].filter(Boolean).join(" · ");
                      return (
                        <div className="filter-card" key={f.id}>
                          <div className="filter-preview-wrap">
                            <FilterCompare
                              beforeSrc={pair.beforeDataUrl}
                              afterSrc={pair.afterDataUrl}
                              alt={displayName}
                              labelRight={f.name}
                              photographer={pair.photographer}
                              license={pair.license}
                              lang={lang}
                              onZoom={
                                pair.afterDataUrl
                                  ? () => setZoomedFilter(f)
                                  : undefined
                              }
                            />
                            {isInstalled && (
                              <span className="filter-preview-badge">
                                {t.filterInstalledBadge}
                              </span>
                            )}
                          </div>
                          <div className="filter-card-body">
                            <div className="filter-card-head">
                              <span className="filter-card-title" title={displayName}>{displayName}</span>
                              {f.author && (
                                <span className="filter-card-author" title={byline}>{byline}</span>
                              )}
                              {typeof f.downloadCount === "number" && (
                                <span className="filter-card-count">
                                  {t.filterDownloads(f.downloadCount)}
                                </span>
                              )}
                            </div>
                            <div className="filter-card-desc">{displayDesc}</div>
                          </div>
                          <div className="filter-card-foot">
                            <div className="filter-card-tags">
                              {f.tags.slice(0, 2).map((tg) => (
                                <span className="tag muted" key={tg}>
                                  {catalogText(tg, lang)}
                                </span>
                              ))}
                            </div>
                            {isInstalled ? (
                              <button
                                className="btn danger"
                                disabled={!activeSd?.drive || isBusy}
                                onClick={() => void handleRemoveFilter(f)}
                              >
                                {t.filterRemove}
                              </button>
                            ) : (
                              <button
                                className="btn primary"
                                disabled={!activeSd?.drive || isBusy}
                                onClick={() => void handleInstallFilter(f)}
                              >
                                {isBusy ? t.btnInstalling : t.filterInstall}
                              </button>
                            )}
                          </div>
                        </div>
                      );
                    })}
                  </div>
                );
              })()}
            </div>
          </>
        )}

        {zoomedFilter && (
          <div
            className="lightbox-backdrop"
            onClick={() => setZoomedFilter(null)}
          >
            <div
              className="lightbox-card"
              onClick={(e) => e.stopPropagation()}
            >
              <div className="lightbox-head">
                <div style={{ minWidth: 0, overflowWrap: "anywhere" }}>
                  <strong>
                    {zoomedFilter.i18n?.[lang]?.name || zoomedFilter.name}
                  </strong>
                  {zoomedFilter.author && (
                    <span className="muted" style={{ fontSize: 12 }}>
                      {" @"}{zoomedFilter.author}
                    </span>
                  )}
                  {zoomedFilter.credits && (
                    <div className="muted" style={{ fontSize: 12, marginTop: 4 }}>
                      {zoomedFilter.credits}
                    </div>
                  )}
                </div>
                <button
                  className="btn"
                  onClick={() => setZoomedFilter(null)}
                >
                  ✕
                </button>
              </div>
              <div className="lightbox-stage">
                <FilterCompare
                  beforeSrc={previewPair(zoomedFilter).beforeDataUrl}
                  afterSrc={previewPair(zoomedFilter).afterDataUrl}
                  alt={zoomedFilter.name}
                  labelRight={zoomedFilter.name}
                  photographer={previewPair(zoomedFilter).photographer}
                  license={previewPair(zoomedFilter).license}
                  lang={lang}
                  showLabels
                />
              </div>
            </div>
          </div>
        )}

        {zoomedImg && (
          <div
            className="lightbox-backdrop"
            onClick={() => setZoomedImg(null)}
          >
            <div
              className="lightbox-card"
              onClick={(e) => e.stopPropagation()}
            >
              <div className="lightbox-head">
                <strong>{zoomedImg.title}</strong>
                <button className="btn" onClick={() => setZoomedImg(null)}>
                  ✕
                </button>
              </div>
              <div className="lightbox-stage">
                <img
                  src={zoomedImg.url}
                  alt={zoomedImg.title}
                  style={{ width: "100%", height: "100%", objectFit: "contain", display: "block" }}
                />
              </div>
            </div>
          </div>
        )}

        {page === "logs" && (
          <>
            <header className="page-header">
              <div className="page-title">{t.navLogs}</div>
              <div className="header-actions">
                <button
                  className="btn"
                  disabled={!activeSd}
                  onClick={() => activeSd && loadLog(activeSd.drive, logSource)}
                >
                  {t.refreshLog}
                </button>
              </div>
            </header>
            <div className="page-body">
              <div className="log-controls">
                <select
                  className="select"
                  value={logSource}
                  onChange={(e) => setLogSource(e.target.value)}
                >
                  <option value="__main__">{t.mainLog}</option>
                  {modules
                    .filter((m) => m.hasModuleLog)
                    .map((m) => (
                      <option key={m.name} value={m.name}>
                        {m.name} ({fmtSize(m.moduleLogBytes)})
                      </option>
                    ))}
                </select>
                <input
                  className="input"
                  style={{ flex: 1 }}
                  placeholder={t.logFilterPlaceholder}
                  value={logFilter}
                  onChange={(e) => setLogFilter(e.target.value)}
                />
              </div>
              <pre className="log-pre">{filteredLog || t.noLogContent}</pre>
            </div>
          </>
        )}

        {page === "ap_patch" && (
          <>
            <header className="page-header">
              <div className="page-title">
                {t.navAp}{" "}
                <span className={`tag ${apBadge.cls}`} style={{ marginLeft: 6 }}>
                  {apBadge.text}
                </span>
              </div>
              <div className="header-actions">
                <button
                  className="btn ghost"
                  onClick={() => setApAdvOpen((v) => !v)}
                >
                  {apAdvOpen ? t.maintClose : t.maintOpen}
                </button>
              </div>
            </header>
            <div className="page-body">
              <div className="group-box">
                <div className="meta-strip">
                  <span>
                    {activeModelLabel} · FW {patchInfo?.ap.firmware ?? "-"} · /usr/lib/appFw.so
                  </span>
                  <span className={`tag ${patchInfo?.ap.ready ? "ok" : "danger"}`}>
                    {patchInfo?.ap.ready ? t.statusReady : t.statusMissing}
                  </span>
                </div>
                {patchInfo && patchInfo.ap.missingFiles.length > 0 && (
                  <div className="meta-strip" style={{ color: "var(--danger)" }}>
                    {t.missingPrefix}: {patchInfo.ap.missingFiles.join(", ")}
                  </div>
                )}
                <div className="action-row">
                  <div className="action-btns">
                    <button
                      className="btn primary"
                      disabled={!patchInfo?.ap.ready || !!patchBusy || !inTauri}
                      onClick={() => execAp("prepare_ap")}
                    >
                      {patchBusy === "ap:prepare_ap" ? t.stepVerifying : t.stepVerify}
                    </button>
                    <button
                      className="btn danger-outline"
                      disabled={
                        !patchInfo?.ap.ready ||
                        !!patchBusy ||
                        !inTauri ||
                        !apResult?.canWrite
                      }
                      onClick={() =>
                        execAp("install", t.confirmApInstallDso(activeDsoPath))
                      }
                    >
                      {patchBusy === "ap:install" ? t.stepWriting : t.stepWrite}
                    </button>
                  </div>
                  <span className="muted" style={{ fontSize: 11.5 }}>
                    {patchBusy?.startsWith("ap:")
                      ? t.hintRunning
                      : apResult?.canWrite
                        ? t.hintVerified
                        : t.hintVerifyFirst}
                  </span>
                </div>
                {apAdvOpen && (
                  <div className="adv-bar">
                    <span className="muted" style={{ fontSize: 11.5 }}>
                      {t.maintLabel}
                    </span>
                    <div className="action-btns">
                      <button
                        className="btn"
                        disabled={!patchInfo?.ap.ready || !!patchBusy || !inTauri}
                        onClick={() => execAp("check")}
                      >
                        {t.btnCheckHash}
                      </button>
                      <button
                        className="btn"
                        disabled={!patchInfo?.ap.ready || !!patchBusy || !inTauri}
                        onClick={() => execAp("writer_check")}
                      >
                        {t.btnWriterCheck}
                      </button>
                      <button
                        className="btn danger-outline"
                        disabled={!patchInfo?.ap.ready || !!patchBusy || !inTauri}
                        onClick={() => execAp("restore", t.confirmApRestore)}
                      >
                        {t.btnUninstallPatch}
                      </button>
                      <button
                        className="btn"
                        disabled={!patchInfo?.ap.ready || !!patchBusy || !inTauri}
                        onClick={() => execAp("clean")}
                      >
                        {t.btnClean}
                      </button>
                      {apResult?.detectedState === "foreign_staging" && (
                        <button
                          className="btn danger-outline"
                          disabled={!patchInfo?.ap.ready || !!patchBusy || !inTauri}
                          onClick={() =>
                            setConfirmModal({
                              title: t.confirmCleanForeignTitle,
                              message: t.confirmCleanForeign(
                                "backups",
                                extractForeignStagingDetails(apResult?.output)
                              ),
                              danger: true,
                              onConfirm: () => {
                                setConfirmModal(null);
                                void runApNow("clean_foreign");
                              },
                            })
                          }
                        >
                          {t.btnCleanForeign}
                        </button>
                      )}
                    </div>
                  </div>
                )}
              </div>

              <div className="group-box" style={{ flex: 1, minHeight: 0, display: "flex", flexDirection: "column" }}>
                <div className="group-head">
                  <span>{t.execLog}</span>
                  <button className="btn ghost" onClick={() => setApLog("")} disabled={!apLog}>
                    {t.clear}
                  </button>
                </div>
                <pre
                  ref={apLogRef}
                  className="log-pre patch-log"
                  style={{ border: "none", borderRadius: 0 }}
                >
                  {apLog || t.noOutput}
                </pre>
              </div>
            </div>
          </>
        )}

        {page === "pilot_dso" && (
          <>
            <header className="page-header">
              <div className="page-title">
                {lang === "de" ? "Pilot-Kernkomponente" : t.navPilotDso}
                {apResult && (
                  <span className={`tag ${apBadge.cls}`} style={{ marginLeft: 8 }}>
                    {apBadge.text}
                  </span>
                )}
              </div>
            </header>
            <div className="page-body">
              <div className="group-box">
                <div className="meta-strip">
                  <span>
                    {t.pilotDsoSubtitle(activeDsoPath)}
                    {patchInfo?.ap.pilotSize ? ` · ${fmtSize(patchInfo.ap.pilotSize)}` : ""}
                  </span>
                  <span className={`tag ${patchInfo?.ap.ready ? "ok" : "danger"}`}>
                    {patchInfo?.ap.ready ? t.statusReady : t.statusMissing}
                  </span>
                </div>
                <div className="action-row">
                  <div className="action-btns">
                    <button
                      className="btn primary"
                      disabled={!patchInfo?.ap.ready || !!patchBusy || !inTauri}
                      onClick={() => void syncPilotNow()}
                    >
                      {t.btnSyncPilotDso(activeDsoSoname)}
                    </button>
                    <button
                      className="btn danger-outline"
                      disabled={!patchInfo?.ap.ready || !!patchBusy || !inTauri}
                      onClick={() =>
                        execAp(
                          "update_pilot",
                          t.confirmApUpdatePilotDso(activeDsoPath)
                        )
                      }
                    >
                      {t.btnUpdatePilotDso(activeDsoSoname)}
                    </button>
                    <button
                      className="btn"
                      disabled={!patchInfo?.ap.ready || !!patchBusy || !inTauri}
                      onClick={() => execAp("check")}
                    >
                      {t.btnCheckHash}
                    </button>
                    <button
                      className="btn"
                      disabled={!patchInfo?.ap.ready || !!patchBusy || !inTauri}
                      onClick={() => execAp("clean")}
                    >
                      {t.btnClean}
                    </button>
                    {apResult?.detectedState === "foreign_staging" && (
                      <button
                        className="btn danger-outline"
                        disabled={!patchInfo?.ap.ready || !!patchBusy || !inTauri}
                        onClick={() =>
                          setConfirmModal({
                            title: t.confirmCleanForeignTitle,
                            message: t.confirmCleanForeign(
                              "backups",
                              extractForeignStagingDetails(apResult?.output)
                            ),
                            danger: true,
                            onConfirm: () => {
                              setConfirmModal(null);
                              void runApNow("clean_foreign");
                            },
                          })
                        }
                      >
                        {t.btnCleanForeign}
                      </button>
                    )}
                  </div>
                </div>
              </div>

              <div className="group-box" style={{ flex: 1, minHeight: 0, display: "flex", flexDirection: "column" }}>
                <div className="group-head">
                  <span>{t.execLog}</span>
                  <button className="btn ghost" onClick={() => setApLog("")} disabled={!apLog}>
                    {t.clear}
                  </button>
                </div>
                <pre
                  ref={apLogRef}
                  className="log-pre patch-log"
                  style={{ border: "none", borderRadius: 0 }}
                >
                  {apLog || t.noOutput}
                </pre>
              </div>
            </div>
          </>
        )}

        {page === "uipc" && (
          <>
            <header className="page-header">
              <div className="page-title">
                {t.navUipc}{" "}
                <span className={`tag ${uipcBadge.cls}`} style={{ marginLeft: 6 }}>
                  {uipcBadge.text}
                </span>
              </div>
              <div className="header-actions">
                <button
                  className="btn ghost"
                  onClick={() => setUipcAdvOpen((v) => !v)}
                >
                  {uipcAdvOpen ? t.maintClose : t.maintOpen}
                </button>
              </div>
            </header>
            <div className="page-body">
              <div className="group-box">
                <div className="meta-strip">
                  <span>
                    {activeModelLabel} · FW {patchInfo?.ap.firmware ?? "-"} · /cp/cpapp-b.bin
                  </span>
                  <span className={`tag ${patchInfo?.uipc.ready ? "ok" : "danger"}`}>
                    {patchInfo?.uipc.ready ? t.statusReady : t.statusMissing}
                  </span>
                </div>
                {patchInfo && patchInfo.uipc.missingFiles.length > 0 && (
                  <div className="meta-strip" style={{ color: "var(--danger)" }}>
                    {t.missingPrefix}: {patchInfo.uipc.missingFiles.join(", ")}
                  </div>
                )}
                <div className="action-row">
                  <div className="action-btns">
                    <button
                      className="btn primary"
                      disabled={!patchInfo?.uipc.ready || !!patchBusy || !inTauri}
                      onClick={() => execUipc("cp_check")}
                    >
                      {patchBusy === "uipc:cp_check" ? t.stepVerifying : t.stepVerify}
                    </button>
                    <button
                      className="btn danger-outline"
                      disabled={
                        !patchInfo?.uipc.ready ||
                        !!patchBusy ||
                        !inTauri ||
                        !uipcResult?.canWrite
                      }
                      onClick={() => execUipc("cp_install", t.confirmCpInstall)}
                    >
                      {patchBusy === "uipc:cp_install" ? t.stepWriting : t.stepWrite}
                    </button>
                  </div>
                  <span className="muted" style={{ fontSize: 11.5 }}>
                    {patchBusy?.startsWith("uipc:")
                      ? t.hintRunning
                      : uipcResult?.canWrite
                        ? t.hintVerified
                        : t.hintVerifyFirst}
                  </span>
                </div>
                {uipcAdvOpen && (
                  <div className="adv-bar">
                    <span className="muted" style={{ fontSize: 11.5 }}>
                      {t.maintLabel}
                    </span>
                    <div className="action-btns">
                      <button
                        className="btn"
                        disabled={!patchInfo?.uipc.ready || !!patchBusy || !inTauri}
                        onClick={() => execUipc("cp_writer_check")}
                      >
                        {t.btnWriterCheck}
                      </button>
                      <button
                        className="btn danger-outline"
                        disabled={!patchInfo?.uipc.ready || !!patchBusy || !inTauri}
                        onClick={() => execUipc("cp_restore", t.confirmCpRestore)}
                      >
                        {t.btnUninstallPatch}
                      </button>
                      <button
                        className="btn danger-outline"
                        disabled={!patchInfo?.uipc.ready || !!patchBusy || !inTauri}
                        onClick={() => execUipc("cp_repair_restore", t.confirmCpRepair)}
                      >
                        {t.btnRepair}
                      </button>
                      <button
                        className="btn"
                        disabled={!patchInfo?.uipc.ready || !!patchBusy || !inTauri}
                        onClick={() => execUipc("cp_clean")}
                      >
                        {t.btnClean}
                      </button>
                      {uipcResult?.detectedState === "foreign_staging" && (
                        <button
                          className="btn danger-outline"
                          disabled={!patchInfo?.uipc.ready || !!patchBusy || !inTauri}
                          onClick={() =>
                            setConfirmModal({
                              title: t.confirmCleanForeignTitle,
                              message: t.confirmCleanForeign(
                                "cp-backups",
                                extractForeignStagingDetails(uipcResult?.output)
                              ),
                              danger: true,
                              onConfirm: () => {
                                setConfirmModal(null);
                                void runUipcNow("cp_clean_foreign");
                              },
                            })
                          }
                        >
                          {t.btnCleanForeign}
                        </button>
                      )}
                    </div>
                  </div>
                )}
              </div>

              <div className="group-box" style={{ flex: 1, minHeight: 0, display: "flex", flexDirection: "column" }}>
                <div className="group-head">
                  <span>{t.execLog}</span>
                  <button
                    className="btn ghost"
                    onClick={() => setUipcLog("")}
                    disabled={!uipcLog}
                  >
                    {t.clear}
                  </button>
                </div>
                <pre
                  ref={uipcLogRef}
                  className="log-pre patch-log"
                  style={{ border: "none", borderRadius: 0 }}
                >
                  {uipcLog || t.noOutput}
                </pre>
              </div>
            </div>
          </>
        )}

        {page === "settings" && (
          <>
            <header className="page-header">
              <div className="page-title">{t.settingsTitle}</div>
            </header>
            <div className="page-body">
              <div className="group-box">
                <div className="group-head">
                  <span>{t.langGroup}</span>
                </div>
                <div className="info-row">
                  <div>
                    <div>{t.langLabel}</div>
                    <div className="info-sub">{t.langDesc}</div>
                  </div>
                  <div className="seg-tabs">
                    <button
                      className={`seg-tab ${lang === "zh-CN" ? "active" : ""}`}
                      onClick={() => changeLang("zh-CN")}
                    >
                      简体中文
                    </button>
                    <button
                      className={`seg-tab ${lang === "en" ? "active" : ""}`}
                      onClick={() => changeLang("en")}
                    >
                      English
                    </button>
                    <button
                      className={`seg-tab ${lang === "de" ? "active" : ""}`}
                      onClick={() => changeLang("de")}
                    >
                      Deutsch
                    </button>
                  </div>
                </div>
              </div>

              <div className="group-box">
                <div className="group-head">
                  <span>{t.aboutGroup}</span>
                  <button
                    className="btn ghost"
                    disabled={!inTauri || guiUpdateChecking || guiUpdating}
                    onClick={() => void runCheckGuiUpdate(false)}
                  >
                    {guiUpdateChecking ? t.checkingGuiUpdate : t.btnCheckGuiUpdate}
                  </button>
                </div>
                <div className="info-row">
                  <div>
                    <div>{t.appVersionLabel}</div>
                    {guiUpdate?.hasUpdate && guiUpdate.notes && (
                      <div className="info-sub">{guiUpdate.notes}</div>
                    )}
                  </div>
                  <div className="action-btns" style={{ alignItems: "center" }}>
                    <span className="mono muted">
                      Pilot Manager v{APP_VERSION}
                      {guiUpdate && !guiUpdate.hasUpdate ? ` (${t.guiUpToDate})` : ""}
                    </span>
                    {guiUpdate?.hasUpdate && (
                      <>
                        {guiUpdate.canSelfUpdate && (
                          <button
                            className="btn primary"
                            disabled={guiUpdating}
                            onClick={() => void runApplyGuiUpdate()}
                          >
                            {guiUpdating ? t.applyingGuiUpdate : t.btnApplyGuiUpdate}
                          </button>
                        )}
                        <button
                          className="btn ghost"
                          onClick={() => openUrl(guiUpdate.releaseUrl)}
                        >
                          {t.openReleasePage}
                        </button>
                      </>
                    )}
                  </div>
                </div>
                <div className="info-row">
                  <div>{t.licenseLabel}</div>
                  <div className="mono muted">GPL-3.0</div>
                </div>
                <div className="info-row">
                  <div>{t.repoLabel}</div>
                  <button className="btn ghost" onClick={() => openUrl(PILOT_REPO_URL)}>
                    {t.openGithub}
                  </button>
                </div>
              </div>

              <div className="group-box">
                <div className="group-head">
                  <span>{t.buildGroup}</span>
                </div>
                <div className="meta-strip">{t.buildIntro}</div>
                {BUILD_STACK.map((item) => (
                  <div className="info-row" key={item.name}>
                    <div>
                      <div>{item.name}</div>
                      <div className="info-sub">{lang === "de" ? item.descDe : item.desc}</div>
                    </div>
                    <button className="btn ghost" onClick={() => openUrl(item.url)}>
                      Link
                    </button>
                  </div>
                ))}
              </div>
            </div>
          </>
        )}

        <footer className="statusbar">
          <span className={statusMsg.err ? "err" : ""}>{statusMsg.text}</span>
          <span className="mono">
            {activeSd ? `${activeSd.drive}\\pilot` : t.noSdShort}
          </span>
        </footer>
      </main>

      {dragHover && activeSd && (
        <div className="drop-overlay">{t.dropOverlay(activeSd.drive)}</div>
      )}

      {confirmModal && (
        <div className="modal-mask" onClick={() => setConfirmModal(null)}>
          <div className="modal-card" onClick={(e) => e.stopPropagation()}>
            <div className="modal-head">{confirmModal.title}</div>
            <div className="modal-body">{confirmModal.message}</div>
            <div className="modal-foot">
              <button className="btn" onClick={() => setConfirmModal(null)}>
                {t.cancel}
              </button>
              <button
                className={confirmModal.danger ? "btn danger-outline" : "btn primary"}
                onClick={confirmModal.onConfirm}
              >
                {t.confirmExec}
              </button>
            </div>
          </div>
        </div>
      )}

      {replaceModal && activeSd && (
        <div className="modal-mask" onClick={() => setReplaceModal(null)}>
          <div
            className="modal-card"
            style={{ width: 520 }}
            onClick={(e) => e.stopPropagation()}
          >
            <div className="modal-head">{t.replaceConfirmTitle}</div>
            <div className="modal-body">
              <div style={{ marginBottom: 10 }}>
                {replaceModal.isDowngrade
                  ? t.replaceWarnDowngrade(activeSd.drive, replaceModal.fileName)
                  : t.replaceWarnCustom(activeSd.drive, replaceModal.fileName)}
              </div>
              <div
                style={{
                  background: "var(--nav-bg)",
                  border: "1px solid var(--border)",
                  borderRadius: 6,
                  padding: "8px 10px",
                  fontSize: 11.5,
                  display: "flex",
                  flexDirection: "column",
                  gap: 8,
                }}
              >
                <div>
                  <div style={{ color: "var(--warn)", fontWeight: 600, marginBottom: 2 }}>
                    {t.replaceLocalLabel} ·{" "}
                    {replaceModal.localVersion
                      ? `v${replaceModal.localVersion}`
                      : t.replaceUnknownVer}
                    {replaceModal.localSource ? ` (${replaceModal.localSource})` : ""}
                  </div>
                  <div className="mono" style={{ wordBreak: "break-all", color: "#d5d8e0" }}>
                    SHA-256: {replaceModal.localSha || "-"}
                  </div>
                </div>
                <div style={{ borderTop: "1px solid var(--border)", paddingTop: 8 }}>
                  <div style={{ color: "var(--ok)", fontWeight: 600, marginBottom: 2 }}>
                    {t.replaceRemoteLabel} ·{" "}
                    {replaceModal.remoteVersion
                      ? `v${replaceModal.remoteVersion}`
                      : t.replaceUnknownVer}
                  </div>
                  <div className="mono" style={{ wordBreak: "break-all", color: "#d5d8e0" }}>
                    SHA-256: {replaceModal.remoteSha || t.replaceNoSha}
                  </div>
                </div>
              </div>
            </div>
            <div className="modal-foot">
              <button className="btn" onClick={() => setReplaceModal(null)}>
                {t.cancel}
              </button>
              <button
                className="btn danger-outline"
                disabled={!!downloadingId}
                onClick={replaceModal.onConfirm}
              >
                {t.btnConfirmReplace}
              </button>
            </div>
          </div>
        </div>
      )}

      {announcement && (() => {
        const pickLoc = (map: Record<string, string> | undefined, fb: string) =>
          (map?.[lang] || map?.en || map?.zh || Object.values(map || {}).find((v) => v.trim()) || fb).trim();
        const annTitle = pickLoc(announcement.title, t.announcementDefaultTitle);
        const annBody = pickLoc(announcement.body, "");
        const annLink = pickLoc(announcement.linkLabel, t.announcementOpenLink);
        const borderColor =
          announcement.severity === "critical"
            ? "var(--danger)"
            : announcement.severity === "warning"
              ? "var(--warn)"
              : "var(--accent)";
        const dismissAnn = () => {
          if (announcement.dismissible) {
            localStorage.setItem("pilot_dismissed_announcement_id", announcement.id);
          }
          setAnnouncement(null);
        };
        return (
          <div className="modal-mask" onClick={() => announcement.dismissible && setAnnouncement(null)}>
            <div
              className="modal-card"
              style={{ width: 520, borderColor }}
              onClick={(e) => e.stopPropagation()}
            >
              <div className="modal-head" style={{ display: "flex", alignItems: "center", gap: 8 }}>
                <span>{annTitle}</span>
                {announcement.severity && announcement.severity !== "info" && (
                  <span className={`tag ${announcement.severity === "critical" ? "danger" : "warn"}`}>
                    {announcement.severity.toUpperCase()}
                  </span>
                )}
              </div>
              <div className="modal-body" style={{ maxHeight: "55vh", overflowY: "auto" }}>
                <MarkdownView
                  text={annBody}
                  onOpenUrl={openUrl}
                  onImageClick={(title, url) => setZoomedImg({ title, url })}
                />
              </div>
              <div className="modal-foot">
                {announcement.url && (
                  <button className="btn" onClick={() => openUrl(announcement.url)}>
                    {annLink}
                  </button>
                )}
                <button className="btn primary" onClick={dismissAnn}>
                  {announcement.dismissible ? t.announcementDismiss : t.announcementClose}
                </button>
              </div>
            </div>
          </div>
        );
      })()}

      {releaseModal && (
        <div className="modal-mask" onClick={() => setReleaseModal(null)}>
          <div
            className="modal-card"
            style={{
              width: "min(860px, 92vw)",
              height: "min(560px, 82vh)",
              display: "flex",
              flexDirection: "column",
              overflow: "hidden",
            }}
            onClick={(e) => e.stopPropagation()}
          >
            <div
              className="modal-head"
              style={{
                display: "flex",
                alignItems: "center",
                gap: 8,
                flexWrap: "wrap",
                flexShrink: 0,
              }}
            >
              <span>{t.releaseModalTitle(releaseModal.name)}</span>
              {(releaseModal.info?.tag || releaseModal.version) && (
                <span className="tag muted mono">
                  {releaseModal.info?.tag || `v${releaseModal.version}`}
                </span>
              )}
              {releaseModal.author && (
                <span className="tag muted">@{releaseModal.author}</span>
              )}
              {releaseModal.info?.prerelease && <span className="tag warn">Pre-release</span>}
            </div>
            <div
              className="modal-body"
              style={{
                flex: 1,
                minHeight: 0,
                display: "flex",
                gap: 18,
                overflow: "hidden",
                padding: "14px 18px",
              }}
            >
              {/* Left pane: module preview + card summary */}
              <div
                style={{
                  width: 270,
                  flexShrink: 0,
                  display: "flex",
                  flexDirection: "column",
                  gap: 10,
                  overflowY: "auto",
                  paddingRight: 14,
                  borderRight: "1px solid var(--border)",
                }}
              >
                {releaseModal.preview ? (
                  <img
                    src={releaseModal.preview}
                    alt={releaseModal.name}
                    onClick={() =>
                      setZoomedImg({ title: releaseModal.name, url: releaseModal.preview! })
                    }
                    style={{
                      width: "100%",
                      aspectRatio: "16 / 9",
                      objectFit: "cover",
                      borderRadius: 8,
                      border: "1px solid var(--border)",
                      cursor: "zoom-in",
                      background: "#141518",
                      flexShrink: 0,
                    }}
                  />
                ) : (
                  <div
                    style={{
                      width: "100%",
                      aspectRatio: "16 / 9",
                      borderRadius: 8,
                      border: "1px solid var(--border)",
                      background: "#181a1e",
                      color: "var(--muted)",
                      fontSize: 13,
                      fontFamily: "var(--mono)",
                      display: "flex",
                      alignItems: "center",
                      justifyContent: "center",
                      letterSpacing: "0.6px",
                      flexShrink: 0,
                    }}
                  >
                    {(releaseModal.id || releaseModal.name).toUpperCase()}
                  </div>
                )}
                <div style={{ fontWeight: 600, fontSize: 14, lineHeight: 1.4 }}>
                  {releaseModal.name}
                </div>
                {releaseModal.fallbackDesc && (
                  <div style={{ fontSize: 12.5, lineHeight: 1.55, color: "#cfd4de" }}>
                    {releaseModal.fallbackDesc}
                  </div>
                )}
                {releaseModal.notes && (
                  <div style={{ fontSize: 12, lineHeight: 1.5, color: "var(--warn)" }}>
                    {t.labelNote}: {releaseModal.notes}
                  </div>
                )}
                <div
                  className="mono muted"
                  style={{
                    fontSize: 11.5,
                    display: "flex",
                    flexDirection: "column",
                    gap: 4,
                    marginTop: "auto",
                    paddingTop: 8,
                    borderTop: "1px solid var(--border)",
                  }}
                >
                  {releaseModal.soName && <div>{releaseModal.soName}</div>}
                  {releaseModal.models && releaseModal.models.length > 0 && (
                    <div>
                      {t.labelModel}: {releaseModal.models.join(", ")}
                    </div>
                  )}
                  {releaseModal.requires && releaseModal.requires.length > 0 && (
                    <div>
                      {t.labelDeps}: {releaseModal.requires.join(", ")}
                    </div>
                  )}
                </div>
              </div>

              {/* Right pane: GitHub Release notes */}
              <div
                style={{
                  flex: 1,
                  minWidth: 0,
                  overflowY: "auto",
                  paddingRight: 4,
                }}
              >
                {releaseModal.loading ? (
                  <div className="muted" style={{ paddingTop: 6 }}>
                    {t.releaseLoading}
                  </div>
                ) : releaseModal.info ? (
                  <>
                    {(releaseModal.info.title || releaseModal.info.publishedAt) && (
                      <div
                        style={{
                          marginBottom: 10,
                          paddingBottom: 8,
                          borderBottom: "1px solid var(--border)",
                        }}
                      >
                        {releaseModal.info.title && (
                          <div style={{ fontWeight: 600, fontSize: 14, marginBottom: 4 }}>
                            {releaseModal.info.title}
                          </div>
                        )}
                        <div
                          className="mono muted"
                          style={{ fontSize: 12, display: "flex", gap: 14, flexWrap: "wrap" }}
                        >
                          {releaseModal.info.tag && (
                            <span>
                              {t.releaseTagLabel}: {releaseModal.info.tag}
                            </span>
                          )}
                          {releaseModal.info.publishedAt && (
                            <span>
                              {t.releasePublishedAt}: {releaseModal.info.publishedAt.slice(0, 10)}
                            </span>
                          )}
                        </div>
                      </div>
                    )}
                    <MarkdownView
                      text={releaseModal.info.body.trim() || t.releaseEmptyBody}
                      onOpenUrl={openUrl}
                      onImageClick={(title, url) => setZoomedImg({ title, url })}
                    />
                  </>
                ) : (
                  <div style={{ color: "var(--warn)", lineHeight: 1.6 }}>
                    {releaseModal.error
                      ? t.releaseLoadFailed(releaseModal.error)
                      : t.releaseEmptyBody}
                  </div>
                )}
              </div>
            </div>
            <div className="modal-foot" style={{ flexShrink: 0 }}>
              {releaseModal.releasesUrl && (
                <button className="btn" onClick={() => openUrl(releaseModal.releasesUrl!)}>
                  {t.releaseOpenGithub}
                </button>
              )}
              <button className="btn primary" onClick={() => setReleaseModal(null)}>
                {t.announcementClose}
              </button>
            </div>
          </div>
        </div>
      )}

      {compatModal && (
        <div className="modal-mask" onClick={() => setCompatModal(null)}>
          <div
            className="modal-card"
            style={{ width: 480 }}
            onClick={(e) => e.stopPropagation()}
          >
            <div className="modal-head">{t.compatModalTitle}</div>
            <div className="modal-body">
              {t.compatModalIntro(
                compatModal.targetDisplayName,
                compatModal.target.version
              )}
              {"\n\n"}
              {compatModal.compat.issues.map(formatCompatIssue).join("\n")}
            </div>
            <div className="modal-foot">
              <button className="btn" onClick={() => setCompatModal(null)}>
                {t.cancel}
              </button>
              <button
                className="btn"
                disabled={!!downloadingId}
                onClick={() => {
                  const modal = compatModal;
                  setCompatModal(null);
                  void onDirectInstall(
                    modal.target.id,
                    modal.targetDisplayName,
                    modal.target.downloadUrl!,
                    modal.target.sha256,
                    modal.targetSo,
                    modal.target.version,
                    modal.target.id
                  );
                }}
              >
                {t.compatBtnContinueOnly}
              </button>
              {(compatModal.compat.actionQueue.length > 1 ||
                compatModal.compat.enableFiles.length > 0) && (
                <button
                  className="btn primary"
                  disabled={!!downloadingId}
                  onClick={() => {
                    const modal = compatModal;
                    setCompatModal(null);
                    void runModuleQueue(
                      modal.compat.actionQueue,
                      modal.compat.enableFiles
                    );
                  }}
                >
                  {t.compatBtnWithDeps(
                    compatModal.compat.actionQueue.length +
                      compatModal.compat.enableFiles.length
                  )}
                </button>
              )}
            </div>
          </div>
        </div>
      )}
    </div>
  );
}
