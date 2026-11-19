const { createHash, randomUUID } = require("node:crypto");
const fs = require("node:fs/promises");
const path = require("node:path");
const { fileURLToPath, pathToFileURL } = require("node:url");

const digest = text => createHash("sha256").update(text).digest("hex");

function configPath(file, folder) {
  if (folder) {
    const relative = path.relative(folder, file);
    if (relative && relative !== ".." && !relative.startsWith(".." + path.sep) && !path.isAbsolute(relative)) {
      const parts = relative.split(path.sep);
      const local = parts.join("/");
      // Keep literal filenames out of VS Code's variable substitution step.
      if (local.includes("${") || local.startsWith("file:./")) return "file:./" + parts.map(encodeURIComponent).join("/");
      return local;
    }
  }
  return file.includes("${") ? pathToFileURL(file).href : file;
}

function readConfigPath(value, folder) {
  if (typeof value !== "string") return value;
  if (value.startsWith("file:///")) return fileURLToPath(value);
  if (value.startsWith("file:./") && folder)
    return fileURLToPath(new URL(value, pathToFileURL(folder + path.sep)));
  return value;
}

function makeProfile(record, folder) {
  const outcome = record.panic ? `패닉 ${record.line}행` : `반환 ${record.result ?? "()"}`;
  return {
    type: "salus", request: "launch", name: `Salus 재현 · ${path.basename(record.program).replace(/\$\{/g, "%24{")} · ${outcome}`,
    program: configPath(record.program, folder),
    ...(record.input ? {scheduleInput: configPath(record.input, folder)} : {}),
    schedulePath: record.pathToken, scheduleFingerprint: record.fingerprint,
    ...(record.panic ? {stopOnPanic: true} : {stopOnEntry: true})
  };
}

function recordKey(record) {
  return digest(JSON.stringify([record.uri, record.input ?? null, record.pathToken, record.fingerprint,
    record.panic, record.panic ? record.line : record.result]));
}

async function saveRecord(directory, record) {
  await fs.mkdir(directory, {recursive: true, mode: 0o700});
  const tmp = path.join(directory, randomUUID() + ".tmp");
  const file = await fs.open(tmp, "wx", 0o600);
  try {
    try {
      await file.writeFile(JSON.stringify(record));
      await file.sync();
    } finally { await file.close(); }
    // Publish a complete record in one rename. Concurrent saves of other witnesses touch different files.
    await fs.rename(tmp, path.join(directory, recordKey(record) + ".json"));
  } finally {
    await fs.rm(tmp, {force: true});
  }
}

async function removeRecord(directory, key) {
  if (!/^[a-f0-9]{64}$/.test(key)) throw new Error("잘못된 재현 구성 식별값입니다.");
  await fs.rm(path.join(directory, key + ".json"), {force: true});
}

async function profiles(directory, include, folder) {
  const entries = [];
  const shortNames = new Map();
  let names;
  try { names = await fs.readdir(directory); }
  catch (error) { if (error.code === "ENOENT") return []; throw error; }
  for (const name of names.filter(n => /^[0-9a-f]{64}\.json$/.test(n)).sort()) {
    const key = name.slice(0, -5);
    let record;
    try { record = JSON.parse(await fs.readFile(path.join(directory, name), "utf8")); }
    catch (error) { if (error.code === "ENOENT" || error instanceof SyntaxError) continue; throw error; }
    if (!record || typeof record.uri !== "string" || typeof record.program !== "string" ||
        recordKey(record) !== key || !include(record.uri)) continue;
    const config = makeProfile(record, folder);
    const shortName = config.name + " · " + key.slice(-12);
    shortNames.set(shortName, (shortNames.get(shortName) || 0) + 1);
    entries.push({key, config, shortName});
  }
  // VS Code remembers a dynamic configuration by name. Saving another witness must
  // never make F5 select the previous occupant of an ordinal such as "(2)".
  for (const {key, config, shortName} of entries) {
    config.name = shortNames.get(shortName) === 1 ? shortName : config.name + " · " + key;
  }
  return entries;
}

module.exports = { configPath, readConfigPath, makeProfile, saveRecord, removeRecord, profiles };
