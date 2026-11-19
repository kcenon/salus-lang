const { execFile } = require("node:child_process");

// UTF-8 stdin cannot represent unpaired UTF-16 surrogates without changing text.
const unpaired = /[\uD800-\uDBFF](?![\uDC00-\uDFFF])|(?<![\uD800-\uDBFF])[\uDC00-\uDFFF]/;
const decoder = new TextDecoder("utf-8", { fatal: true });

function splitsPair(text, offset) {
  const left = text.charCodeAt(offset - 1), right = text.charCodeAt(offset);
  return (left === 13 && right === 10) ||
    (left >= 0xd800 && left <= 0xdbff && right >= 0xdc00 && right <= 0xdfff);
}

function minimalEdits(document, source, formatted) {
  if (source === formatted) return [];
  const limit = Math.min(source.length, formatted.length);
  let start = 0, suffix = 0;
  while (start < limit && source[start] === formatted[start]) ++start;
  if (splitsPair(source, start) || splitsPair(formatted, start)) --start;
  while (suffix < limit - start && source[source.length - suffix - 1] === formatted[formatted.length - suffix - 1])
    ++suffix;
  if (splitsPair(source, source.length - suffix) || splitsPair(formatted, formatted.length - suffix)) --suffix;
  return [{
    range: { start: document.positionAt(start), end: document.positionAt(source.length - suffix) },
    newText: formatted.slice(start, formatted.length - suffix)
  }];
}

async function formatEdits(executable, document, source, options, signal) {
  if (unpaired.test(source)) return [];
  const width = options?.tabSize;
  const indent = options?.insertSpaces === false ? ["--use-tabs"] :
    ["--indent-width", String(Number.isInteger(width) && width >= 1 && width <= 16 ? width : 4)];
  const bytes = await new Promise((resolve, reject) => {
    let inputError;
    const child = execFile(executable, ["fmt", "--editor", ...indent, "--stdin"], {
      encoding: "buffer", timeout: 10000, maxBuffer: 64 * 1024 * 1024, killSignal: "SIGKILL", signal, windowsHide: true
    }, (error, stdout) => {
      if (error?.code === 1) return resolve(null); // Incomplete syntax in the editor.
      if (error || inputError) return reject(error || inputError);
      resolve(stdout);
    });
    child.stdin.on("error", error => { inputError = error; });
    child.stdin.end(source, "utf8");
  });
  if (bytes === null || signal.aborted) return [];
  // Accept only the formatter protocol. Empty output from an unrelated tool must never delete a file.
  const reply = JSON.parse(decoder.decode(bytes));
  if (reply?.salusFormat !== 1 || typeof reply.text !== "string" || !reply.text.length || unpaired.test(reply.text))
    throw new Error("Invalid Salus formatter response");
  return minimalEdits(document, source, reply.text);
}

module.exports = { formatEdits };
