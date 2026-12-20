import { ESPLoader, Transport } from "esptool-js";

/** Chrome only says "Failed to open serial port" when another tab or app already holds the port. */
function explainOpenError(e: unknown): Error {
  const msg = e instanceof Error ? e.message : String(e);
  if (/failed to open serial port/i.test(msg))
    return new Error(
      "The stick's USB-C port is in use by another tab or app (for example the local Studio, another Companion tab or a serial monitor). Close it there and try again."
    );
  return e instanceof Error ? e : new Error(msg);
}

const ESPRESSIF_VID = 0x303a;
/** USB product ID of the ESP32-S3's built-in USB-Serial-JTAG (ROM download mode and MatOS). Only this one can be reset remotely. */
const USB_JTAG_PID = 0x1001;
const DOWNLOAD_MODE_HINT =
  "Hold the power button on the side of the stick for about 2 seconds until the green LED blinks (download mode), then click Install again and choose the port again.";
const NVS_START = 0x9000;
const NVS_END = 0xf000;
const FLASH_BAUD = 460800;
const MONITOR_BAUD = 115200;

export type SerialStatus = "idle" | "open" | "flashing" | "waiting";

export interface SerialState {
  status: SerialStatus;
  deviceId: string | null;
  version: string | null;
  /** What the stick itself reports over USB-C: false = it has no pairing token (e.g. unpaired on the stick). */
  stickPaired: boolean | null;
  error: string | null;
}

export interface SerialLine {
  ts: number;
  line: string;
}

export interface FlashOptions {
  image: Uint8Array;
  offset: number;
  /** Keep the settings partition (Wi-Fi, pairing, API keys) when writing a full MatOS image. */
  preserveSettings: boolean;
  onLog: (line: string) => void;
  onProgress?: (pct: number) => void;
}

type Listener<T> = (v: T) => void;

const enc = new TextEncoder();

function sleep(ms: number) {
  return new Promise((r) => window.setTimeout(r, ms));
}

/** One Web Serial (USB-C) connection: live log, settings over `@MATOS_CFG`, and flashing via esptool-js. */
export class SerialLink {
  private snapshot: SerialState = { status: "idle", deviceId: null, version: null, stickPaired: null, error: null };
  private stateListeners = new Set<Listener<SerialState>>();
  private lineListeners = new Set<Listener<SerialLine>>();
  private port: SerialPort | null = null;
  private reader: ReadableStreamDefaultReader<Uint8Array> | null = null;
  private readLoop: Promise<void> | null = null;
  private rx = "";
  private stopping = false;
  /** One USB-C command at a time: the port allows a single writer, and replies are matched by prefix. */
  private queue: Promise<unknown> = Promise.resolve();
  private waiters: { prefix: string[]; resolve: (line: string) => void }[] = [];
  readonly history: SerialLine[] = [];

  constructor() {
    if (typeof navigator !== "undefined" && "serial" in navigator) {
      navigator.serial.addEventListener("connect", this.onAnyPortConnect);
    }
  }

  get current(): SerialState {
    return this.snapshot;
  }

  get hasPort(): boolean {
    return this.port !== null;
  }

  onState(fn: Listener<SerialState>): () => void {
    this.stateListeners.add(fn);
    return () => this.stateListeners.delete(fn);
  }

  onLine(fn: Listener<SerialLine>): () => void {
    this.lineListeners.add(fn);
    return () => this.lineListeners.delete(fn);
  }

  private set(patch: Partial<SerialState>) {
    this.snapshot = { ...this.snapshot, ...patch };
    for (const fn of this.stateListeners) fn(this.snapshot);
  }

  private emitLine(line: string) {
    const entry = { ts: Date.now(), line };
    this.history.push(entry);
    if (this.history.length > 800) this.history.splice(0, this.history.length - 800);
    for (const fn of this.lineListeners) fn(entry);
  }

  clearHistory() {
    this.history.length = 0;
  }

  /** Opens the browser's port picker (needs a click). */
  async choose(): Promise<void> {
    const port = await navigator.serial.requestPort({ filters: [{ usbVendorId: ESPRESSIF_VID }] });
    await this.use(port);
  }

  private async use(port: SerialPort) {
    if (this.port && this.port !== port) await this.forget();
    this.port = port;
    port.addEventListener("disconnect", this.onPortGone);
    port.addEventListener("connect", this.onPortBack);
    await this.openMonitor();
    void this.identify();
  }

  async forget(): Promise<void> {
    const port = this.port;
    if (!port) return;
    port.removeEventListener("disconnect", this.onPortGone);
    port.removeEventListener("connect", this.onPortBack);
    await this.closeMonitor();
    this.port = null;
    this.set({ status: "idle", deviceId: null, version: null, stickPaired: null, error: null });
  }

  private onPortGone = () => {
    if (this.snapshot.status === "flashing") return;
    void this.closeMonitor().then(() => this.set({ status: "waiting" }));
  };

  private onPortBack = () => {
    if (this.snapshot.status !== "waiting") return;
    void this.reopen();
  };

  /** Chrome may hand out a new SerialPort object when the stick re-enumerates after a manual restart. */
  private onAnyPortConnect = (e: Event) => {
    const port = e.target as SerialPort;
    if (this.snapshot.status !== "waiting" || port === this.port) return;
    if (port.getInfo().usbVendorId !== ESPRESSIF_VID) return;
    if (this.port) {
      this.port.removeEventListener("disconnect", this.onPortGone);
      this.port.removeEventListener("connect", this.onPortBack);
    }
    this.port = port;
    port.addEventListener("disconnect", this.onPortGone);
    port.addEventListener("connect", this.onPortBack);
    void this.reopen();
  };

  /** Re-opens the log after the stick came back; right after enumeration the port can refuse to open for a moment. */
  private async reopen(attempts = 120) {
    const port = this.port;
    for (let i = 0; i < attempts && this.port === port && this.snapshot.status === "waiting"; i++) {
      try {
        await this.openMonitor();
        void this.identify();
        return;
      } catch {
        await sleep(500);
      }
    }
  }

  private async openMonitor() {
    const port = this.port;
    if (!port) throw new Error("No USB-C port selected");
    // A second open() on the same port throws; only open when it is closed.
    if (!port.readable) {
      try {
        await port.open({ baudRate: MONITOR_BAUD });
      } catch (e) {
        throw explainOpenError(e);
      }
    }
    this.set({ status: "open", error: null });
    this.readLoop = this.pump(port);
  }

  private async pump(port: SerialPort) {
    const decoder = new TextDecoder();
    while (port.readable && this.port === port) {
      const reader = port.readable.getReader();
      this.reader = reader;
      try {
        for (;;) {
          const { value, done } = await reader.read();
          if (done) break;
          if (value) this.ingest(decoder.decode(value, { stream: true }));
        }
      } catch {
        // device reset or unplugged
      } finally {
        reader.releaseLock();
        this.reader = null;
      }
      if (this.stopping || this.snapshot.status !== "open") break;
    }
  }

  private ingest(text: string) {
    this.rx += text;
    let nl: number;
    while ((nl = this.rx.indexOf("\n")) !== -1) {
      const line = this.rx.slice(0, nl).replace(/\r$/, "");
      this.rx = this.rx.slice(nl + 1);
      const w = this.waiters.find((x) => x.prefix.some((p) => line.startsWith(p)));
      if (w) {
        this.waiters = this.waiters.filter((x) => x !== w);
        w.resolve(line);
      }
      if (line.trim()) this.emitLine(line);
    }
    if (this.rx.length > 8192) this.rx = this.rx.slice(-4096);
  }

  private async closeMonitor() {
    const port = this.port;
    this.stopping = true;
    try {
      await this.reader?.cancel();
    } catch {
      // already gone
    }
    await this.readLoop?.catch(() => {});
    this.readLoop = null;
    if (port?.readable || port?.writable) {
      try {
        await port.close();
      } catch {
        // already closed
      }
    }
    this.rx = "";
    this.stopping = false;
  }

  private async writeLine(text: string) {
    const port = this.port;
    if (!port?.writable) throw new Error("USB-C port is not open");
    const writer = port.writable.getWriter();
    try {
      await writer.write(enc.encode(text));
    } finally {
      writer.releaseLock();
    }
  }

  private waitFor(prefix: string[], timeoutMs: number): Promise<string | null> {
    return new Promise((resolve) => {
      const entry = { prefix, resolve: (line: string) => resolve(line) };
      this.waiters.push(entry);
      window.setTimeout(() => {
        if (this.waiters.includes(entry)) {
          this.waiters = this.waiters.filter((x) => x !== entry);
          resolve(null);
        }
      }, timeoutMs);
    });
  }

  /** Reads the stick's live settings (USB-C is trusted: no pairing token needed). */
  private exclusive<T>(job: () => Promise<T>): Promise<T> {
    const run = this.queue.then(job, job);
    this.queue = run.catch(() => {});
    return run;
  }

  readConfig(): Promise<Record<string, unknown>> {
    return this.exclusive(() => this.readConfigNow());
  }

  private async readConfigNow(): Promise<Record<string, unknown>> {
    let cfg: Record<string, unknown> | null = null;
    let problem = "No answer over USB-C. Is MatOS running on the stick?";
    for (let attempt = 0; attempt < 3 && !cfg; attempt++) {
      const reply = this.waitFor(["@MATOS_CFG_DATA "], 2500);
      await this.writeLine("\n@MATOS_GET_CFG\n");
      const line = await reply;
      if (!line) continue;
      try {
        cfg = JSON.parse(line.slice("@MATOS_CFG_DATA ".length)) as Record<string, unknown>;
      } catch {
        // A log line from the stick can land in the middle of the reply; ask again
        problem = "The settings sent over USB-C arrived garbled.";
      }
    }
    if (!cfg) throw new Error(problem);
    this.set({
      deviceId: typeof cfg.device_id === "string" && cfg.device_id ? cfg.device_id : this.snapshot.deviceId,
      version: typeof cfg.version === "string" && cfg.version ? cfg.version : this.snapshot.version,
      stickPaired: typeof cfg.paired === "boolean" ? cfg.paired : this.snapshot.stickPaired,
    });
    return cfg;
  }

  writeConfig(payload: Record<string, unknown>): Promise<void> {
    return this.exclusive(() => this.writeConfigNow(payload));
  }

  private async writeConfigNow(payload: Record<string, unknown>): Promise<void> {
    const reply = this.waitFor(["@MATOS_CFG_OK", "@MATOS_CFG_ERR"], 3000);
    await this.writeLine(`\n@MATOS_CFG ${JSON.stringify(payload)}\n`);
    const line = await reply;
    if (!line) throw new Error("No answer over USB-C. Is MatOS running on the stick?");
    if (line.startsWith("@MATOS_CFG_ERR")) throw new Error("The stick could not apply the settings sent over USB-C.");
    if (typeof payload.pair_token === "string" && payload.pair_token) this.set({ stickPaired: true });
  }

  /** Finds out which stick is plugged in (blank sticks without MatOS stay unknown). MatOS needs a few seconds to boot. */
  async identify(): Promise<void> {
    const port = this.port;
    const deadline = Date.now() + 45_000;
    while (this.snapshot.status === "open" && this.port === port && Date.now() < deadline) {
      try {
        await this.readConfig();
        return;
      } catch {
        await sleep(1200);
      }
    }
  }

  async flash(opts: FlashOptions): Promise<void> {
    const port = this.port;
    if (!port) throw new Error("Choose the USB-C port first");
    const { image, offset, onLog } = opts;
    this.set({ status: "flashing", error: null });
    await this.closeMonitor();

    const files =
      offset === 0 && opts.preserveSettings && image.length > NVS_END
        ? [
            { data: image.slice(0, NVS_START), address: 0 },
            { data: image.slice(NVS_END), address: NVS_END },
          ]
        : [{ data: image, address: offset }];

    const transport = new Transport(port, false);
    try {
      const loader = new ESPLoader({
        transport,
        baudrate: FLASH_BAUD,
        terminal: {
          clean() {},
          writeLine: (d: string) => onLog(d),
          write: (d: string) => {
            if (d.trim()) onLog(d.trim());
          },
        },
      });
      if (port.getInfo().usbProductId !== USB_JTAG_PID)
        onLog(`The firmware on this stick cannot be restarted into download mode from the browser. ${DOWNLOAD_MODE_HINT}`);
      let timer = 0;
      const chip = await Promise.race([
        loader.main(),
        new Promise<never>((_, reject) => {
          timer = window.setTimeout(
            () => reject(new Error(`The stick did not answer in download mode. ${DOWNLOAD_MODE_HINT}`)),
            30_000
          );
        }),
      ]).finally(() => window.clearTimeout(timer));
      if (!/ESP32-S3/i.test(chip)) throw new Error(`This is a ${chip}, not an M5StickS3 (ESP32-S3).`);
      if (files.length > 1) onLog("Keeping the stick's settings (NVS 0x9000-0xF000 is not written).");
      const total = files.reduce((n, f) => n + f.data.length, 0);
      const done = new Array(files.length).fill(0);
      await loader.writeFlash({
        fileArray: files,
        flashMode: "keep",
        flashFreq: "keep",
        flashSize: "keep",
        eraseAll: false,
        compress: true,
        reportProgress: (i, written) => {
          done[i] = written;
          opts.onProgress?.(Math.floor((done.reduce((a, b) => a + b, 0) * 100) / total));
        },
      });
      opts.onProgress?.(100);
      await loader.after("hard_reset");
      onLog(
        "Flash complete. If the stick does not restart by itself within a few seconds, press the power button on its side once."
      );
    } catch (e) {
      const err = explainOpenError(e);
      this.set({ error: err.message });
      throw err;
    } finally {
      try {
        await transport.disconnect();
      } catch {
        // already closed
      }
      this.set({ status: "waiting", deviceId: null, version: null, stickPaired: null });
    }

    // The ESP32-S3 re-enumerates on USB after the reset; reopen the log once it is back.
    await sleep(500);
    await this.reopen();
  }
}

export const serial = new SerialLink();
