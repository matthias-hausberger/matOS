import { crc32, decodePttAdpcmBlock, decodeWalkieAdpcm, encodeWalkieAdpcm } from "./codec";
import { IS_WEB } from "./env";

// GATT layout shared with firmware/matos/main/matos_mic_ptt.c
const uuid = (n: number) => `4d61744f-5300-4d69-6300-00000000000${n}`;
export const MATOS_SERVICE = uuid(1);
const AUDIO_CHAR = uuid(2);
const CTRL_CHAR = uuid(3);
const PROXY_CHAR = uuid(4);
const OTA_CHAR = uuid(5);
const WALKIE_CHAR = uuid(6);

const WRITE_CHUNK = 160; // JSON writes with response stay well below the ATT MTU
const OTA_CHUNK = 177; // OTA data per write-without-response packet (+5 B header fits a 185 B MTU)
const OTA_WINDOW = 8192;

// reconnecting: a short drop, the stick still counts as online. waiting: the stick is off or asleep; this browser
// reconnects on its own as soon as it is back.
export type BleStatus = "idle" | "connecting" | "connected" | "reconnecting" | "waiting";

export interface BleState {
  status: BleStatus;
  name: string | null;
  version: string | null;
  canReadConfig: boolean;
  hasOta: boolean;
  hasWalkie: boolean;
  error: string | null;
}

export interface PttAudioPacket {
  pcm: Int16Array;
  rate: number;
  active: boolean;
  end: boolean;
}

export type WalkieEvent =
  | { event: "status"; listen?: boolean; volume?: number }
  | { event: "channel"; channel: number }
  | { event: "ptt_start" | "ptt_end" | "call_beep"; sender: string; channel: number }
  | { event: "audio"; sender: string; channel: number; pcm: Int16Array; pred: number; idx: number; payload: Uint8Array };

type Listener<T> = (value: T) => void;

class Emitter<T> {
  private listeners = new Set<Listener<T>>();
  on(fn: Listener<T>): () => void {
    this.listeners.add(fn);
    return () => this.listeners.delete(fn);
  }
  emit(value: T) {
    for (const fn of this.listeners) fn(value);
  }
}

const enc = new TextEncoder();
const dec = new TextDecoder();

function sleep(ms: number) {
  return new Promise((r) => window.setTimeout(r, ms));
}

/** Background tabs get throttled Bluetooth: retry once the tab is visible again. */
function whenVisible(): Promise<void> {
  if (document.visibilityState === "visible") return Promise.resolve();
  return new Promise((resolve) => {
    const on = () => {
      if (document.visibilityState !== "visible") return;
      document.removeEventListener("visibilitychange", on);
      resolve();
    };
    document.addEventListener("visibilitychange", on);
  });
}

const LAST_DEVICE_KEY = "matos.ble.last"; // {id, name} of the stick to restore after a page reload; cleared by Disconnect

/** Connection events in the browser console (DevTools), with Chrome's raw errors, to diagnose drops. */
function bleLog(msg: string, err?: unknown) {
  const t = new Date().toLocaleTimeString();
  if (err === undefined) console.info(`[MatOS BLE ${t}] ${msg}`);
  else console.warn(`[MatOS BLE ${t}] ${msg}:`, err instanceof Error ? `${err.name}: ${err.message}` : err);
}

function friendlyBleError(e: unknown): string {
  const msg = e instanceof Error ? e.message : String(e);
  if (/cancel|disconnected|unknown reason|connection failed|NetworkError/i.test(msg))
    return "The stick did not answer over Bluetooth. Wake it with a button press, keep it nearby and try again.";
  return msg;
}

/** Waits for text messages (OTA notifications) one at a time, with a timeout. */
class MessageQueue {
  private items: string[] = [];
  private waiter: ((v: string) => void) | null = null;
  push(msg: string) {
    if (this.waiter) {
      const w = this.waiter;
      this.waiter = null;
      w(msg);
    } else {
      this.items.push(msg);
    }
  }
  next(timeoutMs: number): Promise<string | null> {
    const item = this.items.shift();
    if (item !== undefined) return Promise.resolve(item);
    return new Promise((resolve) => {
      const t = window.setTimeout(() => {
        this.waiter = null;
        resolve(null);
      }, timeoutMs);
      this.waiter = (v) => {
        window.clearTimeout(t);
        resolve(v);
      };
    });
  }
}

export interface OtaOptions {
  pairToken: string;
  /** Where the stick should try to download over its own Wi-Fi first (GitHub HTTPS or the local Studio). */
  otaUrl?: string;
  /** Loaded only if the stick falls back to a Bluetooth update. */
  loadBinary: () => Promise<Uint8Array>;
  onLog: (line: string) => void;
}

/** One Web Bluetooth connection to a MatOS stick: settings, pairing, updates, push-to-talk audio, walkie-talkie and the HTTP relay. */
export class BleLink {
  readonly state = new Emitter<BleState>();
  readonly audio = new Emitter<PttAudioPacket>();
  readonly walkie = new Emitter<WalkieEvent>();

  private snapshot: BleState = {
    status: "idle",
    name: null,
    version: null,
    canReadConfig: false,
    hasOta: false,
    hasWalkie: false,
    error: null,
  };
  private device: BluetoothDevice | null = null;
  private chars = new Map<string, BluetoothRemoteGATTCharacteristic>();
  private gattQueue: Promise<unknown> = Promise.resolve();
  private manualDisconnect = false;
  private looping = false;
  private wakeLoop: (() => void) | null = null;
  private otaQueue: MessageQueue | null = null;
  /**
   * An update started on the stick itself (Settings -> Studio -> Studio Update) asks for the image with BLE_READY.
   * Returns the pairing token and image source, or null when this Companion cannot serve that stick.
   */
  onStickUpdate: (() => Promise<{ token: string; loadBinary: () => Promise<Uint8Array>; log: (l: string) => void } | null>) | null =
    null;
  /**
   * The hosted web app has no Studio: the stick's Studio requests (127.0.0.1 over the Bluetooth proxy) are answered here,
   * e.g. GET /api/ota/check for Software Update. Returns null for paths it does not serve.
   */
  onStudioRequest: ((path: string) => Promise<{ status: number; body: string } | null>) | null = null;
  private ctrlRx = "";
  private configWaiter: { resolve: (v: Record<string, unknown>) => void; reject: (e: Error) => void } | null = null;
  private proxyRx = "";
  private walkieSeq = 1;
  private walkiePred = 0;
  private walkieIdx = 0;
  walkieChannel = 1;

  get current(): BleState {
    return this.snapshot;
  }

  get connected(): boolean {
    return this.snapshot.status === "connected";
  }

  private set(patch: Partial<BleState>) {
    this.snapshot = { ...this.snapshot, ...patch };
    this.state.emit(this.snapshot);
  }

  /** Opens the browser's device picker (needs a click); with a name it only lists that stick. */
  async connect(name?: string): Promise<void> {
    const device = await navigator.bluetooth.requestDevice({
      filters: name ? [{ name }] : [{ services: [MATOS_SERVICE] }, { namePrefix: "MatOS" }],
      optionalServices: [MATOS_SERVICE],
    });
    bleLog(`picked ${device.name} (id ${device.id})`);
    await this.attach(device);
    localStorage.setItem(LAST_DEVICE_KEY, JSON.stringify({ id: device.id, name: device.name || "" }));
  }

  /**
   * After a page reload: reconnects to the stick this browser used last without the picker. Chrome remembers the
   * permission; getDevices() is missing in browsers that do not, then the user clicks Connect as before.
   */
  async restore(): Promise<boolean> {
    let last: { id?: string; name?: string } = {};
    try {
      last = JSON.parse(localStorage.getItem(LAST_DEVICE_KEY) || "{}");
    } catch {
      // older entry (plain name) or broken: nothing to restore
    }
    const bt = navigator.bluetooth as (Bluetooth & { getDevices?: () => Promise<BluetoothDevice[]> }) | undefined;
    if (!last.id) return false;
    if (!bt?.getDevices) {
      bleLog("restore: getDevices() not available in this browser, click Connect after a reload");
      return false;
    }
    if (this.device) return false;
    // By id: the browser may remember the same stick name more than once (e.g. under an old Bluetooth address)
    const device = (await bt.getDevices().catch(() => [] as BluetoothDevice[])).find((d) => d.id === last.id);
    if (!device || this.device) {
      bleLog(`restore: ${last.name} (id ${last.id}) is not among the devices this site may use`);
      return false;
    }
    const name = device.name || last.name || "MatOS";
    bleLog(`restore: reconnecting to ${name} (id ${device.id})`);
    this.device = device;
    this.manualDisconnect = false;
    device.removeEventListener("gattserverdisconnected", this.onDisconnected);
    device.addEventListener("gattserverdisconnected", this.onDisconnected);
    this.set({ status: "reconnecting", name, error: null });
    void this.reconnectLoop(0);
    return true;
  }

  async disconnect(): Promise<void> {
    bleLog("disconnect requested by the user");
    localStorage.removeItem(LAST_DEVICE_KEY);
    this.manualDisconnect = true;
    this.wakeLoop?.();
    this.device?.gatt?.disconnect();
    this.reset("idle");
  }

  private reset(status: BleStatus, error: string | null = null) {
    this.chars.clear();
    this.otaQueue?.push("__DISCONNECT__");
    this.configWaiter?.reject(new Error("Bluetooth connection lost"));
    this.configWaiter = null;
    this.ctrlRx = "";
    this.proxyRx = "";
    // While reconnecting it is still the same stick: keep its version so the page does not flash "no firmware"
    const version = status === "reconnecting" || status === "waiting" ? this.snapshot.version : null;
    this.set({ status, version, canReadConfig: false, hasOta: false, hasWalkie: false, error });
  }

  private async attach(device: BluetoothDevice) {
    if (this.device && this.device !== device) {
      this.manualDisconnect = true;
      this.device.gatt?.disconnect();
    }
    this.device = device;
    this.manualDisconnect = false;
    device.removeEventListener("gattserverdisconnected", this.onDisconnected);
    device.addEventListener("gattserverdisconnected", this.onDisconnected);
    this.set({ status: "connecting", name: device.name || "MatOS", error: null });
    try {
      await this.setupGatt(device);
    } catch (e) {
      bleLog(`connect to ${device.name} failed`, e);
      device.gatt?.disconnect();
      const msg = friendlyBleError(e);
      this.reset("idle", msg);
      throw new Error(msg);
    }
  }

  private onDisconnected = () => {
    if (this.looping) return; // a failed reconnect attempt, the loop carries on
    const wasConnected = this.snapshot.status === "connected";
    const by = this.manualDisconnect ? ", by the user" : "";
    bleLog(`link closed (was ${this.snapshot.status}${by}, tab ${document.visibilityState})`);
    this.reset(this.manualDisconnect ? "idle" : "reconnecting");
    if (!this.manualDisconnect && wasConnected) void this.reconnectLoop();
  };

  /**
   * Reconnects until it works or the user disconnects: quick retries for about a minute (display off, a reboot after
   * an update), then "waiting" with a retry every 10 s, plus an immediate one whenever the stick advertises again.
   */
  private async reconnectLoop(firstDelay = 1500) {
    const device = this.device;
    if (!device || this.looping) return;
    this.looping = true;
    const onAdvert = () => {
      if (this.wakeLoop) bleLog("stick advertises again: reconnecting now");
      this.wakeLoop?.();
    };
    const watch = new AbortController();
    let watching = false;
    try {
      const started = Date.now();
      let delay = firstDelay;
      let attempt = 0;
      while (!this.manualDisconnect && this.device === device && !this.connected) {
        await Promise.race([sleep(delay), new Promise<void>((r) => (this.wakeLoop = r))]);
        this.wakeLoop = null;
        await whenVisible();
        if (this.manualDisconnect || this.device !== device || this.connected) return;
        try {
          bleLog(`reconnect attempt ${++attempt}`);
          await this.setupGatt(device);
          bleLog(`reconnected after ${attempt} attempt(s)`);
          return;
        } catch (e) {
          bleLog(`reconnect attempt ${attempt} failed`, e);
          device.gatt?.disconnect();
        }
        if (Date.now() - started > 60000) {
          if (this.snapshot.status !== "waiting") {
            bleLog("stick unreachable for 1 min: waiting, retry every 10 s");
            this.reset("waiting");
          }
          delay = 10000;
          if (!watching && "watchAdvertisements" in device) {
            device.addEventListener("advertisementreceived", onAdvert);
            watching = await device
              .watchAdvertisements({ signal: watch.signal })
              .then(() => true)
              .catch((e) => {
                bleLog("watchAdvertisements() unavailable, polling only", e);
                return false;
              });
          }
        } else {
          delay = Math.min(10000, delay + 2000);
        }
      }
    } finally {
      this.looping = false;
      this.wakeLoop = null;
      device.removeEventListener("advertisementreceived", onAdvert);
      if (watching) watch.abort();
    }
  }

  private async setupGatt(device: BluetoothDevice) {
    // gatt.connect() never settles when the stick is off or out of range
    const server = await Promise.race([
      device.gatt!.connect(),
      sleep(20000).then(() => {
        device.gatt?.disconnect();
        throw new Error(`${device.name || "The stick"} did not answer over Bluetooth. Is it switched on and nearby?`);
      }),
    ]);
    const service = await server.getPrimaryService(MATOS_SERVICE);
    this.chars.clear();
    const optional = async (id: string) => {
      try {
        return await service.getCharacteristic(id);
      } catch {
        return null;
      }
    };

    const ctrl = await service.getCharacteristic(CTRL_CHAR);
    this.chars.set(CTRL_CHAR, ctrl);
    let canReadConfig = false;
    if (ctrl.properties.notify) {
      ctrl.addEventListener("characteristicvaluechanged", this.onCtrl);
      await ctrl.startNotifications();
      canReadConfig = true;
    }

    const audio = await optional(AUDIO_CHAR);
    if (audio) {
      this.chars.set(AUDIO_CHAR, audio);
      audio.addEventListener("characteristicvaluechanged", this.onAudio);
      await audio.startNotifications();
    }

    const proxy = await optional(PROXY_CHAR);
    if (proxy) {
      this.chars.set(PROXY_CHAR, proxy);
      proxy.addEventListener("characteristicvaluechanged", this.onProxy);
      await proxy.startNotifications();
    }

    const ota = await optional(OTA_CHAR);
    if (ota) {
      this.chars.set(OTA_CHAR, ota);
      ota.addEventListener("characteristicvaluechanged", this.onOta);
      await ota.startNotifications();
    }

    const walkie = await optional(WALKIE_CHAR);
    if (walkie) {
      this.chars.set(WALKIE_CHAR, walkie);
      walkie.addEventListener("characteristicvaluechanged", this.onWalkie);
      await walkie.startNotifications();
    }

    this.set({
      status: "connected",
      name: device.name || "MatOS",
      canReadConfig,
      hasOta: Boolean(ota),
      hasWalkie: Boolean(walkie),
      error: null,
    });
    await this.readVersion();
  }

  /** GATT operations must not overlap. */
  private gatt<T>(fn: () => Promise<T>): Promise<T> {
    const run = this.gattQueue.then(fn, fn);
    this.gattQueue = run.catch(() => undefined);
    return run;
  }

  private char(id: string): BluetoothRemoteGATTCharacteristic {
    const c = this.chars.get(id);
    if (!c || !this.connected) throw new Error("No MatOS stick connected over Bluetooth");
    return c;
  }

  async readVersion(): Promise<string | null> {
    try {
      const v = await this.gatt(() => this.char(CTRL_CHAR).readValue());
      const txt = dec.decode(v).trim();
      const ver = txt.includes(":") ? txt.split(":", 2)[1].trim() : "";
      if (ver) this.set({ version: ver });
      return ver || null;
    } catch {
      return this.snapshot.version;
    }
  }

  /** Sends a JSON command/config to the stick and checks its reply. */
  async sendJson(payload: Record<string, unknown>): Promise<void> {
    const raw = enc.encode(JSON.stringify(payload) + "\n");
    const ctrl = this.char(CTRL_CHAR);
    const ack = await this.gatt(async () => {
      for (let off = 0; off < raw.length; off += WRITE_CHUNK) {
        await ctrl.writeValueWithResponse(raw.slice(off, off + WRITE_CHUNK));
      }
      return dec.decode(await ctrl.readValue()).trim();
    });
    if (ack === "DENIED") throw new Error("The stick denied access (wrong PIN or pairing token).");
    if (ack.includes(":")) {
      const ver = ack.split(":", 2)[1].trim();
      if (ver) this.set({ version: ver });
    }
  }

  /** Reads the stick's live settings (needs MatOS with Bluetooth config read). */
  async readConfig(pairToken: string): Promise<Record<string, unknown>> {
    if (!this.snapshot.canReadConfig) throw new Error("This MatOS version can't send its settings over Bluetooth.");
    const ctrl = this.char(CTRL_CHAR);
    const raw = enc.encode(JSON.stringify({ cmd: "get_config", pair_token: pairToken }) + "\n");
    const result = new Promise<Record<string, unknown>>((resolve, reject) => {
      const t = window.setTimeout(() => {
        this.configWaiter = null;
        reject(new Error("The stick did not send its settings in time."));
      }, 8000);
      this.configWaiter = {
        resolve: (v) => {
          window.clearTimeout(t);
          resolve(v);
        },
        reject: (e) => {
          window.clearTimeout(t);
          reject(e);
        },
      };
    });
    this.ctrlRx = "";
    await this.gatt(async () => {
      for (let off = 0; off < raw.length; off += WRITE_CHUNK) {
        await ctrl.writeValueWithResponse(raw.slice(off, off + WRITE_CHUNK));
      }
    });
    return result;
  }

  private onCtrl = (ev: Event) => {
    const v = (ev.target as BluetoothRemoteGATTCharacteristic).value;
    if (!v) return;
    this.ctrlRx += dec.decode(v);
    let nl: number;
    while ((nl = this.ctrlRx.indexOf("\n")) !== -1) {
      const line = this.ctrlRx.slice(0, nl).trim();
      this.ctrlRx = this.ctrlRx.slice(nl + 1);
      const waiter = this.configWaiter;
      if (!waiter || !line) continue;
      this.configWaiter = null;
      if (line === "DENIED") {
        waiter.reject(new Error("The stick denied access (pairing token not accepted)."));
        continue;
      }
      try {
        const cfg = JSON.parse(line) as Record<string, unknown>;
        if (typeof cfg.version === "string" && cfg.version) this.set({ version: cfg.version });
        waiter.resolve(cfg);
      } catch {
        waiter.reject(new Error("The stick sent unreadable settings."));
      }
    }
  };

  // --- Push-to-Talk audio ---

  private onAudio = (ev: Event) => {
    const v = (ev.target as BluetoothRemoteGATTCharacteristic).value;
    if (!v) return;
    const raw = new Uint8Array(v.buffer, v.byteOffset, v.byteLength);
    if (raw.length >= 4 && raw[0] === 0x4d && raw[1] === 0x54) {
      const flags = raw[2];
      const rateKhz = raw[3];
      const payload = raw.slice(4);
      const pcm =
        flags & 0x80
          ? decodePttAdpcmBlock(payload)
          : new Int16Array(payload.buffer, payload.byteOffset, payload.byteLength >> 1);
      this.audio.emit({
        pcm,
        rate: rateKhz >= 8 ? rateKhz * 1000 : 16000,
        active: Boolean(flags & 0x01),
        end: Boolean(flags & 0x02),
      });
    } else {
      const copy = raw.slice();
      this.audio.emit({ pcm: new Int16Array(copy.buffer, 0, copy.length >> 1), rate: 16000, active: true, end: false });
    }
  };

  // --- HTTP relay: the stick asks the Companion to fetch weather / Clockify data when it has no Wi-Fi ---

  private onProxy = (ev: Event) => {
    const v = (ev.target as BluetoothRemoteGATTCharacteristic).value;
    if (!v) return;
    this.proxyRx += dec.decode(v);
    let nl: number;
    while ((nl = this.proxyRx.indexOf("\n")) !== -1) {
      const line = this.proxyRx.slice(0, nl).trim();
      this.proxyRx = this.proxyRx.slice(nl + 1);
      if (line) void this.handleProxyRequest(line);
    }
  };

  private async handleProxyRequest(rawJson: string) {
    let id = 0;
    let status = -1;
    let body = "";
    let retryAfter = 0;
    let maxBody = 3400;
    try {
      const req = JSON.parse(rawJson);
      id = Number(req.id) || 0;
      maxBody = Math.max(256, Math.min(3800, Number(req.max_body) || 3400));
      const headers: Record<string, string> = {};
      for (const [k, val] of Object.entries((req.headers as Record<string, unknown>) || {})) {
        if (!/^(host|connection|content-length|user-agent|accept-encoding)$/i.test(k)) headers[k] = String(val);
      }
      let url = String(req.url || "");
      // The stick addresses Studio as 127.0.0.1:<port it was paired with>. Send those requests to this page's own
      // server instead (its /api proxy reaches the right port); the hosted web app has no Studio to ask.
      const loopback = url.match(/^https?:\/\/(?:127\.0\.0\.1|localhost)(?::\d+)?(\/.*)?$/i);
      const local = loopback && IS_WEB ? await this.onStudioRequest?.(loopback[1] || "/") : null;
      if (local) {
        status = local.status;
        body = local.body;
      } else if (loopback && IS_WEB) {
        status = 503;
        body = "No local Studio in the web app";
      } else {
        if (loopback) url = loopback[1] || "/";
        const r = await fetch(url, {
          method: String(req.method || "GET").toUpperCase(),
          headers,
          body: typeof req.body === "string" ? req.body : undefined,
        });
        status = r.status;
        body = (await r.text()).slice(0, maxBody);
        const ra = r.headers.get("retry-after");
        if (ra && /^\d+$/.test(ra)) retryAfter = Number(ra);
      }
    } catch (e) {
      status = -1;
      body = String(e instanceof Error ? e.message : e).slice(0, 180);
    }

    const encode = (b: string) =>
      enc.encode(
        JSON.stringify({ id, status, epoch: Math.floor(Date.now() / 1000), retry_after: retryAfter, body: b }) + "\n"
      );
    // The stick's receive buffer is about twice the requested body size: never send a reply it would truncate
    const cap = 2 * maxBody + 400;
    let reply = encode(body);
    while (reply.length > cap && body) {
      body = body.slice(0, Math.max(0, body.length - Math.max(64, reply.length - cap)));
      reply = encode(body);
    }
    try {
      const proxy = this.char(PROXY_CHAR);
      await this.gatt(async () => {
        for (let off = 0; off < reply.length; off += WRITE_CHUNK) {
          await proxy.writeValueWithResponse(reply.slice(off, off + WRITE_CHUNK));
        }
      });
    } catch {
      // stick disconnected meanwhile
    }
  }

  // --- Firmware update: the stick tries its own Wi-Fi first and asks for a Bluetooth transfer if that fails ---

  private onOta = (ev: Event) => {
    const v = (ev.target as BluetoothRemoteGATTCharacteristic).value;
    if (!v) return;
    const msg = dec.decode(v).trim();
    if (!msg) return;
    if (this.otaQueue) this.otaQueue.push(msg);
    else if (msg === "BLE_READY") void this.serveStickUpdate();
  };

  private async serveStickUpdate() {
    const q = new MessageQueue();
    this.otaQueue = q;
    try {
      const job = await this.onStickUpdate?.();
      if (!job) return;
      job.log("The stick asked for an update over Bluetooth.");
      try {
        await this.streamOta(await job.loadBinary(), job.token, q, job.log);
      } catch (e) {
        job.log(`Update failed: ${e instanceof Error ? e.message : String(e)}`);
      }
    } finally {
      if (this.otaQueue === q) this.otaQueue = null;
    }
  }

  /** Starts an update. Resolves once the stick reboots into the new firmware (or rejects with the reason). */
  async runOta(opts: OtaOptions): Promise<"wifi" | "ble"> {
    if (!this.snapshot.hasOta) throw new Error("This MatOS version has no Bluetooth update support.");
    const q = new MessageQueue();
    this.otaQueue = q;
    const log = opts.onLog;
    try {
      const cmd: Record<string, unknown> = { cmd: "ota", pair_token: opts.pairToken };
      if (opts.otaUrl) cmd.ota_url = opts.otaUrl;
      await this.sendJson(cmd);
      log("Update started on the stick…");

      let deadline = Date.now() + 120_000;
      let sawWifiOk = false;
      while (Date.now() < deadline) {
        const msg = await q.next(5000);
        if (msg === null) continue;
        if (msg === "__DISCONNECT__") {
          if (sawWifiOk) {
            log("The stick downloaded the update over Wi-Fi and is restarting.");
            return "wifi";
          }
          throw new Error("Bluetooth connection lost during the update.");
        }
        if (msg === "WIFI_TRY") {
          deadline = Date.now() + 120_000;
          log("The stick is trying to download the update over its own Wi-Fi…");
        } else if (msg === "WIFI_OK") {
          sawWifiOk = true;
          deadline = Date.now() + 180_000;
          log("The stick is connected to Wi-Fi and downloading the update.");
        } else if (msg.startsWith("BLE_REASON:")) {
          log(`Switching to a Bluetooth transfer (${msg.slice(11).trim()}).`);
        } else if (msg === "BLE_READY") {
          const data = await opts.loadBinary();
          await this.streamOta(data, opts.pairToken, q, log);
          return "ble";
        } else if (msg.startsWith("ERR:")) {
          throw new Error(`The stick reported an update error: ${msg.slice(4)}`);
        }
      }
      throw new Error("The stick did not report any update progress.");
    } finally {
      if (this.otaQueue === q) this.otaQueue = null;
    }
  }

  private async streamOta(data: Uint8Array, token: string, q: MessageQueue, log: (l: string) => void) {
    const ota = this.char(OTA_CHAR);
    const total = data.length;
    const t0 = performance.now();
    log(`Bluetooth transfer: ${(total / 1024).toFixed(0)} KB`);

    const reply = async (timeoutMs: number): Promise<string> => {
      const end = Date.now() + timeoutMs;
      while (Date.now() < end) {
        const m = await q.next(Math.max(200, end - Date.now()));
        if (m === null) break;
        if (m === "WIFI_TRY" || m === "WIFI_OK" || m === "BLE_READY" || m.startsWith("BLE_REASON:")) continue;
        return m;
      }
      throw new Error("The stick did not answer during the Bluetooth transfer.");
    };

    const start = new Uint8Array(9 + enc.encode(token).length);
    const sv = new DataView(start.buffer);
    sv.setUint8(0, 0x01);
    sv.setUint32(1, total, true);
    sv.setUint32(5, crc32(data), true);
    start.set(enc.encode(token), 9);
    await this.gatt(() => ota.writeValueWithResponse(start));
    const first = await reply(10_000);
    if (first !== "ACK:0") throw new Error(`The stick rejected the update (${first}).`);

    let offset = 0;
    let retries = 0;
    let lastPct = -10;
    while (offset < total) {
      const winEnd = Math.min(offset + OTA_WINDOW, total);
      await this.gatt(async () => {
        for (let pos = offset; pos < winEnd; pos += OTA_CHUNK) {
          const end = Math.min(pos + OTA_CHUNK, winEnd);
          const pkt = new Uint8Array(5 + end - pos);
          const dv = new DataView(pkt.buffer);
          dv.setUint8(0, 0x02);
          dv.setUint32(1, pos, true);
          pkt.set(data.subarray(pos, end), 5);
          await ota.writeValueWithoutResponse(pkt);
        }
        const sync = new Uint8Array(5);
        const dv = new DataView(sync.buffer);
        dv.setUint8(0, 0x03);
        dv.setUint32(1, winEnd, true);
        await ota.writeValueWithResponse(sync);
      });
      const rep = await reply(10_000);
      if (rep === "__DISCONNECT__") throw new Error("Bluetooth connection lost during the update.");
      if (rep.startsWith("ACK:")) {
        offset = Number(rep.slice(4));
        retries = 0;
        const pct = Math.floor((offset * 100) / total);
        if (pct >= lastPct + 10 || offset === total) {
          lastPct = pct;
          const kbps = offset / 1024 / Math.max(0.1, (performance.now() - t0) / 1000);
          log(`Bluetooth transfer: ${pct}% (${Math.floor(offset / 1024)}/${Math.floor(total / 1024)} KB, ${kbps.toFixed(0)} KB/s)`);
        }
      } else if (rep.startsWith("NACK:")) {
        if (++retries > 8) throw new Error(`Too many lost Bluetooth packets at ${rep.slice(5)}.`);
        offset = Number(rep.slice(5));
        log(`Repeating the last 8 KB from ${Math.floor(offset / 1024)} KB (attempt ${retries}/8)…`);
      } else {
        throw new Error(`The stick reported an error: ${rep}`);
      }
    }

    await this.gatt(() => ota.writeValueWithResponse(new Uint8Array([0x04])));
    const done = await reply(15_000).catch(() => "__DISCONNECT__");
    if (done !== "DONE" && done !== "__DISCONNECT__") throw new Error(`Finishing the update failed (${done}).`);
    log(`Bluetooth transfer complete in ${((performance.now() - t0) / 1000).toFixed(0)} s. The stick is restarting.`);
  }

  // --- Walkie-Talkie relay (the stick bridges ESP-NOW channels 1-8 to the Companion) ---

  private onWalkie = (ev: Event) => {
    const v = (ev.target as BluetoothRemoteGATTCharacteristic).value;
    if (!v) return;
    const raw = new Uint8Array(v.buffer, v.byteOffset, v.byteLength).slice();
    const text = dec.decode(raw.subarray(0, Math.min(raw.length, 16)));
    if (text.startsWith("C:LISTEN:")) {
      this.walkie.emit({ event: "status", listen: text[9] === "1" });
      return;
    }
    if (text.startsWith("C:VOL:")) {
      const vol = parseInt(dec.decode(raw).slice(6), 10);
      if (!Number.isNaN(vol)) this.walkie.emit({ event: "status", volume: Math.max(10, Math.min(100, vol)) });
      return;
    }
    if (text.startsWith("C:CH:")) {
      const ch = parseInt(dec.decode(raw).slice(5), 10);
      if (ch >= 1 && ch <= 8) {
        this.walkieChannel = ch;
        this.walkie.emit({ event: "channel", channel: ch });
      }
      return;
    }
    // Packet header (matos_walkie.c wt_pkt_t): "MW", type, channel, seq u16, sender[12], pred i16, idx u8, len u8
    if (raw.length < 22 || raw[0] !== 0x4d || raw[1] !== 0x57) return;
    const dv = new DataView(raw.buffer);
    const type = raw[2];
    const channel = raw[3];
    const senderBytes = raw.subarray(6, 18);
    const zero = senderBytes.indexOf(0);
    const sender = dec.decode(zero >= 0 ? senderBytes.subarray(0, zero) : senderBytes).trim() || "MatOS";
    const pred = dv.getInt16(18, true);
    const idx = raw[20];
    const len = raw[21];
    if (type === 2) this.walkie.emit({ event: "ptt_start", sender, channel });
    else if (type === 3) this.walkie.emit({ event: "ptt_end", sender, channel });
    else if (type === 4) this.walkie.emit({ event: "call_beep", sender, channel });
    else if (type === 1 && len > 0) {
      const payload = raw.subarray(22, 22 + len);
      this.walkie.emit({ event: "audio", sender, channel, pcm: decodeWalkieAdpcm(payload, pred, idx), pred, idx, payload });
    }
  };

  private async walkieWrite(data: Uint8Array<ArrayBuffer>) {
    const c = this.char(WALKIE_CHAR);
    await this.gatt(() => c.writeValueWithoutResponse(data));
  }

  private walkiePacket(type: number, sender: string, pred = 0, idx = 0, payload: Uint8Array = new Uint8Array(0)): Uint8Array<ArrayBuffer> {
    const pkt = new Uint8Array(22 + payload.length);
    const dv = new DataView(pkt.buffer);
    pkt[0] = 0x4d;
    pkt[1] = 0x57;
    pkt[2] = type;
    pkt[3] = this.walkieChannel;
    dv.setUint16(4, this.walkieSeq, true);
    this.walkieSeq = (this.walkieSeq + 1) & 0xffff;
    pkt.set(enc.encode(sender).subarray(0, 11), 6);
    dv.setInt16(18, pred, true);
    pkt[20] = idx;
    pkt[21] = payload.length;
    pkt.set(payload, 22);
    return pkt;
  }

  async walkieSetListen(enabled: boolean, channel?: number) {
    if (channel && channel >= 1 && channel <= 8) this.walkieChannel = channel;
    await this.walkieWrite(enc.encode(`C:LISTEN:${enabled ? 1 : 0}:${this.walkieChannel}`));
  }

  async walkieSetVolume(volume: number) {
    const vol = Math.max(10, Math.min(100, Math.round(volume / 10) * 10));
    await this.walkieWrite(enc.encode(`C:VOL:${vol}`));
    return vol;
  }

  async walkieBeep(sender: string) {
    await this.walkieWrite(enc.encode(`C:BEEP:${sender.slice(0, 11)}`));
  }

  async walkiePttStart(sender: string) {
    this.walkiePred = 0;
    this.walkieIdx = 0;
    await this.walkieWrite(this.walkiePacket(2, sender));
  }

  /** 8 kHz mono PCM, sent as 20 ms ADPCM packets. */
  async walkieSendPcm(samples: Int16Array, sender: string) {
    for (let off = 0; off + 1 < samples.length; off += 160) {
      let chunk = samples.subarray(off, Math.min(off + 160, samples.length));
      if (chunk.length % 2) {
        const padded = new Int16Array(chunk.length + 1);
        padded.set(chunk);
        padded[chunk.length] = chunk[chunk.length - 1];
        chunk = padded;
      }
      const pred0 = this.walkiePred;
      const idx0 = this.walkieIdx;
      const [adpcm, pred, idx] = encodeWalkieAdpcm(chunk, pred0, idx0);
      this.walkiePred = pred;
      this.walkieIdx = idx;
      await this.walkieWrite(this.walkiePacket(1, sender, pred0, idx0, adpcm));
    }
  }

  async walkiePttEnd(sender: string) {
    await this.walkieWrite(this.walkiePacket(3, sender));
  }
}

export const ble = new BleLink();
