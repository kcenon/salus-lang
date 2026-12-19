const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const { execFileSync } = require("node:child_process");
const esbuild = require("esbuild");

const root = path.resolve(__dirname, "..");
const manifest = require("../package.json");
const fullVersion = fs.readFileSync(path.resolve(root, "../../VERSION"), "utf8").trim();
const coreVersion = fullVersion.split("-")[0].split("+")[0];
if (manifest.version !== coreVersion) {
  throw new Error(`VS Code package.json version (${manifest.version}) must match VERSION core (${coreVersion} from ${fullVersion}).`);
}
const isPrerelease = fullVersion.includes("-");
const { platform, arch } = process;
if (!["darwin", "linux"].includes(platform) || !["arm64", "x64"].includes(arch)) {
  throw new Error("Build the native Salus VSIX on macOS or Linux (arm64 or x64).");
}
// 같은 Linux라도 glibc와 musl용 바이너리가 다르다. 실제로 빌드한 호스트에 맞는 VSIX 대상 이름을 선택한다.
const targetOS = platform === "linux" && !process.report.getReport().header.glibcVersionRuntime ? "alpine" : platform;
const target = targetOS + "-" + arch;
const temp = fs.mkdtempSync(path.join(os.tmpdir(), "salus-vsix-"));
try {
  const build = path.join(temp, "build");
  execFileSync("make", ["-C", path.resolve(root, "../../compiler/prototype"), "-j4",
    "BUILD_DIR=" + build, "CXXFLAGS=-O2", "all"], { stdio: "inherit" });

  // 작업 트리 전체를 패키징하지 않고 배포 목록에 있는 파일과 방금 만든 바이너리만 임시 디렉터리에 모은다.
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
  // 런타임 의존성은 이 진입점 안에 둔다. VSIX 설치는
  // 오프라인에서 동작해야 하며 개발 트리의 node_modules를 갖지 않는다.
  const bundled = esbuild.buildSync({
    absWorkingDir: root, entryPoints: ["src/language-client.cjs", "src/language-server.cjs", "src/launch-config.cjs"],
    outdir: path.join(stage, "src"), outExtension: { ".js": ".cjs" },
    bundle: true, platform: "node", format: "cjs", target: "node16",
    // UMD 진입점의 로더는 require를 매개변수로 받는다. ESM import를 직접 번들한다.
    alias: { "jsonc-parser": "jsonc-parser/lib/esm/main.js" },
    external: ["vscode", "./inspect.cjs", "./compiler.cjs", "./formatting.cjs"], metafile: true
  });
  execFileSync(process.execPath, ["--test", path.join(root, "test/launch.test.cjs")], {
    cwd: stage, stdio: "inherit", env: { ...process.env, NODE_PATH: "",
      SALUS_TEST_LAUNCH_CONFIG: path.join(stage, "src", "launch-config.cjs") }
  });
  // SDK는 Unix 프로세스 트리 정리 도우미를 __dirname 기준으로 찾는다.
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
  const vsceArgs = ["exec", "--yes", "--package=@vscode/vsce@4.1.1", "--", "vsce", "package"];
  if (isPrerelease) vsceArgs.push("--pre-release");
  vsceArgs.push(
    "--target", target, "--no-dependencies", "--allow-missing-repository", "--skip-license",
    "--baseContentUrl", "https://github.com/kcenon/salus-lang/blob/main/editors/vscode",
    "--baseImagesUrl", "https://raw.githubusercontent.com/kcenon/salus-lang/main/editors/vscode",
    "--out", output);
  execFileSync("npm", vsceArgs,
  { cwd: stage, stdio: "inherit" });
} finally {
  fs.rmSync(temp, { recursive: true, force: true });
}
