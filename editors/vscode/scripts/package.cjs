const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const { execFileSync } = require("node:child_process");
const esbuild = require("esbuild");

const root = path.resolve(__dirname, "..");
const manifest = require("../package.json");
const { platform, arch } = process;
if (!["darwin", "linux"].includes(platform) || !["arm64", "x64"].includes(arch)) {
  throw new Error("Build the native Salus VSIX on macOS or Linux (arm64 or x64).");
}
const targetOS = platform === "linux" && !process.report.getReport().header.glibcVersionRuntime ? "alpine" : platform;
const target = targetOS + "-" + arch;
const temp = fs.mkdtempSync(path.join(os.tmpdir(), "salus-vsix-"));
try {
  const build = path.join(temp, "build");
  execFileSync("make", ["-C", path.resolve(root, "../../compiler/prototype"), "-j4",
    "BUILD_DIR=" + build, "CXXFLAGS=-O2", "all"], { stdio: "inherit" });

  const stage = path.join(temp, "extension");
  fs.mkdirSync(path.join(stage, "bin"), { recursive: true });
  for (const file of ["package.json", ...manifest.files.filter(file => file !== "bin/")]) {
    fs.cpSync(path.join(root, file), path.join(stage, file), {
      recursive: true,
      filter(source) {
        const name = path.basename(source);
        return name !== ".DS_Store" && !name.startsWith("._");
      }
    });
  }
  for (const file of ["salus", "libsalus_rt.a"]) {
    fs.copyFileSync(path.join(build, file), path.join(stage, "bin", file));
  }
  // Keep runtime dependencies inside these entry points. A VSIX install
  // must work offline and doesn't have the development tree's node_modules.
  const bundled = esbuild.buildSync({
    absWorkingDir: root, entryPoints: ["src/language-client.cjs", "src/language-server.cjs", "src/launch-config.cjs"],
    outdir: path.join(stage, "src"), outExtension: { ".js": ".cjs" },
    bundle: true, platform: "node", format: "cjs", target: "node16",
    // The UMD entry's loader takes require as a parameter. Bundle the ESM imports directly.
    alias: { "jsonc-parser": "jsonc-parser/lib/esm/main.js" },
    external: ["vscode", "./inspect.cjs", "./compiler.cjs", "./formatting.cjs"], metafile: true
  });
  execFileSync(process.execPath, ["--test", path.join(root, "test/launch.test.cjs")], {
    cwd: stage, stdio: "inherit", env: { ...process.env, NODE_PATH: "",
      SALUS_TEST_LAUNCH_CONFIG: path.join(stage, "src", "launch-config.cjs") }
  });
  // The SDK resolves its Unix process-tree cleanup helper relative to __dirname.
  const terminate = path.join(stage, "src", "terminateProcess.sh");
  fs.copyFileSync(path.join(root, "node_modules/vscode-languageclient/lib/node/terminateProcess.sh"), terminate);
  fs.chmodSync(terminate, 0o755);
  const packages = new Set(Object.keys(bundled.metafile.inputs)
    .map(file => file.match(/^node_modules\/([^/]+)\//)?.[1]).filter(Boolean));
  const notices = new Map();
  const cryptoLicense = fs.readFileSync(path.join(root, "../../compiler/prototype/third_party/monocypher/LICENCE.md"), "utf8");
  notices.set(cryptoLicense.trimEnd(), ["Monocypher 4.0.3"]);
  for (const name of [...packages].sort()) {
    const dir = path.join(root, "node_modules", name);
    const { version } = JSON.parse(fs.readFileSync(path.join(dir, "package.json"), "utf8"));
    const files = fs.readdirSync(dir).filter(f => /^(licen[cs]e(?:\..+)?|thirdpartynotices\.txt)$/i.test(f));
    if (!files.length) throw new Error("Missing license text for " + name);
    for (const file of files) {
      const body = fs.readFileSync(path.join(dir, file), "utf8").trimEnd();
      if (!notices.has(body)) notices.set(body, []);
      notices.get(body).push(name + "@" + version);
    }
  }
  for (const [body, names] of notices)
    fs.appendFileSync(path.join(stage, "THIRD-PARTY-NOTICES.txt"), "\n" + names.join(", ") + "\n\n" + body + "\n");
  fs.chmodSync(path.join(stage, "bin", "salus"), 0o755);
  const output = path.join(root, [manifest.name, target, manifest.version].join("-") + ".vsix");
  execFileSync("npm", ["exec", "--yes", "--package=@vscode/vsce@4.1.1", "--", "vsce", "package",
    "--target", target, "--no-dependencies", "--allow-missing-repository", "--skip-license", "--out", output],
  { cwd: stage, stdio: "inherit" });
} finally {
  fs.rmSync(temp, { recursive: true, force: true });
}
