const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs/promises");
const os = require("node:os");
const path = require("node:path");
const { makeProfile, saveRecord, removeRecord, profiles, reportFileName, validReportPath } =
  require("../src/replay-profiles.cjs");

const folder = path.resolve("스케줄 폴더");
const program = path.join(folder, "nested", "사례 '$x'.sal");
const record = {uri: "vscode-remote://ssh-remote+sample/사례", program, input: path.join(folder, "빈 입력.txt"),
  pathToken: "v1", fingerprint: "v1." + "0".repeat(64) + "." + "1".repeat(64), panic: false, result: null};

test("saved launch configurations follow the source folder and retain explicitly empty fixtures", () => {
  const config = makeProfile(record, folder);
  assert.equal(config.program, "nested/사례 '$x'.sal");
  assert.equal(config.scheduleInput, "빈 입력.txt");
  assert.equal(config.stopOnEntry, true);
  assert.equal(config.stopOnPanic, undefined);
  assert.match(config.name, /반환 \(\)$/);
  assert.equal(makeProfile(record).program, program);
  const external = path.resolve("스케줄 폴더2", "input");
  assert.equal(makeProfile({...record, input: external}, folder).scheduleInput, external);
});

// 병행 저장과 재시도 뒤에도 서로 다른 실패 경로가 보존되어야 한다. 로컬과 원격 문서의 키가 충돌하는 경우도 포함한다.
test("independent saved outcomes survive retries, concurrent saves, deletion and remote URI scoping", async t => {
  const directory = await fs.mkdtemp(path.join(os.tmpdir(), "salus-saved-"));
  t.after(() => fs.rm(directory, {recursive: true, force: true}));
  const alt = {...record, pathToken: "v1.1/2"};
  const fail = {...record, panic: true, line: 9, result: undefined};
  await saveRecord(directory, alt);
  const savedName = (await profiles(directory, () => true, folder))[0].config.name;
  await Promise.all([record, alt, record, fail, {...alt, uri: "file:///elsewhere"}].map(item => saveRecord(directory, item)));
  const list = () => profiles(directory, uri => uri === record.uri, folder);
  const entries = await list();
  assert.equal((await fs.readdir(directory)).length, 4);
  assert.equal(entries.length, 3);
  assert.equal(new Set(entries.map(e => e.config.name)).size, 3);
  assert.equal(entries.find(e => e.config.schedulePath === alt.pathToken).config.name, savedName);
  assert.equal(entries.find(e => e.config.stopOnPanic).config.scheduleFingerprint, record.fingerprint);
  const key = entries.find(e => e.config.schedulePath === alt.pathToken).key;
  assert.equal((await fs.stat(path.join(directory, key + ".json"))).mode & 0o077, 0);
  await removeRecord(directory, key);
  assert.equal((await list()).length, 2);
  assert.equal((await profiles(directory, uri => uri === "file:///elsewhere")).length, 1);
});

// 연결한 프로그램의 탐색 보고서는 UTF-8이 아닌 경로를 16진 표기와 "fileEncoding":"hex"로 준다.
test("exploration failures name hex-encoded files by their readable bytes and keep Unicode names", () => {
  const hex = Buffer.concat([Buffer.from("dir \u2028/검증 ", "utf8"), Buffer.from([0xff, 0xe2, 0x82]), Buffer.from(".sal")]).toString("hex");
  assert.equal(reportFileName(hex, "hex"), "검증 \\xff\\xe2\\x82.sal");
  assert.equal(reportFileName("ward/검증 \u2028.sal"), "검증 \u2028.sal");
  assert.equal(reportFileName("ff", "hex"), "\\xff");
  const bom = Buffer.concat([Buffer.from("root/﻿표﻿시"), Buffer.from([0xfe]), Buffer.from(".sal")]).toString("hex");
  assert.equal(reportFileName(bom, "hex"), "﻿표﻿시\\xfe.sal");
  assert.ok(validReportPath(hex, "hex") && validReportPath("ward/검증.sal"));
  for (const [value, encoding] of [["", undefined], ["F0", "hex"], ["abc", "hex"], ["ff", "base64"], [1, undefined]])
    assert.equal(validReportPath(value, encoding), false, String(value));
});
