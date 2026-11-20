const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs/promises");
const os = require("node:os");
const path = require("node:path");
const { createHash } = require("node:crypto");
const { spawnSync } = require("node:child_process");
const { makeProfile, saveRecord, removeRecord, profiles, reportFileName, validReportPath, recordingMode, readRecordingInfo,
  exploreReport } = require("../src/replay-profiles.cjs");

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
    [{...v2, sources: 1}], [{...v2, sources: 2.5}], [{...v2, sources: "4"}], [{...v2, engine: "llvm"}], [{...v2, engine: undefined}], [{...v2, events: -1}],
    [{...v2, replayable: false}], [{...v2, version: 3}], [{...v1, version: "1"}], [{...negotiated, debugger: "true"}, true],
    [{...negotiated, replayable: false}, true], [{...negotiated, version: 3}, true], [{...negotiated, sources: 1}, true]])
    assert.equal(recordingMode(bad, asked), undefined, JSON.stringify(bad));
});

// 빌드한 실행 파일이 남긴 기록("engine":"native")은 완주한 기록뿐이다. v1은 이전과 같이 디버거로, v2는 AST·MIR 기록과
// 같이 각 질의가 받은 값으로 연다(협상 질의의 true는 디버거, 협상하지 않은 질의의 false는 noDebug 실행). 질의와 맞지 않는
// debugger 값, 중단·교체 필드가 붙은 모양, 모르는 엔진은 모순이다.
test("native recordings follow the reported debugger capability and reject contradictory status fields", () => {
  const v1 = {version: 1, engine: "native", input: "embedded", events: 0};
  const raw = {version: 2, engine: "native", input: "external", events: 3, sources: 4, debugger: false};
  const negotiated = {...raw, debugger: true};
  for (const asked of [false, true]) {
    for (const input of ["external", "embedded", "empty"]) assert.equal(recordingMode({...v1, input}, asked), "debug");
    for (const extra of [{replayable: false}, {replayable: false, interrupted: false, reloads: []}, {interrupted: true},
      {reloads: []}, {replayable: true}]) {
      assert.equal(recordingMode({...v1, ...extra}, asked), undefined, JSON.stringify([extra, asked]));
      assert.equal(recordingMode({...(asked ? negotiated : raw), ...extra}, asked), undefined, JSON.stringify([extra, asked]));
    }
  }
  assert.equal(recordingMode(raw), "run");
  assert.equal(recordingMode(negotiated, true), "debug");
  for (const input of ["external", "embedded", "empty"]) {
    assert.equal(recordingMode({...raw, input, events: 0, sources: 2}), "run");
    assert.equal(recordingMode({...negotiated, input, events: 0, sources: 2}, true), "debug");
  }
  for (const [bad, asked] of [[negotiated, false], [raw, true], [{...raw, debugger: undefined}, false],
    [{...negotiated, debugger: "true"}, true], [{...raw, replayable: false, interrupted: true, reloads: []}, false],
    [{...raw, replayable: false, interrupted: true, reloads: []}, true], [{...negotiated, engine: "Native"}, true],
    [{...raw, engine: "llvm"}, false], [{...negotiated, sources: 1}, true], [{...raw, events: -1}, false],
    [{...negotiated, version: 3}, true], [{...v1, input: "stdin"}, false]])
    assert.equal(recordingMode(bad, asked), undefined, JSON.stringify([bad, asked]));
  // 엔진 필드가 없거나 다른 v1 응답(이전 호출자)은 이전과 같이 판별한다.
  for (const asked of [false, true]) {
    const legacy = {version: 1, input: "external", events: 1};
    assert.equal(recordingMode(legacy, asked), "debug");
    assert.equal(recordingMode({...legacy, engine: "llvm"}, asked), "debug");
    assert.equal(recordingMode({...legacy, replayable: false, interrupted: true, reloads: []}, asked), "reloaded");
    assert.equal(recordingMode({...legacy, replayable: false, interrupted: false, reloads: [{task: "1", revision: 1, line: 2, column: 3}]}, asked), "reloaded");
  }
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

// 스케줄 탐색 세 명령도 .sal과 .salproj 편집기에서 보이고(명령은 .salproj의 entry를 대상으로 한다), 신뢰하지 않은
// 작업 영역에서는 막힌다. 네이티브 빌드 명령은 이전처럼 .sal에서만 보인다.
test("schedule exploration, saving and saved replays appear for Salus sources and projects, gated by workspace trust", () => {
  const {commands, menus} = require("../package.json").contributes;
  for (const command of ["salus.exploreSchedules", "salus.saveSchedule", "salus.replaySavedSchedule", "salus.buildFile"]) {
    const [palette] = menus.commandPalette.filter(item => item.command === command);
    const [title] = menus["editor/title"].filter(item => item.command === command);
    const {enablement} = commands.find(item => item.command === command);
    const project = command !== "salus.buildFile";
    for (const [language, shown] of [["salus", true], ["salus-project", project], ["markdown", false], ["salus-other", false]]) {
      for (const trusted of [true, false]) {
        const context = {editorLangId: language, resourceLangId: language, isWorkspaceTrusted: trusted};
        const label = `${command} ${language} trusted=${trusted}`;
        assert.equal(evaluateWhen(palette.when, context), shown, label);
        if (title) assert.equal(evaluateWhen(title.when, context), shown && trusted, label);
        assert.equal(evaluateWhen(enablement, context), trusted, label);
      }
    }
  }
});

// ----- 스케줄 탐색의 질의 단계(exploreReport) -----
// 이전 CLI는 협상 옵션을 소스를 읽기 전에 이 모양으로 거부한다(실제 부모 판의 첫 줄과 사용법 첫 단어).
const OLD_EXPLORE = "salus: unknown, incomplete or repeated option '--debug-sources'\nusage: salus check [--library] FILE\n";
const PRE_FINGERPRINT = "salus: unknown, incomplete or repeated option '--fingerprint'\nusage: salus check FILE\n";
const FP = "v1." + "a".repeat(64) + "." + "b".repeat(64);
const SOURCES = ["app.sal", "lib/calc.sal"];
const linkedReport = (debuggerValue, extra = {}) => ({status: "panic", runs: 1, maxSchedules: 256, maxDepth: 8, runLimit: false,
  depthLimit: false, outcomes: [], fingerprint: FP, linked: {debugger: debuggerValue, sources: SOURCES},
  failure: {code: "E_RUNTIME", line: 3, column: 9, file: "lib/calc.sal", schedulePath: "v1"}, ...extra});
const exited = (code, stdout, stderr = "", fields = {}) =>
  ({error: code === 0 ? null : Object.assign(new Error("Command failed"), {code, killed: false, signal: null, ...fields}), stdout, stderr});

function scriptedExplorer(replies) {
  const calls = [];
  return {calls, run: async args => { calls.push(args); return replies.shift(); }};
}
const BASE = ["run", "--engine", "mir", "--explore-schedules", "--max-schedules", "256", "--schedule-depth", "8"];

test("schedule exploration negotiates linked debugging first and keeps the fingerprint and plain fallbacks of older CLIs", async () => {
  // 이 판의 CLI: 협상 질의 하나로 끝난다. --debug-sources 1은 --fingerprint와 소스보다 앞이다.
  const current = scriptedExplorer([exited(1, JSON.stringify(linkedReport(true)) + "\n")]);
  const negotiated = await exploreReport(current.run, BASE, "/w/app.sal");
  assert.equal(negotiated.level, "negotiated");
  assert.equal(negotiated.report.linked.debugger, true);
  assert.deepEqual(current.calls, [[...BASE, "--debug-sources", "1", "--fingerprint", "/w/app.sal"]]);
  // 단일 소스 보고서는 협상해도 linked가 없다.
  const { linked: _, failure, ...single } = linkedReport(true);
  const { file: __, ...entryFailure } = failure;
  const alone = scriptedExplorer([exited(1, JSON.stringify({...single, failure: entryFailure}))]);
  assert.equal((await exploreReport(alone.run, BASE, "s.sal")).report.linked, undefined);
  // 부모 판 CLI: 협상 문법을 거부하면 이전 --fingerprint 질의로 한 번만 다시 묻고 debugger:false를 그대로 받는다.
  const parent = scriptedExplorer([exited(2, "", OLD_EXPLORE), exited(1, JSON.stringify(linkedReport(false)))]);
  const legacy = await exploreReport(parent.run, BASE, "app.sal");
  assert.deepEqual([legacy.level, legacy.report.linked.debugger], ["fingerprint", false]);
  assert.deepEqual(parent.calls.map(args => args.slice(BASE.length)),
    [["--debug-sources", "1", "--fingerprint", "app.sal"], ["--fingerprint", "app.sal"]]);
  // --fingerprint도 모르는 CLI는 이전처럼 지문 없이 탐색하고, 저장할 때는 갱신을 안내한다(세 번째 실행 없음).
  const ancient = () => scriptedExplorer([exited(2, "", OLD_EXPLORE), exited(2, "", PRE_FINGERPRINT),
    exited(0, JSON.stringify({status: "complete", runs: 1, outcomes: [{result: 0, runs: 1, schedulePath: "v1"}]}))]);
  const plain = ancient();
  assert.equal((await exploreReport(plain.run, BASE, "s.sal")).level, "plain");
  assert.equal(plain.calls.length, 3);
  const saving = ancient();
  await assert.rejects(exploreReport(saving.run, BASE, "s.sal", true), /0\.9\.0 이상/);
  assert.equal(saving.calls.length, 2);
  // 취소하면 다음 단계로 넘어가지 않는다.
  const cancelled = scriptedExplorer([undefined, exited(1, JSON.stringify(linkedReport(false)))]);
  assert.equal(await exploreReport(cancelled.run, BASE, "app.sal"), undefined);
  assert.equal(cancelled.calls.length, 1);
});

test("only the old syntax refusal downgrades an exploration; other failures and contradicting reports are reported once", async () => {
  const valid = JSON.stringify(linkedReport(false));
  for (const [label, reply, message] of [
    ["timeout", exited(null, "", OLD_EXPLORE, {killed: true, signal: "SIGTERM"})],
    ["signal", exited(null, "", OLD_EXPLORE, {signal: "SIGKILL"})],
    ["other status", exited(1, "", OLD_EXPLORE)],
    ["partial output", exited(2, '{"status":', OLD_EXPLORE)],
    ["first line only", exited(2, "", "salus: unknown, incomplete or repeated option '--debug-sources'\n")],
    ["another option", exited(2, "", "salus: unknown, incomplete or repeated option '--input'\nusage: salus check x\n")],
    ["unsupported protocol", exited(2, "", "salus: unsupported --debug-sources protocol (this salus supports 1)\nusage: salus check x\n")],
    ["missing input", exited(2, "", "salus: cannot read program input file\n"), /입력 파일을 읽을 수 없습니다/],
    ["source diagnostic", exited(1, "", "app.sal:2:8: [E_MODULE_NOT_FOUND] module lib.calc was not found\n")],
    ["large report", exited("ERR_CHILD_PROCESS_STDIO_MAXBUFFER", valid.slice(0, 40), ""), /너무 큽니다/],
    ["missing tool", {error: Object.assign(new Error("spawn salus ENOENT"), {code: "ENOENT"}), stdout: "", stderr: ""}],
    // 협상 질의의 false, 상태와 맞지 않는 종료 코드, 지문 없는 협상 응답은 형식 밖이다. 다시 묻지 않는다.
    ["negotiated false", exited(1, valid)],
    ["status mismatch", exited(0, JSON.stringify(linkedReport(true)))],
    ["no fingerprint", exited(1, JSON.stringify(linkedReport(true, {fingerprint: undefined})))],
    ["string debugger", exited(1, JSON.stringify(linkedReport("true")))],
    ["one source", exited(1, JSON.stringify(linkedReport(true, {linked: {debugger: true, sources: ["app.sal"]}})))],
    ["no failure file", exited(1, JSON.stringify(linkedReport(true, {failure: {code: "E_RUNTIME", line: 3, column: 9, schedulePath: "v1"}})))]]) {
    const run = scriptedExplorer([reply, exited(1, valid)]);
    await assert.rejects(exploreReport(run.run, BASE, "app.sal"), message || /스케줄 탐색을 완료하지 못했습니다/, label);
    assert.equal(run.calls.length, 1, label);
  }
  // 이전 질의가 true를 내면(형식 밖) 열지 않는다.
  const odd = scriptedExplorer([exited(2, "", OLD_EXPLORE), exited(1, JSON.stringify(linkedReport(true)))]);
  await assert.rejects(exploreReport(odd.run, BASE, "app.sal"), /스케줄 탐색을 완료하지 못했습니다/);
  assert.equal(odd.calls.length, 2);
});

// ----- 연결한 프로그램의 저장 기록 -----
const linkedRecord = {uri: "file:///w/app.sal", program: path.join(folder, "src", "app ${env:HOME}.sal"),
  input: path.join(folder, "빈 입력.txt"), pathToken: "v1.0/2.0/3.0/3.1/2.1/2.2/2.2/2", fingerprint: record.fingerprint,
  panic: true, line: 3, result: undefined};

test("linked panic records name the failing module, keep literal ${...} and hex names, and separate same-line panics", async t => {
  const left = {...linkedRecord, file: path.join(folder, "src/lib/left.sal")};
  const right = {...linkedRecord, file: path.join(folder, "src/lib/right.sal")};
  const config = makeProfile(left, folder);
  assert.equal(config.name, "Salus 재현 · app %24{env:HOME}.sal · 패닉 left.sal 3행");
  assert.equal(config.program, "file:./src/app%20%24%7Benv%3AHOME%7D.sal");
  assert.deepEqual([config.stopOnPanic, config.stopOnEntry, config.scheduleInput], [true, undefined, "빈 입력.txt"]);
  // 실행 인수에는 모듈 파일이 들어가지 않는다. 디버거는 패닉한 실제 파일을 CLI에서 받는다.
  assert.equal(JSON.stringify(config).includes("left.sal\""), false);
  const hex = Buffer.concat([Buffer.from(path.join(folder, "src/lib/") + "${x} "), Buffer.from([0xff]), Buffer.from(".sal")]).toString("hex");
  assert.match(makeProfile({...linkedRecord, file: hex, fileEncoding: "hex"}).name, /· 패닉 %24\{x\} \\xff\.sal 3행$/);
  const directory = await fs.mkdtemp(path.join(os.tmpdir(), "salus-linked-saved-"));
  t.after(() => fs.rm(directory, {recursive: true, force: true}));
  const normal = {...linkedRecord, panic: false, line: undefined, result: 1, pathToken: "v1"};
  for (const item of [left, right, normal, {...left}, {...linkedRecord, file: hex, fileEncoding: "hex"}]) await saveRecord(directory, item);
  // 같은 행·경로·지문이라도 다른 모듈의 패닉은 다른 항목이다. 같은 기록을 다시 저장해도 하나다.
  const entries = await profiles(directory, uri => uri === linkedRecord.uri, folder);
  assert.equal(entries.length, 4);
  assert.deepEqual(entries.map(e => e.config.name.replace(/ · [0-9a-f]{12}$/, "")).sort(), [
    "Salus 재현 · app %24{env:HOME}.sal · 반환 1", "Salus 재현 · app %24{env:HOME}.sal · 패닉 %24{x} \\xff.sal 3행",
    "Salus 재현 · app %24{env:HOME}.sal · 패닉 left.sal 3행", "Salus 재현 · app %24{env:HOME}.sal · 패닉 right.sal 3행"]);
  // 저장 파일에는 경로·식별값만 있고 입력 원문이나 소스 원문은 없다.
  for (const name of await fs.readdir(directory)) {
    const saved = JSON.parse(await fs.readFile(path.join(directory, name), "utf8"));
    assert.deepEqual(Object.keys(saved).filter(k => !["uri", "program", "input", "pathToken", "fingerprint", "panic", "line",
      "result", "file", "fileEncoding"].includes(k)), []);
  }
  // 형식 밖의 파일 표기는 키가 맞아도 목록에 넣지 않는다. 일부는 정상 기록과 키가 같으므로 다른 디렉터리에 둔다.
  const odd = path.join(directory, "odd");
  await fs.mkdir(odd);
  for (const bad of [{...left, fileEncoding: "base64"}, {...left, file: ""}, {...normal, file: left.file}, {...normal, fileEncoding: "hex"},
    {...left, file: "zz", fileEncoding: "hex"}]) {
    const key = createHash("sha256").update(JSON.stringify([bad.uri, bad.input ?? null, bad.pathToken, bad.fingerprint, bad.panic,
      bad.panic ? bad.line : bad.result, ...(bad.file !== undefined ? [bad.file, bad.fileEncoding ?? null] : [])])).digest("hex");
    await fs.writeFile(path.join(odd, key + ".json"), JSON.stringify(bad));
  }
  assert.equal((await fs.readdir(odd)).length, 5);
  assert.equal((await profiles(odd, () => true, folder)).length, 0);
});

// 부모 판(7b3ba53)의 실제 replay-profiles.cjs와 저장 디렉터리를 공유한다. 이전 판이 저장한 단일 소스 기록은 이름·구성·키가
// 그대로이고 삭제할 수 있다. 새 연결 패닉 기록은 이전 판이 키를 맞추지 못해 목록에 넣지 않는다.
const PARENT = "7b3ba53fa1d07c4e9b0ba4a1e40b096554dc4eef";
test("records saved by the previous extension keep their keys, names and launch configurations", async t => {
  const old = spawnSync("git", ["-C", path.resolve(__dirname, "../../.."), "show", PARENT + ":editors/vscode/src/replay-profiles.cjs"]);
  if (old.status !== 0) return t.skip("the parent extension needs the repository history");
  const directory = await fs.mkdtemp(path.join(os.tmpdir(), "salus-saved-compat-"));
  t.after(() => fs.rm(directory, {recursive: true, force: true}));
  const legacyFile = path.join(directory, "old-replay-profiles.cjs");
  await fs.writeFile(legacyFile, old.stdout);
  const previous = require(legacyFile);
  const store = path.join(directory, "schedules-v1");
  const single = {...record, panic: true, line: 9, result: undefined};
  for (const item of [record, single]) await previous.saveRecord(store, item);
  const before = await previous.profiles(store, () => true, folder);
  const after = await profiles(store, () => true, folder);
  assert.deepEqual(after, before);
  assert.equal(after.length, 2);
  await saveRecord(store, {...linkedRecord, uri: record.uri, file: "/w/lib/left.sal"});
  assert.equal((await previous.profiles(store, () => true, folder)).length, 2);
  assert.equal((await profiles(store, () => true, folder)).length, 3);
  await removeRecord(store, after.find(e => e.config.stopOnPanic).key);
  assert.equal((await previous.profiles(store, () => true, folder)).length, 1);
});

// 두 번째 단계(--fingerprint만)의 거부도 0.9 이전 CLI의 실제 모양일 때만 지문 없이 다시 묻는다. 저장 요청은 그때만
// 갱신을 안내한다. 부분 출력·다른 오류·신호·시간 초과·문구를 중간에 담은 출력은 세 번째 실행 없이 알린다.
test("the fingerprint fallback also requires the exact pre-fingerprint refusal", async () => {
  const plainReport = exited(0, JSON.stringify({status: "complete", runs: 1, outcomes: [{result: 0, runs: 1, schedulePath: "v1"}]}));
  for (const saving of [false, true]) {
    const genuine = scriptedExplorer([exited(2, "", OLD_EXPLORE), exited(2, "", PRE_FINGERPRINT), plainReport]);
    if (saving) await assert.rejects(exploreReport(genuine.run, BASE, "s.sal", true), /0\.9\.0 이상/);
    else assert.equal((await exploreReport(genuine.run, BASE, "s.sal")).level, "plain");
    assert.equal(genuine.calls.length, saving ? 2 : 3);
  }
  for (const [label, reply] of [
    ["partial output", exited(2, '{"status":"panic"', PRE_FINGERPRINT)],
    ["other error", exited(2, "", "salus: cannot read program input file\n")],
    ["other option", exited(2, "", "salus: unknown, incomplete or repeated option '--input'\nusage: salus check FILE\n")],
    ["contained text", exited(2, "", "app.sal:1:1: note option '--fingerprint'\n" + PRE_FINGERPRINT)],
    ["no usage", exited(2, "", "salus: unknown, incomplete or repeated option '--fingerprint'\n")],
    ["other status", exited(1, "", PRE_FINGERPRINT)],
    ["signal", exited(null, "", PRE_FINGERPRINT, {signal: "SIGKILL"})],
    ["timeout", exited(null, "", PRE_FINGERPRINT, {killed: true, signal: "SIGTERM"})]]) {
    for (const saving of [false, true]) {
      const run = scriptedExplorer([exited(2, "", OLD_EXPLORE), reply, plainReport]);
      await assert.rejects(exploreReport(run.run, BASE, "s.sal", saving), /스케줄 탐색|입력 파일/, label);
      assert.equal(run.calls.length, 2, label);
    }
  }
  // 첫 단계도 문구를 중간에 담거나 출력이 있으면 다시 묻지 않는다.
  for (const reply of [exited(2, "", "x\n" + OLD_EXPLORE), exited(2, "{", OLD_EXPLORE)]) {
    const run = scriptedExplorer([reply, exited(1, JSON.stringify(linkedReport(false)))]);
    await assert.rejects(exploreReport(run.run, BASE, "app.sal"));
    assert.equal(run.calls.length, 1);
  }
});

// 연결한 보고서의 실패 파일은 linked.sources의 한 항목과 같은 문자열·같은 표기여야 한다. 아니면 목록·디버그·저장 전에
// 형식 밖으로 알리고 다시 묻지 않는다. 단일 소스의 실패는 이전처럼 file이 없다.
test("a linked failure must name one of the reported sources with the same encoding", async () => {
  const hexSources = {debugger: true, sources: ["app.sal", "abff"], hexSources: [1]};
  const plainSources = {debugger: true, sources: ["app.sal", "abff"]};
  const at = (linked, file, fileEncoding) => linkedReport(true, {linked,
    failure: {code: "E_RUNTIME", line: 3, column: 9, file, ...(fileEncoding ? {fileEncoding} : {}), schedulePath: "v1"}});
  for (const [label, report, ok] of [
    ["listed module", linkedReport(true), true], ["entry", at(hexSources, "app.sal"), true],
    ["hex module", at(hexSources, "abff", "hex"), true], ["plain abff", at(plainSources, "abff"), true],
    ["unlisted file", linkedReport(true, {failure: {...linkedReport(true).failure, file: "lib/other.sal"}}), false],
    ["hex claimed for a plain entry", at(plainSources, "abff", "hex"), false],
    ["plain claimed for a hex entry", at(hexSources, "abff"), false],
    ["hex entry name spelled differently", at(hexSources, "ABFF", "hex"), false]]) {
    for (const level of ["negotiated", "fingerprint"]) {
      const value = level === "negotiated" ? report : {...report, linked: {...report.linked, debugger: false}};
      const replies = level === "negotiated" ? [exited(1, JSON.stringify(value))]
        : [exited(2, "", OLD_EXPLORE), exited(1, JSON.stringify(value))];
      const run = scriptedExplorer([...replies, exited(1, JSON.stringify(value))]);
      if (ok) assert.equal((await exploreReport(run.run, BASE, "app.sal")).level, level, label);
      else await assert.rejects(exploreReport(run.run, BASE, "app.sal"), /스케줄 탐색을 완료하지 못했습니다/, label);
      assert.equal(run.calls.length, replies.length, label);
    }
  }
  // 단일 소스의 실패에 file을 붙이거나, 연결한 실패에서 file을 빼면 형식 밖이다.
  const { linked: _, ...single } = linkedReport(true);
  for (const report of [single, {...linkedReport(true), failure: {code: "E_RUNTIME", line: 3, column: 9, schedulePath: "v1"}}]) {
    const run = scriptedExplorer([exited(1, JSON.stringify(report))]);
    await assert.rejects(exploreReport(run.run, BASE, "app.sal"));
  }
});
