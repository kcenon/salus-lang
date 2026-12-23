# Model-Sim 폐기 및 제품 검증 처분 매트릭스 (#531)

> **언어**: [English](model-sim-retirement.md) | **한국어**

## 1. 개요 및 개수 대조

GitHub 이슈 `#531`의 일환으로 `CI_PROFILES["model-sim"]` 아래에 있던 모든 레거시 Python 참조 모델 테스트 스위트를 메서드 단위로 감사하고, 실제 제품 검증 공백은 네이티브/MIR/AST Salus 제품 테스트로 이관했으며, G3/G3b 퍼징 근거의 출처를 Python 무작위 루프에서 제품 C99/Salus libFuzzer 타깃(`tools/product_fuzz_evidence.py`)으로 재지정하고, 비제품 참조 모델 모듈(`tools/{med_core,med_hl7_fhir,net_audit_policy,med_dicom,p4_pacs}.py`)을 폐기했습니다. 이에 따라 `#101` Track M 재현성 스위트만 `CI_PROFILES["track-m-reference"]`에 유지됩니다.

이력상의 15개 `model-sim` 스위트 전체의 정확한 메서드 목록은 **총 55개 메서드**(`#530` 이전 원래 54개 메서드 + `#530` `9c8e6cb4`에서 추가된 `test_m5_and_evidence.py::test_retired_python_evidence_wrapper_is_removed` 1개)입니다:

- **5개 메서드 (2개 스위트)**: `#530`에서 이미 교체되어 `CI_PROFILES["safety-pr"]`로 이전됨:
  - `tests/prototype/test_sbom_sealed_integrity.py` (3개 메서드)
  - `tests/prototype/test_m5_and_evidence.py` (2개 메서드)
- **35개 메서드 (9개 스위트)**: 기존 제품 검증 범위를 확인하거나 누락된 제품 수준 단언을 이관한 뒤 폐기함:
  - `test_med_core.py` (6), `test_net_audit_plaintext.py` (3), `test_hl7_fhir_g3.py` (3), `test_g3_defensive_fuzz.py` (5), `test_p3_runtime_hardening.py` (4), `test_dicom_gateway.py` (3), `test_g3b_dicom_defensive_fuzz.py` (5; HU 오라클 퍼징 메서드 1건은 `tests/m1/test_hu_oracle.py`로 이전), `test_p3b_p4_e2e_hardening.py` (3), `test_p4_pacs.py` (3).
- **11개 메서드 (3개 스위트)**: `#101` Track M 재현성 계약에 따라 `CI_PROFILES["track-m-reference"]` 아래에만 엄격히 유지함:
  - `test_g3b_reconcile_and_hu.py` (6), `test_m4_gateway_differential.py` (3), `test_m2_a08_a40.py` (2).
- **4개 메서드 (운영 훈련 스위트 1개)**: `tools/net_audit_policy.py`와의 결합을 제거하고 `CI_PROFILES["safety-pr"]`로 승격(실제 `salus build --release`, `sbom`, `provenance`, `verify-binary` 구동):
  - `test_cvd_drill.py` (4).

처분 범례:
- `COVERED`: `salus`(AST, MIR, 네이티브 또는 CLI)를 실행하는 기존 제품 테스트가 이미 다루고 있음.
- `PORT`: 실제 검증 공백을 제품 테스트 / 선언적 `.sal` 픽스처 / 제품 퍼저로 이관했으며, `tools/mutate.py` 또는 기록된 단일 줄 결함 주입을 통해 회귀 실패를 입증함.
- `RETIRE`: `#516` 기능 동결에 따라 Salus 제품에 존재하지 않는 참조 모델 전용 시뮬레이션 기능.
- `KEEP_TRACK_M`: `#101` Track M 재현성을 위해 보존함(`track-m-reference` 또는 `safety-pr` 오라클 테스트); 제품 검증 범위를 주장하지 않음.
- `RECLASSIFY_OPS_DRILL`: `safety-pr`로 승격된 네이티브 컴파일러 운영 훈련.

---

## 2. 전체 55개 메서드 처분 매트릭스

| # | 레거시 스위트 | 테스트 메서드 | 처분 | 제품 검증 / 조치 | 회귀 증명 (`PORT` 행) |
|---|---|---|---|---|---|
| 1 | `test_med_core.py` | `MedCoreTests.test_med_units_clinical_input_and_display_policy` | `PORT` | `tests/prototype/test_units_display_entry.py`(`salus units`에서 대소문자·복합 금지 약어 `5 CC`, `10 Iu`, `1 qd`, `2 qod`, `10 U/mL`, `5 IU/L`, `20 cc/hr`, `Infinity`, `-Infinity` 추가) | `tools/mutate.py --file units.cpp --only units.cpp:425:20:eq-ne --suites units-display` -> `killed` (22건 하위 테스트 실패, 2.0초) |
| 2 | `test_med_core.py` | `MedCoreTests.test_med_phi_blocks_implicit_str_and_audits_reveal` | `COVERED` | `tests/prototype/test_phi_generic.py`, `tests/prototype/test_safety_class_and_phi_map.py` | 기존 제품 검증 범위 |
| 3 | `test_med_core.py` | `MedCoreTests.test_med_coding_version_and_loinc_check_digit` | `COVERED` | `tests/prototype/test_coding_parse.py`(3-엔진 LOINC/SNOMED 검증 및 정적 불일치) | 기존 제품 검증 범위 |
| 4 | `test_med_core.py` | `MedCoreTests.test_med_alert_grouping_escalation_and_heartbeat` | `RETIRE` | Salus 제품에 `med.alert` 런타임 없음 (`#516`) | 기능 폐기 |
| 5 | `test_med_core.py` | `MedCoreTests.test_med_ops_auth_rbac_expiry_and_audit` | `RETIRE` | Salus 제품에 `med.ops` RBAC 런타임 없음 (`#516`) | 기능 폐기 |
| 6 | `test_med_core.py` | `MedCoreTests.test_patient_matching_config_approval_and_rollback` | `RETIRE` | Salus 제품에 환자 매칭 승인 저장소 없음 (`#516`) | 기능 폐기 |
| 7 | `test_net_audit_plaintext.py` | `NetAuditPlaintextTests.test_tls_mtls_and_mandatory_timeout` | `PORT` | `tests/prototype/test_rt_tls_http_abi.py::test_tls12_profile_negative_timeout_mtls_missing_cert_and_tls10_rejection` | `stdlib/salus/tls_http_shim.c`에 부정 주입(`valid_timeout` 항상 true) -> `rc=1` (`FAILED (failures=2)`) |
| 8 | `test_net_audit_plaintext.py` | `NetAuditPlaintextTests.test_separated_audit_hash_chain_and_tamper_detection` | `PORT` | `tests/prototype/test_rt_observability_abi.py::test_separated_channels_phi_redaction_and_tamper_detection`(`PHI:`, `PatientName=`, `patient_name=`, SSN/RRN, `Bearer `, `\n`, `\r`, `\|`에 대한 `audit::append` 거부 추가) | `stdlib/salus/observability_shim.c`에 부정 주입(`salus_rt_audit_append`의 `count_sensitive_patterns` 가드 우회) -> `rc=1` (`SALUS_TEST_OK` 누락) |
| 9 | `test_net_audit_plaintext.py` | `NetAuditPlaintextTests.test_static_plaintext_and_phi_policy_checker` | `PORT` | `tests/ui/declarative/plaintext_comment_no_bypass.sal`, `tests/run/declarative/plaintext_class_b_annotated.sal`, `tests/prototype/test_cli_lint_and_safety_class.py`, `tests/prototype/test_compiler_audit_and_allow.py` | `tools/mutate.py --file engine.cpp --only engine.cpp:364:17:eq-ne --suites declarative-sal-runner` -> `killed` (3건 실패, 15.5초) |
| 10 | `test_hl7_fhir_g3.py` | `Hl7FhirG3Tests.test_mllp_hl7_parse_and_original_vs_enhanced_ack` | `PORT` | `tests/prototype/test_stdlib_medical_modules.py::test_framing_str_and_hl7_enhanced_ack_and_adversarial_three_engines`(3개 엔진에서 순수 Salus `framing::mllp_wrap_str`/`mllp_unwrap_str`, `hl7::build_ack` `CA`/`CE`/`CR`/`AR`/`AE`, `MSH-11="T"/"D"`) | `stdlib/salus/framing.sal`에 부정 주입(`mllp_wrap_str` `b == 11 \|\| b == 28` 가드 제거) -> `rc=1` (`FAILED (failures=3)`) |
| 11 | `test_hl7_fhir_g3.py` | `Hl7FhirG3Tests.test_fhir_modifier_extension_rejected_and_lost_response_recovered` | `COVERED` | `tests/prototype/test_stdlib_medical_modules.py`, `tests/m2/test_restart.py`, `tests/m2/test_network.py` | 기존 제품 검증 범위 |
| 12 | `test_hl7_fhir_g3.py` | `Hl7FhirG3Tests.test_med_hl7_fhir_hardening_edges` | `PORT` | `tests/prototype/test_stdlib_medical_modules.py`(`mllp_wrap_str`/`mllp_unwrap_str`의 `0x0B`/`0x1C` 우회 삽입, 3파트 `MSH-9` + `MSH-11="D"`, 중첩 리스트 `[[{modifierExtension}]]`), `tests/m2/test_restart.py`, `tests/m2/test_network.py` | 동일 `stdlib/salus/framing.sal` 및 `stdlib/salus/fhir.sal` 부정 실행(`rc=1`, 3개 엔진) |
| 13 | `test_g3_defensive_fuzz.py` | `G3DefensiveFuzzTests.test_mllp_unframe_and_stream_frames_fuzz_no_unhandled_crash` | `PORT` | `tests/prototype/test_g3_product_fuzz.py`(`tools/product_fuzz_evidence.py`의 `framing`, `sal_framing` libFuzzer/드라이버 타깃) + `tests/prototype/test_rt_framing_abi.py`의 NUL 바이트 검사 | `stdlib/salus/framing_shim.c`에 부정 주입(`is_valid_utf8_no_nul` `0x00` 검사 우회) -> `rc=1` (`SALUS_TEST_OK` 누락) |
| 14 | `test_g3_defensive_fuzz.py` | `G3DefensiveFuzzTests.test_hl7_parser_fuzz_and_malformed_headers_controlled_errors` | `PORT` | `tests/prototype/test_g3_product_fuzz.py`(`sal_hl7` 제품 퍼저) + `tests/prototype/test_stdlib_medical_modules.py`의 구조화된 적대적 HL7 사례 | `stdlib/salus/hl7.sal`에 부정 주입(`hl7::parse` 빈 `MSH-10` 가드 우회) -> `rc=1` (`FAILED (failures=3)`) |
| 15 | `test_g3_defensive_fuzz.py` | `G3DefensiveFuzzTests.test_fhir_nested_modifier_extension_always_rejected` | `PORT` | `tests/prototype/test_g3_product_fuzz.py`(`sal_fhir` 제품 퍼저) + `tests/prototype/test_stdlib_medical_modules.py`의 깊이 1..7 교대 배열/객체 `modifierExtension` 테스트 | `stdlib/salus/fhir.sal`에 부정 주입(`has_modifier_extension`이 `false` 반환) -> `rc=1` (`FAILED (failures=3)`) |
| 16 | `test_g3_defensive_fuzz.py` | `G3DefensiveFuzzTests.test_tls_soup_and_plaintext_phi_defensive_boundaries` | `PORT` | `tests/prototype/test_g3_product_fuzz.py`(`tls_http` 제품 퍼저) + `tests/prototype/test_rt_tls_http_abi.py`(TLS 1.2 최소, 음수 타임아웃, 클라이언트 인증서 누락, TLS 1.0 거부) + `test_cli_sbom_provenance.py` / `test_cvd_drill.py` | 동일 `stdlib/salus/tls_http_shim.c` 부정 실행(`rc=1`, `FAILED (failures=2)`) |
| 17 | `test_g3_defensive_fuzz.py` | `G3DefensiveFuzzTests.test_ops_boundary_rbac_expiry_phi_and_audit_tamper_resistance` | `PORT` / `RETIRE` | 파트 A(`med.ops` RBAC)는 `#516`에 따라 `RETIRE`; 파트 B는 `tests/prototype/test_g3_product_fuzz.py`(`observability` 퍼저) + `tests/prototype/test_rt_observability_abi.py`로 이관 | 동일 `stdlib/salus/observability_shim.c` 부정 실행(`rc=1`, `SALUS_TEST_OK` 누락) |
| 18 | `test_p3_runtime_hardening.py` | `TestP3RuntimeHardening.test_tls_handshake_policy_and_soup_inventory_44` | `COVERED` | `tests/prototype/test_rt_tls_http_abi.py`, `test_cli_sbom_provenance.py`, `test_cvd_drill.py` | 기존 제품 검증 범위 |
| 19 | `test_p3_runtime_hardening.py` | `TestP3RuntimeHardening.test_alert_bundling_escalation_and_fallback_recovery_49` | `RETIRE` | Salus 제품에 `med.alert` 런타임 없음 (`#516`) | 기능 폐기 |
| 20 | `test_p3_runtime_hardening.py` | `TestP3RuntimeHardening.test_ops_rbac_and_matching_config_approval_rollback_52_53` | `RETIRE` | Salus 제품에 `med.ops` RBAC 또는 매칭 저장소 없음 (`#516`) | 기능 폐기 |
| 21 | `test_p3_runtime_hardening.py` | `TestP3RuntimeHardening.test_hl7_fhir_a01_fault_drills_and_demo_guard_50_51_56` | `COVERED` | `tests/m2/test_salus.py`, `tests/m2/test_restart.py`, `test_examples_e2e.py`, `test_m5_and_evidence.py`, `test_stdlib_medical_modules.py` | 기존 범위 + #10 ACK 이관 |
| 22 | `test_dicom_gateway.py` | `DicomGatewayTests.test_dicom_korean_charsets_and_lps_ras_frames` | `PORT` | `tests/prototype/test_rt_pacs_bridge_abi.py::test_negative_charset_fixtures_and_unsupported_charsets_fail_closed`(`ISO_IR 192` 잘못된 UTF-8, `ISO 2022 IR 149` 잘못된 JIS 이스케이프) + `space_frame_mismatch.sal`, `test_volume_3d_acceptance.py` | `runtime/abi/salus_rt_ksx1001.h`에 부정 주입(알 수 없는 문자셋을 `SALUS_CS_ASCII`로 매핑) -> `rc=1` (`SALUS_NEG_CHARSET_OK` 누락) |
| 23 | `test_dicom_gateway.py` | `DicomGatewayTests.test_quarantine_scp_echo_store_fsync_and_conflict` | `PORT` | `tests/prototype/test_examples_e2e.py::test_dicom_store_scp_idempotent_conflict_restart_and_uid_rejection_e2e`(`safety-pr`에서 컴파일된 `examples/dicom/store_scp.sal` 및 `store_scu.sal` 실행, `pynetdicom` 불필요) | `examples/dicom/dicom/storage.sal`에 부정 주입(충돌 `-4` 시 `49681` 대신 `0` 반환) -> `rc=1` (`status 0 != status 49681`) |
| 24 | `test_dicom_gateway.py` | `DicomGatewayTests.test_gateway_journal_crash_recovery_without_duplicate_fhir` | `COVERED` | `tests/prototype/test_rt_db_crash_recovery.py`, `test_examples_e2e.py`, `test_sqlite_and_gateway_live.py`, `tests/m2/test_restart.py` | 기존 제품 검증 범위 |
| 25 | `test_g3b_dicom_defensive_fuzz.py` | `G3bDicomDefensiveFuzzTests.test_dicom_charset_decoder_rejects_unsupported_and_malformed_bytes` | `PORT` | `tests/prototype/test_g3b_product_fuzz.py`(`pacs_bridge`, `framing` 제품 퍼저) + `test_rt_pacs_bridge_abi.py`의 미지원 문자셋(`ISO 2022 IR 87`, `SHIFT_JIS`, `UTF-16`) | 동일 `runtime/abi/salus_rt_ksx1001.h` 부정 실행(`rc=1`, `SALUS_NEG_CHARSET_OK` 누락) |
| 26 | `test_g3b_dicom_defensive_fuzz.py` | `G3bDicomDefensiveFuzzTests.test_quarantine_scp_blocks_path_traversal_and_conflicting_sop_overwrite` | `PORT` | `tests/prototype/test_g3b_product_fuzz.py` + `tests/prototype/test_examples_e2e.py`(경로 탈출/잘못된 UID 중단 및 `0xC211` 충돌 보존) + `test_rt_pacs_bridge_abi.py`(`0o600` 권한 모드) | 동일 `examples/dicom/dicom/storage.sal` 부정 실행(`rc=1`) |
| 27 | `test_g3b_dicom_defensive_fuzz.py` | `G3bDicomDefensiveFuzzTests.test_coordinate_frame_mixing_rejected` | `COVERED` | `tests/ui/declarative/space_frame_mismatch.sal`, `tests/run/declarative/space_affine_transform.sal`, `tests/prototype/test_volume_3d_acceptance.py` | 기존 제품 검증 범위 |
| 28 | `test_g3b_dicom_defensive_fuzz.py` | `G3bDicomDefensiveFuzzTests.test_quarantine_privilege_boundary_and_audit_outage_hold` | `RETIRE` | 유지된 Track M 테스트 #37(`test_g3b_reconcile_and_hu.py`)과 중복; 제품 격리 RBAC 없음 (`#516`) | 중복 폐기 |
| 29 | `test_g3b_dicom_defensive_fuzz.py` | `G3bDicomDefensiveFuzzTests.test_ct_hu_oracle_fuzz_handles_arbitrary_metadata_without_crash` | `KEEP_TRACK_M` | `review/m1-hu/oracle.py`와 함께 `tests/m1/test_hu_oracle.py`로 이전(`safety-pr` + `linux-x86-64-g3b.yml`) | 독립 오라클 검사 |
| 30 | `test_p3b_p4_e2e_hardening.py` | `TestP3bP4E2eHardening.test_dicom_core_and_fsync_journal_recovery_58_59` | `COVERED` | `test_rt_pacs_bridge_abi.py`, `test_examples_e2e.py`, `test_rt_db_crash_recovery.py`, `space_frame_mismatch.sal` | 기존 제품 검증 범위 |
| 31 | `test_p3b_p4_e2e_hardening.py` | `TestP3bP4E2eHardening.test_quarantine_export_wipe_rematch_and_audit_hold_recovery_26_61_62_63` | `RETIRE` | 유지된 Track M 테스트 #37 및 #38(`test_g3b_reconcile_and_hu.py`)과 중복 | 중복 폐기 |
| 32 | `test_p3b_p4_e2e_hardening.py` | `TestP3bP4E2eHardening.test_p4_scu_scp_dicomweb_deid_and_codec_sandbox_74_78_31` | `RETIRE` | v1 이후 P4 DICOMweb, mini-PACS, 키 기반 가명화, `#78` 코덱 샌드박스는 제품 범위 외(`#516`); 기존 Q/R 및 PS3.15 기본 프로파일은 `tests/dicom/test_query_retrieve.py`, `test_rt_pacs_bridge_abi.py`, `test_examples_e2e.py`에서 검증 | 기능 폐기 |
| 33 | `test_p4_pacs.py` | `P4PacsTests.test_mini_pacs_cfind_cmove_cget_and_dicomweb` | `RETIRE` | v1 이후 P4 DICOMweb / mini-PACS는 제품 범위 외(`#516`) | 기능 폐기 |
| 34 | `test_p4_pacs.py` | `P4PacsTests.test_ps315_pseudonymize_anonymize_and_burned_in_rejection` | `RETIRE` | 이중 모드 키 기반 가명화는 제품 범위 외(`#516`); PS3.15 기본 프로파일 + burned-in 차단은 `test_rt_pacs_bridge_abi.py` 및 `test_examples_e2e.py`에서 검증 | 기능 폐기 |
| 35 | `test_p4_pacs.py` | `P4PacsTests.test_codec_sandbox_isolates_crash_and_decodes_valid` | `RETIRE` | v1 이후 `#78` 코덱 샌드박스는 제품 범위 외(`#516`) | 기능 폐기 |
| 36 | `test_g3b_reconcile_and_hu.py` | `G3bReconcileAndHuTests.test_hu_oracle_42_cases_pass` | `KEEP_TRACK_M` | `CI_PROFILES["track-m-reference"]`에 보존 (`#101`) | Track M 참조 |
| 37 | `test_g3b_reconcile_and_hu.py` | `G3bReconcileAndHuTests.test_quarantine_release_review_export_wipe_and_forged_rejection` | `KEEP_TRACK_M` | `CI_PROFILES["track-m-reference"]`에 보존 (`#101`) | Track M 참조 |
| 38 | `test_g3b_reconcile_and_hu.py` | `G3bReconcileAndHuTests.test_study_auto_rematch_after_a40_merge_and_late_order` | `KEEP_TRACK_M` | `CI_PROFILES["track-m-reference"]`에 보존 (`#101`) | Track M 참조 |
| 39 | `test_g3b_reconcile_and_hu.py` | `G3bReconcileAndHuTests.test_g3b_item9_walkthrough_passes_and_records_unmeasured_formative` | `KEEP_TRACK_M` | `CI_PROFILES["track-m-reference"]`에 보존 (`#101`) | Track M 참조 |
| 40 | `test_g3b_reconcile_and_hu.py` | `G3bReconcileAndHuTests.test_assign_correct_and_batch_enforce_revisions_uncertain_and_caps` | `KEEP_TRACK_M` | `CI_PROFILES["track-m-reference"]`에 보존 (`#101`) | Track M 참조 |
| 41 | `test_g3b_reconcile_and_hu.py` | `G3bReconcileAndHuTests.test_g3b_item9_docs_pin_walkthrough_id_and_external_gate_pending` | `KEEP_TRACK_M` | `CI_PROFILES["track-m-reference"]`에 보존 (`#101`) | Track M 참조 |
| 42 | `test_m4_gateway_differential.py` | `M4GatewayDifferentialTests.test_all_8_m4_scenarios_match_independent_reference` | `KEEP_TRACK_M` | `CI_PROFILES["track-m-reference"]`에 보존 (`#101`) | Track M 참조 |
| 43 | `test_m4_gateway_differential.py` | `M4GatewayDifferentialTests.test_each_scenario_carries_transition_id_inputs_and_replay_command` | `KEEP_TRACK_M` | `CI_PROFILES["track-m-reference"]`에 보존 (`#101`) | Track M 참조 |
| 44 | `test_m4_gateway_differential.py` | `M4GatewayDifferentialTests.test_single_scenario_replay_filter` | `KEEP_TRACK_M` | `CI_PROFILES["track-m-reference"]`에 보존 (`#101`) | Track M 참조 |
| 45 | `test_m2_a08_a40.py` | `M2A08A40Tests.test_a08_updates_patient_and_bumps_version` | `KEEP_TRACK_M` | `CI_PROFILES["track-m-reference"]`에 보존 (`#101`) | Track M 참조 |
| 46 | `test_m2_a08_a40.py` | `M2A08A40Tests.test_a40_merges_subsumed_into_survivor_and_is_idempotent` | `KEEP_TRACK_M` | `CI_PROFILES["track-m-reference"]`에 보존 (`#101`) | Track M 참조 |
| 47 | `test_cvd_drill.py` | `CvdSupportDrillTests.test_security_policy_documents_lifecycle_intake_and_internal_records` | `RECLASSIFY_OPS_DRILL` | `net_audit_policy`와의 결합 해제(`tools/drill_audit.py`) 및 `CI_PROFILES["safety-pr"]` 승격 | 운영 훈련 (`SECURITY.md` 계약) |
| 48 | `test_cvd_drill.py` | `CvdSupportDrillTests.test_simulated_defect_drill_end_to_end` | `RECLASSIFY_OPS_DRILL` | 네이티브 `salus build --release`, `sbom`, `provenance`, `verify-binary` 실행; `safety-pr` 승격 | 네이티브 `salus` 바이너리 실행 |
| 49 | `test_cvd_drill.py` | `CvdSupportDrillTests.test_soup_triage_sla_rejects_late_triage_and_negative_skew` | `RECLASSIFY_OPS_DRILL` | `CI_PROFILES["safety-pr"]`로 승격 | SLA 검증 점검 |
| 50 | `test_cvd_drill.py` | `CvdSupportDrillTests.test_intake_sla_rejects_late_acknowledgement_and_negative_skew` | `RECLASSIFY_OPS_DRILL` | `CI_PROFILES["safety-pr"]`로 승격 | SLA 검증 점검 |
| 51 | `test_sbom_sealed_integrity.py` | `SbomSealedIntegrityTests.test_retired_python_wrapper_is_removed` | `COVERED` | `#530`에서 네이티브 `salus`로 이관 (`safety-pr`) | `#530`에서 완료 |
| 52 | `test_sbom_sealed_integrity.py` | `SbomSealedIntegrityTests.test_reproducible_provenance_sbom_and_integrity_halt` | `COVERED` | `#530`에서 네이티브 `salus`로 이관 (`safety-pr`) | `#530`에서 완료 |
| 53 | `test_sbom_sealed_integrity.py` | `SbomSealedIntegrityTests.test_sealed_diagnostic_consent_aead_and_retention` | `COVERED` | `#530`에서 네이티브 `salus`로 이관 (`safety-pr`) | `#530`에서 완료 |
| 54 | `test_m5_and_evidence.py` | `M5AndEvidenceTests.test_retired_python_evidence_wrapper_is_removed` | `COVERED` | `#530`에서 추가 및 `safety-pr`로 이동 | `#530`에서 완료 |
| 55 | `test_m5_and_evidence.py` | `M5AndEvidenceTests.test_release_evidence_accepts_release_and_refuses_non_release_and_bad_handoff` | `COVERED` | `#530`에서 네이티브 `salus evidence`로 이관 (`safety-pr`) | `#530`에서 완료 |

---

## 3. 재지정된 G3 및 G3b 제품 퍼징 근거

- **실행기 및 검증기**: `tools/product_fuzz_evidence.py` (`schema: "salus.product-fuzz-evidence.v1"`).
- **G3 (`tests/prototype/test_g3_product_fuzz.py`, `.github/workflows/linux-x86-64-g3.yml`)**:
  - `framing` (`tests/fuzz/framing_fuzz.cc` + `stdlib/salus/framing_shim.c`), `tls_http` (`tests/fuzz/tls_http_fuzz.cc` + `stdlib/salus/tls_http_shim.c` + OpenSSL 3), `observability` (`tests/fuzz/observability_fuzz.cc` + `stdlib/salus/observability_shim.c`), `sal_framing` (`tests/fuzz/sal/framing_fuzz.cc`), `sal_hl7` (`tests/fuzz/sal/hl7_fuzz.cc`), `sal_fhir` (`tests/fuzz/sal/fhir_fuzz.cc`)를 컴파일하고 실행합니다.
  - `#531` 이전 동결 아카이브 검사는 유지하면서, 실시간 CI 실행에서는 `tests/m2/test_g3_evidence_contract.py`가 `build.sha256`의 `salus` 항목과 일치하는 정확한 `product_binary.sha256`을 검증합니다.
- **G3b (`tests/prototype/test_g3b_product_fuzz.py`, `.github/workflows/linux-x86-64-g3b.yml`)**:
  - `pacs_bridge` (`tests/fuzz/pacs_bridge_fuzz.cc` + `stdlib/salus/pacs_bridge_shim.c`)와 `framing` (`tests/fuzz/framing_fuzz.cc` + `stdlib/salus/framing_shim.c`)을 컴파일하고 실행하며, CI에서 `compiler/prototype/build/salus` 기준으로 검증합니다.
- libFuzzer 런타임이 있는 Ubuntu CI에서는 C99 shim 하네스를 `-fsanitize=fuzzer-no-link,address,undefined` / `-fsanitize=fuzzer,address,undefined`로 컴파일하고 `sal_*` 하네스는 `compiler/prototype/build` 및 `-fsanitize=fuzzer`와 링크합니다. `tests/fuzz/corpus/` 아래의 추적 시드가 변경되지 않도록 실행 전 모든 코퍼스 디렉터리를 임시 디렉터리로 복사합니다. `libclang_rt.fuzzer`가 없는 호스트(예: macOS Apple clang)에서는 시드 고정 결정론적 C++ 독립 드라이버가 모든 코퍼스 파일과 `N`회의 xorshift64* 변이를 실행합니다(C99 shim에는 ASan/UBSan 적용).

## 4. Track M 보존 경계

`#101` 및 `#531` 비목표에 따라 이력 재현성 산출물(`tools/quarantine_cli.py`, `tools/gateway_journal.py`, `tools/m2_adt_a08_a40.py`, `review/m4-gateway/`, `review/m1-hu/`, `tools/g3b_reconcile_walkthrough.py`)은 변경 없이 유지됩니다. `CI_PROFILES["track-m-reference"]`만 3개 Track M 참조 스위트(`m2-a08-a40`, `g3b-reconcile-hu`, `m4-gateway-differential`)를 실행하며, 제품 보장 항목(Claim)과 `CI_PROFILES["safety-pr"]`은 전적으로 컴파일된 제품 테스트 및 `tools/check_boundary.py`의 바이너리 비실행 차단 가드에 의존합니다.
