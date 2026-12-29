import type { ImageHandle } from "ziran";
import { desktop_request, desktop_capabilities, desktop_activity } from "./client.c";

export type NetworkChange = {
  uri: string;
  revision: string;
  local?: string;
  origin?: string;
  originRevision?: string;
  previousMode?: number;
  digest?: string;
  token?: string;
};
export type DesktopError = {
  changes?: NetworkChange[];
  historyIncomplete?: boolean;
  ok: false;
  error:
    | "unsupported"
    | "unavailable"
    | "denied"
    | "invalid"
    | "missing"
    | "exists"
    | "cancelled"
    | "limit"
    | "io"
    | "protocol";
  message: string;
  mergeable?: boolean;
  replaceable?: boolean;
};
export type DesktopHandler = { id: string; name: string };
export type DesktopVolume = {
  name: string;
  path: string;
  size: number;
  free: number;
  removable: boolean;
};
export type DesktopLocation = { path: string } | { uri: string };
export type DesktopCapabilities = {
  ok: true;
  icons: boolean;
  thumbnails: boolean;
  terminal: boolean;
  handlers: boolean;
  choose: boolean;
  volumes: boolean;
  devices: boolean;
  network: boolean;
  fileManager: boolean;
  launchers: boolean;
  launcherEditor: boolean;
  /** Mounted listings can report the server's total and free space. */
  serverSpace: boolean;
  /** The Catfish file search is installed. */
  catfish: boolean;
  actions: boolean;
  extensions: boolean;
  recent: boolean;
  links: boolean;
  newWindow: boolean;
  windowGroup: boolean;
  activity: boolean;
};
export type DesktopDevice = {
  id: number;
  uuid?: string;
  volumeId?: number;
  name: string;
  path: string;
  uri?: string;
  mounted: boolean;
  canMount: boolean;
  shouldAutomount: boolean;
  canUnmount: boolean;
  canEject: boolean;
  /** Ejecting stops the whole drive. Name the action after what that means. */
  stop?: "remove" | "disconnect" | "stop" | "lock";
};
export type NetworkLocation = {
  name: string;
  uri: string;
  browse: boolean;
  file?: boolean;
  link?: boolean;
  linkTarget?: string;
  canTrash?: boolean;
  canChmod?: boolean;
  mode?: number;
  uid?: number;
  gid?: number;
  revision?: string;
  size?: number;
  allocatedSize?: number;
  modified?: number;
  created?: number;
  accessed?: number;
  changed?: number;
};
export type NetworkRequest =
  | { op: "previewText" | "previewImage"; uri: string }
  | { op: "browseNetwork"; uri: string }
  | { op: "browseMounted"; uri: string; pageSize?: number; space?: boolean }
  | {
      op: "copyRemote" | "moveRemote";
      uri: string;
      expected?: string;
      destination: string;
      name?: string;
      direct?: boolean;
      verify?: boolean;
      merge?: boolean;
      interactive?: boolean;
      replace?: boolean;
    }
  | { op: "deleteRemote" | "trashRemote"; uri: string; expected?: string }
  | { op: "resolveRemote"; uri: string; expected: string }
  | {
      op: "linkRemote";
      uri: string;
      expected: string;
      destination: string;
      name: string;
    }
  | {
      op: "chmodRemote";
      uri: string;
      mode: number;
      fileMode?: number;
      expected: string;
    }
  | { op: "restoreMove"; uri: string; token: string }
  | { op: "restoreReplacement"; uri: string; token: string }
  | { op: "removeDownload"; uri: string; source: string; digest: string }
  | {
      op: "removeCreatedRemote" | "restoreTrashedRemote";
      uri: string;
      expected: string;
      digest: string;
    }
  | { op: "renameRemote"; uri: string; name: string; expected?: string }
  | { op: "openRemote"; uri: string; handler?: string }
  | {
      op: "download" | "moveToLocal";
      digest?: string;
      uri: string;
      expected?: string;
      directory: string;
      name?: string;
      direct?: boolean;
      verify?: boolean;
      merge?: boolean;
      interactive?: boolean;
      replace?: boolean;
    }
  | {
      op: "upload" | "moveToServer";
      digest?: string;
      uri: string;
      source: string;
      name?: string;
      direct?: boolean;
      verify?: boolean;
      merge?: boolean;
      interactive?: boolean;
      replace?: boolean;
    }
  | {
      op: "createRemoteFile" | "createRemoteFolder";
      uri: string;
      name: string;
    }
  | {
      op: "pollNetwork";
      paused?: boolean;
      decision?: { id: number; action: "skip" | "replace" | "keep"; name?: string };
    }
  | { op: "cancelNetwork" };
export type NetworkState = {
  changes?: NetworkChange[];
  historyIncomplete?: boolean;
  ok: true;
  pending: boolean;
  locations: NetworkLocation[];
  transferred?: number;
  space?: { size: number; free: number };
  collision?: { id: number; uri: string; replaceable: boolean };
  skipped?: number;
  text?: string;
  image?: ImageHandle;
  sourceWidth?: number;
  sourceHeight?: number;
};
export type DeviceRequest =
  | { op: "mount" | "unmount" | "eject"; device: number }
  | { op: "connect"; uri: string }
  | { op: "pollDevice" | "cancelDevice" };
export type DeviceState = { ok: true; pending: boolean; path: string; uri?: string };
export type DeviceList = { ok: true; devices: DesktopDevice[] };
export type ExtensionQuery = {
  op:
    | "fileActions"
    | "folderActions"
    | "extensionSettings"
    | "propertyPages"
    | "renamers"
    | "dropActions"
    | "sendTo";
  paths: string[];
};
export type ExtensionItem = { id: number; name: string; enabled: boolean };
export type ExtensionList = { ok: true; items: ExtensionItem[] };
export type RecentFiles = { ok: true; paths: string[] };
export type FileManagerEvent = {
  ok: true;
  active: boolean;
  method: "" | "ShowFolders" | "ShowItems" | "ShowItemProperties";
  paths: string[];
};
export type LauncherInfo = {
  ok: true;
  command: string;
  version: string;
  /** Installed launchers and launchers the owner approved with these contents. */
  trusted: boolean;
  /** The address a link launcher opens. */
  url?: string;
  name?: string;
  icon?: string;
};
export const inspectLauncher = desktop_request as (request: {
  op: "inspectLauncher";
  path: string;
}) => LauncherInfo | DesktopError;
/** `offerDefault` lets the user also make the choice the default application. */
export type ChooseRequest = { op: "choose"; offerDefault?: boolean } & DesktopLocation;
export type DesktopRequest =
  | { op: "editLauncher" | "inspectLauncher"; path: string }
  /** `trust` marks the inspected contents as secure before launching them. */
  | { op: "runLauncher"; path: string; version: string; trust?: boolean }
  | { op: "openTabs" | "selectTabs"; paths: string[] }
  /** Start `thunar-volman` for devices connected since the first call. */
  | { op: "pollVolumeManager" }
  | { op: "pollTabs" | "pollFileManager" | "pollWindows" | "closeWindows" }
  | { op: "recent" }
  | { op: "forgetRecent"; path: string }
  | ExtensionQuery
  | { op: "activateExtension"; id: number }
  | { op: "dismissExtensions" | "pumpExtensions" }
  | NetworkRequest
  | DeviceRequest
  | { op: "action"; path: string; argv: string[]; startupName?: string }
  | { op: "devices" }
  | { op: "capabilities" | "volumes" | "activity" }
  | ({ op: "handlers" } & DesktopLocation)
  | ChooseRequest
  | ({ op: "open"; handler?: string } & DesktopLocation)
  | ({ op: "setDefault"; handler: string } & DesktopLocation)
  | { op: "newWindow"; uri: string }
  | { op: "terminal" | "newWindow"; path: string }
  | ArtworkRequest
  | { op: "release"; image: ImageHandle };
export type HandlerResult = {
  ok: true;
  mime: string;
  defaultHandler: string;
  handlers: DesktopHandler[];
};
export type VolumeResult = { ok: true; volumes: DesktopVolume[]; revision: number };
export type ArtworkResult = {
  ok: true;
  image: ImageHandle;
  /** Encoded source dimensions before thumbnail scaling and EXIF rotation. */
  sourceWidth?: number;
  sourceHeight?: number;
};
export type ChoiceResult = { ok: true; handler: DesktopHandler };
/** Aggregate OS idle time and uptime including/excluding suspend, in milliseconds. */
export type DesktopActivity = {
  ok: true;
  idleMs: number;
  elapsedMs: number;
  awakeMs: number;
};
export type DesktopResult =
  | DesktopError
  | DesktopCapabilities
  | FileManagerEvent
  | RecentFiles
  | HandlerResult
  | VolumeResult
  | ArtworkResult
  | ChoiceResult
  | DesktopActivity
  | LauncherInfo
  | NetworkState
  | DeviceState
  | DeviceList
  | ExtensionList
  | { ok: true };

/** Paths use the reversible absolute virtual spelling returned by namespace. */
export const desktopRequest = desktop_request as (
  request: DesktopRequest
) => DesktopResult;
export const pollWindows = desktop_request as (request: {
  op: "pollWindows";
}) => { ok: true; closeRequested: boolean } | DesktopError;
export const recentFiles = desktop_request as (request: {
  op: "recent";
}) => RecentFiles | DesktopError;
export const desktopCapabilities = desktop_capabilities as () => DesktopCapabilities;
/** No key, pointer, window or application information is collected. */
export const desktopActivity = desktop_activity as () => DesktopActivity | DesktopError;
export type ArtworkRequest =
  | { op: "icon" | "thumbnail"; path: string; size: number }
  | { op: "themeIcon"; name: string; size: number };
export const desktopArtwork = desktop_request as (
  request: ArtworkRequest
) => ArtworkResult | DesktopError;
export const desktopHandlers = desktop_request as (
  request: { op: "handlers" } & DesktopLocation
) => HandlerResult | DesktopError;
export const desktopVolumes = desktop_request as (request: {
  op: "volumes";
}) => VolumeResult | DesktopError;
export const chooseHandler = desktop_request as (
  request: ChooseRequest
) => ChoiceResult | DesktopError;

export const desktopNetwork = desktop_request as (
  request: NetworkRequest
) => NetworkState | DesktopError;
export const desktopDevices = desktop_request as (request: {
  op: "devices";
}) => DeviceList | DesktopError;
export const desktopDevice = desktop_request as (
  request: DeviceRequest
) => DeviceState | DesktopError;

export const desktopExtensions = desktop_request as (
  request: ExtensionQuery
) => ExtensionList | DesktopError;

export const activateExtension = desktop_request as (request: {
  op: "activateExtension";
  id: number;
}) => { ok: true; names?: string[] } | DesktopError;

/** Opt into local file-manager requests for the lifetime of this client. */
export const pollFileManager = desktop_request as (request: {
  op: "pollFileManager" | "pollTabs";
}) => FileManagerEvent | DesktopError;
