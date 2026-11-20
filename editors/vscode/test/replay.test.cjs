const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs/promises");
const os = require("node:os");
const path = require("node:path");
const { makeProfile, saveRecord, removeRecord, profiles, reportFileName, validReportPath, recordingMode, readRecordingInfo } =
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

// 기록 메타데이터의 판별: v1은 늘 디버거다. v2는 협상한 질의(--info --debug-sources 1)의 debugger:true만 디버거이고,
// 협상하지 않은 --info(이전 CLI)의 debugger:false는 noDebug 실행이다. 각 질의는 자기 값만 받는다.
test("recording metadata selects the debugger for v1 and negotiated v2, and the noDebug run for legacy v2", () => {
  const v1 = {version: 1, engine: "ast", input: "external", events: 2};
  const v2 = {version: 2, engine: "mir", input: "embedded", events: 1, sources: 4, debugger: false};
  const negotiated = {...v2, debugger: true};
  for (const asked of [false, true]) {
    assert.equal(recordingMode(v1, asked), "debug");
    assert.equal(recordingMode({...v1, replayable: false, interrupted: true, reloads: []}, asked), "reloaded");
  }
  assert.equal(recordingMode(v2), "run");
  assert.equal(recordingMode(negotiated, true), "debug");
  for (const input of ["external", "empty"]) {
    assert.equal(recordingMode({...v2, input}), "run");
    assert.equal(recordingMode({...negotiated, input}, true), "debug");
  }
  // 이전 질의의 true와 협상 질의의 false는 다른 뜻일 수 있으므로 열지 않는다.
  assert.equal(recordingMode(negotiated), undefined);
  assert.equal(recordingMode(v2, true), undefined);
  for (const [bad, asked] of [[undefined], [null], ["v2"], [{...v1, input: "stdin"}], [{...v2, debugger: undefined}],
    [{...v2, sources: 1}], [{...v2, sources: 2.5}], [{...v2, sources: "4"}], [{...v2, engine: "native"}], [{...v2, events: -1}],
    [{...v2, replayable: false}], [{...v2, version: 3}], [{...v1, version: "1"}], [{...negotiated, debugger: "true"}, true],
    [{...negotiated, replayable: false}, true], [{...negotiated, version: 3}, true], [{...negotiated, sources: 1}, true]])
    assert.equal(recordingMode(bad, asked), undefined, JSON.stringify(bad));
});

// 프로그램이 끝나기 전에 멈춘 v2 디버그 세션(debug --record)은 두 질의 모두 debugger:false와 중단 표지를 담는다.
// 이 판은 그 모양을 두 질의 관례 어느 쪽에서든 "interrupted"로 알아보고, 조금이라도 다르면 형식 밖으로 남긴다.
test("an interrupted v2 debug session is recognised from either query and other shapes stay unreadable", () => {
  const stopped = {version: 2, engine: "mir", input: "external", events: 1, sources: 4, debugger: false,
    replayable: false, interrupted: true, reloads: []};
  for (const asked of [false, true]) {
    for (const input of ["external", "embedded", "empty"])
      assert.equal(recordingMode({...stopped, input}, asked), "interrupted");
    assert.equal(recordingMode({...stopped, events: 0}, asked), "interrupted");
    for (const bad of [{...stopped, debugger: true}, {...stopped, debugger: undefined}, {...stopped, engine: "ast"},
      {...stopped, interrupted: false}, {...stopped, interrupted: "true"}, {...stopped, interrupted: undefined},
      {...stopped, reloads: [{task: "1", revision: 1, line: 2, column: 3}]}, {...stopped, reloads: undefined},
      {...stopped, reloads: {}}, {...stopped, replayable: "false"}, {...stopped, replayable: true}, {...stopped, sources: 1},
      {...stopped, events: -1}, {...stopped, version: 3}, {...stopped, input: "stdin"}])
      assert.equal(recordingMode(bad, asked), undefined, JSON.stringify([bad, asked]));
  }
  // replayable 없이 중단·교체 필드만 있는 v2는 완주로도 중단으로도 보지 않는다. 모르는 필드는 무시한다.
  const complete = {version: 2, engine: "mir", input: "external", sources: 4, events: 1};
  for (const [asked, shown] of [[true, true], [false, false]]) {
    for (const extra of [{interrupted: true}, {interrupted: false}, {reloads: []},
      {reloads: [{task: "1", revision: 1, line: 2, column: 1}]}, {interrupted: true, reloads: []}])
      assert.equal(recordingMode({...complete, debugger: shown, ...extra}, asked), undefined, JSON.stringify([extra, asked]));
    assert.equal(recordingMode({...complete, debugger: shown, futureField: 1}, asked), asked ? "debug" : "run");
  }
  // v1의 편집·중단 기록은 이전과 같이 "reloaded"다.
  assert.equal(recordingMode({...stopped, version: 1, sources: undefined, debugger: undefined}), "reloaded");
});

// 실제 이전 CLI가 협상 질의를 거부하는 모양(종료 2, 빈 출력, 첫 줄과 사용법)만 이전 --info로 다시 묻는다.
const OLD_REFUSAL = "salus: invalid or repeated replay option\nusage: salus check [--library] FILE\n";
function failure(fields) { return Object.assign(new Error("Command failed"), {stdout: "", stderr: "", ...fields}); }

test("only the actual old-CLI syntax refusal falls back to the legacy query; other failures are reported", async () => {
  const v2 = {version: 2, engine: "ast", input: "empty", events: 0, sources: 2};
  const scripted = replies => {
    const calls = [];
    const exec = async (file, args, options) => {
      calls.push(args);
      const reply = replies.shift();
      if (reply instanceof Error) throw reply;
      return {stdout: reply, stderr: ""};
    };
    return {exec, calls};
  };
  const negotiated = scripted([JSON.stringify({...v2, debugger: true}) + "\n"]);
  assert.deepEqual(await readRecordingInfo(negotiated.exec, "salus", "r.salrec", {}),
    {info: {...v2, debugger: true}, negotiated: true, mode: "debug"});
  assert.deepEqual(negotiated.calls, [["replay", "r.salrec", "--info", "--debug-sources", "1"]]);
  const old = scripted([failure({code: 2, stderr: OLD_REFUSAL}), JSON.stringify({...v2, debugger: false})]);
  assert.equal((await readRecordingInfo(old.exec, "salus", "r.salrec", {})).mode, "run");
  assert.deepEqual(old.calls, [["replay", "r.salrec", "--info", "--debug-sources", "1"], ["replay", "r.salrec", "--info"]]);
  // 이전 CLI의 v2 응답이 true라면(형식 밖) 열지 않는다.
  const odd = scripted([failure({code: 2, stderr: OLD_REFUSAL}), JSON.stringify({...v2, debugger: true})]);
  assert.equal((await readRecordingInfo(odd.exec, "salus", "r.salrec", {})).mode, undefined);
  for (const [label, error] of [
    ["authentication", failure({code: 2, stderr: "salus: recording authentication failed (wrong key or modified file)\n"})],
    ["key directory", failure({code: 2, stderr: "salus: a private recording key directory owned by this user is required\n"})],
    ["unreadable", failure({code: 2, stderr: "salus: cannot read a valid recording\n"})],
    ["schema", failure({code: 2, stderr: "salus: invalid or unsupported recording\n"})],
    ["unsupported protocol", failure({code: 2, stderr: "salus: unsupported --debug-sources protocol (this salus supports 1)\nusage: x\n"})],
    ["timeout", failure({code: null, killed: true, signal: "SIGTERM", stderr: OLD_REFUSAL})],
    ["signal", failure({code: null, signal: "SIGKILL", stderr: OLD_REFUSAL})],
    ["other status", failure({code: 1, stderr: OLD_REFUSAL})],
    ["unexpected output", failure({code: 2, stdout: "{}", stderr: OLD_REFUSAL})],
    ["first line only", failure({code: 2, stderr: "salus: invalid or repeated replay option\n"})],
    ["missing tool", Object.assign(new Error("spawn salus ENOENT"), {code: "ENOENT"})],
    ["output limit", failure({code: "ERR_CHILD_PROCESS_STDIO_MAXBUFFER", stderr: OLD_REFUSAL})]]) {
    const run = scripted([error, JSON.stringify({...v2, debugger: false})]);
    await assert.rejects(readRecordingInfo(run.exec, "salus", "r.salrec", {}), err => err === error, label);
    assert.equal(run.calls.length, 1, label);
  }
  const malformed = scripted(["not json", JSON.stringify({...v2, debugger: false})]);
  await assert.rejects(readRecordingInfo(malformed.exec, "salus", "r.salrec", {}), SyntaxError);
  assert.equal(malformed.calls.length, 1);
});

test("an interrupted v2 recording keeps its mode through the negotiated query and the old-CLI fallback", async () => {
  const stopped = {version: 2, engine: "mir", input: "empty", events: 0, sources: 2, debugger: false,
    replayable: false, interrupted: true, reloads: []};
  const replies = [JSON.stringify(stopped) + "\n"];
  const exec = async () => ({stdout: replies.shift(), stderr: ""});
  assert.deepEqual(await readRecordingInfo(exec, "salus", "r.salrec", {}), {info: stopped, negotiated: true, mode: "interrupted"});
  const fallback = [failure({code: 2, stderr: OLD_REFUSAL}), JSON.stringify(stopped)];
  const old = async () => { const reply = fallback.shift(); if (reply instanceof Error) throw reply; return {stdout: reply, stderr: ""}; };
  assert.equal((await readRecordingInfo(old, "salus", "r.salrec", {})).mode, "interrupted");
  // 협상 질의가 모순된 v2(중단·교체 필드는 있고 replayable이 없음)를 내면 열지 않으며 이전 질의로 다시 묻지 않는다.
  for (const extra of [{interrupted: true}, {reloads: [{task: "1", revision: 1, line: 2, column: 1}]}]) {
    const calls = [];
    const odd = async (file, args) => {
      calls.push(args);
      return {stdout: JSON.stringify({version: 2, engine: "mir", input: "external", sources: 4, events: 1, debugger: true, ...extra}),
        stderr: ""};
    };
    assert.equal((await readRecordingInfo(odd, "salus", "r.salrec", {})).mode, undefined, JSON.stringify(extra));
    assert.equal(calls.length, 1);
  }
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
