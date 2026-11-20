const { execFile } = require("node:child_process");

// UTF-8 stdin은 텍스트를 바꾸지 않고는 짝이 없는 UTF-16 서로게이트를 표현할 수 없다.
const unpaired = /[\uD800-\uDBFF](?![\uDC00-\uDFFF])|(?<![\uD800-\uDBFF])[\uDC00-\uDFFF]/;
const decoder = new TextDecoder("utf-8", { fatal: true });

function splitsPair(text, offset) {
  const left = text.charCodeAt(offset - 1), right = text.charCodeAt(offset);
  return (left === 13 && right === 10) ||
    (left >= 0xd800 && left <= 0xdbff && right >= 0xdc00 && right <= 0xdfff);
}

// 같은 접두사·접미사를 남겨 편집 범위를 줄인다. UTF-16 문자 쌍이나 CRLF는 중간에서 잘리면 원문이 달라지므로 경계를 함께 이동한다.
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

// 저장 전 버퍼를 그대로 포매터에 보낸다. 사용자가 그사이 편집했는지 확인한 뒤 해당 판의 수정만 반환한다.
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
      if (error?.code === 1) return resolve(null); // 편집기 안의 불완전한 구문이다.
      if (error || inputError) return reject(error || inputError);
      resolve(stdout);
    });
    child.stdin.on("error", error => { inputError = error; });
    child.stdin.end(source, "utf8");
  });
  if (bytes === null || signal.aborted) return [];
  // 포매터 프로토콜만 받아들인다. 관련 없는 도구의 빈 출력이 파일을 삭제해서는 절대 안 된다.
  const reply = JSON.parse(decoder.decode(bytes));
  if (reply?.salusFormat !== 1 || typeof reply.text !== "string" || !reply.text.length || unpaired.test(reply.text))
    throw new Error("Invalid Salus formatter response");
  return minimalEdits(document, source, reply.text);
}

module.exports = { formatEdits };
