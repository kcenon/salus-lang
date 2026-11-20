const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs/promises");
const os = require("node:os");
const path = require("node:path");
const { makeProfile, saveRecord, removeRecord, profiles, reportFileName, validReportPath, recordingMode } =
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

// replay --info의 판별: v1은 디버거, 로컬 모듈을 연결한 v2는 디버거 없는 실행이다. 나머지 모양은 열지 않는다.
test("recording metadata selects the debugger for v1 and the noDebug run for linked v2 recordings", () => {
  const v1 = {version: 1, engine: "ast", input: "external", events: 2};
  const v2 = {version: 2, engine: "mir", input: "embedded", events: 1, sources: 4, debugger: false};
  assert.equal(recordingMode(v1), "debug");
  assert.equal(recordingMode({...v1, replayable: false, interrupted: true, reloads: []}), "reloaded");
  assert.equal(recordingMode(v2), "run");
  for (const input of ["external", "empty"]) assert.equal(recordingMode({...v2, input}), "run");
  for (const bad of [undefined, null, "v2", {...v1, input: "stdin"}, {...v2, debugger: true}, {...v2, debugger: undefined},
    {...v2, sources: 1}, {...v2, sources: 2.5}, {...v2, sources: "4"}, {...v2, engine: "native"}, {...v2, events: -1},
    {...v2, replayable: false}, {...v2, version: 3}, {...v1, version: "1"}])
    assert.equal(recordingMode(bad), undefined, JSON.stringify(bad));
});

// 메뉴 when 절 중 이 테스트에 필요한 부분(==, >, &&, ||, 괄호, 단독 키)만 평가한다. 모르는 토큰은 실패로 드러낸다.
function evaluateWhen(clause, context) {
  const tokens = clause.match(/\(|\)|&&|\|\||==|>|[\w.-]+/g);
  assert.equal(tokens.join(""), clause.replace(/\s+/g, ""), clause);
  let at = 0;
  const value = token => /^\d+$/.test(token) ? Number(token) : token;
  const primary = () => {
    if (tokens[at] === "(") { at++; const inner = or(); assert.equal(tokens[at++], ")", clause); return inner; }
    const key = tokens[at++];
    if (tokens[at] === "==") { at++; return context[key] === value(tokens[at++]); }
    if (tokens[at] === ">") { at++; return context[key] > value(tokens[at++]); }
    return Boolean(context[key]);
  };
  const and = () => { let result = primary(); while (tokens[at] === "&&") { at++; result = primary() && result; } return result; };
  const or = () => { let result = and(); while (tokens[at] === "||") { at++; result = and() || result; } return result; };
  const result = or();
  assert.equal(at, tokens.length, clause);
  return result;
}

// .sal과 .salproj 편집기 모두 기록 저장·재생을 제목 표시줄 메뉴와 명령 팔레트에 보여야 하고, 신뢰하지 않은 작업 영역에서는 막혀야 한다.
test("record and replay commands appear for Salus sources and projects only, gated by workspace trust", () => {
  const {commands, menus} = require("../package.json").contributes;
  for (const command of ["salus.recordRun", "salus.replayRecording"]) {
    const [palette] = menus.commandPalette.filter(item => item.command === command);
    const [title] = menus["editor/title"].filter(item => item.command === command);
    const {enablement} = commands.find(item => item.command === command);
    assert.ok(palette && title && enablement, command);
    for (const [language, shown] of [["salus", true], ["salus-project", true], ["markdown", false], ["salus-other", false]]) {
      for (const trusted of [true, false]) {
        const context = {editorLangId: language, resourceLangId: language, isWorkspaceTrusted: trusted};
        const label = `${command} ${language} trusted=${trusted}`;
        assert.equal(evaluateWhen(palette.when, context), shown, label);
        assert.equal(evaluateWhen(title.when, context), shown && trusted, label);
        assert.equal(evaluateWhen(enablement, context), trusted, label);
      }
    }
  }
});
