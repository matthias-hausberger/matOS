export interface FirmwareMeta {
  catalog_id?: string;
  name?: string;
  version?: string;
  source_url?: string;
  default_rotation?: number;
  downloaded_at?: number;
}

export interface LocalFirmware {
  filename: string;
  path: string;
  size: number;
  size_mb: number;
  modified: number;
  is_merged_flash: boolean;
  has_partition_table: boolean;
  chip_hint: string;
  elf_path: string | null;
  meta?: FirmwareMeta;
}

export interface CatalogFirmware {
  id: string;
  name: string;
  description: string;
  repo: string;
  asset_pattern: string;
  category: string;
  homepage: string;
  default_rotation: number;
  installed: boolean;
  local_filename: string | null;
}

export interface UnifiedFirmware {
  id: string;
  kind: "project" | "catalog" | "custom";
  name: string;
  description: string;
  category: string;
  homepage: string | null;
  repo: string | null;
  default_rotation: number;
  installed: boolean;
  installed_version?: string | null;
  latest_remote_version?: string | null;
  update_available?: boolean;
  versions: LocalFirmware[];
}

export interface HardwareState {
  attached: boolean;
  backlight: boolean;
  display_on: boolean;
  lcd_power: boolean;
  speaker_enable: boolean;
  btn_a: boolean;
  btn_b: boolean;
  btn_pwr: boolean;
  battery_mv: number;
  usb_connected: boolean;
  imu: {
    pitch: number;
    roll: number;
    yaw: number;
    shaking: boolean;
    temp_c?: number;
  };
  stats: {
    spi_transfers: number;
    frame_seq: number;
    i2c: {
      bmi270: number;
      m5pm1: number;
      es8311: number;
    };
  };
}

export interface EmulatorStatus {
  running: boolean;
  powered_on?: boolean;
  esp_emu_available: boolean;
  firmware: LocalFirmware | null;
  wifi: {
    ssid: string;
    password: string;
  };
  connectivity?: {
    wifi_enabled: boolean;
    ble_enabled: boolean;
  };
  display: {
    width: number;
    height: number;
    offset_mode: "auto" | "sticks3" | "raw";
    panel_inverted: boolean;
  };
  started_at: number | null;
  hardware: HardwareState | null;
}

export interface SerialEntry {
  ts: number;
  stream: "uart" | "system" | "tx";
  line: string;
}

export interface IrEvent {
  dir: "tx" | "rx";
  ts: number;
  detail: string;
}

export interface DownloadProgress {
  catalog_id: string;
  filename: string;
  received: number;
  total: number;
  percent: number;
}

/** Wi-Fi push-to-talk and the Wispr bridge of the local server (local development only). */
export interface CompanionAudioStatus {
  udp_port: number;
  udp_listening: boolean;
  ptt_active: boolean;
  active_source: string | null;
  sample_rate: number;
  rms_level: number;
  wave_history?: number[];
  packets_received: number;
  bytes_received: number;
  has_recording: boolean;
  recording_duration_s: number;
  recording_at: number | null;
  wispr?: {
    enabled: boolean;
    hotkey: "fn" | "right_option" | "right_command";
    key_down: boolean;
    last_ok: boolean | null;
  };
}

export interface DiscoveredDevice {
  id: string;
  name: string;
  kind: "emulator" | "hardware";
  online: boolean;
  paired?: boolean;
  transports: string[]; // Priority order: "usb" | "wifi" | "ble" | "ble-adv" | "cosim"
  active_transport?: "usb" | "wifi" | "ble" | "cosim" | null;
  ip: string | null;
  ssid: string | null;
  version: string;
  battery_pct: number | null;
  usb: boolean;
  ble_address: string | null;
  ble_connected: boolean;
  usb_port: string | null;
  last_seen: number | null;
}

export interface PendingPairRequest {
  id: string;
  name: string;
  code: string;
  ip: string;
  version: string;
  ts: number;
}

export interface PairedStickInfo {
  id: string;
  name: string;
  last_ip?: string;
  paired_at?: number;
}

export interface PairingState {
  studio: {
    name: string;
    host: string;
    port: number;
    audio_port: number;
  };
  paired: PairedStickInfo[];
  pending: PendingPairRequest[];
}

export type ReleaseChannel = "local" | "stable" | "beta" | "alpha";

export interface MatosStatus {
  companion_version?: string;
  min_compat_fw_version?: string;
  max_compat_fw_version?: string;
  idf_installed: boolean;
  idf_path: string | null;
  project_dir: string;
  firmware_source?: "release" | "local_build" | null;
  release_repo?: string;
  release_channel?: ReleaseChannel;
  use_local_build?: boolean;
  latest_release_version?: string | null;
  latest_release_channel?: ReleaseChannel | null;
  latest_release_url?: string | null;
  release_update_available?: boolean;
  merged_bin_ready: boolean;
  merged_filename: string | null;
  source_version?: string;
  built_version?: string;
  source_dirty?: boolean;
  config_dirty?: boolean;
  build_needed?: boolean;
  change_reason?: string;
  ota_ready: boolean;
  ota_size: number;
  ota_sha: string | null;
  ota_built_at: number | null;
  ota_urls: {
    emulator: string;
    lan: string;
  };
}
