const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs/promises");
const os = require("node:os");
const path = require("node:path");
const { createHash } = require("node:crypto");
const { spawn: spawnChild, spawnSync } = require("node:child_process");
const { makeProfile, saveRecord, removeRecord, profiles, reportFileName, validReportPath, recordingMode, summaryMode, resultLabel,
  readRecordingInfo, INFO_MAX_BYTES, SUMMARY_MAX_BYTES, KILL_GRACE_MS, exploreReport } = require("../src/replay-profiles.cjs");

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
  assert.match(config.name, /return \(\)$/);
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

test("checked entry results keep distinct saved names and reject contradictory metadata", async t => {
  const directory = await fs.mkdtemp(path.join(os.tmpdir(), "salus-checked-entry-"));
  t.after(() => fs.rm(directory, {recursive: true, force: true}));
  const numeric = {...record, result: 1};
  const err = {...numeric, resultKind: "Result<void>"};
  const ok = {...err, result: 0};
  await Promise.all([numeric, err, ok, {...err, result: 5}].map(item => saveRecord(directory, item)));
  const saved = await profiles(directory, () => true, folder);
  assert.equal(saved.length, 3);
  assert.deepEqual(new Set(saved.map(item => item.config.name.match(/ - return (.*?) · /)[1])), new Set(["1", "Ok()", "Err"]));

  const report = {status: "complete", runs: 1, fingerprint: record.fingerprint, outcomes: []};
  const run = outcomes => exploreReport(async () => exited(0, JSON.stringify({...report, outcomes})), BASE, program);
  const witness = {runs: 1, schedulePath: "v1", resultKind: err.resultKind};
  assert.deepEqual((await run([{...witness, result: 0}, {...witness, result: 1}])).report.outcomes.map(resultLabel), ["Ok()", "Err"]);
  await assert.rejects(run([{...witness, result: 2}]));
  await assert.rejects(run([{...witness, result: 0, resultKind: "invalid"}]));

  const info = {version: 1, engine: "native", input: "empty", events: 0, mainResult: "err"};
  assert.equal(recordingMode(info), "debug");
  assert.equal(summaryMode({...info, mainResult: "ok"}), "debug");
  assert.equal(summaryMode({...info, mainResult: "invalid"}), undefined);
  assert.equal(recordingMode({...info, interrupted: true}), undefined);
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
    // 끝난 자리를 담지 않은 v1 중단 기록(이전 판 CLI가 썼다)은 본문을 바꿨든 아니든 다시 기록하라는 "interrupted"다(0.35.0까지는
    // "stopped"·"reloaded"). 순번 없는 v1 여러 판 기록은 "unnumbered"다.
    assert.equal(recordingMode({...v1, replayable: false, interrupted: true, reloads: []}, asked), "interrupted");
    assert.equal(recordingMode({...v1, replayable: false, interrupted: true, reloads: [{task: "1", revision: 1, line: 2, column: 3}]},
      asked), "interrupted");
    assert.equal(recordingMode({...v1, replayable: false, interrupted: false, reloads: [{task: "1", revision: 1, line: 2, column: 3}]},
      asked), "unnumbered");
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
    [{...negotiated, replayable: false}, true], [{...negotiated, version: 3}, true], [{...negotiated, sources: 1}, true],
    [{...v2, sources: 1025}], [{...negotiated, sources: 1025}, true], [{...v2, events: 1000001}], [{...v2, events: 1.5}]])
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
    assert.equal(recordingMode({...legacy, replayable: false, interrupted: true, reloads: []}, asked), "interrupted");
    assert.equal(recordingMode({...legacy, replayable: false, interrupted: false, reloads: [{task: "1", revision: 1, line: 2, column: 3}]}, asked), "unnumbered");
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
  // 끝난 자리를 담지 않은 v1 중단 기록도 이전 판 CLI가 쓴 중단 기록("interrupted")이다.
  assert.equal(recordingMode({...stopped, version: 1, sources: undefined, debugger: undefined}), "interrupted");
});

// 함수 본문을 바꾼 v2 디버그 세션(debug --record의 여러 판 기록)은 두 질의 모두 debugger:false이고, 교체 지점마다
// 정지 지점의 파일 번호(source)와 그 판이 바꾼 파일 번호(changed)를 담는다. 이 판은 그 모양을 v1과 같은 "reloaded"로
// 알아보고(중단 표지와 함께여도 같다), 교체 지점의 모양·범위·순서가 CLI 판독기가 받는 것과 조금이라도 다르면 형식 밖으로
// 남긴다.
test("a reloaded v2 debug session is recognised from either query and malformed revision points stay unreadable", () => {
  const point = {task: "1", revision: 1, source: 2, line: 5, column: 5, changed: [1, 2]};
  const early = {task: "0", revision: 1, source: 0, line: 0, column: 0, changed: [0]};
  const revised = {version: 2, engine: "mir", input: "empty", events: 0, sources: 3, debugger: false,
    replayable: false, interrupted: false, reloads: [point, {...point, revision: 2, changed: [0]}]};
  for (const asked of [false, true]) {
    assert.equal(recordingMode(revised, asked), "reloaded");
    // 끝난 자리("end")가 없는 여러 판 중단 기록은 이전 판 CLI가 썼다. 다시 기록하라고 알리는 "interrupted"다.
    assert.equal(recordingMode({...revised, interrupted: true}, asked), "interrupted");
    // CLI 판독기가 받는 경계값이다. 첫 go 전의 리로드 뒤 정지는 실행을 시작한 판(2) 이상의 프레임이다.
    for (const reloads of [[early, {...point, revision: 2}], [early, {...early, revision: 2}, {...point, revision: 3}],
      [{...point, task: "18446744073709551615", line: 2147483647, column: 2147483647}]])
      assert.equal(recordingMode({...revised, reloads}, asked), "reloaded", JSON.stringify([reloads, asked]));
    for (const bad of [{...point, source: 3}, {...point, source: undefined}, {...point, changed: []}, {...point, changed: [2, 1]},
      {...point, changed: [1, 1]}, {...point, changed: [3]}, {...point, changed: undefined}, {...point, task: 1},
      {...point, task: "01"}, {...point, revision: 0}, {...point, line: 0}, {...early, line: 1}, {...early, source: 1},
      {task: "1", revision: 1, line: 5, column: 5}, null,
      // CLI 판독기의 범위 밖: 첫 지점의 프레임 리비전은 판 1뿐이고, 행·열은 INT_MAX, 태스크는 UINT64_MAX 이하다.
      {...point, revision: 2}, {...early, revision: 2}, {...point, line: 2147483648}, {...point, column: 2147483648},
      {...point, task: "18446744073709551616"}])
      assert.equal(recordingMode({...revised, reloads: [bad]}, asked), undefined, JSON.stringify([bad, asked]));
    // 작성기가 만들 수 없는 순서: 정지 뒤의 첫 go 전 리로드, 교체 직전 판이 아닌 첫 go 전 리로드, 실행을 시작한 판보다
    // 오래된 프레임의 정지, 바로 앞 판보다 새 프레임의 정지.
    for (const reloads of [[point, {...early, revision: 2}], [early, {...early, revision: 1}], [early, point],
      [early, {...early, revision: 2}, {...point, revision: 2}], [point, {...point, revision: 3}]])
      assert.equal(recordingMode({...revised, reloads}, asked), undefined, JSON.stringify([reloads, asked]));
    for (const bad of [{...revised, debugger: true}, {...revised, engine: "ast"}, {...revised, engine: "native"},
      {...revised, interrupted: undefined}, {...revised, replayable: undefined}, {...revised, reloads: {}}])
      assert.equal(recordingMode(bad, asked), undefined, JSON.stringify([bad, asked]));
  }
  // CLI 판독기의 수 범위다. 파일 2–1,024개, 사건 1,000,000건 이하, 교체 지점은 40 MiB 기록에 들어가는 v2 교체 지점 수
  // (파일 1,024개면 24 + 64 × 1,025바이트씩 639개) 이하다.
  const wide = {...revised, sources: 1024, events: 1000000, reloads: [{...point, source: 1023, changed: [1, 1023]}]};
  const stop = {task: "1", revision: 1, source: 0, line: 1, column: 1, changed: [0]};
  for (const asked of [false, true]) {
    assert.equal(recordingMode(wide, asked), "reloaded");
    assert.equal(recordingMode({...wide, reloads: Array(639).fill(stop)}, asked), "reloaded");
    for (const bad of [{...wide, sources: 1025, reloads: [{...point, source: 1024, changed: [1024]}]},
      {...wide, sources: 1025}, {...wide, events: 1000001}, {...revised, events: 1000001},
      {...wide, reloads: Array(640).fill(stop)}])
      assert.equal(recordingMode(bad, asked), undefined, JSON.stringify([bad.sources, bad.events, bad.reloads.length, asked]));
  }
  // 교체 지점이 없는 중단 기록의 판별은 그대로다.
  assert.equal(recordingMode({...revised, interrupted: true, reloads: []}), "interrupted");
  assert.equal(recordingMode({...revised, reloads: []}), undefined);
});

// 요약 질의(--info --debug-sources 1 --summary)의 응답은 협상 질의와 같되 교체 지점 목록 대신 그 수(reloadCount)를 담는다.
// 판별은 상세 응답과 같고, 수의 범위(정수, v2는 40 MiB 기록에 들어가는 교체 지점 수 이하)만 본다. 목록이 붙으면 모순이다.
test("the bounded summary selects the same mode as the detailed negotiated response", () => {
  const complete = {version: 2, engine: "mir", input: "embedded", events: 1, sources: 4, debugger: true};
  const stopped = {...complete, debugger: false, replayable: false, interrupted: true, reloadCount: 0};
  const revised = {...stopped, interrupted: false, reloadCount: 3};
  const v1 = {version: 1, engine: "ast", input: "empty", events: 0};
  for (const [summary, mode] of [[complete, "debug"], [{...complete, engine: "native"}, "debug"], [stopped, "interrupted"],
    [revised, "reloaded"], [{...revised, interrupted: true}, "interrupted"], [v1, "debug"], [{...v1, engine: "native"}, "debug"],
    [{...v1, replayable: false, interrupted: false, reloadCount: 1}, "unnumbered"], [{...complete, futureField: 1}, "debug"],
    [{...complete, sources: 1024, events: 1000000}, "debug"],
    // 파일 1,024개 v2의 교체 지점은 40 MiB 안에 639개(24 + 64 × 1,025바이트씩)까지 들어간다.
    [{...revised, sources: 1024, reloadCount: 639}, "reloaded"], [{...revised, sources: 2, reloadCount: 194180}, "reloaded"]])
    assert.equal(summaryMode(summary), mode, JSON.stringify(summary));
  for (const bad of [undefined, null, "summary", {...complete, debugger: false}, {...complete, reloadCount: 0},
    {...complete, replayable: true}, {...stopped, reloadCount: undefined}, {...stopped, reloadCount: -1},
    {...stopped, reloadCount: "0"}, {...stopped, reloadCount: 1.5}, {...stopped, interrupted: false},
    {...stopped, reloads: []}, {...revised, reloads: [{task: "1", revision: 1, source: 0, line: 1, column: 1, changed: [0]}]},
    {...v1, reloads: []}, {...revised, engine: "ast"}, {...revised, debugger: true}, {...revised, interrupted: "false"},
    {...revised, sources: 1025}, {...complete, sources: 1025}, {...complete, events: 1000001}, {...revised, events: 1000001},
    {...revised, sources: 1024, reloadCount: 640}, {...revised, sources: 2, reloadCount: 194181},
    {...complete, engine: "native", reloadCount: 0}, {...complete, engine: "native", interrupted: false}])
    assert.equal(summaryMode(bad), undefined, JSON.stringify(bad));
  // 요약의 표준 출력 한도는 필드마다 가장 긴 표기로 쓴 CLI 출력 한 줄이다. 순번을 담은 여러 판 기록의 요약(끝에
  // "sourcesFrom", 엔진 "mir", 교체 지점 32 + 64 × (파일 수 + 1)바이트)이 더 길고, 끝난 자리를 담은 여러 판 중단 기록의
  // 요약(끝에 "end", 태스크·순번 UINT64_MAX, 프레임 리비전 = 교체 지점 수 + 1, 파일 번호 1,023, 행·열 INT_MAX)이 가장 길다.
  const longest = JSON.stringify({version: 2, engine: "native", input: "embedded", events: 1000000, sources: 1024,
    debugger: false, replayable: false, interrupted: false, reloadCount: 40 * 1024 * 1024 / 20}) + "\n";
  const sequenced = JSON.stringify({version: 2, engine: "mir", input: "embedded", events: 1000000, sources: 1024,
    debugger: false, replayable: false, interrupted: false, reloadCount: 187245, sourcesFrom: false}) + "\n";
  const ended = JSON.stringify({version: 2, engine: "mir", input: "embedded", events: 1000000, sources: 1024,
    debugger: false, replayable: false, interrupted: true, reloadCount: 187245, sourcesFrom: true,
    end: {kind: "input", task: "18446744073709551615", revision: 187246, source: 1023, line: 2147483647, column: 2147483647,
      sequence: "18446744073709551615"}}) + "\n";
  assert.equal(Buffer.byteLength(longest), 161);
  assert.equal(Buffer.byteLength(sequenced), 177);
  assert.equal(Buffer.byteLength(ended), 332);
  const bounded = { ...JSON.parse(ended), inputBoundaries: 65535 };
  assert.equal(summaryMode({ ...bounded, reloadCount: 639,
    end: { ...bounded.end, revision: 640 } }), "endedSources");
  const authenticated = { ...bounded, authenticatedSources: true };
  assert.equal(SUMMARY_MAX_BYTES, Buffer.byteLength(JSON.stringify(authenticated) + "\n"));
  assert.equal(SUMMARY_MAX_BYTES, 384);
  const whole = { version: 1, engine: "mir", input: "empty", events: 1, authenticatedSources: true };
  assert.equal(summaryMode(whole), "sources");
  assert.equal(summaryMode({ ...whole, authenticatedSources: false }), undefined);
  assert.equal(summaryMode({ ...whole, engine: "native" }), undefined);
  assert.equal(summaryMode({ ...authenticated, reloadCount: 639,
    end: { ...bounded.end, revision: 640 } }), "endedSources");
});

// 교체 지점마다 실행 순번("sequence", 10진 문자열)을 담고 끝에 replay --sources-from으로 재생할 수 있는지("sourcesFrom")를
// 더한 여러 판 기록의 응답이다. 끝까지 실행한 기록("sourcesFrom":true)은 세 질의 모두 판별 원문 저장소로 여는 "sources"이고,
// 중단 기록("sourcesFrom":false)은 다른 여러 판 기록과 같은 "reloaded"로 알려 열지 않는다. 여는 판단에 쓰는 값이 모순되면
// (중단 기록의 true, 교체 지점 없는 true, 불리언이 아닌 값, 재생할 수 있는 기록에 붙은 필드) 형식 밖이다. 요약은 161바이트를
// 넘을 수 있으므로 한도(177바이트) 안의 가장 긴 응답도 받는다.
test("a finished revision recording with stop sequences opens from its source store; an interrupted one stays closed", async () => {
  const point = {task: "1", revision: 1, source: 1, line: 5, column: 5, changed: [1], sequence: "3"};
  const detailed = {version: 2, engine: "mir", input: "external", events: 4, sources: 3, debugger: false,
    replayable: false, interrupted: false, reloads: [point, {...point, revision: 2, changed: [2], sequence: "9"}],
    sourcesFrom: true};
  for (const asked of [false, true]) {
    assert.equal(recordingMode(detailed, asked), "sources");
    // 끝난 자리가 없는 순번 있는 중단 기록(3363f6b·8efb95b의 CLI)은 다시 기록하라고 알린다.
    assert.equal(recordingMode({...detailed, interrupted: true, sourcesFrom: false}, asked), "interrupted");
    // 순번 없는 이전 판의 여러 판 기록은 이전과 같이 "reloaded"다.
    const { sourcesFrom: _, ...unsequenced } = detailed;
    assert.equal(recordingMode({...unsequenced, reloads: unsequenced.reloads.map(({sequence, ...p}) => p)}, asked), "reloaded");
    for (const bad of [{...detailed, interrupted: true}, {...detailed, sourcesFrom: "true"}, {...detailed, sourcesFrom: 1},
      {...detailed, reloads: [], interrupted: true}, {...detailed, reloads: []}])
      assert.equal(recordingMode(bad, asked), undefined, JSON.stringify(bad));
  }
  const complete = {version: 2, engine: "mir", input: "empty", events: 0, sources: 3, debugger: true};
  assert.equal(recordingMode(complete, true), "debug");
  assert.equal(recordingMode({...complete, sourcesFrom: true}, true), undefined);
  assert.equal(recordingMode({...complete, debugger: false, sourcesFrom: false}, false), undefined);
  const { reloads, ...rest } = detailed;
  assert.equal(summaryMode({...rest, reloadCount: reloads.length}), "sources");
  assert.equal(summaryMode({...rest, reloadCount: reloads.length, interrupted: true, sourcesFrom: false}), "interrupted");
  assert.equal(summaryMode({...rest, reloadCount: reloads.length, interrupted: true}), undefined);
  assert.equal(summaryMode({...rest, reloadCount: 0}), undefined);
  const widest = {version: 2, engine: "mir", input: "embedded", events: 1000000, sources: 1024, debugger: false,
    replayable: false, interrupted: false, reloadCount: 187245, sourcesFrom: false};
  const reply = JSON.stringify(widest) + "\n";
  assert.ok(Buffer.byteLength(reply) > 161 && Buffer.byteLength(reply) <= SUMMARY_MAX_BYTES);
  const run = fakeSpawn([{stdout: reply}]);
  assert.deepEqual(await readRecordingInfo(run.spawn, "salus", "r.salrec"), {info: widest, level: "summary", mode: undefined});
  const fits = {...widest, sources: 2};
  const fitted = fakeSpawn([{stdout: JSON.stringify(fits) + "\n"}]);
  assert.deepEqual(await readRecordingInfo(fitted.spawn, "salus", "r.salrec"), {info: fits, level: "summary", mode: "reloaded"});
});

// 정해진 응답을 내는 가짜 child_process.spawn이다. 응답은 {stdout, stderr, code, signal, chunk, hang, term, exit} 또는 시작
// 실패(Error)다. chunk가 있으면 표준 출력을 그 바이트 수의 조각으로 나눠 쓴다. hang이면 kill될 때까지 끝나지 않는다. term은
// SIGTERM을 받은 자식의 반응이다. 없으면 그 신호로 끝나고, "ignore"이면 무시해 SIGKILL로만 끝나며, 문자열 {stdout}이면 그
// 출력을 쓰고 종료 코드 0으로 끝난다. exit가 있으면 출력을 쓴 뒤 그 종료 코드로 'exit'를 알린다. hang과 함께 쓰면 자식은
// 끝났지만 후손이 물려받은 출력 파이프가 열려 있어 'close'가 오지 않는 경우다. signals는 자식마다 받은 신호(kill 호출)의
// 목록이다.
const { EventEmitter, once } = require("node:events");
const { PassThrough } = require("node:stream");
function fakeSpawn(replies) {
  const calls = [], options = [], signals = [];
  const spawn = (file, args, opts) => {
    calls.push(args);
    options.push(opts);
    const reply = replies.shift();
    const child = new EventEmitter();
    child.stdout = new PassThrough();
    child.stderr = new PassThrough();
    const received = [];
    signals.push(received);
    let closed = false;
    const close = (code, signal) => { if (!closed) { closed = true; child.emit("close", code, signal); } };
    child.kill = signal => {
      received.push(signal);
      if (signal === "SIGTERM" && reply.term === "ignore") return true;
      if (signal === "SIGTERM" && reply.term?.stdout !== undefined) {
        setImmediate(() => { child.stdout.end(reply.term.stdout); child.stderr.end(); close(0, null); });
        return true;
      }
      setImmediate(() => close(null, signal));
      return true;
    };
    setImmediate(async () => {
      if (reply instanceof Error) return child.emit("error", reply);
      const out = Buffer.from(reply.stdout ?? "");
      const size = reply.chunk ?? Math.max(out.length, 1);
      for (let i = 0; i < out.length; i += size) child.stdout.write(out.subarray(i, i + size));
      child.stderr.write(reply.stderr ?? "");
      if ("exit" in reply) child.emit("exit", reply.exit, null);
      if (reply.hang) return;
      const ended = [once(child.stdout, "end"), once(child.stderr, "end")];
      child.stdout.end();
      child.stderr.end();
      await Promise.all(ended);
      close("code" in reply ? reply.code : 0, reply.signal ?? null);
    });
    return child;
  };
  return {spawn, calls, options, signals};
}

// 실제 이전 CLI가 앞 단계의 질의를 거부하는 모양(종료 2, 빈 출력, 첫 줄과 사용법)만 다음 단계로 다시 묻는다.
const OLD_REFUSAL = "salus: invalid or repeated replay option\nusage: salus check [--library] FILE\n";
const REFUSED = {code: 2, stderr: OLD_REFUSAL};
const SUMMARY = ["replay", "r.salrec", "--info", "--debug-sources", "1", "--summary"];
const NEGOTIATED = ["replay", "r.salrec", "--info", "--debug-sources", "1"];
const LEGACY = ["replay", "r.salrec", "--info"];

test("only the actual old-CLI syntax refusal falls back to the next query; other failures are reported", async () => {
  const v2 = {version: 2, engine: "ast", input: "empty", events: 0, sources: 2};
  const ask = async replies => {
    const run = fakeSpawn(replies);
    return {result: await readRecordingInfo(run.spawn, "salus", "r.salrec", {}), calls: run.calls};
  };
  const summary = await ask([{stdout: JSON.stringify({...v2, debugger: true}) + "\n"}]);
  assert.deepEqual(summary, {result: {info: {...v2, debugger: true}, level: "summary", mode: "debug"}, calls: [SUMMARY]});
  // --summary를 모르는 직전 판 CLI는 협상 질의로, --debug-sources도 모르는 그 이전 CLI는 --info로 답한다.
  const parent = await ask([REFUSED, {stdout: JSON.stringify({...v2, debugger: true}) + "\n"}]);
  assert.deepEqual(parent, {result: {info: {...v2, debugger: true}, level: "negotiated", mode: "debug"}, calls: [SUMMARY, NEGOTIATED]});
  const older = await ask([REFUSED, REFUSED, {stdout: JSON.stringify({...v2, debugger: false})}]);
  assert.deepEqual(older, {result: {info: {...v2, debugger: false}, level: "legacy", mode: "run"}, calls: [SUMMARY, NEGOTIATED, LEGACY]});
  // 각 단계는 자기 debugger 값만 받는다.
  assert.equal((await ask([REFUSED, REFUSED, {stdout: JSON.stringify({...v2, debugger: true})}])).result.mode, undefined);
  assert.equal((await ask([REFUSED, {stdout: JSON.stringify({...v2, debugger: false})}])).result.mode, undefined);
  assert.equal((await ask([{stdout: JSON.stringify({...v2, debugger: false})}])).result.mode, undefined);
  // JSON이 아닌 응답은 다시 묻지 않고 열 수 없는 기록이다.
  for (const replies of [[{stdout: "not json"}], [REFUSED, {stdout: "not json"}], [REFUSED, REFUSED, {stdout: ""}]]) {
    const {result, calls} = await ask([...replies, {stdout: JSON.stringify({...v2, debugger: false})}]);
    assert.deepEqual([result.mode, calls.length], [undefined, replies.length], JSON.stringify(replies));
  }
  const failures = [
    ["authentication", {code: 2, stderr: "salus: recording authentication failed (wrong key or modified file)\n"}],
    ["key directory", {code: 2, stderr: "salus: a private recording key directory owned by this user is required\n"}],
    ["unreadable", {code: 2, stderr: "salus: cannot read a valid recording\n"}],
    ["schema", {code: 2, stderr: "salus: invalid or unsupported recording\n"}],
    ["unsupported protocol", {code: 2, stderr: "salus: unsupported --debug-sources protocol (this salus supports 1)\nusage: x\n"}],
    ["signal", {code: null, signal: "SIGKILL", stderr: OLD_REFUSAL}],
    ["other status", {code: 1, stderr: OLD_REFUSAL}],
    ["unexpected output", {code: 2, stdout: "{}", stderr: OLD_REFUSAL}],
    ["first line only", {code: 2, stderr: "salus: invalid or repeated replay option\n"}],
    ["missing tool", Object.assign(new Error("spawn salus ENOENT"), {code: "ENOENT"})]];
  // 어느 단계에서 실패해도 다시 묻지 않는다. 마지막 단계의 문법 거부도 그대로 알린다.
  for (const before of [[], [REFUSED], [REFUSED, REFUSED]]) {
    for (const [label, reply] of [...failures, ...(before.length === 2 ? [["refused again", REFUSED]] : [])]) {
      const run = fakeSpawn([...before, reply, {stdout: JSON.stringify({...v2, debugger: false})}]);
      await assert.rejects(readRecordingInfo(run.spawn, "salus", "r.salrec", {}), error => {
        if (reply instanceof Error) return error === reply;
        return error.code === reply.code && error.signal === (reply.signal ?? null) && error.stderr === reply.stderr;
      }, label);
      assert.equal(run.calls.length, before.length + 1, `${label} after ${before.length}`);
    }
  }
  // 시간 제한은 단계마다 자식에 SIGTERM을 보내며 다시 묻지 않는다.
  const slow = fakeSpawn([{hang: true, stderr: OLD_REFUSAL}, {stdout: JSON.stringify({...v2, debugger: true})}]);
  await assert.rejects(readRecordingInfo(slow.spawn, "salus", "r.salrec", {timeout: 20}),
    error => error.timedOut === true && error.killed === true && error.signal === "SIGTERM" && error.code === null);
  assert.equal(slow.calls.length, 1);
});

// 시간 제한이 지나거나 표준 출력이 한도를 넘으면 그 순간에 질의 실패로 확정한다. 그 뒤 자식이 SIGTERM을 받고 유효한 요약을
// 쓴 뒤 0으로 끝나도, 신호를 무시해도 결과는 같고 다시 묻지 않는다. 자식 정리는 결과와 따로 한다. SIGTERM에 끝난 자식에는
// 더 보내지 않고, 무시한 자식에는 KILL_GRACE_MS 뒤에 SIGKILL을 보낸다. 결과를 기다리지 않고 상태만 보므로 회귀해도 멈추지
// 않고 실패한다.
test("a time-out or an output overrun settles the query at once and the child is still terminated", async t => {
  t.mock.timers.enable({apis: ["setTimeout"]});
  const turns = async () => { for (let i = 0; i < 8; i++) await new Promise(setImmediate); };
  const valid = JSON.stringify({version: 2, engine: "mir", input: "empty", events: 0, sources: 2, debugger: true}) + "\n";
  const over = "x".repeat(SUMMARY_MAX_BYTES + 1);
  for (const [label, reply, timeout, code, signals] of [
    ["exits 0 with a valid summary after SIGTERM", {hang: true, term: {stdout: valid}}, 20, null, ["SIGTERM"]],
    ["ignores SIGTERM", {hang: true, term: "ignore"}, 20, null, ["SIGTERM", "SIGKILL"]],
    ["overruns the summary and ignores SIGTERM", {stdout: over, hang: true, term: "ignore"}, 0,
      "ERR_CHILD_PROCESS_STDIO_MAXBUFFER", ["SIGTERM", "SIGKILL"]],
    ["overruns the summary and exits 0 after SIGTERM", {stdout: over, hang: true, term: {stdout: valid}}, 0,
      "ERR_CHILD_PROCESS_STDIO_MAXBUFFER", ["SIGTERM"]]]) {
    const run = fakeSpawn([reply, {stdout: valid}]);
    let outcome = "pending";
    readRecordingInfo(run.spawn, "salus", "r.salrec", {timeout}).then(value => { outcome = value; }, error => { outcome = error; });
    await turns();
    if (timeout) {
      assert.equal(outcome, "pending", label);
      t.mock.timers.tick(timeout);
      await turns();
    }
    assert.ok(outcome instanceof Error, `${label}: ${JSON.stringify(outcome)}`);
    assert.deepEqual([outcome.code, outcome.timedOut, outcome.killed, outcome.signal],
      [code, code === null ? true : undefined, true, "SIGTERM"], label);
    assert.deepEqual([run.calls.length, run.signals[0]], [1, ["SIGTERM"]], label);
    t.mock.timers.tick(KILL_GRACE_MS - 1);
    await turns();
    assert.deepEqual(run.signals[0], ["SIGTERM"], label);
    t.mock.timers.tick(1);
    await turns();
    assert.deepEqual(run.signals[0], signals, label);
  }
});

// 실제 자식 프로세스에서도 같다. 자식은 SIGTERM 처리기를 둔 뒤 표준 오류에 ready를 쓰므로, 질의가 실패할 때 그 줄을 받았다면
// 신호는 처리기가 받았다. SIGTERM을 받고 유효한 요약을 쓴 뒤 0으로 끝나는 자식이 있어도 질의는 시간 초과이고, SIGTERM을
// 무시하는 자식이 있어도 질의는 시간 제한에서 끝나며 그 자식은 KILL_GRACE_MS 뒤 SIGKILL로 끝난다.
test("a real child that answers SIGTERM with a summary or ignores it cannot change or hold a timed-out query",
  {timeout: 30000}, async () => {
    const valid = JSON.stringify({version: 2, engine: "mir", input: "empty", events: 0, sources: 2, debugger: true}) + "\n";
    const ready = "process.stderr.write('ready\\n'); setInterval(() => {}, 1000);";
    for (const [label, script, status] of [
      ["answer", "process.stdout.on('error', () => {}); process.on('SIGTERM', () => process.stdout.write(" +
        JSON.stringify(valid) + ", () => process.exit(0))); " + ready, [0, null]],
      ["ignore", "process.on('SIGTERM', () => {}); " + ready, [null, "SIGKILL"]]]) {
      let child;
      const spawn = (file, args, options) => (child = spawnChild(process.execPath, ["-e", script], options));
      const error = await readRecordingInfo(spawn, "salus", "r.salrec", {timeout: 1000}).then(() => undefined, e => e);
      assert.ok(error, label);
      assert.deepEqual([error.code, error.timedOut, error.killed, error.signal, error.stderr],
        [null, true, true, "SIGTERM", "ready\n"], label);
      const settled = Date.now();
      const exit = child.exitCode !== null || child.signalCode !== null ? [child.exitCode, child.signalCode]
        : await once(child, "exit");
      assert.deepEqual(exit, status, label);
      if (label === "ignore") assert.ok(Date.now() - settled >= KILL_GRACE_MS - 100, label);
    }
  });

// 자식이 이미 끝났지만 후손이 출력 파이프를 물려받아 열어 둔 채 시간 제한이 지나면, 질의는 그 순간에 시간 초과로 끝나고 끝난
// 자식에는 어느 신호도 보내지 않는다(kill 호출 0회, KILL_GRACE_MS 뒤에도). 오류는 timedOut 참·code null로 시간 초과임을
// 알리고, 보낸 신호가 없으므로 killed 거짓·signal null이다. 유효한 요약을 쓰고 0으로 끝난 자식도 성공이 아니고, 이전 CLI의
// 거부(종료 코드 2와 그 첫 줄)를 쓰고 끝난 자식도 오류가 code null이므로 다음 질의로 다시 묻지 않는다.
test("a time-out after the child has exited with its pipes held open sends no signal and reports none", async t => {
  t.mock.timers.enable({apis: ["setTimeout"]});
  const turns = async () => { for (let i = 0; i < 8; i++) await new Promise(setImmediate); };
  const valid = JSON.stringify({version: 2, engine: "mir", input: "empty", events: 0, sources: 2, debugger: true}) + "\n";
  for (const [label, reply] of [
    ["exits 0 with a valid summary", {stdout: valid, exit: 0, hang: true}],
    ["exits 2 with the old-CLI refusal", {stderr: OLD_REFUSAL, exit: 2, hang: true}]]) {
    const run = fakeSpawn([reply, {stdout: valid}]);
    let outcome = "pending";
    readRecordingInfo(run.spawn, "salus", "r.salrec", {timeout: 20}).then(value => { outcome = value; }, error => { outcome = error; });
    await turns();
    assert.equal(outcome, "pending", label);
    t.mock.timers.tick(20);
    await turns();
    assert.ok(outcome instanceof Error, `${label}: ${JSON.stringify(outcome)}`);
    assert.match(outcome.message, /^Command timed out: /, label);
    assert.deepEqual([outcome.code, outcome.timedOut, outcome.killed, outcome.signal, outcome.stdout, outcome.stderr],
      [null, true, false, null, reply.stdout ?? "", reply.stderr ?? ""], label);
    assert.deepEqual([run.calls.length, run.signals[0]], [1, []], label);
    t.mock.timers.tick(KILL_GRACE_MS);
    await turns();
    assert.deepEqual(run.signals[0], [], label);
  }
});

// 실제 자식 프로세스에서도 같다. 자식은 표준 출력·오류를 물려받은 손자를 띄워 그 pid를 표준 오류에 쓰고 바로 끝난다. 손자가
// 파이프를 열어 두므로 'exit'만 오고 'close'는 오지 않는다. 질의는 시간 제한에서 끝나고 끝난 자식의 kill은 한 번도 부르지 않는다.
test("a real child that exits while a descendant holds its pipes is not signalled when the query times out",
  {timeout: 30000}, async () => {
    const script = "const g = require('node:child_process').spawn(process.execPath, ['-e', 'setTimeout(() => {}, 30000)'], " +
      "{stdio: ['ignore', 'inherit', 'inherit']}); process.stderr.write(g.pid + '\\n'); g.unref();";
    let child, kills = 0;
    const spawn = (file, args, options) => {
      child = spawnChild(process.execPath, ["-e", script], options);
      const kill = child.kill.bind(child);
      child.kill = signal => { kills += 1; return kill(signal); };
      return child;
    };
    const error = await readRecordingInfo(spawn, "salus", "r.salrec", {timeout: 2000}).then(() => undefined, e => e);
    const grandchild = Number(error?.stderr?.trim());
    try {
      assert.ok(error);
      // 자식은 시간 제한 전에 스스로 끝났다.
      assert.deepEqual([child.exitCode, child.signalCode], [0, null]);
      assert.deepEqual([error.code, error.timedOut, error.killed, error.signal, kills], [null, true, false, null, 0]);
      assert.ok(Number.isSafeInteger(grandchild) && grandchild > 0, error.stderr);
    } finally {
      if (grandchild > 0) try { process.kill(grandchild, "SIGKILL"); } catch { /* 이미 끝났다. */ }
    }
  });

// 요약의 표준 출력 한도는 SUMMARY_MAX_BYTES다. 넘으면 자식을 끝내고 다시 묻지 않는다. 표준 오류는 어느 단계에서나 앞
// SUMMARY_MAX_BYTES 바이트만 남기며, 더 긴 출력(이전 CLI가 거부하며 쓰는 사용법 전체)은 읽어서 버리므로 종료 코드를 그대로
// 본다. 호출자의 출력 한도(maxBuffer)는 쓰지 않는다.
test("the summary and standard error are bounded and the old-CLI refusal is still recognised", async () => {
  const exact = JSON.stringify({version: 2, engine: "native", input: "embedded", events: 1000000, sources: 1024,
    debugger: true}).padEnd(SUMMARY_MAX_BYTES - 1, " ") + "\n";
  const fits = fakeSpawn([{stdout: exact}]);
  assert.equal((await readRecordingInfo(fits.spawn, "salus", "r.salrec", {maxBuffer: 1})).mode, "debug");
  const asked = {cwd: "/w", env: {A: "1"}, timeout: 10000, windowsHide: true, maxBuffer: 8192};
  const over = fakeSpawn([{stdout: exact + " "}, {stdout: exact}]);
  await assert.rejects(readRecordingInfo(over.spawn, "salus", "r.salrec", asked),
    error => error.code === "ERR_CHILD_PROCESS_STDIO_MAXBUFFER" && error.killed === true);
  assert.deepEqual([over.calls.length, over.options[0]], [1, {cwd: "/w", env: {A: "1"}, windowsHide: true,
    stdio: ["ignore", "pipe", "pipe"]}]);
  const usage = OLD_REFUSAL + "x".repeat(1024 * 1024);
  const old = fakeSpawn([{code: 2, stderr: usage}, {code: 2, stderr: usage},
    {stdout: JSON.stringify({version: 1, engine: "ast", input: "empty", events: 0})}]);
  assert.equal((await readRecordingInfo(old.spawn, "salus", "r.salrec", asked)).level, "legacy");
  const noisy = fakeSpawn([{code: 2, stderr: "salus: invalid or unsupported recording\n" + "y".repeat(1024 * 1024)}]);
  await assert.rejects(readRecordingInfo(noisy.spawn, "salus", "r.salrec", asked), error => error.code === 2 &&
    error.stderr.length === SUMMARY_MAX_BYTES && error.stderr.startsWith("salus: invalid or unsupported recording\n"));
  assert.equal(INFO_MAX_BYTES, 256 + (40 * 1024 * 1024 / 20) * 92);
});

// 이전 CLI의 상세 응답은 모으지 않고 조각마다 해석한다. 조각을 어디서 나누든(1바이트, 문자열·이스케이프·다중 바이트 문자의
// 중간 포함) 같은 응답을 JSON.parse해 recordingMode에 준 판별과 같고, info는 reloads 대신 그 수 reloadCount를 담는다.
test("the detailed fallback is read incrementally with the same verdict as parsing the whole response", async () => {
  const point = {task: "1", revision: 1, source: 2, line: 5, column: 5, changed: [1, 2]};
  const revised = {version: 2, engine: "mir", input: "empty", events: 0, sources: 3, debugger: false,
    replayable: false, interrupted: false, reloads: [point, {...point, revision: 2, changed: [0]}]};
  const v1 = {version: 1, engine: "mir", input: "external", events: 2, replayable: false, interrupted: true,
    reloads: [{task: "1", revision: 1, line: 4, column: 5}, {task: "0", revision: 2, line: 0, column: 0}]};
  const texts = [
    JSON.stringify(revised), JSON.stringify(v1), JSON.stringify({...revised, interrupted: true, reloads: []}),
    JSON.stringify({version: 2, engine: "native", input: "embedded", events: 3, sources: 4, debugger: true}),
    JSON.stringify(revised, null, 2) + "\n\n", JSON.stringify({...revised, reloads: [{...point, source: 3}]}),
    JSON.stringify({...revised, sources: 1025}), JSON.stringify({...revised, events: 1000001}),
    // 파일 수가 목록 뒤에 와도, 모르는 필드의 문자열이 괄호·쉼표·따옴표·이스케이프·다중 바이트 문자를 담아도 같다.
    JSON.stringify({reloads: revised.reloads, ...revised, note: "a,]}[{\\\" 병동😀", nested: {reloads: [1]}}),
    JSON.stringify({reloads: [{...point, changed: [1, 2], note: "],[ \"x\" ,"}], ...revised}).replace("reloads", "\\u0072eloads"),
    JSON.stringify({...revised, reloads: {}}), JSON.stringify({...revised, reloads: [point, null]})];
  for (const text of texts) {
    const parsed = JSON.parse(text);
    const {reloads, ...rest} = parsed;
    const expected = {mode: recordingMode(parsed, true),
      info: Array.isArray(reloads) ? {...rest, reloadCount: reloads.length} : parsed};
    for (const chunk of [1, 2, 3, 7, 64, undefined]) {
      const run = fakeSpawn([REFUSED, {stdout: text, chunk}]);
      const {info, level, mode} = await readRecordingInfo(run.spawn, "salus", "r.salrec", {});
      assert.deepEqual({info, mode}, expected, `${chunk}: ${text}`);
      assert.equal(level, "negotiated");
    }
  }
  // JSON이 아니거나 모양을 벗어난 응답은 열 수 없는 기록이다. 길이·멤버 수 한도는 아래 시험이 따로 본다.
  const malformed = [
    "", "null", "[]", "\"v2\"", "{", "{}{}", "{} x", "{,}", "{\"version\":2,}", "{\"reloads\":[1,]}", "{\"reloads\":[,1]}",
    "{\"reloads\":[1}", "{\"reloads\":[] []}", "{\"reloads\":[],\"reloads\":[]}", "{\"reloads\":5,\"reloads\":[]}",
    "{\"reloads\":[],\"reloads\":5}", JSON.stringify(revised).slice(0, -1), JSON.stringify(revised) + "]"];
  for (const text of malformed) {
    for (const chunk of [1, 5, undefined]) {
      const run = fakeSpawn([REFUSED, {stdout: text, chunk}]);
      assert.equal((await readRecordingInfo(run.spawn, "salus", "r.salrec", {})).mode, undefined, `${chunk}: ${text.slice(0, 80)}`);
    }
  }
  // 교체 지점이 많은 v1 응답(이전 한도 8,192바이트의 천 배가 넘는다)도 64 KiB 조각으로 읽어 판별한다.
  const many = {version: 1, engine: "mir", input: "empty", events: 0, replayable: false, interrupted: false,
    reloads: Array.from({length: 200000}, (_, i) => ({task: "1", revision: i + 1, line: 4, column: 5}))};
  const text = JSON.stringify(many);
  assert.ok(text.length > 8192 * 1000);
  const big = fakeSpawn([REFUSED, REFUSED, {stdout: text, chunk: 65536}]);
  const read = await readRecordingInfo(big.spawn, "salus", "r.salrec", {});
  assert.deepEqual([read.level, read.mode, read.info.reloadCount, "reloads" in read.info], ["legacy", "unnumbered", 200000, false]);
});

// 상세 판독기의 길이 한도(UTF-16 코드 단위 16,384개)는 구분 기호 사이의 원문마다(멤버 하나, reloads의 원소 하나, reloads
// 멤버의 이름 부분과 닫은 ']' 뒤의 공백) 적용하고, 멤버 수 한도는 32개다. 각 사례는 그대로면 "reloaded"인 정상 v2 응답에서
// 그 단위 하나만 늘렸으므로 길이·수 검사만이 거부의 원인이다. 한도와 같으면 받고 하나 넘으면 받지 않으며, 응답을 한 번에
// 보내든 어떤 크기의 조각으로 나눠 보내든(한도 경계의 조각, 다중 바이트 문자를 가르는 조각 포함) 결과가 같다. 한도는 바이트가
// 아니라 디코딩한 문자열의 코드 단위로 센다. 한글("가", 1단위·3바이트)이나 서로게이트 쌍("😀", 2단위·4바이트)으로 채운 멤버·
// 원소는 UTF-8 바이트로는 한도를 넘어도 코드 단위가 16,384개이면 받고 16,385개이면 받지 않는다. 정상 교체 지점에 ASCII 24 KiB
// 문자열 필드를 더한 응답도 어느 조각에서나 거부한다.
test("the detailed fallback applies its code-unit length and member limits the same way at every chunk size", async () => {
  const UNITS = 16384;
  const point = {task: "1", revision: 1, source: 1, line: 5, column: 5, changed: [1]};
  const revised = {version: 2, engine: "mir", input: "empty", events: 0, sources: 2, debugger: false,
    replayable: false, interrupted: false, reloads: [point, {...point, revision: 2}]};
  const base = JSON.stringify(revised);
  assert.ok(base.endsWith("]}") && base.split("\"reloads\":[").length === 2);
  // ch로 채운 n 코드 단위의 문자열이다. ch가 두 단위("😀")이고 n이 홀수이면 끝에 "x" 하나를 더한다.
  const fill = (n, ch) => ch.repeat(Math.floor(n / ch.length)) + "x".repeat(n % ch.length);
  const units = {
    // 마지막 멤버 "note":"…"의 원문이 n 코드 단위다.
    member: (n, ch = "x") => JSON.stringify({...revised, note: fill(n - 9, ch)}),
    // 둘째 교체 지점의 원문이 n 코드 단위다(모르는 필드는 판별에 쓰지 않는다).
    element: (n, ch = "x") => JSON.stringify({...revised, reloads: [point,
      {...point, revision: 2, note: fill(n - JSON.stringify({...point, revision: 2, note: ""}).length, ch)}]}),
    // reloads 멤버의 이름 부분(앞 쉼표 뒤부터 '[' 앞까지, 공백과 "reloads":)이 n자다.
    head: n => base.replace("\"reloads\":[", " ".repeat(n - 10) + "\"reloads\":["),
    // 닫은 reloads 뒤의 공백이 n자다.
    tail: n => base.slice(0, -1) + " ".repeat(n) + "}"};
  // 다중 바이트 문자로 채운 멤버·원소의 경계다. 같은 코드 단위의 ASCII 응답(그 단위가 16,384바이트)과 코드 단위 수는 같고,
  // 늘어난 바이트만큼 그 단위의 UTF-8 바이트가 늘었다. 그래서 한도와 같아 받는 사례도 그 단위는 UTF-8로 한도를 넘는다.
  const wide = [["가", 49134, 48992], ["😀", 32758, 32688]].flatMap(([ch, ...bytes]) =>
    [units.member, units.element].flatMap((unit, k) => {
      const fits = unit(UNITS, ch);
      assert.equal(fits.length, unit(UNITS).length, ch);
      assert.equal(UNITS + Buffer.byteLength(fits) - Buffer.byteLength(unit(UNITS)), bytes[k], ch);
      return [[fits, "reloaded"], [unit(UNITS + 1, ch), undefined]];
    }));
  const cases = [[base, "reloaded"], [units.element(24 * 1024 + 300), undefined],
    ...Object.values(units).flatMap(unit => [[unit(UNITS), "reloaded"], [unit(UNITS + 1), undefined]]), ...wide,
    // reloads가 아닌 최상위 멤버는 32개까지다(위 응답에는 8개가 있다).
    ...[[32, "reloaded"], [33, undefined]].map(([n, mode]) =>
      [JSON.stringify({...revised, ...Object.fromEntries(Array.from({length: n - 8}, (_, i) => [`f${i}`, 0]))}), mode])];
  for (const [text, mode] of cases) {
    assert.equal(recordingMode(JSON.parse(text), true), "reloaded");
    for (const chunk of [undefined, 65536, UNITS + 1, UNITS, 4096, 1000, 7, 3]) {
      const run = fakeSpawn([REFUSED, {stdout: text, chunk}]);
      assert.equal((await readRecordingInfo(run.spawn, "salus", "r.salrec", {})).mode, mode,
        `${chunk}: ${text.length} units, ${Buffer.byteLength(text)} bytes`);
    }
  }
});

// 상세 응답(모든 판의 실제 CLI)에는 요약의 reloadCount가 없고, 요약 응답에는 상세의 reloads가 없다. 상세 경로는 reloadCount가
// 붙은 응답을, 요약 경로는 reloads가 붙은 응답을 형식 밖으로 둔다. 그래서 같은 응답은 두 필드가 다 없으면 두 경로에서 같은
// 판별이고, 다 있으면 두 경로 모두 열지 않는다. 정상 완주 v2 협상 응답에 "reloadCount":1을 넣은 응답도 두 경로 모두 열지
// 않으며, reloads와 함께 온 reloadCount가 목록의 수로 덮어써지지도 않는다.
test("the detailed and summary paths reject each other's reload field and agree on the rest", async () => {
  const complete = {version: 2, engine: "mir", input: "empty", events: 0, sources: 2, debugger: true};
  const point = {task: "1", revision: 1, source: 1, line: 5, column: 5, changed: [1]};
  const revised = {...complete, debugger: false, replayable: false, interrupted: false};
  const v1 = {version: 1, engine: "ast", input: "empty", events: 0};
  const ask = async (text, before, chunk) => {
    const run = fakeSpawn([...before, {stdout: text, chunk}]);
    const {info, mode} = await readRecordingInfo(run.spawn, "salus", "r.salrec", {});
    return {info, mode};
  };
  const detailed = text => ask(text, [REFUSED]), summary = text => ask(text, []);
  // 상세 경로에서 reloadCount가 붙은 응답(요약 경로에서 열리는 요약 모양 포함)은 목록이 있든 없든, 어느 조각에서나 열지 않는다.
  for (const info of [{...complete, reloadCount: 1}, {...complete, reloadCount: 0}, {...revised, reloadCount: 1},
    {...revised, interrupted: true, reloadCount: 0}, {...v1, reloadCount: 0},
    {...v1, replayable: false, interrupted: true, reloadCount: 0}]) {
    assert.equal(recordingMode(info, true), undefined, JSON.stringify(info));
    assert.equal(recordingMode(info, false), undefined, JSON.stringify(info));
    for (const before of [[REFUSED], [REFUSED, REFUSED]])
      for (const chunk of [undefined, 5])
        assert.deepEqual(await ask(JSON.stringify(info), before, chunk), {info: undefined, mode: undefined}, JSON.stringify(info));
  }
  // 두 필드가 다 있으면 순서와 수에 상관없이 두 경로 모두 열지 않는다. 요약 한도(161바이트)를 넘는 응답은 요약 경로에서
  // 질의 실패이며 역시 열지 않는다.
  for (const info of [{...revised, reloads: [point], reloadCount: 1}, {...revised, reloadCount: 7, reloads: [point]},
    {...revised, interrupted: true, reloads: [], reloadCount: 0}, {...complete, reloads: [], reloadCount: 0},
    {...v1, reloads: [], reloadCount: 0}])
    for (const path of [detailed, summary])
      assert.equal((await path(JSON.stringify(info)).catch(() => ({}))).mode, undefined, JSON.stringify(info));
  // 두 필드가 다 없으면 두 경로의 판별이 같다.
  for (const [info, mode] of [[complete, "debug"], [{...complete, futureField: 1}, "debug"], [v1, "debug"],
    [{...complete, debugger: false}, undefined], [{...complete, interrupted: true}, undefined], [revised, undefined]]) {
    const text = JSON.stringify(info);
    assert.deepEqual([(await detailed(text)).mode, (await summary(text)).mode], [mode, mode], text);
  }
});

test("an interrupted v2 recording keeps its mode through the summary and the old-CLI fallbacks", async () => {
  const stopped = {version: 2, engine: "mir", input: "empty", events: 0, sources: 2, debugger: false,
    replayable: false, interrupted: true};
  const summary = fakeSpawn([{stdout: JSON.stringify({...stopped, reloadCount: 0}) + "\n"}]);
  assert.deepEqual(await readRecordingInfo(summary.spawn, "salus", "r.salrec", {}),
    {info: {...stopped, reloadCount: 0}, level: "summary", mode: "interrupted"});
  for (const before of [[REFUSED], [REFUSED, REFUSED]]) {
    const old = fakeSpawn([...before, {stdout: JSON.stringify({...stopped, reloads: []})}]);
    assert.deepEqual(await readRecordingInfo(old.spawn, "salus", "r.salrec", {}),
      {info: {...stopped, reloadCount: 0}, level: before.length === 1 ? "negotiated" : "legacy", mode: "interrupted"});
  }
  // 요약 질의가 모순된 v2(중단·교체 필드는 있고 replayable이 없음)를 내면 열지 않으며 이전 질의로 다시 묻지 않는다.
  for (const extra of [{interrupted: true}, {reloadCount: 1}, {reloads: []}]) {
    const odd = fakeSpawn([{stdout: JSON.stringify({version: 2, engine: "mir", input: "external", sources: 4, events: 1,
      debugger: true, ...extra})}]);
    assert.equal((await readRecordingInfo(odd.spawn, "salus", "r.salrec", {})).mode, undefined, JSON.stringify(extra));
    assert.equal(odd.calls.length, 1);
  }
});

// 메뉴 when 절 중 이 테스트에 필요한 부분(==, >, &&, ||, 괄호, 단독 키)만 평가한다. 모르는 토큰은 실패로 드러낸다.
// 끝난 자리("end")를 담은 v2 중단 기록이다(0.35.0과 함께 나온 CLI부터). 교체 지점이 없으면 "ended", 순번을 담은 여러 판
// 기록이면 "sourcesFrom":true와 함께 "endedSources"이고, 세 질의 어디서든 같은 판별이다. 끝난 자리의 모양·범위가 CLI 판독기가
// 받는 것과 다르거나 다른 필드와 모순되면 형식 밖이다. 끝난 자리가 없는 중단 기록(이전 판 CLI)은 "interrupted"다.
test("an interrupted recording that records where it ended opens up to there; malformed ends stay unreadable", async () => {
  const end = {kind: "site", task: "1", revision: 1, source: 3, line: 4, column: 5, sequence: "10"};
  const stopped = {version: 2, engine: "mir", input: "external", events: 1, sources: 4, debugger: false,
    replayable: false, interrupted: true, reloads: [], end};
  const start = {kind: "start", task: "0", revision: 0, source: 0, line: 0, column: 0, sequence: "0"};
  const { reloads: _, ...brief } = stopped;
  for (const asked of [false, true]) {
    assert.equal(recordingMode(stopped, asked), "ended");
    for (const kind of ["site", "panic", "data", "input"])
      assert.equal(recordingMode({...stopped, end: {...end, kind}}, asked), "ended", kind);
    assert.equal(recordingMode({...stopped, input: "empty", events: 0, end: start}, asked), "ended");
    assert.equal(recordingMode({...stopped, end: {...end, task: "18446744073709551615", sequence: "18446744073709551615",
      line: 2147483647, column: 2147483647}}, asked), "ended");
    for (const bad of [{...end, kind: "stop"}, {...end, kind: undefined}, {...end, task: 1}, {...end, task: "01"},
      {...end, task: "18446744073709551616"}, {...end, task: "0"}, {...end, sequence: "0"}, {...end, sequence: 10},
      {...end, revision: 0}, {...end, revision: 2}, {...end, source: 4}, {...end, source: -1}, {...end, line: 0},
      {...end, column: 2147483648}, {...end, extra: 1}, (({ column: _c, ...rest }) => rest)(end), null, [], "end"])
      assert.equal(recordingMode({...stopped, end: bad}, asked), undefined, JSON.stringify([bad, asked]));
    // 첫 go 전의 끝은 나머지가 모두 0이고 사건·입력이 없다.
    for (const bad of [{...start, task: "1"}, {...start, line: 1}, {...start, revision: 1}, {...start, sequence: "1"}])
      assert.equal(recordingMode({...stopped, input: "empty", events: 0, end: bad}, asked), undefined, JSON.stringify(bad));
    assert.equal(recordingMode({...stopped, end: start}, asked), undefined);
    assert.equal(recordingMode({...stopped, input: "empty", end: start}, asked), undefined);
    // 끝난 자리는 중단 기록에만 붙고, 교체 지점이 없으면 sourcesFrom이 없다.
    for (const bad of [{...stopped, interrupted: false}, {...stopped, sourcesFrom: true}, {...stopped, sourcesFrom: false},
      {...stopped, debugger: true}, {...stopped, engine: "ast"}])
      assert.equal(recordingMode(bad, asked), undefined, JSON.stringify(bad));
    // 완주 기록(replayable 없음)에 붙은 끝난 자리는 모순이다.
    assert.equal(recordingMode({version: 2, engine: "mir", input: "empty", events: 0, sources: 4, debugger: asked, end},
      asked), undefined);
    // 끝난 자리가 없는 중단 기록은 이전 판 CLI가 썼다.
    const { end: _e, ...old } = stopped;
    assert.equal(recordingMode(old, asked), "interrupted");
  }
  // 여러 판 중단 기록: 순번을 담은 교체 지점과 sourcesFrom:true다. 끝난 정지의 프레임 리비전은 기록한 판 수 이하다.
  const point = {task: "1", revision: 1, source: 1, line: 5, column: 5, changed: [1], sequence: "3"};
  const revised = {version: 2, engine: "mir", input: "empty", events: 0, sources: 3, debugger: false, replayable: false,
    interrupted: true, reloads: [point], sourcesFrom: true, end: {...end, source: 1, line: 5, revision: 2, sequence: "9"}};
  for (const asked of [false, true]) {
    assert.equal(recordingMode(revised, asked), "endedSources");
    for (const bad of [{...revised, sourcesFrom: false}, {...revised, sourcesFrom: undefined},
      {...revised, end: {...revised.end, revision: 3}}, {...revised, reloads: [{...point, source: 3}]}])
      assert.equal(recordingMode(bad, asked), undefined, JSON.stringify(bad));
  }
  // 요약 질의와 상세 응답의 조각 판독도 같은 판별이다. 요약은 이전 한도(177바이트)를 넘을 수 있다.
  assert.equal(summaryMode({...brief, reloadCount: 0}), "ended");
  const { reloads: list, ...rest } = revised;
  assert.equal(summaryMode({...rest, reloadCount: list.length}), "endedSources");
  assert.equal(summaryMode({...rest, reloadCount: 0}), undefined);
  const reply = JSON.stringify({...brief, reloadCount: 0}) + "\n";
  assert.ok(Buffer.byteLength(reply) > 177 && Buffer.byteLength(reply) <= SUMMARY_MAX_BYTES);
  const summary = fakeSpawn([{stdout: reply}]);
  assert.deepEqual(await readRecordingInfo(summary.spawn, "salus", "r.salrec"),
    {info: {...brief, reloadCount: 0}, level: "summary", mode: "ended"});
  for (const chunk of [1, 7, 4096]) {
    const old = fakeSpawn([{code: 2, stderr: "salus: invalid or repeated replay option\nusage: salus check "},
      {stdout: JSON.stringify(revised) + "\n", chunk}]);
    const read = await readRecordingInfo(old.spawn, "salus", "r.salrec");
    assert.deepEqual([read.level, read.mode, read.info.end], ["negotiated", "endedSources", revised.end], String(chunk));
  }
});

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
  await assert.rejects(exploreReport(saving.run, BASE, "s.sal", true), /0\.9\.0 or newer/);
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
    ["missing input", exited(2, "", "salus: cannot read program input file\n"), /Cannot read input file/],
    ["source diagnostic", exited(1, "", "app.sal:2:8: [E_MODULE_NOT_FOUND] module lib.calc was not found\n")],
    ["large report", exited("ERR_CHILD_PROCESS_STDIO_MAXBUFFER", valid.slice(0, 40), ""), /too large/],
    ["missing tool", {error: Object.assign(new Error("spawn salus ENOENT"), {code: "ENOENT"}), stdout: "", stderr: ""}],
    // 협상 질의의 false, 상태와 맞지 않는 종료 코드, 지문 없는 협상 응답은 형식 밖이다. 다시 묻지 않는다.
    ["negotiated false", exited(1, valid)],
    ["status mismatch", exited(0, JSON.stringify(linkedReport(true)))],
    ["no fingerprint", exited(1, JSON.stringify(linkedReport(true, {fingerprint: undefined})))],
    ["string debugger", exited(1, JSON.stringify(linkedReport("true")))],
    ["one source", exited(1, JSON.stringify(linkedReport(true, {linked: {debugger: true, sources: ["app.sal"]}})))],
    ["no failure file", exited(1, JSON.stringify(linkedReport(true, {failure: {code: "E_RUNTIME", line: 3, column: 9, schedulePath: "v1"}})))]]) {
    const run = scriptedExplorer([reply, exited(1, valid)]);
    await assert.rejects(exploreReport(run.run, BASE, "app.sal"), message || /Schedule exploration did not finish/, label);
    assert.equal(run.calls.length, 1, label);
  }
  // 이전 질의가 true를 내면(형식 밖) 열지 않는다.
  const odd = scriptedExplorer([exited(2, "", OLD_EXPLORE), exited(1, JSON.stringify(linkedReport(true)))]);
  await assert.rejects(exploreReport(odd.run, BASE, "app.sal"), /Schedule exploration did not finish/);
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
  assert.equal(config.name, "Salus Replay - app %24{env:HOME}.sal - panic left.sal line 3");
  assert.equal(config.program, "file:./src/app%20%24%7Benv%3AHOME%7D.sal");
  assert.deepEqual([config.stopOnPanic, config.stopOnEntry, config.scheduleInput], [true, undefined, "빈 입력.txt"]);
  // 실행 인수에는 모듈 파일이 들어가지 않는다. 디버거는 패닉한 실제 파일을 CLI에서 받는다.
  assert.equal(JSON.stringify(config).includes("left.sal\""), false);
  const hex = Buffer.concat([Buffer.from(path.join(folder, "src/lib/") + "${x} "), Buffer.from([0xff]), Buffer.from(".sal")]).toString("hex");
  assert.match(makeProfile({...linkedRecord, file: hex, fileEncoding: "hex"}).name, / - panic %24\{x\} \\xff\.sal line 3$/);
  const directory = await fs.mkdtemp(path.join(os.tmpdir(), "salus-linked-saved-"));
  t.after(() => fs.rm(directory, {recursive: true, force: true}));
  const normal = {...linkedRecord, panic: false, line: undefined, result: 1, pathToken: "v1"};
  for (const item of [left, right, normal, {...left}, {...linkedRecord, file: hex, fileEncoding: "hex"}]) await saveRecord(directory, item);
  // 같은 행·경로·지문이라도 다른 모듈의 패닉은 다른 항목이다. 같은 기록을 다시 저장해도 하나다.
  const entries = await profiles(directory, uri => uri === linkedRecord.uri, folder);
  assert.equal(entries.length, 4);
  assert.deepEqual(entries.map(e => e.config.name.replace(/ · [0-9a-f]{12}$/, "")).sort(), [
    "Salus Replay - app %24{env:HOME}.sal - panic %24{x} \\xff.sal line 3",
    "Salus Replay - app %24{env:HOME}.sal - panic left.sal line 3",
    "Salus Replay - app %24{env:HOME}.sal - panic right.sal line 3",
    "Salus Replay - app %24{env:HOME}.sal - return 1"]);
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
  const prevLocale = process.env.SALUS_LOCALE;
  process.env.SALUS_LOCALE = "ko";
  try {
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
  } finally {
    if (prevLocale === undefined) delete process.env.SALUS_LOCALE;
    else process.env.SALUS_LOCALE = prevLocale;
  }
});

// 두 번째 단계(--fingerprint만)의 거부도 0.9 이전 CLI의 실제 모양일 때만 지문 없이 다시 묻는다. 저장 요청은 그때만
// 갱신을 안내한다. 부분 출력·다른 오류·신호·시간 초과·문구를 중간에 담은 출력은 세 번째 실행 없이 알린다.
test("the fingerprint fallback also requires the exact pre-fingerprint refusal", async () => {
  const plainReport = exited(0, JSON.stringify({status: "complete", runs: 1, outcomes: [{result: 0, runs: 1, schedulePath: "v1"}]}));
  for (const saving of [false, true]) {
    const genuine = scriptedExplorer([exited(2, "", OLD_EXPLORE), exited(2, "", PRE_FINGERPRINT), plainReport]);
    if (saving) await assert.rejects(exploreReport(genuine.run, BASE, "s.sal", true), /0\.9\.0 or newer/);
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
      await assert.rejects(exploreReport(run.run, BASE, "s.sal", saving), /Schedule exploration|Cannot read input file/, label);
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
      else await assert.rejects(exploreReport(run.run, BASE, "app.sal"), /Schedule exploration did not finish/, label);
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

// 0.36.0과 함께 나온 CLI부터 단일 소스(v1) 디버그 기록도 순번(sequence)·저장소(sourcesFrom)·끝난 자리(end)를 담는다. v1의
// 교체 지점에는 파일 번호(source)와 바꾼 파일(changed)이 없고 끝난 자리의 파일 번호는 0이다. 끝난 자리가 없는 이전 판의 v1
// 중단 기록은 "interrupted", 순번 없는 이전 판의 v1 여러 판 기록은 "unnumbered"다. 가장 긴 v1 요약도 요약 한도 안이다.
test("single-file recordings with stop sequences or an end open like linked ones and their malformed shapes stay unreadable", async () => {
  const point = {task: "1", revision: 1, line: 10, column: 9, sequence: "9"};
  const end = {kind: "site", task: "1", revision: 2, source: 0, line: 3, column: 5, sequence: "10"};
  const base = {version: 1, engine: "mir", input: "empty", events: 0, replayable: false};
  const revised = {...base, interrupted: false, reloads: [point], sourcesFrom: true};
  const stopped = {...base, interrupted: true, reloads: [point], sourcesFrom: true, end};
  const ended = {...base, interrupted: true, reloads: [], end: {...end, revision: 1}};
  for (const asked of [false, true]) {
    assert.equal(recordingMode(revised, asked), "sources");
    assert.equal(recordingMode(stopped, asked), "endedSources");
    assert.equal(recordingMode(ended, asked), "ended");
    assert.equal(recordingMode({...ended, end: {kind: "start", task: "0", revision: 0, source: 0, line: 0, column: 0,
      sequence: "0"}}, asked), "ended");
    assert.equal(recordingMode({...base, interrupted: true, reloads: []}, asked), "interrupted");
    assert.equal(recordingMode({...base, interrupted: true, reloads: [{...point, sequence: undefined}]}, asked), "interrupted");
    assert.equal(recordingMode({...base, interrupted: false, reloads: [{task: "1", revision: 1, line: 10, column: 9}]}, asked),
      "unnumbered");
    for (const bad of [
      {...revised, sourcesFrom: false}, {...revised, sourcesFrom: "true"}, {...revised, engine: "ast"},
      {...revised, reloads: [{...point, source: 0}]}, {...revised, reloads: [{...point, changed: [0]}]},
      {...revised, reloads: [{...point, sequence: 9}]}, {...revised, reloads: [{...point, revision: 2}]},
      {...revised, reloads: []}, {...revised, interrupted: "false"},
      {...stopped, sourcesFrom: undefined}, {...stopped, end: {...end, source: 1}}, {...stopped, end: {...end, revision: 3}},
      {...ended, sourcesFrom: true}, {...ended, interrupted: false}, {...ended, end: {...end, kind: "stop"}},
      {...base, interrupted: false, reloads: [point]}])
      assert.equal(recordingMode(bad, asked), undefined, JSON.stringify([bad, asked]));
  }
  // 요약도 같은 판별이다. 필드마다 가장 긴 v1 요약(교체 지점 92바이트로 채운 40 MiB 기록)도 한도 안이다.
  const brief = ({reloads, ...rest}) => ({...rest, reloadCount: reloads.length});
  assert.deepEqual([revised, stopped, ended].map(info => summaryMode(brief(info))), ["sources", "endedSources", "ended"]);
  const count = Math.floor(40 * 1024 * 1024 / 92);
  const longest = {version: 1, engine: "mir", input: "embedded", events: 1000000, replayable: false, interrupted: true,
    reloadCount: count, sourcesFrom: true, end: {kind: "input", task: "18446744073709551615", revision: count + 1, source: 0,
      line: 2147483647, column: 2147483647, sequence: "18446744073709551615"}};
  assert.equal(summaryMode(longest), "endedSources");
  assert.ok(Buffer.byteLength(JSON.stringify(longest) + "\n") < SUMMARY_MAX_BYTES);
  assert.equal(summaryMode({...longest, reloadCount: count + 1}), undefined);
  // 이전 CLI의 상세 응답을 조각마다 읽어도 같은 판별이다.
  for (const chunk of [1, 7, 4096]) {
    const old = fakeSpawn([{code: 2, stderr: "salus: invalid or repeated replay option\nusage: salus check "},
      {stdout: JSON.stringify(stopped) + "\n", chunk}]);
    assert.equal((await readRecordingInfo(old.spawn, "salus", "r.salrec")).mode, "endedSources", String(chunk));
  }
});
