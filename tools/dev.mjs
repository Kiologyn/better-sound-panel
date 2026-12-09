// Local development without the Windhawk editor: build the mod with Windhawk's own compiler and
// flags, install it the way the editor does (DLL + registry), change its settings.
//
//   node tools/dev.mjs build [file]              compile only (warnings on), to a temp DLL
//   node tools/dev.mjs install [file] [--reset-settings]
//                                                compile and load into explorer; settings missing
//                                                from the registry get their defaults
//   node tools/dev.mjs set key=value ...         change settings, the mod gets Wh_ModSettingsChanged
//   node tools/dev.mjs settings                  print the stored settings
//   node tools/dev.mjs disable | enable          unload / load the installed mod
//   node tools/dev.mjs uninstall                 remove it from Windhawk
//
// Needs an elevated shell (HKLM and ProgramData are written).

import { execFileSync, spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import YAML from "yaml";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const defaultSource = path.join(root, "better-sound-panel.wh.cpp");

const windhawk = readWindhawkPaths();
const regRoot = "HKLM\\SOFTWARE\\Windhawk\\Engine\\Mods";

function readWindhawkPaths() {
  const installDir = "C:\\Program Files\\Windhawk";
  const ini = fs.readFileSync(path.join(installDir, "windhawk.ini"), "utf16le");
  const get = (k) => ini.match(new RegExp(`^${k}=(.*)$`, "m"))?.[1].trim();
  const expand = (p) => p.replace(/%([^%]+)%/g, (_, v) => process.env[v] ?? "");
  const abs = (p) => (path.isAbsolute(p) ? p : path.join(installDir, p));
  const appData = expand(get("AppDataPath"));
  return {
    compiler: abs(get("CompilerPath")),
    engine: abs(get("EnginePath")),
    mods: path.join(appData, "Engine", "Mods"),
    modsSource: path.join(appData, "ModsSource"),
  };
}

export function parseMod(file) {
  const text = fs.readFileSync(file, "utf8");
  const header = text.match(/\/\/ ==WindhawkMod==([\s\S]*?)\/\/ ==\/WindhawkMod==/);
  if (!header) throw new Error(`${file}: no ==WindhawkMod== block`);
  const meta = {};
  for (const line of header[1].split(/\r?\n/)) {
    const m = line.match(/^\/\/ @(\S+)\s*(.*)$/);
    if (!m) continue;
    const [, key, value] = m;
    if (key === "include" || key === "exclude" || key === "architecture") {
      (meta[key] ??= []).push(value.trim());
    } else {
      meta[key] = value.trim();
    }
  }
  const settingsBlock = text.match(
    /\/\/ ==WindhawkModSettings==\s*\/\*([\s\S]*?)\*\/\s*\/\/ ==\/WindhawkModSettings==/,
  );
  const settings = settingsBlock ? flattenDefaults(YAML.parse(settingsBlock[1])) : {};
  return { text, meta, settings };
}

// Windhawk's settings YAML: a list of items, each with one setting key plus $name, $options…
// A list of items is an object, a list of scalars an array, a list of lists an array of objects.
function flattenDefaults(items, prefix = "", out = {}) {
  for (const item of items ?? []) {
    for (const [key, value] of Object.entries(item)) {
      if (!key.startsWith("$")) flattenValue(value, prefix + key, out);
    }
  }
  return out;
}

function flattenValue(value, key, out) {
  if (!Array.isArray(value)) {
    out[key] = typeof value === "boolean" ? (value ? 1 : 0) : value;
  } else if (value.length && value.every((v) => v && typeof v === "object" && !Array.isArray(v))) {
    flattenDefaults(value, key + ".", out);
  } else {
    value.forEach((v, i) =>
      Array.isArray(v) ? flattenDefaults(v, `${key}[${i}].`, out) : flattenValue(v, `${key}[${i}]`, out),
    );
  }
}

function compile(file, mod, outDll, { warnings }) {
  const target = "x86_64-w64-mingw32";
  const extra = (mod.meta.compilerOptions ?? "").split(/\s+/).filter(Boolean);
  const args = [
    "-std=c++23", "-O2", "-shared", "-DUNICODE", "-D_UNICODE",
    "-DWINVER=0x0A00", "-D_WIN32_WINNT=0x0A00", "-D_WIN32_IE=0x0A00", "-DNTDDI_VERSION=0x0A000008",
    "-D__USE_MINGW_ANSI_STDIO=0", "-DWH_MOD",
    `-DWH_MOD_ID=L"${mod.meta.id}"`, `-DWH_MOD_VERSION=L"${mod.meta.version}"`,
    path.join(windhawk.engine, "64", "windhawk.lib"),
    "-x", "c++", "-", "-include", "windhawk_api.h", "-target", target,
    "-Wl,--export-all-symbols", "-o", outDll,
    ...(warnings
      ? ["-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-missing-field-initializers",
         "-Wno-cast-function-type-mismatch"]
      : []),
    ...extra,
  ];
  const started = Date.now();
  const r = spawnSync(path.join(windhawk.compiler, "bin", "clang++.exe"), args, {
    cwd: windhawk.compiler,
    input: mod.text,
    encoding: "utf8",
    maxBuffer: 64 << 20,
  });
  const log = (r.stdout + r.stderr).replaceAll("<stdin>", path.relative(process.cwd(), file));
  if (log.trim()) process.stdout.write(log);
  if (r.status !== 0) {
    console.error(`Build failed (exit ${r.status})`);
    process.exit(1);
  }
  console.log(`Built ${path.basename(outDll)} in ${((Date.now() - started) / 1000).toFixed(1)} s`);
}

function reg(...args) {
  return execFileSync("reg", [...args, "/reg:64"], { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"] });
}

function regSet(key, name, value) {
  const type = typeof value === "number" ? "REG_DWORD" : "REG_SZ";
  reg("add", key, "/v", name, "/t", type, "/d", String(value), "/f");
}

function readSettings(id) {
  let out;
  try {
    out = reg("query", `${regRoot}\\${id}\\Settings`);
  } catch {
    return {};
  }
  const settings = {};
  for (const line of out.split(/\r?\n/)) {
    const m = line.match(/^ {4}(.+?) {4}(REG_SZ|REG_DWORD) {4}(.*)$/);
    if (!m) continue;
    settings[m[1]] = m[2] === "REG_DWORD" ? parseInt(m[3], 16) : m[3];
  }
  return settings;
}

function writeSettings(id, values) {
  const key = `${regRoot}\\${id}\\Settings`;
  for (const [name, value] of Object.entries(values)) regSet(key, name, value);
  regSet(`${regRoot}\\${id}`, "SettingsChangeTime", Math.floor(Date.now() / 1000));
}

function install(file, { resetSettings }) {
  const mod = parseMod(file);
  const { id, version } = mod.meta;
  const dir = path.join(windhawk.mods, "64");
  const dllName = `${id}_${version}_${Math.floor(100000 + Math.random() * 900000)}.dll`;
  compile(file, mod, path.join(dir, dllName), { warnings: true });

  fs.copyFileSync(file, path.join(windhawk.modsSource, `${id}.wh.cpp`));

  const stored = readSettings(id);
  const missing = Object.fromEntries(
    Object.entries(mod.settings).filter(([k]) => resetSettings || !(k in stored)),
  );
  if (resetSettings) {
    try {
      reg("delete", `${regRoot}\\${id}\\Settings`, "/f");
    } catch {}
  }
  if (Object.keys(missing).length) {
    writeSettings(id, missing);
    console.log(`Settings written: ${Object.keys(missing).join(", ")}`);
  }

  // LibraryFileName last: the engine reloads the mod when its config changes.
  const key = `${regRoot}\\${id}`;
  regSet(key, "Disabled", 0);
  regSet(key, "LoggingEnabled", 1);
  regSet(key, "Include", (mod.meta.include ?? []).join("|"));
  regSet(key, "Exclude", (mod.meta.exclude ?? []).join("|"));
  regSet(key, "Architecture", (mod.meta.architecture ?? ["x86-64"]).join("|"));
  regSet(key, "Version", version);
  regSet(key, "LibraryFileName", dllName);
  console.log(`Installed ${id} ${version} as ${dllName}`);

  // Older builds of this mod: delete the ones explorer has already let go of.
  for (const f of fs.readdirSync(dir)) {
    if (f.startsWith(`${id}_`) && f.endsWith(".dll") && f !== dllName) {
      try {
        fs.unlinkSync(path.join(dir, f));
      } catch {}
    }
  }
}

function parseValue(v) {
  if (v === "true") return 1;
  if (v === "false") return 0;
  return /^-?\d+$/.test(v) ? parseInt(v, 10) : v;
}

const [command = "build", ...rest] = process.argv.slice(2);
const flags = new Set(rest.filter((a) => a.startsWith("--")));
const positional = rest.filter((a) => !a.startsWith("--"));
const file = path.resolve(positional[0] ?? defaultSource);

switch (command) {
  case "build": {
    const mod = parseMod(file);
    const out = path.join(os.tmpdir(), `${mod.meta.id}-check.dll`);
    compile(file, mod, out, { warnings: true });
    break;
  }
  case "install":
    install(file, { resetSettings: flags.has("--reset-settings") });
    break;
  case "set": {
    const id = parseMod(defaultSource).meta.id;
    const values = Object.fromEntries(
      positional.map((kv) => {
        const i = kv.indexOf("=");
        return [kv.slice(0, i), parseValue(kv.slice(i + 1))];
      }),
    );
    writeSettings(id, values);
    console.log(values);
    break;
  }
  case "settings":
    console.log(readSettings(parseMod(file).meta.id));
    break;
  case "disable":
  case "enable":
    regSet(`${regRoot}\\${parseMod(file).meta.id}`, "Disabled", command === "disable" ? 1 : 0);
    console.log(`${command}d`);
    break;
  case "uninstall": {
    const id = parseMod(file).meta.id;
    reg("delete", `${regRoot}\\${id}`, "/f");
    console.log(`Uninstalled ${id}`);
    break;
  }
  default:
    console.error(`Unknown command ${command}`);
    process.exit(2);
}
