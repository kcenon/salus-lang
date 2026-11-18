const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const { execFileSync } = require("node:child_process");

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
  fs.chmodSync(path.join(stage, "bin", "salus"), 0o755);
  const output = path.join(root, [manifest.name, target, manifest.version].join("-") + ".vsix");
  execFileSync("npm", ["exec", "--yes", "--package=@vscode/vsce@4.1.1", "--", "vsce", "package",
    "--target", target, "--no-dependencies", "--allow-missing-repository", "--skip-license", "--out", output],
  { cwd: stage, stdio: "inherit" });
} finally {
  fs.rmSync(temp, { recursive: true, force: true });
}
