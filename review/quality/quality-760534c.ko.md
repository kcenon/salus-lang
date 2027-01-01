# 처리계 품질 지표 (2027-01-01)

HEAD `760534c`, 커밋 전 변경 0건. 임계값 판정은 하지 않는다. 상태: 측정(출처 커밋이 HEAD), 낡음(출처가 HEAD보다 오래됐거나 대상이 바뀌었다), 측정 없음(출처가 없다).

| 지표 | 값 | 출처(파일·명령, 커밋, 날짜) | 상태 |
|---|---|---|---|
| 등록되지 않은 시험 파일 | 등록 누락 0, 제외 목록 2건(사유 있음), 낡은 항목 0 | `tests/verify/test_suite_registry.py의 검사`, 760534c, 2027-01-01 | 측정 |
| 묶음별 실패·오류(verify.py --full) | 측정 없음: verify.py --full --json의 결과가 없다(--verify-json 파일 또는 --run-verify로 준다) | - | 측정 없음 |
| 단계별 건너뜀(verify.py --full) | 측정 없음: verify.py --full --json의 결과가 없다(--verify-json 파일 또는 --run-verify로 준다) | - | 측정 없음 |
| 실행기 대조 불일치(verify.py의 g2 단계) | 측정 없음: verify.py --full --json의 결과가 없다(--verify-json 파일 또는 --run-verify로 준다) | - | 측정 없음 |
| 새니타이저 지적 | 측정 없음: verify.py --full --json의 결과가 없다(--verify-json 파일 또는 --run-verify로 준다) | - | 측정 없음 |
| 사유별 건너뜀(suite_runner로 돈 묶음) | 합계 0, 사유 0종:  | `review/quality/coverage-d41e7d1-with-cli.json`, d41e7d1, 2026-12-15, HEAD보다 커밋 153개 이전 | 낡음 |
| 실행기 대조 불일치(g2 묶음의 실패 시험) | 실패 시험 0 | `review/quality/coverage-8390517-default.json`, 8390517, 2026-12-29, HEAD보다 커밋 9개 이전 | 낡음 |
| 줄·분기 커버리지(기본 묶음) | 줄 75.4%(74695/99091), 분기 59.8%(47267/79029), 파일 126개(대상 밖 25개) | `review/quality/coverage-8390517-default.json`, 8390517, 2026-12-29, HEAD보다 커밋 9개 이전 | 낡음 |
| 줄·분기 커버리지(기본 + cli) | 줄 77.0%(33814/43896), 분기 68.8%(23986/34863), 파일 75개(대상 밖 31개) | `review/quality/coverage-d41e7d1-with-cli.json`, d41e7d1, 2026-12-15, HEAD보다 커밋 153개 이전 | 낡음 |
| 줄·분기 커버리지(이번 실행) | 줄 83.3%(85735/102929), 분기 67.0%(54970/82084), 파일 130개(대상 밖 27개) | `coverage-760534c-default.json`, 760534c, 2027-01-01 | 측정 |
| 변이 점수와 생존·미처리·동치(cli_pkg.cpp) | 점수 47.0%(406/864), 생존(미처리) 458, 동치 0, 시간 초과 7, 빌드 실패 0, 실행 오류 0, 미판정 0, 처음 판정 47.0% | `review/mutation/cli_pkg.json`, a77802f, 2026-12-19, 대상 소스가 바뀜, 출처 커밋이 HEAD의 조상이 아니다 | 낡음 |
| 변이 점수와 생존·미처리·동치(i32.cpp) | 점수 70.1%(96/137), 생존(미처리) 41, 동치 0, 시간 초과 0, 빌드 실패 0, 실행 오류 0, 미판정 0, 처음 판정 70.1% | `review/mutation/i32.json`, a77802f, 2026-12-19, 대상 소스가 바뀜, 출처 커밋이 HEAD의 조상이 아니다 | 낡음 |
| 변이 점수와 생존·미처리·동치(ownership.cpp) | 점수 80.5%(461/573), 생존(미처리) 112, 동치 8, 시간 초과 7, 빌드 실패 0, 실행 오류 0, 미판정 0, 처음 판정 79.3% | `review/mutation/ownership.json`, a77802f, 2026-12-19, 대상 소스가 바뀜, 출처 커밋이 HEAD의 조상이 아니다 | 낡음 |
| 변이 점수와 생존·미처리·동치(spatial.cpp) | 점수 50.0%(8/16), 생존(미처리) 8, 동치 0, 시간 초과 0, 빌드 실패 0, 실행 오류 0, 미판정 0, 처음 판정 50.0% | `review/mutation/spatial.json`, a77802f, 2026-12-19, 대상 소스가 바뀜, 출처 커밋이 HEAD의 조상이 아니다 | 낡음 |
| 변이 점수와 생존·미처리·동치(units.cpp) | 점수 90.8%(248/273), 생존(미처리) 25, 동치 5, 시간 초과 1, 빌드 실패 0, 실행 오류 0, 미판정 0, 처음 판정 89.2% | `review/mutation/units.json`, a77802f, 2026-12-19, 대상 소스가 바뀜, 출처 커밋이 HEAD의 조상이 아니다 | 낡음 |
| 미해결 이상 건수와 나이 | 미해결 0(열림 0, 수정 확인 대기 0; ), 가장 오래된 미해결 측정 없음, 환경 제한 0, 종결 12 | `docs/anomalies.md`, 760534c, 2027-01-01 | 측정 |
| 주장 상태 분포 | 설계만 0 · 시험함 59 · 증거 있음 19 (전체 78) | `spec/claims.md`, 760534c, 2027-01-01 | 측정 |
| 문서 예제의 통과·차단·유보 | 통과 239, 기대 진단 일치 17, 차단 13, 진단 불일치 0, 유보 7 (전체 276 = README·설계 문서의 코드 블록 47 + examples/의 예제 파일 177 + 안내서(docs/guide)의 예제 52) | `python3 -B tools/doccheck/check.py --compiler compiler/prototype/build/salus --json`, 760534c, 2027-01-01 | 측정 |
| 수용 시나리오 | 통과 240 · 실패 0 · 정의되지 않음 0 · 오류 0 · 미실행 0, 구절 64 중 근거 없음 2, 시나리오가 없는 통제 0 | `python3 -B tools/acceptance.py --json -`, 760534c, 2027-01-01 | 측정 |

## 줄·분기 커버리지(기본 묶음): 파일별

| 파일 | 줄 | 분기 |
|---|---|---|
| `cli/cli_evidence.cpp` | 68.9%(635/921) | 42.0%(337/802) |
| `cli/cli_file.hpp` | 86.4%(89/103) | 70.2%(66/94) |
| `cli/cli_impact.cpp` | 99.5%(205/206) | 76.7%(135/176) |
| `cli/cli_pkg.cpp` | 92.2%(2597/2816) | 70.1%(1296/1848) |
| `cli/cli_recording.cpp` | 83.6%(429/513) | 63.9%(225/352) |
| `cli/cli_report.cpp` | 90.7%(1363/1502) | 73.6%(674/916) |
| `cli/cli_sbom.cpp` | 89.8%(1549/1725) | 67.4%(843/1250) |
| `cli/cli_test.cpp` | 93.1%(1329/1427) | 79.4%(934/1176) |
| `cli/cli_trace.cpp` | 77.2%(621/804) | 63.4%(412/650) |
| `cli/git_history.cpp` | 91.6%(131/143) | 62.5%(85/136) |
| `cli/lsp_handlers.cpp` | 79.1%(1647/2082) | 50.6%(1022/2019) |
| `cli/lsp_index.cpp` | 37.9%(1029/2716) | 34.6%(709/2048) |
| `cli/lsp_internal.hpp` | 90.1%(265/294) | 61.7%(164/266) |
| `cli/lsp_protocol.cpp` | 87.7%(1064/1213) | 60.6%(710/1172) |
| `cli/main.cpp` | 86.0%(1668/1939) | 71.9%(1491/2074) |
| `cli/repl.cpp` | 63.1%(893/1416) | 29.3%(276/942) |
| `codegen/mir_llvm.cpp` | 89.5%(1469/1641) | 79.9%(936/1172) |
| `codegen/mir_llvm_coro.cpp` | 86.4%(1156/1338) | 72.3%(691/956) |
| `codegen/mir_llvm_expr.cpp` | 75.9%(1307/1721) | 66.8%(669/1002) |
| `codegen/mir_llvm_ffi.cpp` | 67.4%(1007/1493) | 59.5%(533/896) |
| `codegen/mir_llvm_internal.hpp` | 92.2%(59/64) | 88.0%(44/50) |
| `codegen/mir_llvm_layout.cpp` | 91.0%(1216/1336) | 77.0%(765/994) |
| `codegen/mir_llvm_support.cpp` | 97.5%(462/474) | 86.8%(165/190) |
| `codegen/mir_llvm_support.hpp` | 100.0%(1/1) | -(0/0) |
| `codegen/native_build.cpp` | 87.2%(1269/1456) | 62.6%(657/1049) |
| `frontend/duration.hpp` | 100.0%(34/34) | 86.4%(19/22) |
| `frontend/editor_text.hpp` | 100.0%(50/50) | 96.4%(27/28) |
| `frontend/float_bounds.hpp` | 100.0%(15/15) | 92.9%(26/28) |
| `frontend/format.cpp` | 100.0%(125/125) | 91.1%(195/214) |
| `frontend/i32.cpp` | 57.6%(242/420) | 51.9%(224/432) |
| `frontend/i32.hpp` | 100.0%(7/7) | 100.0%(4/4) |
| `frontend/integer_unit_convert.hpp` | 60.5%(49/81) | 37.5%(21/56) |
| `frontend/modules.cpp` | 78.2%(688/880) | 51.5%(412/800) |
| `frontend/navigation.cpp` | 74.1%(507/684) | 57.7%(383/664) |
| `frontend/parse.cpp` | 82.6%(1554/1881) | 66.0%(887/1344) |
| `frontend/parse_expr.cpp` | 90.8%(1750/1927) | 79.1%(1198/1514) |
| `frontend/parse_internal.hpp` | 90.0%(36/40) | 71.4%(10/14) |
| `frontend/parse_lexer.hpp` | 91.5%(432/472) | 82.2%(350/426) |
| `frontend/project.cpp` | 88.4%(451/510) | 68.2%(244/358) |
| `frontend/spatial.cpp` | 100.0%(56/56) | 95.0%(19/20) |
| `frontend/syntax.hpp` | 95.4%(293/307) | 83.7%(226/270) |
| `frontend/trace_links.hpp` | 100.0%(15/15) | 96.2%(25/26) |
| `frontend/units.cpp` | 95.8%(520/543) | 87.0%(348/400) |
| `frontend/units.hpp` | 100.0%(1/1) | -(0/0) |
| `mir/mir.hpp` | 88.7%(47/53) | 81.7%(49/60) |
| `mir/mir_breakpoints.cpp` | 30.6%(55/180) | 19.9%(35/176) |
| `mir/mir_debug.cpp` | 55.4%(611/1103) | 37.5%(362/966) |
| `mir/mir_lower.cpp` | 91.3%(1419/1555) | 72.4%(562/776) |
| `mir/mir_lower_expr.cpp` | 86.3%(1865/2162) | 78.9%(1346/1706) |
| `mir/mir_lower_internal.hpp` | 99.0%(293/296) | 92.1%(197/214) |
| `mir/mir_reload.cpp` | 74.8%(247/330) | 48.9%(134/274) |
| `mir/mir_reload.hpp` | 91.7%(11/12) | 30.0%(6/20) |
| `mir/mir_verify.cpp` | 81.1%(1317/1624) | 68.0%(1467/2158) |
| `mir/mir_verify.hpp` | 79.3%(172/217) | 66.0%(247/374) |
| `mir/mir_vm.cpp` | 83.0%(1779/2144) | 69.7%(1141/1636) |
| `mir/mir_vm_internal.hpp` | 90.4%(123/136) | 78.3%(47/60) |
| `mir/mir_vm_ops.cpp` | 79.8%(1509/1892) | 72.3%(727/1006) |
| `mir/recording.cpp` | 91.8%(345/376) | 58.0%(327/564) |
| `mir/recording.hpp` | 100.0%(22/22) | 70.0%(21/30) |
| `mir/recording_file.cpp` | 93.1%(501/538) | 65.6%(303/462) |
| `mir/reload_interface.cpp` | 72.3%(222/307) | 41.5%(166/400) |
| `mir/replay_fingerprint.cpp` | 100.0%(36/36) | 91.7%(22/24) |
| `mir/routine.hpp` | 93.8%(75/80) | 66.7%(20/30) |
| `mir/schedule_path.cpp` | 100.0%(96/96) | 98.0%(49/50) |
| `mir/schedule_path.hpp` | 100.0%(1/1) | -(0/0) |
| `mir/schedule_tape.cpp` | 74.6%(53/71) | 60.0%(18/30) |
| `mir/schedule_tape.hpp` | 66.7%(2/3) | 100.0%(2/2) |
| `mir/trace_hit.hpp` | 100.0%(63/63) | 100.0%(24/24) |
| `mir/trace_site.hpp` | 85.7%(6/7) | 100.0%(2/2) |
| `runtime/arc_storage.hpp` | 100.0%(3/3) | -(0/0) |
| `runtime/cpu_job_pool.cpp` | 23.2%(375/1615) | 15.7%(152/966) |
| `runtime/io_reactor.cpp` | 70.0%(205/293) | 48.1%(77/160) |
| `runtime/io_reactor.hpp` | 66.7%(2/3) | -(0/0) |
| `runtime/live_io.cpp` | 85.6%(1499/1752) | 63.7%(944/1483) |
| `runtime/live_io.hpp` | 100.0%(45/45) | 98.0%(100/102) |
| `runtime/native_arrays.cpp` | 88.8%(79/89) | 71.6%(53/74) |
| `runtime/native_cell.hpp` | 100.0%(12/12) | 50.0%(2/4) |
| `runtime/native_error.hpp` | 100.0%(10/10) | 75.0%(6/8) |
| `runtime/native_live_io.cpp` | 95.9%(47/49) | 85.0%(34/40) |
| `runtime/native_object.cpp` | 95.8%(69/72) | 50.0%(14/28) |
| `runtime/native_object.hpp` | 100.0%(11/11) | 100.0%(10/10) |
| `runtime/native_observe.cpp` | 100.0%(20/20) | 50.0%(2/4) |
| `runtime/native_owned.cpp` | 100.0%(96/96) | 81.0%(34/42) |
| `runtime/native_record.cpp` | 66.7%(124/186) | 33.0%(35/106) |
| `runtime/native_record.hpp` | 50.0%(2/4) | -(0/0) |
| `runtime/native_rt_pool.cpp` | 0.8%(3/389) | 0.0%(0/166) |
| `runtime/native_runtime.cpp` | 67.2%(160/238) | 51.3%(60/117) |
| `runtime/native_sync.cpp` | 87.6%(134/153) | 61.3%(38/62) |
| `runtime/native_tasks.cpp` | 68.0%(492/723) | 63.6%(194/305) |
| `runtime/native_text.cpp` | 88.3%(968/1096) | 68.0%(453/666) |
| `runtime/scalar_io.cpp` | 52.8%(371/702) | 52.5%(267/509) |
| `runtime/scheduler.cpp` | 95.8%(795/830) | 82.5%(452/548) |
| `runtime/scheduler.hpp` | 100.0%(5/5) | -(0/0) |
| `runtime/sync_storage.hpp` | 99.1%(115/116) | 54.7%(35/64) |
| `runtime/task_runtime.cpp` | 57.6%(378/656) | 37.5%(84/224) |
| `runtime/vector_retain.hpp` | 100.0%(19/19) | 58.3%(7/12) |
| `stdlib/salus/framing_shim.c` | 70.0%(283/404) | 47.2%(102/216) |
| `stdlib/salus/obs_audit_chain.c` | 73.2%(552/754) | 55.9%(358/640) |
| `stdlib/salus/obs_metrics_log.c` | 76.5%(179/234) | 55.6%(95/171) |
| `stdlib/salus/obs_redaction.c` | 12.3%(169/1376) | 8.4%(123/1468) |
| `stdlib/salus/obs_redaction_rules.c` | 9.1%(118/1300) | 4.6%(95/2060) |
| `stdlib/salus/pacs_charset_deid.c` | 75.3%(405/538) | 52.4%(378/721) |
| `stdlib/salus/pacs_dimse.c` | 68.0%(1320/1941) | 46.3%(625/1349) |
| `stdlib/salus/pacs_part10.c` | 78.1%(1411/1806) | 53.8%(729/1356) |
| `stdlib/salus/sqlite_shim.c` | 69.3%(545/786) | 47.5%(222/467) |
| `stdlib/salus/tls_http_http.c` | 16.2%(206/1273) | 14.0%(128/913) |
| `stdlib/salus/tls_http_tls.c` | 18.6%(223/1198) | 14.0%(126/902) |
| `typeck/analysis.hpp` | 96.2%(178/185) | 89.4%(143/160) |
| `typeck/engine.cpp` | 68.6%(1606/2341) | 51.9%(1005/1938) |
| `typeck/engine_checker.hpp` | 87.8%(1089/1241) | 73.1%(850/1162) |
| `typeck/engine_checker_builtins.cpp` | 90.1%(1920/2130) | 73.2%(903/1234) |
| `typeck/engine_checker_calls.cpp` | 84.1%(1550/1844) | 70.2%(1017/1448) |
| `typeck/engine_checker_concepts.cpp` | 80.6%(1007/1249) | 52.1%(581/1116) |
| `typeck/engine_checker_decls.cpp` | 66.6%(1770/2656) | 54.8%(1146/2090) |
| `typeck/engine_checker_expr.cpp` | 82.5%(1790/2170) | 67.5%(1339/1984) |
| `typeck/engine_checker_generics.cpp` | 73.1%(1325/1813) | 60.0%(819/1366) |
| `typeck/engine_checker_match.cpp` | 82.0%(1637/1997) | 71.0%(1624/2288) |
| `typeck/engine_checker_safety.cpp` | 76.3%(917/1202) | 69.6%(825/1186) |
| `typeck/engine_internal.hpp` | 77.4%(48/62) | 72.4%(42/58) |
| `typeck/engine_interpreter.cpp` | 80.1%(3623/4522) | 70.8%(2308/3262) |
| `typeck/engine_types.cpp` | 76.4%(1247/1632) | 64.6%(1127/1745) |
| `typeck/ownership.cpp` | 92.2%(1697/1841) | 81.4%(1349/1657) |
| `typeck/ownership.hpp` | 100.0%(3/3) | -(0/0) |
| `typeck/ownership_internal.hpp` | 100.0%(1/1) | -(0/0) |
| `typeck/ownership_liveness.cpp` | 96.1%(657/684) | 88.5%(407/460) |
| `typeck/pattern_coverage.hpp` | 100.0%(25/25) | 94.4%(17/18) |

## 줄·분기 커버리지(기본 + cli): 파일별

| 파일 | 줄 | 분기 |
|---|---|---|
| `analysis.hpp` | 96.6%(57/59) | 88.7%(55/62) |
| `arc_storage.hpp` | 100.0%(4/4) | -(0/0) |
| `cli_file.hpp` | 35.3%(30/85) | 43.8%(28/64) |
| `cli_impact.cpp` | 100.0%(203/203) | 92.5%(161/174) |
| `cli_lsp.cpp` | 0.0%(0/1370) | 0.0%(0/1320) |
| `cli_pkg.cpp` | 3.4%(45/1343) | 2.9%(25/854) |
| `cli_recording.cpp` | 99.6%(503/505) | 92.2%(321/348) |
| `cli_sbom.cpp` | 16.7%(138/826) | 13.3%(75/566) |
| `cli_test.cpp` | 81.1%(308/380) | 70.2%(236/336) |
| `cli_trace.cpp` | 100.0%(189/189) | 95.3%(143/150) |
| `duration.hpp` | 100.0%(34/34) | 86.4%(19/22) |
| `editor_text.hpp` | 100.0%(50/50) | 96.4%(27/28) |
| `engine.cpp` | 98.7%(366/371) | 92.1%(186/202) |
| `engine_checker.hpp` | 97.3%(1028/1056) | 87.1%(812/932) |
| `engine_checker_calls.cpp` | 91.9%(1774/1930) | 80.3%(1210/1506) |
| `engine_checker_decls.cpp` | 80.8%(3402/4212) | 68.5%(2407/3516) |
| `engine_checker_expr.cpp` | 90.2%(1789/1983) | 81.6%(1760/2158) |
| `engine_internal.hpp` | 80.6%(50/62) | 70.7%(41/58) |
| `engine_interpreter.cpp` | 81.1%(2181/2688) | 79.2%(1466/1852) |
| `engine_types.cpp` | 94.9%(637/671) | 87.0%(608/699) |
| `float_bounds.hpp` | 93.3%(14/15) | 89.3%(25/28) |
| `format.cpp` | 100.0%(123/123) | 97.1%(198/204) |
| `git_history.cpp` | 96.5%(138/143) | 72.8%(99/136) |
| `i32.cpp` | 41.9%(113/270) | 36.9%(101/274) |
| `i32.hpp` | 100.0%(7/7) | 100.0%(4/4) |
| `live_io.cpp` | 28.7%(306/1065) | 20.1%(200/993) |
| `live_io.hpp` | 100.0%(9/9) | 65.8%(25/38) |
| `main.cpp` | 59.9%(960/1603) | 65.0%(1088/1674) |
| `mir.hpp` | 93.8%(45/48) | 94.0%(47/50) |
| `mir_breakpoints.cpp` | 97.7%(171/175) | 79.8%(134/168) |
| `mir_debug.cpp` | 94.2%(1030/1093) | 80.6%(774/960) |
| `mir_llvm.cpp` | 83.5%(2578/3086) | 75.7%(1502/1984) |
| `mir_llvm_support.cpp` | 98.5%(319/324) | 92.9%(117/126) |
| `mir_llvm_support.hpp` | 100.0%(1/1) | -(0/0) |
| `mir_lower.cpp` | 95.8%(2434/2541) | 88.1%(1454/1650) |
| `mir_reload.cpp` | 97.8%(310/317) | 91.5%(238/260) |
| `mir_reload.hpp` | 91.7%(11/12) | 95.0%(19/20) |
| `mir_vm.cpp` | 88.3%(1820/2060) | 82.6%(1121/1357) |
| `modules.cpp` | 74.5%(505/678) | 56.5%(374/662) |
| `native_arrays.cpp` | 95.2%(60/63) | 76.0%(38/50) |
| `native_build.cpp` | 48.4%(427/883) | 30.6%(187/611) |
| `native_cell.hpp` | 100.0%(12/12) | 50.0%(2/4) |
| `native_object.cpp` | 97.8%(44/45) | 50.0%(1/2) |
| `native_object.hpp` | 100.0%(9/9) | 100.0%(12/12) |
| `native_text.cpp` | 29.3%(148/505) | 33.6%(88/262) |
| `navigation.cpp` | 100.0%(663/663) | 91.4%(592/648) |
| `ownership.cpp` | 90.4%(986/1091) | 82.9%(820/989) |
| `ownership.hpp` | 100.0%(1/1) | -(0/0) |
| `parse.cpp` | 85.6%(2905/3395) | 76.2%(1826/2396) |
| `parse_lexer.hpp` | 96.9%(403/416) | 91.2%(330/362) |
| `pattern_coverage.hpp` | 100.0%(25/25) | 94.4%(17/18) |
| `project.cpp` | 6.8%(30/444) | 1.6%(5/304) |
| `recording.cpp` | 94.4%(355/376) | 80.3%(453/564) |
| `recording.hpp` | 100.0%(22/22) | 90.0%(27/30) |
| `recording_file.cpp` | 95.0%(511/538) | 70.3%(325/462) |
| `reload_interface.cpp` | 97.5%(271/278) | 67.3%(214/318) |
| `repl.cpp` | 97.0%(1180/1217) | 84.9%(706/832) |
| `replay_fingerprint.cpp` | 100.0%(36/36) | 95.8%(23/24) |
| `routine.hpp` | 93.8%(75/80) | 66.7%(20/30) |
| `scalar_io.cpp` | 91.8%(312/340) | 73.6%(218/296) |
| `schedule_path.cpp` | 100.0%(96/96) | 98.0%(49/50) |
| `schedule_path.hpp` | 100.0%(1/1) | -(0/0) |
| `schedule_tape.cpp` | 85.9%(61/71) | 86.7%(26/30) |
| `schedule_tape.hpp` | 100.0%(3/3) | 100.0%(2/2) |
| `scheduler.cpp` | 75.7%(565/746) | 64.7%(322/498) |
| `scheduler.hpp` | 100.0%(3/3) | -(0/0) |
| `spatial.cpp` | 100.0%(56/56) | 95.0%(19/20) |
| `syntax.hpp` | 100.0%(92/92) | 90.3%(112/124) |
| `task_runtime.cpp` | 95.8%(206/215) | 83.3%(80/96) |
| `trace_hit.hpp` | 100.0%(63/63) | 100.0%(24/24) |
| `trace_links.hpp` | 100.0%(15/15) | 96.2%(25/26) |
| `trace_site.hpp` | 80.0%(4/5) | -(0/0) |
| `units.cpp` | 98.3%(475/483) | 93.8%(317/338) |
| `units.hpp` | 100.0%(1/1) | -(0/0) |
| `vector_retain.hpp` | 100.0%(16/16) | 100.0%(6/6) |

## 줄·분기 커버리지(이번 실행): 파일별

| 파일 | 줄 | 분기 |
|---|---|---|
| `cli/cli_dap.cpp` | 95.1%(290/305) | 65.1%(164/252) |
| `cli/cli_evidence.cpp` | 68.9%(635/921) | 42.0%(337/802) |
| `cli/cli_file.hpp` | 86.4%(89/103) | 70.2%(66/94) |
| `cli/cli_impact.cpp` | 99.5%(205/206) | 76.7%(135/176) |
| `cli/cli_pkg.cpp` | 92.2%(2597/2816) | 70.1%(1296/1848) |
| `cli/cli_recording.cpp` | 84.9%(450/530) | 65.6%(240/366) |
| `cli/cli_report.cpp` | 90.7%(1363/1502) | 73.6%(674/916) |
| `cli/cli_sbom.cpp` | 89.8%(1549/1725) | 67.4%(843/1250) |
| `cli/cli_test.cpp` | 93.1%(1329/1427) | 79.4%(934/1176) |
| `cli/cli_trace.cpp` | 77.2%(621/804) | 63.4%(412/650) |
| `cli/git_history.cpp` | 91.6%(131/143) | 62.5%(85/136) |
| `cli/lsp_handlers.cpp` | 82.9%(1726/2082) | 53.9%(1088/2019) |
| `cli/lsp_index.cpp` | 89.5%(2433/2718) | 62.3%(1275/2048) |
| `cli/lsp_internal.hpp` | 90.1%(265/294) | 61.7%(164/266) |
| `cli/lsp_protocol.cpp` | 87.7%(1064/1213) | 61.3%(718/1172) |
| `cli/main.cpp` | 86.3%(1701/1972) | 72.2%(1557/2158) |
| `cli/repl.cpp` | 82.5%(1181/1432) | 61.4%(583/950) |
| `codegen/mir_llvm.cpp` | 91.0%(1494/1641) | 82.3%(964/1172) |
| `codegen/mir_llvm_coro.cpp` | 87.7%(1195/1363) | 72.9%(725/994) |
| `codegen/mir_llvm_expr.cpp` | 76.1%(1314/1727) | 67.7%(680/1004) |
| `codegen/mir_llvm_ffi.cpp` | 68.6%(1043/1521) | 60.3%(544/902) |
| `codegen/mir_llvm_internal.hpp` | 92.2%(59/64) | 88.0%(44/50) |
| `codegen/mir_llvm_layout.cpp` | 91.6%(1228/1340) | 78.7%(787/1000) |
| `codegen/mir_llvm_support.cpp` | 97.5%(462/474) | 87.4%(166/190) |
| `codegen/mir_llvm_support.hpp` | 100.0%(1/1) | -(0/0) |
| `codegen/native_build.cpp` | 87.2%(1269/1456) | 64.1%(672/1049) |
| `frontend/duration.hpp` | 100.0%(34/34) | 86.4%(19/22) |
| `frontend/editor_text.hpp` | 100.0%(50/50) | 96.4%(27/28) |
| `frontend/float_bounds.hpp` | 100.0%(15/15) | 92.9%(26/28) |
| `frontend/format.cpp` | 100.0%(125/125) | 91.1%(195/214) |
| `frontend/i32.cpp` | 57.6%(242/420) | 51.9%(224/432) |
| `frontend/i32.hpp` | 100.0%(7/7) | 100.0%(4/4) |
| `frontend/integer_unit_convert.hpp` | 60.5%(49/81) | 37.5%(21/56) |
| `frontend/modules.cpp` | 86.3%(761/882) | 58.5%(468/800) |
| `frontend/navigation.cpp` | 83.2%(569/684) | 65.4%(434/664) |
| `frontend/parse.cpp` | 83.8%(1623/1936) | 67.2%(935/1392) |
| `frontend/parse_expr.cpp` | 91.0%(1754/1927) | 80.0%(1213/1516) |
| `frontend/parse_internal.hpp` | 90.0%(36/40) | 71.4%(10/14) |
| `frontend/parse_lexer.hpp` | 91.5%(432/472) | 82.4%(351/426) |
| `frontend/project.cpp` | 85.2%(476/559) | 66.4%(259/390) |
| `frontend/spatial.cpp` | 100.0%(56/56) | 95.0%(19/20) |
| `frontend/syntax.hpp` | 95.4%(293/307) | 83.7%(226/270) |
| `frontend/trace_links.hpp` | 100.0%(15/15) | 96.2%(25/26) |
| `frontend/units.cpp` | 95.8%(524/547) | 87.0%(348/400) |
| `frontend/units.hpp` | 100.0%(1/1) | -(0/0) |
| `mir/mir.hpp` | 90.6%(48/53) | 81.7%(49/60) |
| `mir/mir_breakpoints.cpp` | 100.0%(180/180) | 95.5%(168/176) |
| `mir/mir_debug.cpp` | 81.1%(1023/1262) | 64.8%(697/1076) |
| `mir/mir_lower.cpp` | 91.2%(1578/1730) | 72.5%(670/924) |
| `mir/mir_lower_expr.cpp` | 86.9%(1975/2272) | 79.0%(1391/1760) |
| `mir/mir_lower_internal.hpp` | 99.3%(295/297) | 92.1%(197/214) |
| `mir/mir_precision.cpp` | 93.0%(293/315) | 69.1%(130/188) |
| `mir/mir_precision.hpp` | 100.0%(29/29) | 75.0%(21/28) |
| `mir/mir_reload.cpp` | 76.1%(251/330) | 54.0%(148/274) |
| `mir/mir_reload.hpp` | 91.7%(11/12) | 75.0%(15/20) |
| `mir/mir_repl.cpp` | 87.8%(165/188) | 74.5%(70/94) |
| `mir/mir_verify.cpp` | 80.9%(1334/1648) | 68.2%(1493/2190) |
| `mir/mir_verify.hpp` | 81.2%(177/218) | 66.6%(253/380) |
| `mir/mir_vm.cpp` | 83.0%(1932/2329) | 69.9%(1274/1822) |
| `mir/mir_vm_internal.hpp` | 91.2%(134/147) | 80.9%(55/68) |
| `mir/mir_vm_ops.cpp` | 79.9%(1748/2188) | 72.1%(916/1270) |
| `mir/recording.cpp` | 91.8%(345/376) | 58.3%(329/564) |
| `mir/recording.hpp` | 100.0%(22/22) | 70.0%(21/30) |
| `mir/recording_file.cpp` | 94.0%(591/629) | 68.3%(359/526) |
| `mir/reload_interface.cpp` | 72.3%(222/307) | 42.3%(169/400) |
| `mir/replay_fingerprint.cpp` | 100.0%(36/36) | 91.7%(22/24) |
| `mir/routine.hpp` | 93.8%(75/80) | 66.7%(20/30) |
| `mir/schedule_path.cpp` | 100.0%(96/96) | 98.0%(49/50) |
| `mir/schedule_path.hpp` | 100.0%(1/1) | -(0/0) |
| `mir/schedule_tape.cpp` | 74.6%(53/71) | 60.0%(18/30) |
| `mir/schedule_tape.hpp` | 100.0%(3/3) | 100.0%(2/2) |
| `mir/trace_hit.hpp` | 100.0%(63/63) | 100.0%(24/24) |
| `mir/trace_site.hpp` | 85.7%(6/7) | 100.0%(2/2) |
| `runtime/arc_storage.hpp` | 100.0%(3/3) | -(0/0) |
| `runtime/cpu_job_pool.cpp` | 87.1%(1406/1615) | 64.8%(626/966) |
| `runtime/io_reactor.cpp` | 70.0%(205/293) | 48.1%(77/160) |
| `runtime/io_reactor.hpp` | 66.7%(2/3) | -(0/0) |
| `runtime/live_io.cpp` | 85.0%(1527/1796) | 63.3%(961/1517) |
| `runtime/live_io.hpp` | 100.0%(45/45) | 98.0%(100/102) |
| `runtime/native_arrays.cpp` | 88.8%(79/89) | 70.3%(52/74) |
| `runtime/native_cell.hpp` | 100.0%(12/12) | 50.0%(2/4) |
| `runtime/native_error.hpp` | 100.0%(10/10) | 75.0%(6/8) |
| `runtime/native_live_io.cpp` | 95.9%(47/49) | 85.0%(34/40) |
| `runtime/native_object.cpp` | 95.8%(69/72) | 50.0%(14/28) |
| `runtime/native_object.hpp` | 100.0%(11/11) | 100.0%(10/10) |
| `runtime/native_observe.cpp` | 100.0%(20/20) | 50.0%(2/4) |
| `runtime/native_owned.cpp` | 100.0%(96/96) | 81.0%(34/42) |
| `runtime/native_record.cpp` | 66.7%(124/186) | 33.0%(35/106) |
| `runtime/native_record.hpp` | 50.0%(2/4) | -(0/0) |
| `runtime/native_rt_pool.cpp` | 83.3%(324/389) | 72.3%(120/166) |
| `runtime/native_runtime.cpp` | 67.2%(160/238) | 50.4%(59/117) |
| `runtime/native_sync.cpp` | 87.6%(134/153) | 61.3%(38/62) |
| `runtime/native_tasks.cpp` | 68.0%(492/723) | 63.6%(194/305) |
| `runtime/native_text.cpp` | 89.0%(975/1096) | 68.5%(456/666) |
| `runtime/scalar_io.cpp` | 76.6%(542/708) | 61.0%(314/515) |
| `runtime/scheduler.cpp` | 95.8%(795/830) | 82.7%(453/548) |
| `runtime/scheduler.hpp` | 100.0%(5/5) | -(0/0) |
| `runtime/sync_storage.hpp` | 99.1%(115/116) | 54.7%(35/64) |
| `runtime/task_runtime.cpp` | 57.6%(378/656) | 37.5%(84/224) |
| `runtime/vector_retain.hpp` | 100.0%(19/19) | 58.3%(7/12) |
| `stdlib/salus/framing_shim.c` | 70.0%(283/404) | 47.2%(102/216) |
| `stdlib/salus/obs_audit_chain.c` | 76.0%(573/754) | 61.4%(393/640) |
| `stdlib/salus/obs_metrics_log.c` | 76.9%(180/234) | 57.9%(99/171) |
| `stdlib/salus/obs_redaction.c` | 89.1%(1226/1376) | 76.2%(1118/1468) |
| `stdlib/salus/obs_redaction_rules.c` | 96.0%(1248/1300) | 71.8%(1479/2060) |
| `stdlib/salus/pacs_charset_deid.c` | 66.8%(629/942) | 51.1%(515/1007) |
| `stdlib/salus/pacs_dimse.c` | 65.8%(1323/2010) | 44.4%(627/1413) |
| `stdlib/salus/pacs_part10.c` | 79.2%(1430/1806) | 54.5%(739/1356) |
| `stdlib/salus/sqlite_shim.c` | 69.3%(545/786) | 47.5%(222/467) |
| `stdlib/salus/tls_http_http.c` | 78.9%(1383/1752) | 66.5%(860/1294) |
| `stdlib/salus/tls_http_tls.c` | 80.4%(1132/1408) | 61.8%(628/1016) |
| `typeck/analysis.hpp` | 96.2%(178/185) | 89.4%(143/160) |
| `typeck/engine.cpp` | 71.8%(1850/2575) | 53.5%(1163/2172) |
| `typeck/engine_checker.hpp` | 87.9%(1092/1243) | 73.6%(855/1162) |
| `typeck/engine_checker_builtins.cpp` | 90.4%(1978/2188) | 73.3%(953/1300) |
| `typeck/engine_checker_calls.cpp` | 84.6%(1599/1890) | 71.3%(1059/1486) |
| `typeck/engine_checker_concepts.cpp` | 80.7%(1013/1256) | 51.6%(588/1140) |
| `typeck/engine_checker_decls.cpp` | 71.9%(1910/2658) | 57.8%(1210/2094) |
| `typeck/engine_checker_expr.cpp` | 82.7%(1812/2192) | 67.7%(1354/2000) |
| `typeck/engine_checker_generics.cpp` | 73.1%(1325/1813) | 60.3%(824/1366) |
| `typeck/engine_checker_match.cpp` | 82.0%(1643/2003) | 71.0%(1632/2300) |
| `typeck/engine_checker_safety.cpp` | 76.4%(919/1203) | 70.0%(830/1186) |
| `typeck/engine_internal.hpp` | 77.4%(48/62) | 72.4%(42/58) |
| `typeck/engine_interpreter.cpp` | 80.5%(3654/4541) | 71.1%(2336/3286) |
| `typeck/engine_types.cpp` | 76.7%(1252/1632) | 65.1%(1136/1745) |
| `typeck/ownership.cpp` | 92.1%(1785/1939) | 81.0%(1406/1735) |
| `typeck/ownership.hpp` | 100.0%(3/3) | -(0/0) |
| `typeck/ownership_internal.hpp` | 100.0%(1/1) | -(0/0) |
| `typeck/ownership_liveness.cpp` | 96.1%(657/684) | 88.7%(408/460) |
| `typeck/pattern_coverage.hpp` | 100.0%(25/25) | 94.4%(17/18) |

## 미해결 이상

| ID | 상태 | 심각도 | 접수일 | 나이(일) | 접수일의 근거 |
|---|---|---|---|---|---|

## 문서 예제의 모집단

| 모집단 | 전체 | 통과 | 기대 진단 일치 | 차단 | 유보 |
|---|---|---|---|---|---|
| README·설계 문서의 코드 블록 | 47 | 22 | 8 | 12 | 5 |
| examples/의 예제 파일 | 177 | 174 | 0 | 1 | 2 |
| 안내서(docs/guide)의 예제 | 52 | 43 | 9 | 0 | 0 |

## 수용 시나리오의 근거 없음 구절

| 통제 | 구절 | 사유 |
|---|---|---|
| HZ-P0-14 | 2. 실제 화면은 사용적합성 검토에서 확인한다 | 실제 제품 화면의 단위 표시·입력 사용적합성은 제품별 사용적합성 엔지니어링 검토(IEC 62366) 범위이며 처리계·라이브러리 자동 시험의 대상이 아니다 |
| HZ-P0-20 | 2. DICOM은 데이터세트를 해석할 수 없으면 거부하고, 해석 가능한 편차를 기록해 보존한 뒤 사용 시에는 엄격하게 검증한다 | DICOM Part 10 바이너리 데이터세트 파싱과 VR 불일치 보존은 외부 바이너리 픽스처와 네이티브 FFI 경계가 필요해 순수 Salus 수용 시나리오 범위 밖이며 tests/dicom/ 회귀 묶음에서 별도로 검증한다 |
