const { execFile } = require("node:child_process");

// The compiler accepts the unsaved buffer on stdin and returns metadata only.
// Never relay stdout/stderr from an incompatible or user-configured executable to the UI.
function inspectSource(executable, source, signal) {
  return new Promise((resolve, reject) => {
    const options = { encoding: "utf8", signal, timeout: 15000, killSignal: "SIGKILL",
      maxBuffer: 64 * 1024 * 1024, windowsHide: true };
    const child = execFile(executable, ["inspect", "--stdin"], options, (error, stdout) => {
      if (!error) {
        try {
          const data = JSON.parse(stdout);
          if (data.version === 1 && Array.isArray(data.symbols) && Array.isArray(data.occurrences))
            return resolve(data);
        } catch { /* Report a fixed error below. */ }
      }
      reject(new Error("Salus document inspection failed"));
    });
    child.stdin.on("error", error => {
      if (error.code !== "EPIPE" && error.code !== "ERR_STREAM_DESTROYED") child.kill("SIGKILL");
    });
    child.stdin.end(source, "utf8");
  });
}

module.exports = { inspectSource };
