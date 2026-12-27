"""examples/의 모든 파일과 tests/ 아래 P0 픽스처의 현재 동작을 표로 고정한다.

사례마다 입력(대상 경로·인수·표준 입력)과 기대 출력(종료 코드·stdout·stderr 전체)을 손으로 적은 리터럴로 둔다.
기대값은 예제의 주석, 실습 안내와 docs/usage.md에 적힌 값과 대조해 적었다. 다른 시험(tools/verify.py,
tests/prototype/test_cli.py)이 행·열·바이트를 고정하므로 이 시험은 예제 파일을 읽기만 한다.

실행: python3 -IB tests/prototype/test_examples.py [컴파일러 경로]
모든 명령은 저장소 루트를 작업 디렉터리로 하고 대상은 루트 기준 상대 경로로 준다. 그래서 단일 파일의 진단은
`examples/...` 상대 경로를 쓰고, .salproj로 연 실행과 project·verify의 출력은 절대 경로를 쓴다.
절대 경로는 기대값에서 `$ROOT`로 적고 실행할 때 저장소의 실제 경로로 바꾼다. JSON 문자열 값 안에서는 `$JSON_ROOT`로 적고
salus의 JSON 규칙(json_text)대로 이스케이프한 경로로 바꾼다. 두 자리표시자는 원본에서 한 번에 바꾼다(expand).
"""
import contextlib
import difflib
import fnmatch
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from typing import NamedTuple, Optional, Tuple

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
EXAMPLES = ROOT / "examples"
Outcome = Tuple[int, str, str]  # (종료 코드, stdout, stderr). $ROOT는 저장소 절대 경로로 바뀐다.
QUIET: Outcome = (0, "", "")
ENGINES = ("ast", "mir", "native")  # run, run --engine mir, build -o EXE 뒤 EXE 실행
STATIC = ("check", "run", "run --engine mir", "build")

# ----- 목록 ---------------------------------------------------------------------------------------
# examples/ 아래의 모든 파일(examples/ 기준 상대 경로)과 역할이다. 파일이 생기거나 사라지면 test_inventory가 실패한다.
#   run          main이 있는 시작 소스. RUNS에서 세 엔진으로 실행한다.
#   library      다른 소스가 가져오는 모듈. LIBRARIES에서 프로젝트 뿌리로 검사한다.
#   project      .salproj. PROJECT_COMMANDS에서 project·verify·test를 실행한다.
#   requirements .salproj가 가리키는 요구사항 ID 목록. project 출력과 verify 결과로 확인한다.
#   design       제품용 언어 설계 예제. 시제품은 아직 문법을 받지 않으므로 REJECTS에서 현재 진단을 고정한다.
#   docs         저장소 README에서 연결한 실습 안내.
#   network      실소켓 시험(tests/dicom)에서 실행하는 시작 소스. 이 목록에서는 정적 검사와 서식을 확인한다.
INVENTORY = {
    "README.ko.md": "docs",
    "README.md": "docs",
    "arrays.sal": "run",
    "atomic.sal": "run",
    "batch_latency.sal": "run",
    "branches.sal": "run",
    "channel.sal": "run",
    "cleanup_panic.sal": "run",
    "contracts.sal": "run",
    "cpu_jobs.sal": "run",
    "enum.sal": "run",
    "fibonacci.sal": "run",
    "guards.sal": "run",
    "hello.sal": "run",
    "infusion_rate.sal": "design",
    "integers.sal": "run",
    "logic.sal": "run",
    "loops.sal": "run",
    "lost_update.sal": "run",
    "match.sal": "run",
    "pattern_bindings.sal": "run",
    "prototype.sal": "run",
    "radiology_gateway.sal": "design",
    "reply_balance.sal": "run",
    "string_patterns.sal": "run",
    "temperature.sal": "run",
    "timeout.sal": "run",
    "traceability.sal": "run",
    "viewer_4panel.sal": "design",
    "windowed_jobs.sal": "run",
    "traceability.salproj": "project",
    "traceability.requirements.txt": "requirements",
    "modules/app.sal": "run",
    "modules/dose/limit.sal": "library",
    "modules/dose/order.sal": "library",
    "modules/dose/pump.sal": "library",
    "modules/dose/rate.sal": "library",
    "modules/dose/round.sal": "library",
    "modules/infusion.salproj": "project",
    "modules/infusion.requirements.txt": "requirements",
    "bag_timer/main.sal": "run",
    "bag_timer/pump/bag.sal": "library",
    "bag_timer/pump/settings.sal": "library",
    "bag_timer/bag_timer.salproj": "project",
    "language/README.md": "docs",
    "language/cold_storage.sal": "run",
    "language/inspection_log.sal": "run",
    "language/packing_plan.sal": "run",
    "dicom/README.md": "docs",
    "dicom/ct_fixture.sal": "network",
    "dicom/dicom.requirements.txt": "requirements",
    "dicom/dicom.salproj": "project",
    "dicom/dicom/dataset.sal": "library",
    "dicom/dicom/dimse.sal": "library",
    "dicom/dicom/qr.sal": "library",
    "dicom/dicom/qr_command.sal": "library",
    "dicom/dicom/query.sal": "library",
    "dicom/dicom/retrieve.sal": "library",
    "dicom/dicom/storage.sal": "library",
    "dicom/dicom/ul.sal": "library",
    "dicom/dicom/verification.sal": "library",
    "dicom/dicom/wire.sal": "library",
    "dicom/echo_scp.sal": "network",
    "dicom/echo_scu.sal": "network",
    "dicom/find_scu.sal": "network",
    "dicom/get_scu.sal": "network",
    "dicom/move_scu.sal": "network",
    "dicom/pacs_scp.sal": "network",
    "dicom/pacs_scu.sal": "network",
    "dicom/qr_fixture.sal": "network",
    "dicom/qr_scp.sal": "network",
    "dicom/store_scp.sal": "network",
    "dicom/store_scu.sal": "network",
    "vital_monitor/README.md": "docs",
    "vital_monitor/vital_monitor.salproj": "project",
    "vital_monitor/vital_monitor.requirements.txt": "requirements",
    "vital_monitor/main.sal": "run",
    "vital_monitor/vitals/types.sal": "library",
    "vital_monitor/vitals/news2.sal": "library",
    "vital_monitor/vitals/alert.sal": "library",
    "lab_pipeline/README.md": "docs",
    "lab_pipeline/lab_pipeline.salproj": "project",
    "lab_pipeline/lab_pipeline.requirements.txt": "requirements",
    "lab_pipeline/main.sal": "run",
    "lab_pipeline/lab/sample.sal": "library",
    "lab_pipeline/lab/analyzer.sal": "library",
    "lab_pipeline/lab/report.sal": "library",
    "ct_registration/README.md": "docs",
    "ct_registration/ct_registration.salproj": "project",
    "ct_registration/ct_registration.requirements.txt": "requirements",
    "ct_registration/main.sal": "run",
    "ct_registration/geo/space.sal": "library",
    "ct_registration/geo/slice.sal": "library",
    "ct_registration/geo/qc.sal": "library",
    "hl7_triage/README.md": "docs",
    "hl7_triage/hl7_triage.salproj": "project",
    "hl7_triage/hl7_triage.requirements.txt": "requirements",
    "hl7_triage/main.sal": "run",
    "hl7_triage/hl7/parser.sal": "library",
    "hl7_triage/hl7/triage.sal": "library",
    "hl7_triage/hl7/router.sal": "library",
    "device_supervisor/README.md": "docs",
    "device_supervisor/device_supervisor.salproj": "project",
    "device_supervisor/device_supervisor.requirements.txt": "requirements",
    "device_supervisor/main.sal": "run",
    "device_supervisor/sup/config.sal": "library",
    "device_supervisor/sup/worker.sal": "library",
    "device_supervisor/sup/policy.sal": "library",
    "med_coding/README.md": "docs",
    "med_coding/med_coding.salproj": "project",
    "med_coding/med_coding.requirements.txt": "requirements",
    "med_coding/main.sal": "run",
    "med_coding/coding/validator.sal": "library",
    "med_coding/coding/protocol.sal": "library",
    "med_coding/coding/registry.sal": "library",
    "telemetry_frame/README.md": "docs",
    "telemetry_frame/telemetry_frame.salproj": "project",
    "telemetry_frame/telemetry_frame.requirements.txt": "requirements",
    "telemetry_frame/main.sal": "run",
    "telemetry_frame/wire/codec.sal": "library",
    "telemetry_frame/wire/packet.sal": "library",
    "telemetry_frame/wire/waveform.sal": "library",
    "infusion_pump/README.md": "docs",
    "infusion_pump/infusion_pump.salproj": "project",
    "infusion_pump/infusion_pump.requirements.txt": "requirements",
    "infusion_pump/main.sal": "run",
    "infusion_pump/pump/dosing.sal": "library",
    "infusion_pump/pump/state.sal": "library",
    "infusion_pump/pump/controller.sal": "library",
    "dicom_deid/README.md": "docs",
    "dicom_deid/dicom_deid.salproj": "project",
    "dicom_deid/dicom_deid.requirements.txt": "requirements",
    "dicom_deid/main.sal": "run",
    "dicom_deid/deid_cli.sal": "network",
    "dicom_deid/deid/uid.sal": "library",
    "dicom_deid/deid/profile.sal": "library",
    "dicom_deid/deid/part10.sal": "library",
    "pacs_router/README.md": "docs",
    "pacs_router/pacs_router.salproj": "project",
    "pacs_router/pacs_router.requirements.txt": "requirements",
    "pacs_router/main.sal": "run",
    "pacs_router/pacs/aet.sal": "library",
    "pacs_router/pacs/worklist.sal": "library",
    "pacs_router/pacs/forwarder.sal": "library",
    "embedded_pid/README.md": "docs",
    "embedded_pid/embedded_pid.salproj": "project",
    "embedded_pid/embedded_pid.requirements.txt": "requirements",
    "embedded_pid/main.sal": "run",
    "embedded_pid/standalone_cutoff.sal": "run",
    "embedded_pid/pid/gains.sal": "library",
    "embedded_pid/pid/clamp.sal": "library",
    "embedded_pid/pid/step.sal": "library",
    "clinical_math_lib/README.md": "docs",
    "clinical_math_lib/clinical_math_lib.salproj": "project",
    "clinical_math_lib/clinical_math_lib.requirements.txt": "requirements",
    "clinical_math_lib/demo.sal": "run",
    "clinical_math_lib/pk/bsa.sal": "library",
    "clinical_math_lib/pk/clearance.sal": "library",
    "clinical_math_lib/pk/dosing.sal": "library",
    "audit_stream_cli/README.md": "docs",
    "audit_stream_cli/audit_stream_cli.salproj": "project",
    "audit_stream_cli/audit_stream_cli.requirements.txt": "requirements",
    "audit_stream_cli/main.sal": "run",
    "audit_stream_cli/stream/parser.sal": "library",
    "audit_stream_cli/stream/rules.sal": "library",
    "audit_stream_cli/stream/stats.sal": "library",
    "mllp_bridge/README.md": "docs",
    "mllp_bridge/mllp_bridge.salproj": "project",
    "mllp_bridge/mllp_bridge.requirements.txt": "requirements",
    "mllp_bridge/server.sal": "network",
    "mllp_bridge/client.sal": "network",
    "mllp_bridge/mllp/frame.sal": "library",
    "mllp_bridge/mllp/ack.sal": "library",
    "mllp_bridge/mllp/transport.sal": "library",
    "report_vault/README.md": "docs",
    "report_vault/report_vault.salproj": "project",
    "report_vault/report_vault.requirements.txt": "requirements",
    "report_vault/main.sal": "run",
    "report_vault/publish_cli.sal": "network",
    "report_vault/verify_cli.sal": "network",
    "report_vault/vault/checksum.sal": "library",
    "report_vault/vault/format.sal": "library",
    "report_vault/vault/storage.sal": "library",
    "signal_batch/README.md": "docs",
    "signal_batch/signal_batch.salproj": "project",
    "signal_batch/signal_batch.requirements.txt": "requirements",
    "signal_batch/main.sal": "run",
    "signal_batch/dsp/window.sal": "library",
    "signal_batch/dsp/detector.sal": "library",
    "signal_batch/dsp/summary.sal": "library",
    "med_ops_tui/README.md": "docs",
    "med_ops_tui/med_ops_tui.salproj": "project",
    "med_ops_tui/med_ops_tui.requirements.txt": "requirements",
    "med_ops_tui/main.sal": "run",
    "med_ops_tui/tui_app.sal": "network",
    "med_ops_tui/tui/model.sal": "library",
    "med_ops_tui/tui/render.sal": "library",
    "icu_dashboard_tui/README.md": "docs",
    "icu_dashboard_tui/icu_dashboard_tui.salproj": "project",
    "icu_dashboard_tui/icu_dashboard_tui.requirements.txt": "requirements",
    "icu_dashboard_tui/main.sal": "run",
    "icu_dashboard_tui/tui_app.sal": "network",
    "icu_dashboard_tui/dash/beds.sal": "library",
    "icu_dashboard_tui/dash/layout.sal": "library",
    "viewer_state_tui/README.md": "docs",
    "viewer_state_tui/viewer_state_tui.salproj": "project",
    "viewer_state_tui/viewer_state_tui.requirements.txt": "requirements",
    "viewer_state_tui/main.sal": "run",
    "viewer_state_tui/tui_app.sal": "network",
    "viewer_state_tui/view/viewport.sal": "library",
    "viewer_state_tui/view/display_list.sal": "library",
    "hybrid_tui/README.md": "docs",
    "hybrid_tui/hybrid_tui.salproj": "project",
    "hybrid_tui/hybrid_tui.requirements.txt": "requirements",
    "hybrid_tui/main.sal": "run",
    "hybrid_tui/app/deploy.sal": "library",
    "dicom_mwl/README.md": "docs",
    "dicom_mwl/dicom_mwl.salproj": "project",
    "dicom_mwl/dicom_mwl.requirements.txt": "requirements",
    "dicom_mwl/main.sal": "run",
    "dicom_mwl/mwl_scp.sal": "network",
    "dicom_mwl/mwl_scu.sal": "network",
    "dicom_mwl/mwl/worklist.sal": "library",
    "dicom_mwl/mwl/reconcile.sal": "library",
    "dicom_mwl/mwl/wire.sal": "library",
    "dicom_stgcmt/README.md": "docs",
    "dicom_stgcmt/dicom_stgcmt.salproj": "project",
    "dicom_stgcmt/dicom_stgcmt.requirements.txt": "requirements",
    "dicom_stgcmt/main.sal": "run",
    "dicom_stgcmt/journal_cli.sal": "network",
    "dicom_stgcmt/stgcmt_scp.sal": "network",
    "dicom_stgcmt/stgcmt_scu.sal": "network",
    "dicom_stgcmt/stgcmt/protocol.sal": "library",
    "dicom_stgcmt/stgcmt/recovery.sal": "library",
    "dicom_stgcmt/stgcmt/wire.sal": "library",
    "fhir_ig_validator/README.md": "docs",
    "fhir_ig_validator/fhir_ig_validator.salproj": "project",
    "fhir_ig_validator/fhir_ig_validator.requirements.txt": "requirements",
    "fhir_ig_validator/main.sal": "run",
    "fhir_ig_validator/ig/r4_base.sal": "library",
    "fhir_ig_validator/ig/profile.sal": "library",
    "volume_3d_measure/README.md": "docs",
    "volume_3d_measure/volume_3d_measure.salproj": "project",
    "volume_3d_measure/volume_3d_measure.requirements.txt": "requirements",
    "volume_3d_measure/main.sal": "run",
    "volume_3d_measure/vol/geometry.sal": "library",
    "dicom_mpps/README.md": "docs",
    "dicom_mpps/dicom_mpps.salproj": "project",
    "dicom_mpps/dicom_mpps.requirements.txt": "requirements",
    "dicom_mpps/main.sal": "run",
    "dicom_mpps/mpps/state_machine.sal": "library",
    "dicom_mpps/mpps/audit.sal": "library",
    "fhirpath_subset/README.md": "docs",
    "fhirpath_subset/fhirpath_subset.salproj": "project",
    "fhirpath_subset/fhirpath_subset.requirements.txt": "requirements",
    "fhirpath_subset/main.sal": "run",
    "fhirpath_subset/fp/diagnostics.sal": "library",
    "fhirpath_subset/fp/evaluator.sal": "library",
    "fhir_r5_compat/README.md": "docs",
    "fhir_r5_compat/fhir_r5_compat.salproj": "project",
    "fhir_r5_compat/fhir_r5_compat.requirements.txt": "requirements",
    "fhir_r5_compat/main.sal": "run",
    "fhir_r5_compat/r5/negotiate.sal": "library",
    "fhir_r5_compat/r5/version_diff.sal": "library",
    "hospital_gateway/README.md": "docs",
    "hospital_gateway/hospital_gateway.salproj": "project",
    "hospital_gateway/hospital_gateway.requirements.txt": "requirements",
    "hospital_gateway/main.sal": "run",
    "hospital_gateway/gateway_server.sal": "network",
    "hospital_gateway/gateway_client.sal": "network",
    "hospital_gateway/gw/ingest.sal": "library",
    "hospital_gateway/gw/policy.sal": "library",
}
TOP_LEVEL_SAL = 28  # examples/ 바로 아래의 .sal 수(실행 25, 설계 3)
NETWORK_SOURCES = ("examples/dicom/ct_fixture.sal", "examples/dicom/echo_scp.sal", "examples/dicom/echo_scu.sal",
                   "examples/dicom/find_scu.sal", "examples/dicom/get_scu.sal", "examples/dicom/move_scu.sal",
                   "examples/dicom/pacs_scp.sal", "examples/dicom/pacs_scu.sal",
                   "examples/dicom/qr_fixture.sal", "examples/dicom/qr_scp.sal", "examples/dicom/store_scp.sal",
                   "examples/dicom/store_scu.sal",
                   "examples/dicom_deid/deid_cli.sal",
                   "examples/dicom_mwl/mwl_scp.sal", "examples/dicom_mwl/mwl_scu.sal",
                   "examples/dicom_stgcmt/journal_cli.sal",
                   "examples/dicom_stgcmt/stgcmt_scp.sal", "examples/dicom_stgcmt/stgcmt_scu.sal",
                   "examples/hospital_gateway/gateway_server.sal", "examples/hospital_gateway/gateway_client.sal",
                   "examples/mllp_bridge/server.sal", "examples/mllp_bridge/client.sal",
                   "examples/report_vault/publish_cli.sal", "examples/report_vault/verify_cli.sal",
                   "examples/med_ops_tui/tui_app.sal", "examples/icu_dashboard_tui/tui_app.sal",
                   "examples/viewer_state_tui/tui_app.sal")

# ----- 실행 가능한 예제 -----------------------------------------------------------------------------


class Run(NamedTuple):
    id: str
    pins: str                            # 무엇을 고정하는가
    basis: str                           # 근거(파일#절 또는 파일:행)
    target: str                          # 저장소 루트 기준 경로(.sal 또는 .salproj)
    expect: Outcome                      # engines 모두에서 같아야 하는 결과
    stdin: bytes = b""                   # 세 엔진에 같은 바이트를 표준 입력으로 준다.
    flags: Tuple[str, ...] = ()          # run과 build에 똑같이 주는 스케줄·추적 옵션
    native_args: Tuple[str, ...] = ()    # 빌드한 실행 파일에만 주는 인수(태스크 실행 파일의 워커 옵션)
    merged: Optional[str] = None         # stderr를 stdout에 합친 스트림(2>&1). 출력과 감사·추적의 순서를 고정한다.
    engines: Tuple[str, ...] = ENGINES   # 이 행을 대조할 엔진. 기본은 세 엔진 동등성이다.
    partial: str = ""                    # engines가 세 엔진 전부가 아닐 때 나머지 엔진을 빼는 이유(test_run_engine_selection)


APP_STDOUT = ("250 mL over 120 min\n125 mL/h\nwithin the pump limit\n25\naccepted at 125 mL/h\n"
              "1000 mL/h exceeds 500 mL/h\nnothing to infuse\n17\ntrue\nsegments 125, 1000 mL/h\n"
              "pressure 40, 90 at tick 4\nhigh pressure 1\ntrue\n")
# 2>&1로 합치면 센서 소멸자의 감사 두 줄은 구간 속도 출력 뒤, 압력 출력 앞이다. 각 센서 태스크가 값을 보내고 끝날 때 해제된다.
APP_MERGED = ("250 mL over 120 min\n125 mL/h\nwithin the pump limit\n25\naccepted at 125 mL/h\n"
              "1000 mL/h exceeds 500 mL/h\nnothing to infuse\n17\ntrue\nsegments 125, 1000 mL/h\n"
              "audit:sensor 1 stopped\naudit:sensor 4 stopped\n"
              "pressure 40, 90 at tick 4\nhigh pressure 1\ntrue\n")
LOST_UPDATE_PATH = "v1.0/2.0/3.0/3.1/2.1/2.2/2.2/2"  # docs/usage.md의 schedule_path와 같은 토큰이다.
ATOMIC_ZERO_PATH = "v1.0/2.0/3.0/3.1/2.2/2.2/2"       # atomic 탐색 보고서가 반환값 0에 준 재현 경로다.
# 엔진을 일부만 쓰는 행의 이유(Run.partial)
NO_NATIVE_EXPLORE = "스케줄 탐색(--explore-schedules)은 run의 옵션이다. 빌드한 실행 파일에는 탐색이 없어 AST·MIR만 대조한다"
NATIVE_WORKERS = "워커 수·워커 순서 옵션은 빌드한 태스크 실행 파일의 실행 인수다. AST·MIR에는 워커 풀이 없어 네이티브만 대조한다"
AST_FROZEN_PHASE3 = "ADR-017(#611)에 따라 동결된 AST 인터프리터는 Phase 3의 Secret<T>·PatientId 정규화를 지원하지 않아 MIR·네이티브만 대조한다"

RUNS = (
    Run("arrays", "첨자 0과 len()-1로 양 끝 원소를 단위와 함께 읽는다",
        "examples/arrays.sal:12-13,24-25; docs/usage.md#고정-길이-배열에서-원소-읽기",
        "examples/arrays.sal", (0, "5 mg\n9 mg\n", "")),
    Run("atomic-quiet", "추적을 끄면 원자 예제는 출력 없이 종료 코드 0이다(반환값은 종료 코드가 아니다)",
        "docs/usage.md#원자적-읽기의-반환값-확인하기 (추적을 끄면 출력이 없다)",
        "examples/atomic.sal", QUIET),
    Run("atomic-store-first", "store-first에서는 쓰기 뒤에 읽어 main이 1을 돌려준다",
        "docs/usage.md#원자적-읽기의-반환값-확인하기 (store-first → result i32:1)",
        "examples/atomic.sal", (0, "", "result i32:1\n"), flags=("--schedule", "store-first", "--trace-result")),
    Run("atomic-load-first", "load-first에서는 쓰기 전에 읽어 main이 0을 돌려준다",
        "docs/usage.md#원자적-읽기의-반환값-확인하기 (load-first → result i32:0)",
        "examples/atomic.sal", (0, "", "result i32:0\n"), flags=("--schedule", "load-first", "--trace-result")),
    Run("atomic-explore", "한도를 넓힌 탐색은 280개 경로를 모두 실행해 반환값 0과 1을 각각 재현 경로와 함께 보고한다",
        "docs/usage.md#태스크-스케줄을-탐색하고-실패를-재현하기 (280개 경로에서 반환값 0과 1)",
        "examples/atomic.sal",
        (0, '{"status":"complete","runs":280,"maxSchedules":500,"maxDepth":64,"runLimit":false,"depthLimit":false,'
            '"outcomes":[{"result":0,"runs":177,"schedulePath":"' + ATOMIC_ZERO_PATH + '"},'
            '{"result":1,"runs":103,"schedulePath":"v1"}]}\n', ""),
        flags=("--explore-schedules", "--max-schedules", "500", "--schedule-depth", "64"), engines=("ast", "mir"),
        partial=NO_NATIVE_EXPLORE),
    Run("atomic-zero-path", "보고서가 반환값 0에 준 경로를 고정하면 세 엔진이 0을 돌려준다",
        "docs/usage.md#태스크-스케줄을-탐색하고-실패를-재현하기 (outcomes에 반환값별 재현 경로)",
        "examples/atomic.sal", (0, "", "result i32:0\n"), flags=("--schedule-path", ATOMIC_ZERO_PATH, "--trace-result")),
    Run("batch-latency", "var 누산기가 ms 단위를 유지하고 한도 이상 샘플을 센다",
        "examples/batch_latency.sal:22,40-41; docs/usage.md#var로-배치의-지연-시간-집계하기",
        "examples/batch_latency.sal", (0, "total 600 ms, slow 2\n", "")),
    Run("branches", "함수 안의 출력이 끝난 뒤 반환값을 보간한다. 0은 else 경로다",
        "examples/branches.sal:19-20; docs/usage.md#조건에-따라-다른-값-반환하기",
        "examples/branches.sal", (0, "then\nreturn=1\nelse\nreturn=-1\n", "")),
    Run("channel-sender-first", "sender-first에서는 자식이 먼저 보내고 끝난 뒤 부모가 바로 받는다(await-ready)",
        "docs/usage.md#채널의-수신-순서-확인하기 (표의 sender-first 행)",
        "examples/channel.sal",
        (0, "7\n", "task=0 spawn child=1\ntask=1 await-ready op=send\ntask=1 send\ntask=1 finish\n"
                   "task=0 await-ready op=receive\ntask=0 receive\ntask=0 await-ready op=join\ntask=0 join\n"
                   "task=0 finish\n"),
        flags=("--schedule", "sender-first", "--trace-tasks")),
    Run("channel-receiver-first", "receiver-first에서는 부모가 먼저 대기하고 자식의 송신에 깨어난다(await-suspend)",
        "docs/usage.md#채널의-수신-순서-확인하기 (표의 receiver-first 행)",
        "examples/channel.sal",
        (0, "7\n", "task=0 spawn child=1\ntask=0 await-suspend op=receive\ntask=1 await-ready op=send\n"
                   "task=1 send\ntask=0 wake op=receive\ntask=1 finish\ntask=0 receive\n"
                   "task=0 await-ready op=join\ntask=0 join\ntask=0 finish\n"),
        flags=("--schedule", "receiver-first", "--trace-tasks")),
    Run("cleanup-panic-two-beds", "환자 2명이면 나중에 만든 night부터 소멸자가 감사를 남기고 정상 종료한다",
        "examples/cleanup_panic.sal:7-10; docs/usage.md:1411",
        "examples/cleanup_panic.sal",
        (0, "night patients 2\n", "audit:close night\naudit:night checks per patient 6\naudit:close day\n"
                                  "audit:day checks per patient 4\n"),
        stdin=b"bed 1\nbed 2\n",
        merged="night patients 2\naudit:close night\naudit:night checks per patient 6\naudit:close day\n"
               "audit:day checks per patient 4\n"),
    Run("cleanup-panic-empty", "빈 입력에서는 단언 실패의 되감기 중 소멸자가 0으로 나눠 이중 패닉으로 멈추고 day는 해제하지 않는다",
        "examples/cleanup_panic.sal:11-13,25; docs/usage.md:1411",
        "examples/cleanup_panic.sal",
        (1, "night patients 0\n", "audit:close night\nexamples/cleanup_panic.sal:25:30: [E_RUNTIME] double panic "
                                  "while unwinding: i32 division by zero\n")),
    Run("contracts", "pre·post·assert를 모두 통과한 차이 4를 출력한다",
        "examples/contracts.sal:11,23-24; docs/usage.md#함수에-계약-붙이기",
        "examples/contracts.sal", (0, "4\n", "")),
    Run("cpu-jobs", "추적 없이 실행하면 채널 보정값을 더한 타일 합계 한 줄만 쓴다",
        "examples/cpu_jobs.sal:41-42; docs/usage.md#cpu-잡의-우선순위와-결과-확인하기",
        "examples/cpu_jobs.sal", (0, "tiles 10, 100, adjusted 115\n", "")),
    Run("cpu-jobs-receiver-first", "기본 스케줄에서는 부모가 수신을 기다린 뒤 High 잡이 Low보다 먼저 시작하고, 결과는 제출 순서로 회수한다",
        "examples/cpu_jobs.sal:22,42-43; docs/usage.md#cpu-잡의-우선순위와-결과-확인하기",
        "examples/cpu_jobs.sal",
        (0, "tiles 10, 100, adjusted 115\n",
         "task=0 spawn child=1\ntask=0 spawn-job child=2\ntask=0 spawn-job child=3\ntask=0 await-suspend op=receive\n"
         "task=1 await-suspend op=sleep\ntask=1 timer op=sleep tick=2\ntask=3 job-start priority=High\n"
         "task=3 finish\ntask=2 job-start priority=Low\ntask=2 finish\nclock tick=2\ntask=1 wake op=sleep\n"
         "task=1 await-ready op=send\ntask=1 send\ntask=0 wake op=receive\ntask=1 finish\ntask=0 receive\n"
         "task=0 await-ready op=collect\ntask=0 collect child=2\ntask=0 await-ready op=collect\n"
         "task=0 collect child=3\ntask=0 await-ready op=join\ntask=0 join\ntask=0 finish\n"),
        flags=("--schedule", "receiver-first", "--trace-tasks")),
    Run("cpu-jobs-sender-first", "sender-first에서는 각 잡이 다음 제출 전에 시작하므로 Low가 High보다 먼저 시작한다",
        "examples/cpu_jobs.sal:22; docs/usage.md#태스크-실행-파일의-스케줄과-워커-수",
        "examples/cpu_jobs.sal",
        (0, "tiles 10, 100, adjusted 115\n",
         "task=0 spawn child=1\ntask=1 await-suspend op=sleep\ntask=1 timer op=sleep tick=2\n"
         "task=0 spawn-job child=2\ntask=2 job-start priority=Low\ntask=2 finish\ntask=0 spawn-job child=3\n"
         "task=3 job-start priority=High\ntask=3 finish\ntask=0 await-suspend op=receive\nclock tick=2\n"
         "task=1 wake op=sleep\ntask=1 await-ready op=send\ntask=1 send\ntask=0 wake op=receive\ntask=1 finish\n"
         "task=0 receive\ntask=0 await-ready op=collect\ntask=0 collect child=2\ntask=0 await-ready op=collect\n"
         "task=0 collect child=3\ntask=0 await-ready op=join\ntask=0 join\ntask=0 finish\n"),
        flags=("--schedule", "sender-first", "--trace-tasks")),
    Run("cpu-jobs-two-workers", "네이티브 워커 2개로 실행해도 결과는 제출 순서라 같은 줄이다",
        "examples/cpu_jobs.sal:46; docs/usage.md#네이티브-워커-풀로-잡-실행하기",
        "examples/cpu_jobs.sal", (0, "tiles 10, 100, adjusted 115\n", ""),
        native_args=("--job-workers", "2"), engines=("native",), partial=NATIVE_WORKERS),
    Run("cpu-jobs-high-only-worker", "High만 받는 워커 하나로는 Low 잡을 받을 워커가 없어 제출 위치(20:11)에서 실패한다",
        "examples/cpu_jobs.sal:46; docs/usage.md:1475",
        "examples/cpu_jobs.sal",
        (1, "", "examples/cpu_jobs.sal:20:11: [E_RUNTIME] no native worker accepts CPU job priority Low\n"),
        native_args=("--job-worker-order", "High"), engines=("native",), partial=NATIVE_WORKERS),
    Run("enum", "열거형 세 형태의 변형과 가드가 거짓일 때의 다음 분기를 고른다",
        "examples/enum.sal:20-23,41-42; docs/usage.md#열거형의-변형과-필드-꺼내기",
        "examples/enum.sal", (0, "idle\nqueued 3\nretry\nheld 7\n", "")),
    Run("fibonacci", "계약으로 범위를 제한한 재귀가 i32 최댓값 근처의 fib(46)을 계산한다",
        "examples/fibonacci.sal:30-33,55-56; docs/usage.md#여러-진단을-한-번에-확인하기",
        "examples/fibonacci.sal", (0, "fib(10) = 55\nfib(46) = 1836311903\n", "")),
    Run("guards", "이동한 가드는 owner가 해제하고 안쪽 블록의 역순(first, second)으로 감사를 남긴다",
        "examples/guards.sal:16,21-23; docs/usage.md#구조체의-소유권과-해제-순서-확인하기",
        "examples/guards.sal", (0, "first\ndone\n", "audit:first\naudit:second\n"),
        merged="first\naudit:first\naudit:second\ndone\n"),
    Run("hello", "보간한 인사말 한 줄을 세 엔진이 같은 UTF-8 바이트로 쓴다",
        "examples/hello.sal:9-12; docs/usage.md#보간한-문자열을-세-실행기에서-출력하기",
        "examples/hello.sal", (0, "안녕, Salus!\n", "")),
    Run("integers", "i32 문맥의 나눗셈은 0 방향으로 절삭하고 문맥 없는 숫자식은 f64다",
        "examples/integers.sal:4-7,18-19; docs/usage.md#부호-있는-32비트-정수로-계산하기",
        "examples/integers.sal", (0, "-3\n-3.5\n13\n", "")),
    Run("logic", "&&의 단락 평가로 0 나눗셈을 건너뛴다",
        "examples/logic.sal:10-12,28-30; docs/usage.md#여러-조건과-단락-평가",
        "examples/logic.sal", (0, "false\ntrue\nfalse\n", "")),
    Run("loops-replies", "빈 줄(CRLF 포함)은 건너뛰고 STOP에서 멈춰 뒤의 OK를 읽지 않는다",
        "examples/loops.sal:51-52; docs/usage.md#while로-여러-줄의-입력-처리하기",
        "examples/loops.sal", (0, "accepted\nretry\ndone\n", ""), stdin=b"ACK\r\n\nBUSY\nSTOP\nOK\n"),
    Run("loops-unterminated-tail", "CRLF만 있는 줄을 건너뛰고 줄 끝 없는 마지막 OK까지 읽는다",
        "examples/loops.sal:53-54", "examples/loops.sal", (0, "accepted\ndone\n", ""), stdin=b"\r\nOK"),
    Run("loops-empty", "EOF만 있으면 본문 없이 done만 쓴다",
        "examples/loops.sal:9-12,31", "examples/loops.sal", (0, "done\n", "")),
    Run("lost-update-default", "기본 스케줄에서는 두 갱신이 겹치지 않아 2를 돌려준다",
        "examples/lost_update.sal:16-18", "examples/lost_update.sal", (0, "", "result i32:2\n"),
        flags=("--trace-result",)),
    Run("lost-update-explore", "스케줄 탐색이 3번째 실행에서 갱신 누락을 찾아 보고서와 단언 진단을 쓴다(네이티브에는 탐색이 없다)",
        "docs/usage.md#태스크-스케줄을-탐색하고-실패를-재현하기",
        "examples/lost_update.sal",
        (1, '{"status":"panic","runs":3,"maxSchedules":256,"maxDepth":8,"runLimit":false,"depthLimit":false,'
            '"outcomes":[{"result":2,"runs":2,"schedulePath":"v1"}],"failure":{"code":"E_RUNTIME","line":17,'
            '"column":5,"schedulePath":"' + LOST_UPDATE_PATH + '"}}\n',
         "examples/lost_update.sal:17:5: [E_RUNTIME] assertion failed\n"),
        flags=("--explore-schedules",), engines=("ast", "mir"), partial=NO_NATIVE_EXPLORE),
    Run("lost-update-schedule-path", "보고서의 경로를 고정하면 세 엔진이 같은 단언 실패를 재현한다",
        "docs/usage.md#태스크-스케줄을-탐색하고-실패를-재현하기; docs/usage.md:1533",
        "examples/lost_update.sal", (1, "", "examples/lost_update.sal:17:5: [E_RUNTIME] assertion failed\n"),
        flags=("--schedule-path", LOST_UPDATE_PATH)),
    Run("match", "범위·|·가드·_ 분기를 위에서 아래로 고른다",
        "examples/match.sal:14-16,38-39; docs/usage.md#match로-대기열-상태-분류하기",
        "examples/match.sal", (0, "empty\npaused\nready\n", "")),
    Run("pattern-bindings", "let … else와 if let으로 두 변형이 공유하는 count를 바인딩한다",
        "examples/pattern_bindings.sal:23-26,44-45; docs/usage.md#패턴이-맞을-때-변수-바인딩하기",
        "examples/pattern_bindings.sal", (0, "idle\nready 2\nempty\nreview\n", "")),
    Run("prototype", "mg 합의 g 환산, RAS→LPS 변환 뒤 거리 0, 보호 식별자 없는 로그를 출력한다",
        "examples/prototype.sal:22-23; docs/usage.md#빌드하고-예제-실행하기 (1 g, 0 mm, accepted)",
        "examples/prototype.sal", (0, "1 g\n0 mm\naccepted\n", "")),
    Run("reply-balance-negative", "END에서 멈추고 (1-2)*100/3을 0 방향으로 버린 -33을 돌려준다. 반환값은 종료 코드가 아니다",
        "examples/reply_balance.sal:9-11; docs/usage.md:1395 (negative.txt 행)",
        "examples/reply_balance.sal", (0, "replies 3, total -1\n", "result i32:-33\n"),
        stdin=b"ACK\r\nNAK\nNAK\nEND\nACK\n", flags=("--trace-result",)),
    Run("reply-balance-zero", "ACK와 NAK가 상쇄되면 0을 돌려준다",
        "examples/reply_balance.sal:11; docs/usage.md:1396 (zero.txt 행)",
        "examples/reply_balance.sal", (0, "replies 2, total 0\n", "result i32:0\n"),
        stdin=b"ACK\nNAK\nEND\n", flags=("--trace-result",)),
    Run("reply-balance-ack", "ACK 한 줄은 100을 돌려준다",
        "examples/reply_balance.sal:11,20", "examples/reply_balance.sal", (0, "replies 1, total 1\n", "result i32:100\n"),
        stdin=b"ACK\n", flags=("--trace-result",)),
    Run("reply-balance-none", "응답이 없으면 나눗셈 전에 pre 위치(29:5)에서 계약 위반으로 멈춘다",
        "examples/reply_balance.sal:11-12; docs/usage.md:1397 (none.txt 행)",
        "examples/reply_balance.sal",
        (1, "replies 0, total 0\n", "examples/reply_balance.sal:29:5: [E_RUNTIME] precondition failed in `balance`\n"),
        stdin=b"END\n", flags=("--trace-result",)),
    Run("string-patterns", "문자열 리터럴 패턴·가드·대소문자 구분으로 응답을 분류한다",
        "examples/string_patterns.sal:20-25,43-44; docs/usage.md#문자열-패턴으로-응답-분류하기",
        "examples/string_patterns.sal", (0, "accepted\nretry\nhold\nunknown\nempty\nskipped\n", "")),
    Run("temperature", "온도점과 온도 차이를 구별해 출력하고 273.15 K를 0 Cel로 읽는다",
        "examples/temperature.sal:7-10,22-23; docs/usage.md#절대-온도와-온도-차이-계산하기",
        "examples/temperature.sal", (0, "25 Cel\n77 [degF]\n5 K\n0 Cel\n", "")),
    Run("timeout-deadline-first", "기한 3에 스코프를 취소하고 자식 가드를 해제한 뒤 timeout을 쓴다. 자식의 late는 없다",
        "docs/usage.md#가상-시계로-타임아웃-재현하기 (audit:drop-child, timeout)",
        "examples/timeout.sal", (0, "timeout\n", "audit:drop-child\n"),
        flags=("--schedule", "deadline-first"), merged="audit:drop-child\ntimeout\n"),
    Run("timeout-deadline-first-trace", "clock tick=3의 취소, 가드 감사, timeout 출력, clock tick=5, result unit 순서다",
        "docs/usage.md#가상-시계로-타임아웃-재현하기 (추적 설명 단락)",
        "examples/timeout.sal",
        (0, "timeout\n",
         "task=0 timer op=deadline tick=3\ntask=0 spawn child=1\ntask=0 await-suspend op=join\n"
         "task=1 await-suspend op=sleep\ntask=1 timer op=sleep tick=5\nclock tick=3\ntask=0 cancel tick=3\n"
         "task=0 wake op=join reason=cancel\ntask=1 wake op=sleep reason=cancel\ntask=0 await-suspend op=join\n"
         "audit:drop-child\ntask=1 finish reason=cancel\ntask=0 wake op=join\ntask=0 join\n"
         "task=0 await-suspend op=sleep\ntask=0 timer op=sleep tick=5\nclock tick=5\ntask=0 wake op=sleep\n"
         "task=0 finish\nresult unit\n"),
        flags=("--schedule", "deadline-first", "--trace-tasks", "--trace-result"),
        merged="task=0 timer op=deadline tick=3\ntask=0 spawn child=1\ntask=0 await-suspend op=join\n"
               "task=1 await-suspend op=sleep\ntask=1 timer op=sleep tick=5\nclock tick=3\ntask=0 cancel tick=3\n"
               "task=0 wake op=join reason=cancel\ntask=1 wake op=sleep reason=cancel\ntask=0 await-suspend op=join\n"
               "audit:drop-child\ntask=1 finish reason=cancel\ntask=0 wake op=join\ntask=0 join\ntimeout\n"
               "task=0 await-suspend op=sleep\ntask=0 timer op=sleep tick=5\nclock tick=5\ntask=0 wake op=sleep\n"
               "task=0 finish\nresult unit\n"),
    Run("traceability", "추적 속성이 붙은 함수도 보통 함수로 실행한다",
        "examples/traceability.sal:10,30-31", "examples/traceability.sal", (0, "true\n", "")),
    Run("traceability-project", ".salproj를 대상으로 주면 entry를 실행한다",
        "docs/usage.md#salproj로-프로그램과-검증-자료-공유하기 (실행 결과는 true다)",
        "examples/traceability.salproj", (0, "true\n", "")),
    Run("windowed-jobs-docs", "종류별 등급으로 제출한 잡의 UTF-8 바이트 수를 제출 순서로 쓴다. 마지막 줄의 개행은 없어도 된다",
        "docs/usage.md#큰-입력을-일정한-수의-잡으로-처리하기 (3, 6, 1)",
        "examples/windowed_jobs.sal", (0, "3\n6\n1\n", ""), stdin="batch|ABC\nurgent|한글\nnormal|Z".encode()),
    Run("windowed-jobs-window", "9줄 입력은 여덟 번째 제출에서 첫 결과를 회수하고 EOF에서 나머지를 제출 순서로 회수한다",
        "tools/verify.py (windowed-cpu-jobs); examples/windowed_jobs.sal:27-35",
        "examples/windowed_jobs.sal", (0, "3\n2\n3\n2\n3\n2\n3\n2\n5\n", ""),
        stdin=b"batch|one\nurgent|AB\n" * 4 + b"normal|final"),
    Run("windowed-jobs-empty", "빈 입력은 잡을 제출하지 않고 출력 없이 끝난다",
        "examples/windowed_jobs.sal:21-23", "examples/windowed_jobs.sal", QUIET),
    Run("modules-app", "다섯 모듈을 연결한 시작 소스가 열세 줄을 쓰고 센서 소멸자가 감사를 한 번씩 남긴다",
        "examples/modules/app.sal:100-103; docs/usage.md#여러-파일을-모듈로-나누어-호출하기",
        "examples/modules/app.sal", (0, APP_STDOUT, "audit:sensor 1 stopped\naudit:sensor 4 stopped\n"),
        merged=APP_MERGED),
    Run("modules-project-sender-first", ".salproj로 다른 스케줄에서 실행해도 출력과 감사가 같다",
        "docs/usage.md#여러-파일을-모듈로-나누어-호출하기 (다섯 --schedule 순서 … 출력이 같고)",
        "examples/modules/infusion.salproj", (0, APP_STDOUT, "audit:sensor 1 stopped\naudit:sensor 4 stopped\n"),
        flags=("--schedule", "sender-first")),
    Run("bag-timer-pause", "PAUSE의 속도 0은 가져온 pump/bag.sal의 나눗셈 위치로 보고하고 뒤의 FAST는 처리하지 않는다",
        "examples/bag_timer/main.sal:9-10; examples/bag_timer/pump/bag.sal:4",
        "examples/bag_timer/main.sal",
        (1, "RUN 240 min\n", "examples/bag_timer/pump/bag.sal:8:23: [E_RUNTIME] i32 division by zero\n"),
        stdin=b"RUN\r\nPAUSE\nFAST\n"),
    Run("bag-timer-project-pause", ".salproj로 연 실행은 진단에 절대 경로를 쓴다",
        "docs/usage.md#가져온-모듈의-패닉을-디버거로-재생하기 (.salproj로 빌드한 실행 파일은 진단에 절대 경로)",
        "examples/bag_timer/bag_timer.salproj",
        (1, "RUN 240 min\n", "$ROOT/examples/bag_timer/pump/bag.sal:8:23: [E_RUNTIME] i32 division by zero\n"),
        stdin=b"RUN\r\nPAUSE\nFAST\n"),
    Run("bag-timer-running", "두 운전 상태의 남은 시간을 쓰고 확인한 줄 수 2를 돌려준다",
        "examples/bag_timer/main.sal:11", "examples/bag_timer/main.sal",
        (0, "RUN 240 min\nFAST 100 min\n", "result i32:2\n"), stdin=b"RUN\nFAST\n", flags=("--trace-result",)),
    Run("bag-timer-empty", "빈 입력은 0을 돌려준다",
        "examples/bag_timer/main.sal:11", "examples/bag_timer/main.sal", (0, "", "result i32:0\n"),
        flags=("--trace-result",)),
    Run("packing-plan", "주문마다 채운 상자와 남은 낱개를 세고 마지막 상자까지 번호를 붙인다",
        "examples/language/README.md#주문별-포장-계획", "examples/language/packing_plan.sal",
        (0, "box 1\nbox 2\nbox 3\nmanual: 6 loose\n", "")),
    Run("cold-storage", "온도점을 화씨로 환산하고 온도 차이가 한도와 같으면 검토한다",
        "examples/language/README.md#냉장고-온도-기록", "examples/language/cold_storage.sal",
        (0, "end 7 Cel (44.6 [degF])\nchange 3 K\nreview true\n", "")),
    Run("inspection-log", "빈 줄을 건너뛰고 재시도를 한 번만 허용하며 END 이후를 읽지 않는다",
        "examples/language/README.md#검사-기록-분류", "examples/language/inspection_log.sal",
        (0, "accepted\nretry\nhold\nignored\nreview\ndone\n", ""),
        stdin=b"SCAN|PASS\n\nSCAN|BUSY\nSCAN|BUSY\nNOTE|OK\nSCAN|NEW\nEND\nSCAN|OK\n"),
    Run("inspection-log-eof", "CRLF 빈 줄을 건너뛰고 개행이 없는 마지막 레코드를 분류한다",
        "examples/language/inspection_log.sal:8-13,28-45", "examples/language/inspection_log.sal",
        (0, "accepted\ndone\n", ""), stdin=b"\r\nSCAN|OK"),
    Run("vital-monitor", "범위 타입·온도·혈압·의료 코드·PHI 비노출 감사와 세션 소멸자를 세 엔진에서 대조한다",
        "examples/vital_monitor/README.md", "examples/vital_monitor/main.sal",
        (0, "bounds hr=ok spo2=ok\nbounds hr=rejected spo2=rejected\n"
            "codes loinc=8867-4 snomed=22298006 kcd9=I21.9\n"
            "temp 38.8 Cel (101.84 [degF]) delta=2 K\nBED-01: normal\n"
            "BED-02: critical (score=13, high-aggregate-score)\n",
         "audit:bed=BED-01 alert=normal\naudit:bed=BED-02 alert=critical\naudit:session-closed:ICU-A\n")),
    Run("lab-pipeline", "제네릭 구조체·Vec 필터링·파이프·튜플·옵션·희석 농도 단위를 세 엔진에서 대조한다",
        "examples/lab_pipeline/README.md", "examples/lab_pipeline/main.sal",
        (0, "SPEC-101[STAT, repeats=1]\ndilution 2 mg/mL, reagent 0.25 mg\n"
            "batch#42 valid=3 mean=96 (qc-passed)\nfirst-after-cal 44\n", "")),
    Run("ct-registration", "RAS->LPS 좌표 변환·슬라이스 촬영 범위·랜드마크 QC를 세 엔진에서 대조한다",
        "examples/ct_registration/README.md", "examples/ct_registration/main.sal",
        (0, "registration-error 0.5 mm\nwithin-1mm true\nscan-span 30 cm\n"
            "qc: passed\nqc: failed at landmark#2 (2.5 mm)\n", "")),
    Run("hl7-triage", "HL7 파싱·PHI 격리·병렬 CPU 잡·가상 시계 기한 취소를 세 엔진에서 대조한다",
        "examples/hl7_triage/README.md", "examples/hl7_triage/main.sal",
        (0, "MSA|AA|MSG-001\nevent ADT_A01 severity=STAT bytes=40\nMSA|AE|MSG-002\n"
            "parallel-weight 145\nsla-12ms true\ndispatch-6 completed=true delivered=2\n"
            "dispatch-3 completed=false delivered=1\n",
         "audit:ack:AA:MSG-001\naudit:ack:AE:MSG-002\naudit:dispatch-done:fast-ward\n"
         "audit:dispatch-done:slow-archive\naudit:dispatch-done:fast-ward\naudit:dispatch-done:slow-archive\n")),
    Run("device-supervisor", "task::supervise 재시작 한도·Arc 설정 공유·가상 시계·RAII 잠금 해제를 세 엔진에서 대조한다",
        "examples/device_supervisor/README.md", "examples/device_supervisor/main.sal",
        (0, "sensor-try dev=101 attempt=1 tick=0\non-fail attempt=1 tick=0\nlock-release dev=101 attempt=1\n"
            "sensor-try dev=101 attempt=2 tick=0\non-fail attempt=2 tick=0\nlock-release dev=101 attempt=2\n"
            "sensor-try dev=101 attempt=3 tick=0\nsensor-recovered dev=101 attempt=3\nlock-release dev=101 attempt=3\n"
            "transient=RECOVERED tries=3\non-fail attempt=1 tick=2\nlock-release dev=102 attempt=1\n"
            "on-fail attempt=2 tick=4\nlock-release dev=102 attempt=2\non-fail attempt=3 tick=6\n"
            "lock-release dev=102 attempt=3\nburst=SAFE_MODE_ESCALATED tries=3\n"
            "on-fail attempt=1 tick=21\nlock-release dev=103 attempt=1\n"
            "on-fail attempt=2 tick=36\nlock-release dev=103 attempt=2\n"
            "spaced-recovered dev=103 attempt=3\nlock-release dev=103 attempt=3\nspaced=RECOVERED tries=3\n",
         "audit:supervisor fault attempt=1 tick=0\naudit:supervisor fault attempt=2 tick=0\n"
         "audit:supervisor fault attempt=1 tick=2\naudit:supervisor fault attempt=2 tick=4\n"
         "audit:supervisor fault attempt=3 tick=6\naudit:supervisor fault attempt=1 tick=21\n"
         "audit:supervisor fault attempt=2 tick=36\n")),
    Run("med-coding", "런타임 용어 코드 파싱·concept/impl 제네릭 다형성·#[derive(Clone)]을 세 엔진에서 대조한다",
        "examples/med_coding/README.md", "examples/med_coding/main.sal",
        (0, "valid-bundle=4/4\ninvalid-bundle=0/4\nkcd8-E11.9=true\n"
            "LOINC:weight=6:URGENT\nKCD:weight=6:URGENT\nSNOMED:weight=9:URGENT\n"
            "total-risk=21 tier=HIGH\nclone-preserved=true\n",
         "audit:coding-bundle order=ORD-2026-01 passed=4/4 status=ACCEPTED\n"
         "audit:coding-bundle order=ord#bad passed=0/4 status=REJECTED\n")),
    Run("telemetry-frame", "선형 소유 Bytes 코덱·체크섬 변조 거부·[i32; 4] 파형 창 통계를 세 엔진에서 대조한다",
        "examples/telemetry_frame/README.md", "examples/telemetry_frame/main.sal",
        (0, "encoded bytes=11 checksum=5\ndecoded sensor=4102 seq=17 mv=1240 spo2=98\n"
            "tampered=BAD_CHECKSUM\nwaveform amp=230 avg=1260 saturated=false\n", "")),
    Run("infusion-pump", "복합 UCUM 용량 계산·DERS 가드레일·상태 머신 불법 전이 거부·RAII 밸브 클램프를 세 엔진에서 대조한다",
        "examples/infusion_pump/README.md", "examples/infusion_pump/main.sal",
        (0, "valve-clamped ch=1\nch1=COMPLETED:WITHIN_LIMITS:final=STOPPED\n"
            "valve-clamped ch=2\nch2=COMPLETED:SOFT_LIMIT_WARNING:final=STOPPED\n"
            "valve-clamped ch=3\nch3=BLOCKED:HARD_LIMIT_BLOCKED:state=PRIMED\n"
            "unprimed-start=NOT_PRIMED\n",
         "audit:pump ch=1 started rate=70 mL/h verdict=WITHIN_LIMITS\n"
         "audit:pump ch=2 started rate=160 mL/h verdict=SOFT_LIMIT_WARNING\n"
         "audit:pump ch=3 blocked rate=450 mL/h verdict=HARD_LIMIT_BLOCKED\n")),
    Run("dicom-deid", "DICOM UID·SOP 화이트리스트·PS3.15 Phi 비식별화·Part 10 프리앰블 검증을 세 엔진에서 대조한다",
        "examples/dicom_deid/README.md", "examples/dicom_deid/main.sal",
        (0, "part10 bytes=132 magic-ok=true\nct-ingest=SUBJ-1042:CT:EVRLE:2023:INGESTED\n"
            "bad-uid=INVALID_STUDY_UID\n",
         "audit:dicom-deid subject=SUBJ-1042 mod=CT ts=EVRLE status=INGESTED\n")),
    Run("pacs-router", "DICOM AE Title·MWL 처방 대조·C-STORE 감시 재시도·다중 PACS 병행 팬아웃을 세 엔진에서 대조한다",
        "examples/pacs_router/README.md", "examples/pacs_router/main.sal",
        (0, "routed acc=ACC-2026-501 from=CT_ER_01 to=AI_STROKE,PACS_MAIN imgs=180\n"
            "assoc-release aet=AI_STROKE attempt=1\nassoc-release aet=AI_STROKE attempt=2\n"
            "cstore-retry ok=true tries=2\nassoc-release aet=PACS_BACKUP attempt=1\n"
            "assoc-release aet=PACS_BACKUP attempt=2\ncstore-down ok=false tries=2\n"
            "fanout-6 all=true delivered=2\nfanout-3 all=false delivered=1\nmismatch=MODALITY_MISMATCH\n",
         "audit:pacs-cstore-retry attempt=1 tick=0\naudit:pacs-cstore-ok aet=AI_STROKE attempt=2\n"
         "audit:pacs-cstore-retry attempt=1 tick=2\naudit:pacs-cstore-retry attempt=2 tick=4\n"
         "audit:pacs-fanout-done aet=AI_STROKE\naudit:pacs-fanout-done aet=PACS_MAIN\n"
         "audit:pacs-fanout-done aet=AI_STROKE\n")),
    Run("embedded-pid", "순수 스칼라 임베디드 PID 온도 제어 커널 4틱 폐루프 요약 출력과 반환값 0을 세 엔진에서 대조한다",
        "examples/embedded_pid/README.md", "examples/embedded_pid/main.sal",
        (0, "pid-cycle ticks=4 overtemp-cutoff=true recovery=true status=0\n", "result i32:0\n"),
        flags=("--trace-result",)),
    Run("embedded-pid-output", "임베디드 PID 커널의 기본 실행 표준 출력 요약을 세 엔진에서 대조한다",
        "examples/embedded_pid/README.md", "examples/embedded_pid/main.sal",
        (0, "pid-cycle ticks=4 overtemp-cutoff=true recovery=true status=0\n", "")),
    Run("embedded-pid-cutoff", "libsalus_rt.a 없이 링크되는 무런타임 과온 차단 워치독 커널의 반환값 0을 세 엔진에서 대조한다",
        "examples/embedded_pid/README.md", "examples/embedded_pid/standalone_cutoff.sal",
        (0, "", "result i32:0\n"), flags=("--trace-result",)),
    Run("clinical-math-lib", "임상 약동학·체표면적·신기능 라이브러리 패키지 진입점의 반환값 0을 세 엔진에서 대조한다",
        "examples/clinical_math_lib/README.md", "examples/clinical_math_lib/demo.sal",
        (0, "", "result i32:0\n"), flags=("--trace-result",)),
    Run("audit-stream-cli", "표준입력 파이프 감사 스트림 필터·집계 CLI를 세 엔진에서 대조한다",
        "examples/audit_stream_cli/README.md", "examples/audit_stream_cli/main.sal",
        (0, "ESCALATE VENT-02 ALARM/CRIT apnea-15s\nARCHIVE PUMP-01 ACCESS/INFO ok\n"
            "REJECT malformed\nSUMMARY total=3 escalate=1 warn=0 archive=1 reject=1\n",
         "audit:audit.stream.summary SUMMARY total=3 escalate=1 warn=0 archive=1 reject=1\n"),
        stdin=b"ALARM|CRIT|VENT-02|apnea-15s\nACCESS|INFO|PUMP-01|ok\nBADLINE\nEND\n"),
    Run("report-vault", "SLVR v2 바이너리 임상 리포트 직렬화·IEEE CRC-32·비트/교환/상쇄 변조 탐지를 세 엔진에서 대조한다",
        "examples/report_vault/README.md", "examples/report_vault/main.sal",
        (0, "packed=true bytes=61 verified=true\n"
            "tamper-rejected=true swap-rejected=true cancel-rejected=true\n", "")),
    Run("signal-batch", "우선순위 병렬 CPU 워커 풀과 비동기 기준선 보정 배치를 세 엔진에서 대조한다",
        "examples/signal_batch/README.md", "examples/signal_batch/main.sal",
        (0, "batch ppg=30(NORMAL) ward=450(WARN) icu=880(CRITICAL) offset=15\n",
         "audit:signal.batch.done batch ppg=30(NORMAL) ward=450(WARN) icu=880(CRITICAL) offset=15\n")),
    Run("med-ops-tui", "med.ops 격리 영상 조정 TUI의 확인 게이트·유휴 잠금·비-PHI 감사를 세 엔진에서 대조한다",
        "examples/med_ops_tui/README.md", "examples/med_ops_tui/main.sal",
        (0, "MED.OPS TUI case=CASE-PROXY-01\n"
            "[WARN QUARANTINE] sel=0 IMAGE=IMG-ACC-101(CT) | ORDER=ORD-ACC-101(CT) notice=READY\n"
            "[CONFIRM y/n] sel=0 IMAGE=IMG-ACC-101(CT) | ORDER=ORD-ACC-101(CT) notice=AWAIT_CONFIRM\n"
            "[OK ASSIGNED] sel=0 IMAGE=IMG-ACC-101(CT) | ORDER=ORD-ACC-101(CT) notice=ASSIGNED\n"
            "[LOCKED] IDLE SESSION LOCKED - CLINICAL DATA HIDDEN notice=IDLE_LOCKED\n"
            "[OK ASSIGNED] sel=0 IMAGE=IMG-ACC-101(CT) | ORDER=ORD-ACC-101(CT) notice=UNLOCKED\n",
         "audit:med.ops.assign proxy=IMG-ACC-101(CT)\n"),
        stdin=b"a\ny\nidle\nunlock\nq\n"),
    Run("icu-dashboard-tui", "중환자실 다중 베드 TUI의 경보 확인·재악화 재경보를 세 엔진에서 대조한다",
        "examples/icu_dashboard_tui/README.md", "examples/icu_dashboard_tui/main.sal",
        (0, "ICU MONITOR sel=BED-03 unacked-crit=1\n"
            "  BED-01 [OK]   (-) HR=76 SpO2=98% SBP=122\n"
            "  BED-02 [WARN] (NEW) HR=118 SpO2=94% SBP=106\n"
            "> BED-03 [CRIT] (NEW) HR=136 SpO2=89% SBP=86\n"
            "ICU MONITOR sel=BED-03 unacked-crit=0\n"
            "  BED-01 [OK]   (-) HR=76 SpO2=98% SBP=122\n"
            "  BED-02 [WARN] (NEW) HR=118 SpO2=94% SBP=106\n"
            "> BED-03 [CRIT] (ACK) HR=136 SpO2=89% SBP=86\n"
            "ICU MONITOR sel=BED-02 unacked-crit=1\n"
            "  BED-01 [OK]   (-) HR=76 SpO2=98% SBP=122\n"
            "> BED-02 [CRIT] (NEW) HR=138 SpO2=88% SBP=84\n"
            "  BED-03 [CRIT] (ACK) HR=136 SpO2=89% SBP=86\n",
         "audit:icu.alarm.ack bed=BED-03\n"),
        stdin=b"ack\nworsen\nq\n"),
    Run("viewer-state-tui", "4패널 영상 뷰어 상태 모델 TUI의 프리셋·LPS/RAS 변환·환자 맥락 가림을 세 엔진에서 대조한다",
        "examples/viewer_state_tui/README.md", "examples/viewer_state_tui/main.sal",
        (0, "[4-PANEL] ctx=CTX-PT-501 preset=SOFT(W400/L40) lps=Point3<Lps>(12 mm, -24 mm, 100 mm) ras=Point3<Ras>(-12 mm, 24 mm, 100 mm)\n"
            "[4-PANEL] ctx=CTX-PT-501 preset=LUNG(W1500/L-600) lps=Point3<Lps>(12 mm, -24 mm, 100 mm) ras=Point3<Ras>(-12 mm, 24 mm, 100 mm)\n"
            "[4-PANEL] ctx=CTX-PT-501 preset=LUNG(W1500/L-600) lps=Point3<Lps>(12 mm, -24 mm, 102.5 mm) ras=Point3<Ras>(-12 mm, 24 mm, 102.5 mm)\n"
            "[BLANKED] PATIENT CONTEXT UNVERIFIED ctx=CTX-PT-502 - CLINICAL PANELS HIDDEN\n"
            "[4-PANEL] ctx=CTX-PT-502 preset=SOFT(W400/L40) lps=Point3<Lps>(0 mm, 0 mm, 0 mm) ras=Point3<Ras>(0 mm, 0 mm, 0 mm)\n",
         "audit:viewer.context event=switch ctx=CTX-PT-502 verified=false\n"
         "audit:viewer.context event=verify ctx=CTX-PT-502 verified=true\n"),
        stdin=b"lung\nz+\nswitch\nverify\nq\n"),
    Run("hybrid-tui", "순수 Salus 하이브리드 CLI+TUI 도구의 비-TTY CLI 기본 동작을 세 엔진에서 대조한다",
        "examples/hybrid_tui/README.md", "examples/hybrid_tui/main.sal",
        (0, "deploy target=staging note=default mode=cli\n", "")),
    Run("dicom-mwl", "DICOM MWL 매칭 키(날짜 범위·한글 문자셋·와일드카드 가드)와 환자 대조를 세 엔진에서 대조한다",
        "examples/dicom_mwl/README.md", "examples/dicom_mwl/main.sal",
        (0, "MWL SOP=1.2.840.10008.5.1.4.31\n"
            "QUERY ct_range: OK matches=2\n"
            "QUERY mr_korean_prefix: OK matches=1\n"
            "QUERY exact_accession: OK matches=1\n"
            "QUERY wildcard_guard: REJECTED code=ERR_UNBOUNDED_WILDCARD\n"
            "QUERY unsupported_charset: REJECTED code=ERR_UNSUPPORTED_CHARSET\n"
            "QUERY inverted_dates: REJECTED code=ERR_INVALID_DATE_RANGE\n"
            "RECONCILE exact_match: VERIFIED sps=SPS-1001\n"
            "RECONCILE homonym_dob: REJECTED_HOMONYM_MISMATCH sps=SPS-1001\n"
            "RECONCILE missing_accession: QUARANTINED_MISSING_ACCESSION sps=SPS-1003\n"
            "RECONCILE duplicate_order: QUARANTINED_DUPLICATE_ORDER sps=SPS-1003\n"
            "RECONCILE modality_mismatch: REJECTED_MODALITY_MISMATCH sps=SPS-1004\n"
            "RECONCILE patient_id_mismatch: REJECTED_PATIENT_ID_MISMATCH sps=SPS-1004\n",
         "audit:mwl.reconcile decision=VERIFIED acc=ACC-2026-001 sps=SPS-1001\n"
         "audit:mwl.reconcile decision=REJECTED_HOMONYM_MISMATCH acc=ACC-2026-001 sps=SPS-1001\n"
         "audit:mwl.reconcile decision=QUARANTINED_MISSING_ACCESSION sps=SPS-1003\n"
         "audit:mwl.reconcile decision=QUARANTINED_DUPLICATE_ORDER acc=ACC-2026-003\n"
         "audit:mwl.reconcile decision=REJECTED_MODALITY_MISMATCH acc=ACC-2026-004 sps=SPS-1004\n"
         "audit:mwl.reconcile decision=REJECTED_PATIENT_ID_MISMATCH acc=ACC-2026-004 sps=SPS-1004\n")),
    Run("dicom-stgcmt", "DICOM Storage Commitment 영속 fsync 판정·지연 응답·부분 실패·재시작 복구를 세 엔진에서 대조한다",
        "examples/dicom_stgcmt/README.md", "examples/dicom_stgcmt/main.sal",
        (0, "STGCMT SOP=1.2.840.10008.1.20.1 INST=1.2.840.10008.1.20.1.1\n"
            "SCENARIO delayed_full_commit: phase=DELAYED_RESOLVED event=1 committed=3 failed=0 delete=ALLOW_ALL\n"
            "SCENARIO partial_failure: phase=PARTIAL_RESOLVED event=2 committed=1 failed=2 delete=HOLD\n"
            "PARTIAL_DELETE_GATE: i1=true i2=false i3=false\n"
            "SCENARIO expired_delay: phase=EXPIRED_RETRY_NEEDED event=2 committed=0 failed=3 delete=HOLD\n"
            "SCENARIO restart_full_recovery: phase=RECOVERED_AFTER_BOOT event=1 committed=3 failed=0 delete=ALLOW_ALL\n"
            "SCENARIO restart_partial_recovery: phase=RECOVERED_AFTER_BOOT event=2 committed=1 failed=2 delete=HOLD\n"
            "SCENARIO duplicate_reply: phase=DUPLICATE_IGNORED event=1 committed=3 failed=0 delete=HOLD\n",
         "audit:stgcmt.recovery phase=DELAYED_RESOLVED tx=2.25.901.1 elapsed=140\n"
         "audit:stgcmt.recovery phase=PARTIAL_RESOLVED tx=2.25.902.1 committed=1 failed=2\n"
         "audit:stgcmt.recovery phase=EXPIRED_RETRY_NEEDED tx=2.25.901.1 elapsed=350\n"
         "audit:stgcmt.recovery phase=RECOVERED_AFTER_BOOT tx=2.25.901.1 committed=3 failed=0\n"
         "audit:stgcmt.recovery phase=RECOVERED_AFTER_BOOT tx=2.25.902.1 committed=1 failed=2\n"
         "audit:stgcmt.recovery phase=DUPLICATE_IGNORED tx=2.25.901.1\n")),
    Run("fhir-ig-validator", "FHIR R4 기본 구조 통과와 KR Core IG 프로파일 위반 분리를 세 엔진에서 대조한다",
        "examples/fhir_ig_validator/README.md", "examples/fhir_ig_validator/main.sal",
        (0, "IG_PROFILE_PATIENT=http://www.hl7korea.or.kr/fhir/krcore/StructureDefinition/krcore-patient\n"
            "IG_PROFILE_VITALS=http://www.hl7korea.or.kr/fhir/krcore/StructureDefinition/krcore-vital-signs\n"
            "CASE patient_krcore_valid: class=PASS base=OK profile=OK\n"
            "CASE patient_base_ok_profile_missing_id: class=BASE_PASS_PROFILE_FAIL base=OK profile=ERR_IG_MISSING_IDENTIFIER_1_N\n"
            "CASE patient_unknown_modext: class=MODEXT_REJECTED base=ERR_MODIFIER_EXTENSION_UNSUPPORTED profile=ERR_MODIFIER_EXTENSION_UNSUPPORTED\n"
            "CASE vitals_krcore_valid: class=PASS base=OK profile=OK\n"
            "CASE vitals_base_ok_profile_non_loinc: class=BASE_PASS_PROFILE_FAIL base=OK profile=ERR_IG_LOINC_SYSTEM_REQUIRED\n"
            "CASE vitals_base_invalid_status: class=BASE_FAIL base=ERR_BASE_INVALID_OBS_STATUS profile=SKIPPED_BASE_FAILED\n",
         "audit:fhir.ig outcome=PASS profile=krcore-patient\n"
         "audit:fhir.ig outcome=BASE_PASS_PROFILE_FAIL code=ERR_IG_MISSING_IDENTIFIER_1_N profile=krcore-patient\n"
         "audit:fhir.ig outcome=MODEXT_REJECTED profile=krcore-patient\n"
         "audit:fhir.ig outcome=PASS profile=krcore-vital-signs\n"
         "audit:fhir.ig outcome=BASE_PASS_PROFILE_FAIL code=ERR_IG_LOINC_SYSTEM_REQUIRED profile=krcore-vital-signs\n"
         "audit:fhir.ig outcome=BASE_FAIL code=ERR_BASE_INVALID_OBS_STATUS profile=krcore-vital-signs\n")),
    Run("volume-3d-measure", "3D 볼륨 IPP 정렬·간격 균일성·갠트리 틸트·3D 거리/부피·LPS->RAS 변환을 세 엔진에서 대조한다",
        "examples/volume_3d_measure/README.md", "examples/volume_3d_measure/main.sal",
        (0, "STACK uniform_axial: OK\n"
            "STACK missing_slice_gap: ERR_NON_UNIFORM_SPACING\n"
            "STACK gantry_tilt_15deg: ERR_GANTRY_TILT_UNSUPPORTED\n"
            "STACK non_monotonic_ipp: ERR_NON_MONOTONIC_IPP\n"
            "MEASURE dist_3_4_12: 13 mm\n"
            "FRAME lps_to_ras: Point3<Ras>(-3 mm, -4 mm, 12 mm)\n"
            "MEASURE lesion_volume: 1.25 mL\n",
         "audit:vol.geometry status=OK\n"
         "audit:vol.geometry status=ERR_NON_UNIFORM_SPACING\n"
         "audit:vol.geometry status=ERR_GANTRY_TILT_UNSUPPORTED tilt=15\n"
         "audit:vol.geometry status=ERR_NON_MONOTONIC_IPP\n")),
    Run("dicom-mpps", "DICOM MPPS N-CREATE/N-SET 상태 전이·중복·순서 오류·종결 불변성·완료 게이트를 세 엔진에서 대조한다",
        "examples/dicom_mpps/README.md", "examples/dicom_mpps/main.sal",
        (0, "MPPS SOP=1.2.840.10008.3.1.2.3.3\n"
            "SCENARIO create_in_progress: uid=2.25.99.1001 dicom=0x0000 code=CREATED_IN_PROGRESS next=IN_PROGRESS verdict=ACCEPT phi=REDACTED\n"
            "SCENARIO duplicate_create: uid=2.25.99.1001 dicom=0x0111 code=DUP_CREATE_REJECTED next=IN_PROGRESS verdict=REJECT phi=REDACTED\n"
            "SCENARIO update_in_progress: uid=2.25.99.1001 dicom=0x0000 code=UPDATED_IN_PROGRESS next=IN_PROGRESS verdict=ACCEPT phi=REDACTED\n"
            "SCENARIO complete_without_series: uid=2.25.99.1001 dicom=0x0106 code=COMPLETE_REQUIRES_SERIES next=IN_PROGRESS verdict=REJECT phi=REDACTED\n"
            "SCENARIO complete_normal: uid=2.25.99.1001 dicom=0x0000 code=TRANSITION_COMPLETED next=COMPLETED verdict=ACCEPT phi=REDACTED\n"
            "SCENARIO mutate_after_completed: uid=2.25.99.1001 dicom=0x0110 code=TERMINAL_IMMUTABLE next=COMPLETED verdict=REJECT phi=REDACTED\n"
            "SCENARIO out_of_order_set: uid=2.25.99.1002 dicom=0x0112 code=OUT_OF_ORDER_NO_SUCH_OBJECT next=NONE verdict=REJECT phi=REDACTED\n"
            "SCENARIO discontinue_no_reason: uid=2.25.99.1002 dicom=0x0120 code=DISCONTINUE_REQUIRES_REASON next=IN_PROGRESS verdict=REJECT phi=REDACTED\n"
            "SCENARIO discontinue_normal: uid=2.25.99.1002 dicom=0x0000 code=TRANSITION_DISCONTINUED next=DISCONTINUED verdict=ACCEPT phi=REDACTED\n",
         "")),
    Run("fhirpath-subset", "FHIRPath 3치 논리·빈 컬렉션 전파·미지원 연산 fail-closed 진단·깊이 상한을 세 엔진에서 대조한다",
        "examples/fhirpath_subset/README.md", "examples/fhirpath_subset/main.sal",
        (0, "FHIRPATH_SUBSET max_depth=16\n"
            "CASE obs6_pass: expr=obs-6 value=TRUE diag=OK\n"
            "CASE obs6_conflict: expr=obs-6 value=FALSE diag=OK\n"
            "CASE obs7_conflict: expr=obs-7 value=FALSE diag=OK\n"
            "CASE kr_bp_pass: expr=kr-bp-2comp value=TRUE diag=OK\n"
            "CASE implies_false_empty: expr=vital-positive value=TRUE diag=OK\n"
            "CASE empty_propagation: expr=empty-cmp-gt value=EMPTY diag=OK\n"
            "CASE unsupported_resolve: expr=obs-6 value=ERROR diag=ERR_FP_UNSUPPORTED_OP\n"
            "CASE unsupported_memberOf: expr=obs-6 value=ERROR diag=ERR_FP_UNSUPPORTED_OP\n"
            "CASE unsupported_matches: expr=obs-6 value=ERROR diag=ERR_FP_UNSUPPORTED_OP\n"
            "CASE depth_limit_exceeded: expr=obs-6 value=ERROR diag=ERR_FP_DEPTH_LIMIT\n",
         "")),
    Run("fhir-r5-compat", "FHIR R4 vs R5 버전 협상·대표 리소스 차이·R4 불변성 보존·modifierExtension 차단을 세 엔진에서 대조한다",
        "examples/fhir_r5_compat/README.md", "examples/fhir_r5_compat/main.sal",
        (0, "FHIR_COMPAT r4=true r5=true\n"
            "CASE medreq_r4_ok: type=MedicationRequest ver=4.0.1->4.0.1 impact=R4_INVARIANT_PRESERVED diag=OK status=ACCEPT\n"
            "CASE medreq_r5_ok: type=MedicationRequest ver=5.0.0->5.0.0 impact=R5_BREAKING_SCHEMA_OK diag=OK status=ACCEPT\n"
            "CASE medreq_cross_version_reject: type=MedicationRequest ver=4.0.1->5.0.0 impact=VERSION_REJECTED diag=ERR_FHIR_VERSION_MISMATCH status=REJECT\n"
            "CASE medreq_r5_wrong_shape: type=MedicationRequest ver=5.0.0->5.0.0 impact=BREAKING_FIELD_MISMATCH diag=ERR_MEDREQ_SHAPE_MISMATCH status=REJECT\n"
            "CASE diagreport_r5_legacy_field: type=DiagnosticReport ver=5.0.0->5.0.0 impact=BREAKING_FIELD_MISMATCH diag=ERR_DIAGREPORT_STUDY_MISMATCH status=REJECT\n"
            "CASE obs_r5_field_in_r4: type=Observation ver=4.0.1->4.0.1 impact=R5_ONLY_FIELD_IN_R4 diag=ERR_R5_FIELD_IN_R4 status=REJECT\n"
            "CASE patient_r5_core_compat: type=Patient ver=5.0.0->5.0.0 impact=COMPATIBLE_R4_R5 diag=OK status=ACCEPT\n"
            "CASE unknown_version_r4b: type=Patient ver=4.3.0->4.0.1 impact=VERSION_REJECTED diag=ERR_FHIR_VERSION_UNSUPPORTED status=REJECT\n"
            "CASE modext_rejected_r5: type=Patient ver=5.0.0->5.0.0 impact=BLOCKED_MODEXT diag=ERR_MODEXT_REJECTED status=REJECT\n",
         "")),
    Run("hospital-gateway", "stdlib/salus/(hl7,fhir,json,workflow,crypto) 기반 HL7->FHIR Secret<str>/PatientId 가명화·비식별 변환과 전이 정책 요약을 MIR·네이티브에서 대조한다",
        "examples/hospital_gateway/README.md", "examples/hospital_gateway/main.sal",
        (0, "fhir=Patient/pat-c572a3e7d896e1f6691de003bcfa18ff(male) audit_res=Patient/pat-c572a3e7d896e1f6691de003bcfa18ff phi_mrn=true\n"
            "idem=3:HIS|7:ADT^A01|10:MSG-GW-001 start=true finish=true reopen=false backoff_ms=1000\n",
            "audit:gw.ingest ctrl=MSG-GW-001 type=ADT^A01 fhir_id=pat-c572a3e7d896e1f6691de003bcfa18ff\n"),
        engines=("mir", "native"), partial=AST_FROZEN_PHASE3),
    Run("p0-panic-cleanup", "피호출 함수의 단언 실패 뒤 두 가드를 안쪽부터 한 번씩 해제하고 호출자의 다음 문장을 건너뛴다",
        "spec/p0-hazards.md (HZ-P0-06); docs/usage.md:52; tools/verify.py (panic-cleanup)",
        "tests/run/p0-panic-cleanup.sal",
        (1, "begin\n", "audit:worker\naudit:caller\ntests/run/p0-panic-cleanup.sal:10:5: [E_RUNTIME] assertion failed\n"),
        merged="begin\naudit:worker\naudit:caller\ntests/run/p0-panic-cleanup.sal:10:5: [E_RUNTIME] assertion failed\n"),
    Run("p0-optional-chain", "None에서 첨자 인자의 단언을 건너뛰고 Some에서 원래 배열 값 7을 읽는다",
        "spec/p0-hazards.md (HZ-P0-13); tools/verify.py (optional-chain)", "tests/run/p0-optional-chain.sal", (0, "", "")),
    Run("p0-unit-alias", "mcg의 값과 단위는 ug로 읽은 값과 같다",
        "spec/p0-hazards.md (HZ-P0-10); tools/verify.py (unit-alias)", "tests/run/p0-unit-alias.sal", (0, "", "")),
    Run("p0-nan-min-max", "min/max가 양쪽 NaN을 전파하고 유한한 두 값의 경계를 선택한다",
        "spec/p0-hazards.md (HZ-P0-08); tools/verify.py (nan-min-max)", "tests/run/p0-nan-min-max.sal", (0, "", "")),
    Run("p0-explicit-discard", "동기 Result 호출은 이루어지고, 퓨처는 본문 실행 없이 준비한 소유자를 정리한다",
        "spec/p0-hazards.md (HZ-P0-09); tools/verify.py (explicit-discard)", "tests/run/p0-explicit-discard.sal",
        (0, "result\nfunction argument\nfuture capture\nreceiver\nmethod argument\nclosure argument\ndone\n",
         "audit:sync body\naudit:result\naudit:function argument\naudit:future capture\naudit:method argument\n"
         "audit:receiver\naudit:closure argument\n"),
        merged="result\naudit:sync body\naudit:result\nfunction argument\naudit:function argument\n"
               "future capture\naudit:future capture\nreceiver\nmethod argument\naudit:method argument\n"
               "audit:receiver\nclosure argument\naudit:closure argument\ndone\n"),
)

# ----- 정적 진단으로 거부되는 소스 ----------------------------------------------------------------------
# 구현되면 아래 사례가 실패한다. 그때 설계 문서·위해 표와 대조해 기대값을 새 동작으로 갱신하는 검토 신호로 쓴다.


class Reject(NamedTuple):
    id: str
    pins: str
    basis: str
    target: str
    expect: Outcome
    commands: Tuple[str, ...] = STATIC  # build는 산출물을 남기지 않아야 한다.


REJECTS = (
    Reject("p0-unused-result", "동기 Result를 쓰지 않고 버리면 정적으로 거부한다",
           "spec/p0-hazards.md (HZ-P0-09)", "tests/ui/p0-unused-result.sal",
           (1, "", "tests/ui/p0-unused-result.sal:6:5: [E_TYPE] unused Result; handle it or bind it with `let _ =`\n")),
    Reject("p0-unused-owned-future", "소유 퓨처를 쓰지 않고 버리면 정적으로 거부한다",
           "spec/p0-hazards.md (HZ-P0-09)", "tests/ui/p0-unused-owned-future.sal",
           (1, "", "tests/ui/p0-unused-owned-future.sal:4:5: [E_TYPE] unused owned future; await it or bind it with `let _ =`\n")),
    Reject("p0-unused-async-call", "직접 비동기 호출을 명시 없이 버리면 정적으로 거부한다",
           "spec/p0-hazards.md (HZ-P0-09)", "tests/ui/p0-unused-async-call.sal",
           (1, "", "tests/ui/p0-unused-async-call.sal:6:5: [E_TYPE] `pending` is an async function; await the call directly "
                   "(`pending(...).await`) or spawn it in a task scope, this call does not produce a storable future\n")),
    Reject("design-infusion-rate", "설계 전용 예제의 DoseError 열거형에 붙은 derive를 거부한다",
           "docs/usage.ko.md (주입 속도 예제)", "examples/infusion_rate.sal",
           (1, "", "examples/infusion_rate.sal:31:10: [E_SYNTAX] #[derive(...)] is only allowed on struct declarations\n"),
           STATIC + ("fmt --check",)),
    Reject("design-radiology-gateway", "설계 전용 예제에서 로컬 모듈이 아닌 med.hl7.v2.v251의 별칭을 거부한다",
           "docs/usage.ko.md (영상 게이트웨이 예제)", "examples/radiology_gateway.sal",
           (1, "", "examples/radiology_gateway.sal:45:27: [E_MODULE_UNSUPPORTED] import aliases are only supported "
                   "for local modules\n"), STATIC + ("fmt --check",)),
    Reject("design-viewer-4panel", "설계 전용 예제의 ViewerError 열거형에 붙은 derive를 거부한다",
           "docs/usage.ko.md (4패널 뷰어 예제)", "examples/viewer_4panel.sal",
           (1, "", "examples/viewer_4panel.sal:26:10: [E_SYNTAX] #[derive(...)] is only allowed on struct declarations\n"),
           STATIC + ("fmt --check",)),
    Reject("p0-forbidden-unit", "cc를 원래 위치에서 E_UNIT으로 거부하고 mL을 제시한다",
           "spec/p0-hazards.md (HZ-P0-10); tools/verify.py (forbidden-unit)", "tests/ui/p0-forbidden-unit.sal",
           (1, "", "tests/ui/p0-forbidden-unit.sal:5:18: [E_UNIT] forbidden unit abbreviation 'cc' "
                   "at character 1 of unit 'cc'; use 'mL' instead\n")),
    Reject("p0-integer-unit", "HZ-P0-12: i32 정수 단위를 읽고 나머지가 손실될 환산을 거부한다",
           "spec/p0-hazards.md (HZ-P0-12); tools/verify.py (integer-unit-loss)", "tests/ui/p0-integer-unit.sal",
           (1, "", "tests/ui/p0-integer-unit.sal:5:13: [E_UNIT] cannot convert i32[ms] to i32[s] with `as`: "
                   "integer unit conversion would divide and could lose a remainder\n")),
)

# ----- 가져오는 모듈 ----------------------------------------------------------------------------------


class Library(NamedTuple):
    id: str
    pins: str
    basis: str
    target: str
    project: str      # check --library --project PROJECT TARGET은 (0, "", "")이어야 한다.
    alone: Outcome    # 프로젝트 없이 check TARGET만 줬을 때(모듈 뿌리가 TARGET의 디렉터리)


NOT_FOUND = ("{0}:2:8: [E_MODULE_NOT_FOUND] cannot read module `{1}` from `{2}`; local modules are found relative "
             "to the directory of the entry source\n")
NO_MAIN = "{0}:1:1: [E_NAME] the program has no entry point; add `fn main() {{ ... }}`\n"
INFUSION = "examples/modules/infusion.salproj"
BAG = "examples/bag_timer/bag_timer.salproj"
DICOM = "examples/dicom/dicom.salproj"
VITAL = "examples/vital_monitor/vital_monitor.salproj"
LAB = "examples/lab_pipeline/lab_pipeline.salproj"
CTREG = "examples/ct_registration/ct_registration.salproj"
HL7 = "examples/hl7_triage/hl7_triage.salproj"
SUPERVISOR = "examples/device_supervisor/device_supervisor.salproj"
MEDCOD = "examples/med_coding/med_coding.salproj"
TELEMETRY = "examples/telemetry_frame/telemetry_frame.salproj"
PUMP = "examples/infusion_pump/infusion_pump.salproj"
DEID = "examples/dicom_deid/dicom_deid.salproj"
PACS = "examples/pacs_router/pacs_router.salproj"
PID = "examples/embedded_pid/embedded_pid.salproj"
PKLIB = "examples/clinical_math_lib/clinical_math_lib.salproj"
AUDCLI = "examples/audit_stream_cli/audit_stream_cli.salproj"
MLLP = "examples/mllp_bridge/mllp_bridge.salproj"
VAULT = "examples/report_vault/report_vault.salproj"
SIGBATCH = "examples/signal_batch/signal_batch.salproj"
MEDOPS_TUI = "examples/med_ops_tui/med_ops_tui.salproj"
ICU_TUI = "examples/icu_dashboard_tui/icu_dashboard_tui.salproj"
VIEWER_TUI = "examples/viewer_state_tui/viewer_state_tui.salproj"
DICOM_MWL = "examples/dicom_mwl/dicom_mwl.salproj"
DICOM_STGCMT = "examples/dicom_stgcmt/dicom_stgcmt.salproj"
FHIR_IG = "examples/fhir_ig_validator/fhir_ig_validator.salproj"
VOL3D = "examples/volume_3d_measure/volume_3d_measure.salproj"
DICOM_MPPS = "examples/dicom_mpps/dicom_mpps.salproj"
FHIRPATH_SUBSET = "examples/fhirpath_subset/fhirpath_subset.salproj"
FHIR_R5_COMPAT = "examples/fhir_r5_compat/fhir_r5_compat.salproj"
HOSPITAL_GATEWAY = "examples/hospital_gateway/hospital_gateway.salproj"
HYBRID_TUI = "examples/hybrid_tui/hybrid_tui.salproj"
DICOM_MODULE_NOT_FOUND = NOT_FOUND.replace(":2:8:", ":6:8:")

LIBRARIES = (
    Library("dose-limit", "파일 하나로 주면 dose.round를 dose/dose/round.sal에서 찾아 실패한다",
            "docs/usage.md:167", "examples/modules/dose/limit.sal", INFUSION,
            (1, "", NOT_FOUND.format("examples/modules/dose/limit.sal", "dose.round",
                                     "examples/modules/dose/dose/round.sal"))),
    Library("dose-order", "가져오는 모듈이 없고 main·#[test]도 없어 단독 check는 진입점 없음이다",
            "docs/usage.md:307 (진입점 없는 모듈은 check --library)", "examples/modules/dose/order.sal", INFUSION,
            (1, "", NO_MAIN.format("examples/modules/dose/order.sal"))),
    Library("dose-pump", "단독 check는 dose.rate를 dose/dose/rate.sal에서 찾아 실패한다",
            "docs/usage.md:167", "examples/modules/dose/pump.sal", INFUSION,
            (1, "", NOT_FOUND.format("examples/modules/dose/pump.sal", "dose.rate", "examples/modules/dose/dose/rate.sal"))),
    Library("dose-rate", "문서가 예로 든 rate.sal 단독 검사의 E_MODULE_NOT_FOUND다",
            "docs/usage.md:167 (dose/dose/round.sal을 찾지 못해 E_MODULE_NOT_FOUND)", "examples/modules/dose/rate.sal",
            INFUSION, (1, "", NOT_FOUND.format("examples/modules/dose/rate.sal", "dose.round",
                                               "examples/modules/dose/dose/round.sal"))),
    Library("dose-round", "#[test]가 있는 파일은 main 없이도 단독 check를 통과한다",
            "docs/usage.md:245 (테스트 파일에는 main을 생략할 수 있다)", "examples/modules/dose/round.sal", INFUSION, QUIET),
    Library("pump-bag", "가져오는 모듈이 없고 main·#[test]도 없어 단독 check는 진입점 없음이다",
            "examples/bag_timer/pump/bag.sal:1", "examples/bag_timer/pump/bag.sal", BAG,
            (1, "", NO_MAIN.format("examples/bag_timer/pump/bag.sal"))),
    Library("pump-settings", "가져오는 모듈이 없고 main·#[test]도 없어 단독 check는 진입점 없음이다",
            "examples/bag_timer/pump/settings.sal:1", "examples/bag_timer/pump/settings.sal", BAG,
            (1, "", NO_MAIN.format("examples/bag_timer/pump/settings.sal"))),
    Library("dicom-dataset", "연결된 데이터셋 코덱은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/dicom/README.md", "examples/dicom/dicom/dataset.sal", DICOM,
            (1, "", DICOM_MODULE_NOT_FOUND.format("examples/dicom/dicom/dataset.sal", "dicom.wire",
                                                 "examples/dicom/dicom/dicom/wire.sal"))),
    Library("dicom-dimse", "연결된 명령 코덱은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/dicom/README.md", "examples/dicom/dicom/dimse.sal", DICOM,
            (1, "", DICOM_MODULE_NOT_FOUND.format("examples/dicom/dicom/dimse.sal", "dicom.wire",
                                                 "examples/dicom/dicom/dicom/wire.sal"))),
    Library("dicom-qr", "Q/R 연결 흐름 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/dicom/README.md", "examples/dicom/dicom/qr.sal", DICOM,
            (1, "", DICOM_MODULE_NOT_FOUND.format("examples/dicom/dicom/qr.sal", "dicom.wire",
                                                 "examples/dicom/dicom/dicom/wire.sal"))),
    Library("dicom-qr-command", "Q/R 명령 코덱 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/dicom/README.md", "examples/dicom/dicom/qr_command.sal", DICOM,
            (1, "", DICOM_MODULE_NOT_FOUND.format("examples/dicom/dicom/qr_command.sal", "dicom.ul",
                                                 "examples/dicom/dicom/dicom/ul.sal"))),
    Library("dicom-query", "식별자와 보관소 색인 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/dicom/README.md", "examples/dicom/dicom/query.sal", DICOM,
            (1, "", DICOM_MODULE_NOT_FOUND.format("examples/dicom/dicom/query.sal", "dicom.wire",
                                                 "examples/dicom/dicom/dicom/wire.sal"))),
    Library("dicom-retrieve", "MOVE·GET 하위 작업 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/dicom/README.md", "examples/dicom/dicom/retrieve.sal", DICOM,
            (1, "", DICOM_MODULE_NOT_FOUND.format("examples/dicom/dicom/retrieve.sal", "dicom.wire",
                                                 "examples/dicom/dicom/dicom/wire.sal"))),
    Library("dicom-storage", "연결된 Storage 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/dicom/README.md", "examples/dicom/dicom/storage.sal", DICOM,
            (1, "", DICOM_MODULE_NOT_FOUND.format("examples/dicom/dicom/storage.sal", "dicom.wire",
                                                 "examples/dicom/dicom/dicom/wire.sal"))),
    Library("dicom-ul", "연결된 Association 코덱은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/dicom/README.md", "examples/dicom/dicom/ul.sal", DICOM,
            (1, "", DICOM_MODULE_NOT_FOUND.format("examples/dicom/dicom/ul.sal", "dicom.wire",
                                                 "examples/dicom/dicom/dicom/wire.sal"))),
    Library("dicom-verification", "연결된 Verification 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/dicom/README.md", "examples/dicom/dicom/verification.sal", DICOM,
            (1, "", DICOM_MODULE_NOT_FOUND.format("examples/dicom/dicom/verification.sal", "dicom.wire",
                                                 "examples/dicom/dicom/dicom/wire.sal"))),
    Library("dicom-wire", "바이트 단위 테스트가 있는 라이브러리는 check 단독 입력으로도 검사한다",
            "examples/dicom/README.md", "examples/dicom/dicom/wire.sal", DICOM, QUIET),
    Library("vital-types", "생체신호 범위 타입·의료 코드 모듈은 단독 check에서 진입점 없음이다",
            "examples/vital_monitor/README.md", "examples/vital_monitor/vitals/types.sal", VITAL,
            (1, "", NO_MAIN.format("examples/vital_monitor/vitals/types.sal"))),
    Library("gw-ingest", "hospital_gateway HL7 인제스트·FHIR 변환 모듈은 단독 check에서 진입점 없음이다",
            "examples/hospital_gateway/README.md", "examples/hospital_gateway/gw/ingest.sal", HOSPITAL_GATEWAY,
            (1, "", NO_MAIN.format("examples/hospital_gateway/gw/ingest.sal"))),
    Library("gw-policy", "hospital_gateway 전달 상태 전이·백오프 정책 모듈은 단독 check에서 진입점 없음이다",
            "examples/hospital_gateway/README.md", "examples/hospital_gateway/gw/policy.sal", HOSPITAL_GATEWAY,
            (1, "", NO_MAIN.format("examples/hospital_gateway/gw/policy.sal"))),
    Library("vital-news2", "NEWS2 점수 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/vital_monitor/README.md", "examples/vital_monitor/vitals/news2.sal", VITAL,
            (1, "", NOT_FOUND.replace(":2:8:", ":6:8:").format("examples/vital_monitor/vitals/news2.sal", "vitals.types",
                                                               "examples/vital_monitor/vitals/vitals/types.sal"))),
    Library("vital-alert", "경보·PHI 감사 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/vital_monitor/README.md", "examples/vital_monitor/vitals/alert.sal", VITAL,
            (1, "", NOT_FOUND.replace(":2:8:", ":5:8:").format("examples/vital_monitor/vitals/alert.sal", "vitals.types",
                                                               "examples/vital_monitor/vitals/vitals/types.sal"))),
    Library("lab-sample", "검체·희석 농도 모듈은 단독 check에서 진입점 없음이다",
            "examples/lab_pipeline/README.md", "examples/lab_pipeline/lab/sample.sal", LAB,
            (1, "", NO_MAIN.format("examples/lab_pipeline/lab/sample.sal"))),
    Library("lab-analyzer", "검체 보정·Vec 필터 모듈은 단독 check에서 진입점 없음이다",
            "examples/lab_pipeline/README.md", "examples/lab_pipeline/lab/analyzer.sal", LAB,
            (1, "", NO_MAIN.format("examples/lab_pipeline/lab/analyzer.sal"))),
    Library("lab-report", "배치 요약 보고서 모듈은 단독 check에서 진입점 없음이다",
            "examples/lab_pipeline/README.md", "examples/lab_pipeline/lab/report.sal", LAB,
            (1, "", NO_MAIN.format("examples/lab_pipeline/lab/report.sal"))),
    Library("geo-space", "3D 좌표계 변환 모듈은 단독 check에서 진입점 없음이다",
            "examples/ct_registration/README.md", "examples/ct_registration/geo/space.sal", CTREG,
            (1, "", NO_MAIN.format("examples/ct_registration/geo/space.sal"))),
    Library("geo-slice", "슬라이스 촬영 범위 모듈은 단독 check에서 진입점 없음이다",
            "examples/ct_registration/README.md", "examples/ct_registration/geo/slice.sal", CTREG,
            (1, "", NO_MAIN.format("examples/ct_registration/geo/slice.sal"))),
    Library("geo-qc", "랜드마크 품질 판정 모듈은 단독 check에서 진입점 없음이다",
            "examples/ct_registration/README.md", "examples/ct_registration/geo/qc.sal", CTREG,
            (1, "", NO_MAIN.format("examples/ct_registration/geo/qc.sal"))),
    Library("hl7-parser", "HL7 파서·ACK 모듈은 단독 check에서 진입점 없음이다",
            "examples/hl7_triage/README.md", "examples/hl7_triage/hl7/parser.sal", HL7,
            (1, "", NO_MAIN.format("examples/hl7_triage/hl7/parser.sal"))),
    Library("hl7-triage", "HL7 우선순위·SLA 모듈은 단독 check에서 진입점 없음이다",
            "examples/hl7_triage/README.md", "examples/hl7_triage/hl7/triage.sal", HL7,
            (1, "", NO_MAIN.format("examples/hl7_triage/hl7/triage.sal"))),
    Library("hl7-router", "HL7 병행 라우터 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/hl7_triage/README.md", "examples/hl7_triage/hl7/router.sal", HL7,
            (1, "", NOT_FOUND.replace(":2:8:", ":5:8:").format("examples/hl7_triage/hl7/router.sal", "hl7.triage",
                                                               "examples/hl7_triage/hl7/hl7/triage.sal"))),
    Library("sup-config", "감시자 설정 모듈은 단독 check에서 진입점 없음이다",
            "examples/device_supervisor/README.md", "examples/device_supervisor/sup/config.sal", SUPERVISOR,
            (1, "", NO_MAIN.format("examples/device_supervisor/sup/config.sal"))),
    Library("sup-worker", "감시자 작업자 모듈은 단독 check에서 진입점 없음이다",
            "examples/device_supervisor/README.md", "examples/device_supervisor/sup/worker.sal", SUPERVISOR,
            (1, "", NO_MAIN.format("examples/device_supervisor/sup/worker.sal"))),
    Library("sup-policy", "감시자 정책 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/device_supervisor/README.md", "examples/device_supervisor/sup/policy.sal", SUPERVISOR,
            (1, "", NOT_FOUND.replace(":2:8:", ":6:8:").format("examples/device_supervisor/sup/policy.sal",
                                                               "sup.config",
                                                               "examples/device_supervisor/sup/sup/config.sal"))),
    Library("coding-validator", "임상 용어 파서 모듈은 단독 check에서 진입점 없음이다",
            "examples/med_coding/README.md", "examples/med_coding/coding/validator.sal", MEDCOD,
            (1, "", NO_MAIN.format("examples/med_coding/coding/validator.sal"))),
    Library("coding-protocol", "임상 가중치 모듈은 단독 check에서 진입점 없음이다",
            "examples/med_coding/README.md", "examples/med_coding/coding/protocol.sal", MEDCOD,
            (1, "", NO_MAIN.format("examples/med_coding/coding/protocol.sal"))),
    Library("coding-registry", "임상 용어 감사 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/med_coding/README.md", "examples/med_coding/coding/registry.sal", MEDCOD,
            (1, "", NOT_FOUND.replace(":2:8:", ":6:8:").format("examples/med_coding/coding/registry.sal",
                                                               "coding.validator",
                                                               "examples/med_coding/coding/coding/validator.sal"))),
    Library("wire-codec", "이진 코덱 모듈은 단독 check에서 진입점 없음이다",
            "examples/telemetry_frame/README.md", "examples/telemetry_frame/wire/codec.sal", TELEMETRY,
            (1, "", NO_MAIN.format("examples/telemetry_frame/wire/codec.sal"))),
    Library("wire-packet", "이진 패킷 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/telemetry_frame/README.md", "examples/telemetry_frame/wire/packet.sal", TELEMETRY,
            (1, "", NOT_FOUND.replace(":2:8:", ":6:8:").format("examples/telemetry_frame/wire/packet.sal",
                                                               "wire.codec",
                                                               "examples/telemetry_frame/wire/wire/codec.sal"))),
    Library("wire-waveform", "파형 창 통계 모듈은 단독 check에서 진입점 없음이다",
            "examples/telemetry_frame/README.md", "examples/telemetry_frame/wire/waveform.sal", TELEMETRY,
            (1, "", NO_MAIN.format("examples/telemetry_frame/wire/waveform.sal"))),
    Library("pump-dosing", "주입 용량 계산 모듈은 단독 check에서 진입점 없음이다",
            "examples/infusion_pump/README.md", "examples/infusion_pump/pump/dosing.sal", PUMP,
            (1, "", NO_MAIN.format("examples/infusion_pump/pump/dosing.sal"))),
    Library("pump-state", "주입 상태 머신 모듈은 단독 check에서 진입점 없음이다",
            "examples/infusion_pump/README.md", "examples/infusion_pump/pump/state.sal", PUMP,
            (1, "", NO_MAIN.format("examples/infusion_pump/pump/state.sal"))),
    Library("pump-controller", "주입 통합 제어 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/infusion_pump/README.md", "examples/infusion_pump/pump/controller.sal", PUMP,
            (1, "", NOT_FOUND.replace(":2:8:", ":6:8:").format("examples/infusion_pump/pump/controller.sal",
                                                               "pump.dosing",
                                                               "examples/infusion_pump/pump/pump/dosing.sal"))),
    Library("deid-uid", "DICOM UID·SOP 분류 모듈은 단독 check에서 진입점 없음이다",
            "examples/dicom_deid/README.md", "examples/dicom_deid/deid/uid.sal", DEID,
            (1, "", NO_MAIN.format("examples/dicom_deid/deid/uid.sal"))),
    Library("deid-profile", "DICOM 비식별화 프로필 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/dicom_deid/README.md", "examples/dicom_deid/deid/profile.sal", DEID,
            (1, "", NOT_FOUND.replace(":2:8:", ":6:8:").format("examples/dicom_deid/deid/profile.sal",
                                                               "deid.uid",
                                                               "examples/dicom_deid/deid/deid/uid.sal"))),
    Library("deid-part10", "DICOM Part 10 프리앰블 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/dicom_deid/README.md", "examples/dicom_deid/deid/part10.sal", DEID,
            (1, "", NOT_FOUND.replace(":2:8:", ":6:8:").format("examples/dicom_deid/deid/part10.sal",
                                                               "deid.profile",
                                                               "examples/dicom_deid/deid/deid/profile.sal"))),
    Library("pacs-aet", "PACS AE Title 정책 모듈은 단독 check에서 진입점 없음이다",
            "examples/pacs_router/README.md", "examples/pacs_router/pacs/aet.sal", PACS,
            (1, "", NO_MAIN.format("examples/pacs_router/pacs/aet.sal"))),
    Library("pacs-worklist", "PACS MWL 처방 대조 모듈은 진입 파일과 같은 모듈 뿌리를 쓴다",
            "examples/pacs_router/README.md", "examples/pacs_router/pacs/worklist.sal", PACS,
            (1, "", NOT_FOUND.replace(":2:8:", ":6:8:").format("examples/pacs_router/pacs/worklist.sal",
                                                               "pacs.aet",
                                                               "examples/pacs_router/pacs/pacs/aet.sal"))),
    Library("pacs-forwarder", "PACS C-STORE 재시도·팬아웃 모듈은 단독 check에서 진입점 없음이다",
            "examples/pacs_router/README.md", "examples/pacs_router/pacs/forwarder.sal", PACS,
            (1, "", NO_MAIN.format("examples/pacs_router/pacs/forwarder.sal"))),
    Library("pid-gains", "임베디드 PID 제어 계수 모듈을 프로젝트 뿌리로 검사한다",
            "examples/embedded_pid/README.md", "examples/embedded_pid/pid/gains.sal", PID,
            (1, "", NO_MAIN.format("examples/embedded_pid/pid/gains.sal"))),
    Library("pid-clamp", "임베디드 PID 포화·과온 차단 모듈을 프로젝트 뿌리로 검사한다",
            "examples/embedded_pid/README.md", "examples/embedded_pid/pid/clamp.sal", PID,
            (1, "", NO_MAIN.format("examples/embedded_pid/pid/clamp.sal"))),
    Library("pid-step", "임베디드 PID 이산 스텝 모듈을 프로젝트 뿌리로 검사한다",
            "examples/embedded_pid/README.md", "examples/embedded_pid/pid/step.sal", PID,
            (1, "", NOT_FOUND.replace(":2:8:", ":5:8:").format("examples/embedded_pid/pid/step.sal",
                                                               "pid.gains",
                                                               "examples/embedded_pid/pid/pid/gains.sal"))),
    Library("pk-bsa", "체표면적(BSA)·이상체중 라이브러리 모듈을 프로젝트 뿌리로 검사한다",
            "examples/clinical_math_lib/README.md", "examples/clinical_math_lib/pk/bsa.sal", PKLIB,
            (1, "", NO_MAIN.format("examples/clinical_math_lib/pk/bsa.sal"))),
    Library("pk-clearance", "Cockcroft-Gault 신기능 라이브러리 모듈을 프로젝트 뿌리로 검사한다",
            "examples/clinical_math_lib/README.md", "examples/clinical_math_lib/pk/clearance.sal", PKLIB,
            (1, "", NO_MAIN.format("examples/clinical_math_lib/pk/clearance.sal"))),
    Library("pk-dosing", "반코마이신 용량 라이브러리 모듈을 프로젝트 뿌리로 검사한다",
            "examples/clinical_math_lib/README.md", "examples/clinical_math_lib/pk/dosing.sal", PKLIB,
            (1, "", NOT_FOUND.replace(":2:8:", ":5:8:").format("examples/clinical_math_lib/pk/dosing.sal",
                                                               "pk.clearance",
                                                               "examples/clinical_math_lib/pk/pk/clearance.sal"))),
    Library("stream-parser", "감사 스트림 파서 모듈을 프로젝트 뿌리로 검사한다",
            "examples/audit_stream_cli/README.md", "examples/audit_stream_cli/stream/parser.sal", AUDCLI,
            (1, "", NO_MAIN.format("examples/audit_stream_cli/stream/parser.sal"))),
    Library("stream-rules", "감사 스트림 규칙 분류 모듈을 프로젝트 뿌리로 검사한다",
            "examples/audit_stream_cli/README.md", "examples/audit_stream_cli/stream/rules.sal", AUDCLI,
            (1, "", NOT_FOUND.replace(":2:8:", ":4:8:").format("examples/audit_stream_cli/stream/rules.sal",
                                                               "stream.parser",
                                                               "examples/audit_stream_cli/stream/stream/parser.sal"))),
    Library("stream-stats", "감사 스트림 집계 모듈을 프로젝트 뿌리로 검사한다",
            "examples/audit_stream_cli/README.md", "examples/audit_stream_cli/stream/stats.sal", AUDCLI,
            (1, "", NOT_FOUND.replace(":2:8:", ":4:8:").format("examples/audit_stream_cli/stream/stats.sal",
                                                               "stream.rules",
                                                               "examples/audit_stream_cli/stream/stream/rules.sal"))),
    Library("mllp-frame", "MLLP 프레이밍 모듈은 단위 테스트가 있어 단독 check도 통과한다",
            "examples/mllp_bridge/README.md", "examples/mllp_bridge/mllp/frame.sal", MLLP, QUIET),
    Library("mllp-ack", "MLLP ACK 생성 모듈은 단위 테스트가 있어 단독 check도 통과한다",
            "examples/mllp_bridge/README.md", "examples/mllp_bridge/mllp/ack.sal", MLLP, QUIET),
    Library("mllp-transport", "MLLP TCP 전송 모듈을 프로젝트 뿌리로 검사한다",
            "examples/mllp_bridge/README.md", "examples/mllp_bridge/mllp/transport.sal", MLLP,
            (1, "", NOT_FOUND.replace(":2:8:", ":4:8:").format("examples/mllp_bridge/mllp/transport.sal",
                                                               "mllp.frame",
                                                               "examples/mllp_bridge/mllp/mllp/frame.sal"))),
    Library("vault-checksum", "리포트 보관함 체크섬 모듈을 프로젝트 뿌리로 검사한다",
            "examples/report_vault/README.md", "examples/report_vault/vault/checksum.sal", VAULT,
            (1, "", NO_MAIN.format("examples/report_vault/vault/checksum.sal"))),
    Library("vault-format", "리포트 보관함 SLVR 포맷 모듈을 프로젝트 뿌리로 검사한다",
            "examples/report_vault/README.md", "examples/report_vault/vault/format.sal", VAULT,
            (1, "", NOT_FOUND.replace(":2:8:", ":10:8:").format("examples/report_vault/vault/format.sal",
                                                                "vault.checksum",
                                                                "examples/report_vault/vault/vault/checksum.sal"))),
    Library("vault-storage", "리포트 보관함 원자적 파일 발행 모듈을 프로젝트 뿌리로 검사한다",
            "examples/report_vault/README.md", "examples/report_vault/vault/storage.sal", VAULT,
            (1, "", NOT_FOUND.replace(":2:8:", ":5:8:").format("examples/report_vault/vault/storage.sal",
                                                               "vault.format",
                                                               "examples/report_vault/vault/vault/format.sal"))),
    Library("dsp-window", "생체신호 4-샘플 윈도우 모듈을 프로젝트 뿌리로 검사한다",
            "examples/signal_batch/README.md", "examples/signal_batch/dsp/window.sal", SIGBATCH,
            (1, "", NO_MAIN.format("examples/signal_batch/dsp/window.sal"))),
    Library("dsp-detector", "생체신호 이상 등급 판정 모듈을 프로젝트 뿌리로 검사한다",
            "examples/signal_batch/README.md", "examples/signal_batch/dsp/detector.sal", SIGBATCH,
            (1, "", NO_MAIN.format("examples/signal_batch/dsp/detector.sal"))),
    Library("dsp-summary", "생체신호 배치 요약 모듈을 프로젝트 뿌리로 검사한다",
            "examples/signal_batch/README.md", "examples/signal_batch/dsp/summary.sal", SIGBATCH,
            (1, "", NOT_FOUND.replace(":2:8:", ":4:8:").format("examples/signal_batch/dsp/summary.sal",
                                                               "dsp.detector",
                                                               "examples/signal_batch/dsp/dsp/detector.sal"))),
    Library("medops-tui-model", "med.ops TUI 상태 모델 모듈을 프로젝트 뿌리로 검사한다",
            "examples/med_ops_tui/README.md", "examples/med_ops_tui/tui/model.sal", MEDOPS_TUI,
            (1, "", NO_MAIN.format("examples/med_ops_tui/tui/model.sal"))),
    Library("medops-tui-render", "med.ops TUI ANSI 렌더러 모듈을 프로젝트 뿌리로 검사한다",
            "examples/med_ops_tui/README.md", "examples/med_ops_tui/tui/render.sal", MEDOPS_TUI,
            (1, "", NOT_FOUND.replace(":2:8:", ":6:8:").format("examples/med_ops_tui/tui/render.sal",
                                                               "tui.model",
                                                               "examples/med_ops_tui/tui/tui/model.sal"))),
    Library("icu-tui-beds", "중환자실 TUI 베드 상태 모델 모듈을 프로젝트 뿌리로 검사한다",
            "examples/icu_dashboard_tui/README.md", "examples/icu_dashboard_tui/dash/beds.sal", ICU_TUI,
            (1, "", NO_MAIN.format("examples/icu_dashboard_tui/dash/beds.sal"))),
    Library("icu-tui-layout", "중환자실 TUI 표시 폭·렌더러 모듈을 프로젝트 뿌리로 검사한다",
            "examples/icu_dashboard_tui/README.md", "examples/icu_dashboard_tui/dash/layout.sal", ICU_TUI,
            (1, "", NOT_FOUND.replace(":2:8:", ":4:8:").format("examples/icu_dashboard_tui/dash/layout.sal",
                                                               "dash.beds",
                                                               "examples/icu_dashboard_tui/dash/dash/beds.sal"))),
    Library("viewer-tui-viewport", "4패널 뷰어 TUI 뷰포트 상태 모듈을 프로젝트 뿌리로 검사한다",
            "examples/viewer_state_tui/README.md", "examples/viewer_state_tui/view/viewport.sal", VIEWER_TUI,
            (1, "", NO_MAIN.format("examples/viewer_state_tui/view/viewport.sal"))),
    Library("viewer-tui-display-list", "4패널 뷰어 TUI 표시 목록 렌더러 모듈을 프로젝트 뿌리로 검사한다",
            "examples/viewer_state_tui/README.md", "examples/viewer_state_tui/view/display_list.sal", VIEWER_TUI,
            (1, "", NOT_FOUND.replace(":2:8:", ":5:8:").format("examples/viewer_state_tui/view/display_list.sal",
                                                               "view.viewport",
                                                               "examples/viewer_state_tui/view/view/viewport.sal"))),
    Library("hybrid-tui-deploy", "하이브리드 CLI/TUI 배포 상태·렌더 모듈을 프로젝트 뿌리로 검사한다",
            "examples/hybrid_tui/README.md", "examples/hybrid_tui/app/deploy.sal", HYBRID_TUI,
            (1, "", NO_MAIN.format("examples/hybrid_tui/app/deploy.sal"))),
    Library("dicom-mwl-worklist", "DICOM MWL 매칭 키·문자셋 모듈을 프로젝트 뿌리로 검사한다",
            "examples/dicom_mwl/README.md", "examples/dicom_mwl/mwl/worklist.sal", DICOM_MWL, QUIET),
    Library("dicom-mwl-reconcile", "DICOM MWL 환자 대조 모듈을 프로젝트 뿌리로 검사한다",
            "examples/dicom_mwl/README.md", "examples/dicom_mwl/mwl/reconcile.sal", DICOM_MWL,
            (1, "", NOT_FOUND.replace(":2:8:", ":6:8:").format("examples/dicom_mwl/mwl/reconcile.sal",
                                                               "mwl.worklist",
                                                               "examples/dicom_mwl/mwl/mwl/worklist.sal"))),
    Library("dicom-mwl-wire", "DICOM MWL 와이어 스택 모듈을 프로젝트 뿌리로 검사한다",
            "examples/dicom_mwl/README.md", "examples/dicom_mwl/mwl/wire.sal", DICOM_MWL,
            (1, "", NOT_FOUND.replace(":2:8:", ":6:8:").format("examples/dicom_mwl/mwl/wire.sal",
                                                               "mwl.worklist",
                                                               "examples/dicom_mwl/mwl/mwl/worklist.sal"))),
    Library("dicom-stgcmt-protocol", "DICOM Storage Commitment 영속 판정 모듈을 프로젝트 뿌리로 검사한다",
            "examples/dicom_stgcmt/README.md", "examples/dicom_stgcmt/stgcmt/protocol.sal", DICOM_STGCMT, QUIET),
    Library("dicom-stgcmt-recovery", "DICOM Storage Commitment 지연·재시작 복구 모듈을 프로젝트 뿌리로 검사한다",
            "examples/dicom_stgcmt/README.md", "examples/dicom_stgcmt/stgcmt/recovery.sal", DICOM_STGCMT,
            (1, "", NOT_FOUND.replace(":2:8:", ":6:8:").format("examples/dicom_stgcmt/stgcmt/recovery.sal",
                                                               "stgcmt.protocol",
                                                               "examples/dicom_stgcmt/stgcmt/stgcmt/protocol.sal"))),
    Library("dicom-stgcmt-wire", "DICOM Storage Commitment 와이어 스택 모듈을 프로젝트 뿌리로 검사한다",
            "examples/dicom_stgcmt/README.md", "examples/dicom_stgcmt/stgcmt/wire.sal", DICOM_STGCMT,
            (1, "", NOT_FOUND.replace(":2:8:", ":6:8:").format("examples/dicom_stgcmt/stgcmt/wire.sal",
                                                               "stgcmt.protocol",
                                                               "examples/dicom_stgcmt/stgcmt/stgcmt/protocol.sal"))),
    Library("fhir-ig-r4-base", "FHIR R4 기본 구조 및 modifierExtension 모듈을 프로젝트 뿌리로 검사한다",
            "examples/fhir_ig_validator/README.md", "examples/fhir_ig_validator/ig/r4_base.sal", FHIR_IG, QUIET),
    Library("fhir-ig-profile", "KR Core IG 프로파일 검증 모듈을 프로젝트 뿌리로 검사한다",
            "examples/fhir_ig_validator/README.md", "examples/fhir_ig_validator/ig/profile.sal", FHIR_IG,
            (1, "", NOT_FOUND.replace(":2:8:", ":6:8:").format("examples/fhir_ig_validator/ig/profile.sal",
                                                               "ig.r4_base",
                                                               "examples/fhir_ig_validator/ig/ig/r4_base.sal"))),
    Library("volume-3d-geometry", "3D 볼륨 기하·측정 모듈을 프로젝트 뿌리로 검사한다",
            "examples/volume_3d_measure/README.md", "examples/volume_3d_measure/vol/geometry.sal", VOL3D, QUIET),
    Library("dicom-mpps-state-machine", "DICOM MPPS 상태 기계 모듈은 단독 check에서 진입점 없음이다",
            "examples/dicom_mpps/README.md", "examples/dicom_mpps/mpps/state_machine.sal", DICOM_MPPS,
            (1, "", NO_MAIN.format("examples/dicom_mpps/mpps/state_machine.sal"))),
    Library("dicom-mpps-audit", "DICOM MPPS 감사 기록 모듈을 프로젝트 뿌리로 검사한다",
            "examples/dicom_mpps/README.md", "examples/dicom_mpps/mpps/audit.sal", DICOM_MPPS,
            (1, "", NOT_FOUND.replace(":2:8:", ":7:8:").format("examples/dicom_mpps/mpps/audit.sal",
                                                               "mpps.state_machine",
                                                               "examples/dicom_mpps/mpps/mpps/state_machine.sal"))),
    Library("fhirpath-diagnostics", "FHIRPath 연산자·깊이 진단 모듈은 단독 check에서 진입점 없음이다",
            "examples/fhirpath_subset/README.md", "examples/fhirpath_subset/fp/diagnostics.sal", FHIRPATH_SUBSET,
            (1, "", NO_MAIN.format("examples/fhirpath_subset/fp/diagnostics.sal"))),
    Library("fhirpath-evaluator", "FHIRPath 평가기 모듈을 프로젝트 뿌리로 검사한다",
            "examples/fhirpath_subset/README.md", "examples/fhirpath_subset/fp/evaluator.sal", FHIRPATH_SUBSET,
            (1, "", NOT_FOUND.replace(":2:8:", ":8:8:").format("examples/fhirpath_subset/fp/evaluator.sal",
                                                               "fp.diagnostics",
                                                               "examples/fhirpath_subset/fp/fp/diagnostics.sal"))),
    Library("fhir-r5-negotiate", "FHIR R4/R5 버전 협상 모듈은 단독 check에서 진입점 없음이다",
            "examples/fhir_r5_compat/README.md", "examples/fhir_r5_compat/r5/negotiate.sal", FHIR_R5_COMPAT,
            (1, "", NO_MAIN.format("examples/fhir_r5_compat/r5/negotiate.sal"))),
    Library("fhir-r5-version-diff", "FHIR R4/R5 리소스 호환 판정 모듈을 프로젝트 뿌리로 검사한다",
            "examples/fhir_r5_compat/README.md", "examples/fhir_r5_compat/r5/version_diff.sal", FHIR_R5_COMPAT,
            (1, "", NOT_FOUND.replace(":2:8:", ":10:8:").format("examples/fhir_r5_compat/r5/version_diff.sal",
                                                                "r5.negotiate",
                                                                "examples/fhir_r5_compat/r5/r5/negotiate.sal"))),
)

# ----- 테스트·프로젝트 명령 --------------------------------------------------------------------------


class Command(NamedTuple):
    id: str
    pins: str
    basis: str
    argv: Tuple[str, ...]  # salus 뒤의 인수
    expect: Outcome


TEST_COMMANDS = (
    Command("test-arrays", "테스트 1건이 AST·MIR·네이티브에서 같은 결과로 통과한다",
            "examples/arrays.sal:26-27", ("test", "--engines=both", "examples/arrays.sal"),
            (0, "passed reads_each_end_in_milligrams (examples/arrays.sal:17)\n1 passed, 0 failed, 0 errors\n", "")),
    Command("test-batch-latency", "테스트 2건", "examples/batch_latency.sal:42-43",
            ("test", "--engines=both", "examples/batch_latency.sal"),
            (0, "passed counts_the_threshold_itself (examples/batch_latency.sal:26)\n"
                "passed empty_time_is_below_threshold (examples/batch_latency.sal:33)\n2 passed, 0 failed, 0 errors\n", "")),
    Command("test-contracts", "테스트 1건", "examples/contracts.sal:25-26",
            ("test", "--engines=both", "examples/contracts.sal"),
            (0, "passed accepts_equal_bounds_and_a_negative_lower_bound (examples/contracts.sal:17)\n"
                "1 passed, 0 failed, 0 errors\n", "")),
    Command("test-cpu-jobs", "비동기 테스트 1건", "examples/cpu_jobs.sal:44-45",
            ("test", "--engines=both", "examples/cpu_jobs.sal"),
            (0, "passed collects_tiles_in_input_order (examples/cpu_jobs.sal:30)\n1 passed, 0 failed, 0 errors\n", "")),
    Command("test-enum", "테스트 2건", "examples/enum.sal:43-44", ("test", "--engines=both", "examples/enum.sal"),
            (0, "passed rejects_negative_counts (examples/enum.sal:27)\npassed guards_fall_through (examples/enum.sal:33)\n"
                "2 passed, 0 failed, 0 errors\n", "")),
    Command("test-fibonacci", "테스트 3건", "examples/fibonacci.sal:57-58; docs/usage.md:849",
            ("test", "--engines=both", "examples/fibonacci.sal"),
            (0, "passed base_cases (examples/fibonacci.sal:37)\npassed consecutive_terms (examples/fibonacci.sal:43)\n"
                "passed largest_i32_term (examples/fibonacci.sal:50)\n3 passed, 0 failed, 0 errors\n", "")),
    Command("test-integers", "테스트 1건", "examples/integers.sal:20-21",
            ("test", "--engines=both", "examples/integers.sal"),
            (0, "passed rounds_signed_quotients_toward_zero (examples/integers.sal:11)\n1 passed, 0 failed, 0 errors\n", "")),
    Command("test-logic", "테스트 2건", "examples/logic.sal:31-32; docs/usage.md:250",
            ("test", "--engines=both", "examples/logic.sal"),
            (0, "passed zero_groups_skip_division (examples/logic.sal:16)\npassed group_size_boundary (examples/logic.sal:21)\n"
                "2 passed, 0 failed, 0 errors\n", "")),
    Command("test-loops", "테스트 2건", "examples/loops.sal:55-56", ("test", "--engines=both", "examples/loops.sal"),
            (0, "passed checks_the_condition_each_time (examples/loops.sal:35)\n"
                "passed skips_the_body_at_end_of_stream (examples/loops.sal:44)\n2 passed, 0 failed, 0 errors\n", "")),
    Command("test-match", "테스트 2건", "examples/match.sal:40-41; docs/usage.md:706",
            ("test", "--engines=both", "examples/match.sal"),
            (0, "passed boundaries (examples/match.sal:20)\npassed guard_fallthrough (examples/match.sal:31)\n"
                "2 passed, 0 failed, 0 errors\n", "")),
    Command("test-pattern-bindings", "테스트 2건", "examples/pattern_bindings.sal:46-47",
            ("test", "--engines=both", "examples/pattern_bindings.sal"),
            (0, "passed both_variants_supply_a_count (examples/pattern_bindings.sal:30)\n"
                "passed handles_the_other_paths (examples/pattern_bindings.sal:36)\n2 passed, 0 failed, 0 errors\n", "")),
    Command("test-reply-balance", "테스트 1건", "examples/reply_balance.sal:13",
            ("test", "--engines=both", "examples/reply_balance.sal"),
            (0, "passed balance_truncates_toward_zero (examples/reply_balance.sal:52)\n1 passed, 0 failed, 0 errors\n", "")),
    Command("test-string-patterns", "테스트 2건", "examples/string_patterns.sal:45-46",
            ("test", "--engines=both", "examples/string_patterns.sal"),
            (0, "passed reads_exact_codes (examples/string_patterns.sal:29)\n"
                "passed handles_empty_codes_and_other_records (examples/string_patterns.sal:36)\n"
                "2 passed, 0 failed, 0 errors\n", "")),
    Command("test-temperature", "테스트 1건", "examples/temperature.sal:24-25",
            ("test", "--engines=both", "examples/temperature.sal"),
            (0, "passed moving_a_point_recovers_the_signed_interval (examples/temperature.sal:14)\n"
                "1 passed, 0 failed, 0 errors\n", "")),
    Command("test-traceability-verifies", "--verifies RC-CAPACITY는 그 ID를 검증하는 두 테스트만 실행한다",
            "examples/traceability.sal:34-35; docs/usage.md:264",
            ("test", "--verifies", "RC-CAPACITY", "--engines=both", "examples/traceability.sal"),
            (0, "passed accepts_endpoints (examples/traceability.sal:15)\n"
                "passed rejects_outside_range (examples/traceability.sal:22)\n2 passed, 0 failed, 0 errors\n", "")),
    Command("test-windowed-jobs", "테스트 1건", "examples/windowed_jobs.sal:46",
            ("test", "--engines=both", "examples/windowed_jobs.sal"),
            (0, "passed measures_only_the_payload_in_utf8_bytes (examples/windowed_jobs.sal:46)\n"
                "1 passed, 0 failed, 0 errors\n", "")),
    Command("test-modules-dir", "디렉터리를 주면 그 디렉터리가 모듈 뿌리이고 각 소스의 테스트만 모아 6건을 실행한다",
            "docs/usage.md:167 (test examples/modules는 여섯 테스트를 찾는다)",
            ("test", "--engines=both", "examples/modules"),
            (0, "passed short_infusion_exceeds_the_pump_limit (examples/modules/app.sal:50)\n"
                "passed rounds_to_the_nearest_ml_per_hour (examples/modules/app.sal:59)\n"
                "passed labels_come_from_each_module (examples/modules/app.sal:66)\n"
                "passed verdicts_keep_their_payload_across_modules (examples/modules/app.sal:75)\n"
                "passed a_late_sensor_is_cancelled_at_the_deadline (examples/modules/app.sal:92)\n"
                "passed rounds_half_up (examples/modules/dose/round.sal:18)\n6 passed, 0 failed, 0 errors\n", "")),
    Command("test-language-dir", "언어 실습의 테스트 6건을 세 엔진에서 대조한다",
            "examples/language/README.md#다른-실행기에서-결과-확인", ("test", "--engines=both", "examples/language"),
            (0, "passed measures_signed_change (examples/language/cold_storage.sal:38)\n"
                "passed includes_the_limit (examples/language/cold_storage.sal:45)\n"
                "passed uses_the_guard_before_the_fallback (examples/language/inspection_log.sal:64)\n"
                "passed classifies_exact_codes (examples/language/inspection_log.sal:71)\n"
                "passed keeps_remainders_with_each_order (examples/language/packing_plan.sal:54)\n"
                "passed allocates_only_full_boxes (examples/language/packing_plan.sal:62)\n"
                "6 passed, 0 failed, 0 errors\n", "")),
    Command("test-dose-round-alone", "가져오는 모듈이 없는 round.sal은 파일 하나로도 테스트할 수 있다",
            "docs/usage.md:167", ("test", "--engines=both", "examples/modules/dose/round.sal"),
            (0, "passed rounds_half_up (examples/modules/dose/round.sal:18)\n1 passed, 0 failed, 0 errors\n", "")),
)

# 테스트가 없는 실행 예제다. `test FILE`은 E_TEST_NONE을 stderr에, 요약을 stdout에 쓰고 종료 코드 1이다.
# 예제에 테스트가 생기면 TEST_COMMANDS로 옮긴다.
NO_TESTS = ("examples/atomic.sal", "examples/branches.sal", "examples/channel.sal", "examples/cleanup_panic.sal",
            "examples/guards.sal", "examples/hello.sal", "examples/lost_update.sal", "examples/prototype.sal",
            "examples/timeout.sal")
NO_TESTS_EXPECT = (1, "0 passed, 0 failed, 1 errors\n", "{0}:1:1: [E_TEST_NONE] no #[test] functions found\n")

TRACE_ROWS = ("RC-CAPACITY [risk_control, hazard=HZ-OVERFLOW]\n"
              "  implementation $ROOT/examples/traceability.sal:5:11 accepts_count\n"
              "  test $ROOT/examples/traceability.sal:15:4 accepts_endpoints\n"
              "  test $ROOT/examples/traceability.sal:22:4 rejects_outside_range\n"
              "REQ-BATCH-SIZE [requirement]\n"
              "  implementation $ROOT/examples/traceability.sal:5:11 accepts_count\n"
              "  test $ROOT/examples/traceability.sal:15:4 accepts_endpoints\n"
              "2 IDs, 0 issues (static links)\n")
TRACE_TESTS = ("passed accepts_endpoints ($ROOT/examples/traceability.sal:15)\n"
               "passed rejects_outside_range ($ROOT/examples/traceability.sal:22)\n2 passed, 0 failed, 0 errors\n")
INFUSION_TESTS = ("passed short_infusion_exceeds_the_pump_limit ($ROOT/examples/modules/app.sal:50)\n"
                  "passed rounds_to_the_nearest_ml_per_hour ($ROOT/examples/modules/app.sal:59)\n"
                  "passed labels_come_from_each_module ($ROOT/examples/modules/app.sal:66)\n"
                  "passed verdicts_keep_their_payload_across_modules ($ROOT/examples/modules/app.sal:75)\n"
                  "passed a_late_sensor_is_cancelled_at_the_deadline ($ROOT/examples/modules/app.sal:92)\n"
                  "passed rounds_half_up ($ROOT/examples/modules/dose/round.sal:18)\n6 passed, 0 failed, 0 errors\n")

PROJECT_COMMANDS = (
    Command("traceability-project", "entry와 requirements를 프로젝트 폴더 기준 절대 경로로, 생략한 checks를 entry로 해석한다",
            "docs/usage.md#salproj로-프로그램과-검증-자료-공유하기 (지시어 표)", ("project", "examples/traceability.salproj"),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/traceability.sal","checks":"$JSON_ROOT/examples/traceability.sal",'
                '"requirements":"$JSON_ROOT/examples/traceability.requirements.txt"}\n', "")),
    Command("traceability-project-check", "선언 문법만 검사하고 출력 없이 0이다", "docs/usage.md:113",
            ("project", "--check", "examples/traceability.salproj"), QUIET),
    Command("traceability-check", "진입 소스의 타입 검사가 출력 없이 통과한다", "docs/usage.md:114",
            ("check", "examples/traceability.salproj"), QUIET),
    Command("traceability-test-list-json", "JSON 목록의 cases에 두 함수와 검증 ID가 있다", "docs/usage.md:115",
            ("test", "--list", "--json", "examples/traceability.salproj"),
            (0, '{"salusTests":1,"engines":"none","engine_sets":[],"without_ast":0,"cases":[{"file":"$JSON_ROOT/examples/traceability.sal","name":"accepts_endpoints",'
                '"line":15,"column":4,"status":"listed","engines":[],"verifies":["RC-CAPACITY","REQ-BATCH-SIZE"]},'
                '{"file":"$JSON_ROOT/examples/traceability.sal","name":"rejects_outside_range","line":22,"column":4,'
                '"status":"listed","engines":[],"verifies":["RC-CAPACITY"]}],"errors":[]}\n', "")),
    Command("traceability-trace-file", "두 ID마다 구현과 테스트 위치를 나열하고 2 IDs, 0 issues로 끝난다",
            "examples/traceability.sal:32-33; docs/usage.md:262", ("trace", "examples/traceability.sal"),
            (0, TRACE_ROWS.replace("$ROOT/", ""), "")),
    Command("traceability-verify", "요구사항 목록과 대조한 추적 결과와 세 엔진의 테스트 결과를 함께 보여 준다",
            "examples/traceability.sal:36-37; docs/usage.md:107 (2 IDs, 0 issues와 2 passed)",
            ("verify", "examples/traceability.salproj"), (0, TRACE_ROWS + TRACE_TESTS, "")),
    Command("traceability-test-project", ".salproj를 대상으로 주면 checks(여기서는 entry)의 테스트를 절대 경로로 보고한다",
            "docs/usage.md:169 (.salproj를 대상으로 주는 기존 방식)", ("test", "--engines=both", "examples/traceability.salproj"),
            (0, TRACE_TESTS, "")),
    Command("infusion-project", "checks \".\"는 슬래시로 끝나는 프로젝트 디렉터리로 해석한다",
            "examples/modules/infusion.salproj:1-3", ("project", INFUSION),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/modules/app.sal","checks":"$JSON_ROOT/examples/modules/",'
                '"requirements":"$JSON_ROOT/examples/modules/infusion.requirements.txt"}\n', "")),
    Command("infusion-verify", "모듈에 나뉜 구현과 시작 소스의 테스트를 ID 5개로 대조하고 테스트 6건을 확인한다",
            "examples/modules/infusion.salproj:5; examples/modules/app.sal:104-105; docs/usage.md:143",
            ("verify", INFUSION),
            (0, "REQ-INF-LABEL [requirement]\n"
                "  implementation $ROOT/examples/modules/dose/limit.sal:39:11 describe\n"
                "  implementation $ROOT/examples/modules/dose/order.sal:23:11 label\n"
                "  implementation $ROOT/examples/modules/dose/order.sal:31:11 genuine\n"
                "  implementation $ROOT/examples/modules/dose/rate.sal:14:11 describe\n"
                "  test $ROOT/examples/modules/app.sal:66:4 labels_come_from_each_module\n"
                "REQ-INF-LIMIT [requirement]\n"
                "  implementation $ROOT/examples/modules/dose/limit.sal:12:11 accepts\n"
                "  implementation $ROOT/examples/modules/dose/limit.sal:18:11 percent_of_maximum\n"
                "  test $ROOT/examples/modules/app.sal:50:4 short_infusion_exceeds_the_pump_limit\n"
                "REQ-INF-MONITOR [requirement]\n"
                "  implementation $ROOT/examples/modules/dose/pump.sal:30:17 monitor\n"
                "  test $ROOT/examples/modules/app.sal:92:10 a_late_sensor_is_cancelled_at_the_deadline\n"
                "REQ-INF-RATE [requirement]\n"
                "  implementation $ROOT/examples/modules/dose/rate.sal:6:11 ml_per_hour\n"
                "  implementation $ROOT/examples/modules/dose/round.sal:5:11 nearest\n"
                "  test $ROOT/examples/modules/app.sal:50:4 short_infusion_exceeds_the_pump_limit\n"
                "  test $ROOT/examples/modules/app.sal:59:4 rounds_to_the_nearest_ml_per_hour\n"
                "  test $ROOT/examples/modules/dose/round.sal:18:4 rounds_half_up\n"
                "REQ-INF-VERDICT [requirement]\n"
                "  implementation $ROOT/examples/modules/app.sal:15:4 report\n"
                "  implementation $ROOT/examples/modules/dose/limit.sal:26:11 judge\n"
                "  test $ROOT/examples/modules/app.sal:75:4 verdicts_keep_their_payload_across_modules\n"
                "5 IDs, 0 issues (static links)\n" + INFUSION_TESTS, "")),
    Command("infusion-test-project", ".salproj 대상은 checks 전체(6건)를 세 엔진으로 실행한다",
            "docs/usage.md:169", ("test", "--engines=both", INFUSION), (0, INFUSION_TESTS, "")),
    Command("infusion-test-project-filter", "--project는 모듈 뿌리만 가져오고 대상 파일의 고른 테스트 하나만 실행한다",
            "docs/usage.md:169 (--filter rounds_half_up 예)",
            ("test", "--project", INFUSION, "--filter", "rounds_half_up", "examples/modules/dose/round.sal"),
            (0, "passed rounds_half_up (examples/modules/dose/round.sal:18)\n1 passed, 0 failed, 0 errors\n", "")),
    Command("infusion-test-project-dir", "--project와 checks 안의 디렉터리를 주면 그 디렉터리의 테스트만 실행한다",
            "docs/usage.md:169 (대상은 checks 범위 안의 파일·디렉터리)",
            ("test", "--project", INFUSION, "--engines=both", "examples/modules/dose"),
            (0, "passed rounds_half_up (examples/modules/dose/round.sal:18)\n1 passed, 0 failed, 0 errors\n", "")),
    Command("infusion-test-project-no-tests", "다른 모듈을 가져오는 rate.sal도 --project로 고를 수 있으며, 테스트가 없으면 E_TEST_NONE이다",
            "docs/usage.md:169 (dose/rate.sal처럼 다른 모듈을 가져오는 checks 파일)",
            ("test", "--project", INFUSION, "--engines=both", "examples/modules/dose/rate.sal"),
            (1, "0 passed, 0 failed, 1 errors\n",
             "examples/modules/dose/rate.sal:1:1: [E_TEST_NONE] no #[test] functions found\n")),
    Command("bag-timer-project", "requirements를 생략하면 null이다", "examples/bag_timer/bag_timer.salproj:4",
            ("project", BAG),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/bag_timer/main.sal","checks":"$JSON_ROOT/examples/bag_timer/main.sal",'
                '"requirements":null}\n', "")),
    Command("bag-timer-verify", "요구사항이 없으면 추적 단계 없이 테스트 1건만 대조한다",
            "examples/bag_timer/main.sal:12", ("verify", BAG),
            (0, "passed running_states_have_a_finite_time_left ($ROOT/examples/bag_timer/main.sal:34)\n"
                "1 passed, 0 failed, 0 errors\n", "")),
    Command("bag-timer-test-project-entry", "--project와 entry를 주면 entry의 테스트를 상대 경로로 보고한다",
            "docs/usage.md:169 (대상은 그 프로젝트의 entry)",
            ("test", "--project", BAG, "--engines=both", "examples/bag_timer/main.sal"),
            (0, "passed running_states_have_a_finite_time_left (examples/bag_timer/main.sal:34)\n"
                "1 passed, 0 failed, 0 errors\n", "")),
    Command("dicom-project", "dicom.salproj의 경로와 요구사항 목록 경로를 JSON으로 푼다",
            "examples/dicom/dicom.salproj", ("project", DICOM),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/dicom/echo_scp.sal",'
                '"checks":"$JSON_ROOT/examples/dicom/",'
                '"requirements":"$JSON_ROOT/examples/dicom/dicom.requirements.txt"}\n', "")),
    Command("dicom-project-check", "DICOM 실습 프로젝트를 검사한다",
            "examples/dicom/dicom.salproj", ("project", "--check", DICOM), QUIET),
    Command("dicom-project-verify", "이진 경계, 연결 협상, 명령 및 데이터셋 코덱의 요구사항 추적과 테스트를 세 엔진에서 대조한다",
            "examples/dicom/README.md", ("verify", DICOM),
            (0, "REQ-DCM-ECHO [requirement]\n"
                "  implementation $ROOT/examples/dicom/dicom/dimse.sal:28:11 maximum_command\n"
                "  implementation $ROOT/examples/dicom/dicom/dimse.sal:40:11 append_us\n"
                "  implementation $ROOT/examples/dicom/dicom/dimse.sal:46:11 append_ae\n"
                "  implementation $ROOT/examples/dicom/dicom/dimse.sal:59:11 append_uid\n"
                "  implementation $ROOT/examples/dicom/dicom/dimse.sal:70:11 append_group\n"
                "  implementation $ROOT/examples/dicom/dicom/dimse.sal:98:11 echo_request\n"
                "  implementation $ROOT/examples/dicom/dicom/dimse.sal:103:11 echo_response\n"
                "  implementation $ROOT/examples/dicom/dicom/dimse.sal:115:11 valid_group_header\n"
                "  implementation $ROOT/examples/dicom/dicom/dimse.sal:123:11 parse_echo\n"
                "  implementation $ROOT/examples/dicom/dicom/dimse.sal:192:11 command_us\n"
                "  implementation $ROOT/examples/dicom/dicom/dimse.sal:220:11 receive_message\n"
                "  implementation $ROOT/examples/dicom/dicom/dimse.sal:296:11 fragment\n"
                "  implementation $ROOT/examples/dicom/dicom/dimse.sal:321:11 append_command\n"
                "  implementation $ROOT/examples/dicom/dicom/dimse.sal:352:11 send_fragments\n"
                "  implementation $ROOT/examples/dicom/dicom/dimse.sal:396:11 send_command\n"
                "  implementation $ROOT/examples/dicom/dicom/verification.sal:11:11 abort_association\n"
                "  implementation $ROOT/examples/dicom/dicom/verification.sal:19:11 receive_failure\n"
                "  implementation $ROOT/examples/dicom/dicom/verification.sal:30:11 reject_association\n"
                "  implementation $ROOT/examples/dicom/dicom/verification.sal:49:11 accept_release\n"
                "  implementation $ROOT/examples/dicom/dicom/verification.sal:114:11 negotiate\n"
                "  implementation $ROOT/examples/dicom/dicom/verification.sal:152:11 serve\n"
                "  implementation $ROOT/examples/dicom/dicom/verification.sal:163:11 initiate_release\n"
                "  implementation $ROOT/examples/dicom/dicom/verification.sal:180:11 unexpected_response\n"
                "  implementation $ROOT/examples/dicom/dicom/verification.sal:191:11 echo\n"
                "  test $ROOT/examples/dicom/dicom/dimse.sal:402:4 correlates_echo_command_and_response_by_message_id\n"
                "REQ-DCM-QR [requirement]\n"
                "  implementation $ROOT/examples/dicom/dicom/qr.sal:69:11 serve\n"
                "  implementation $ROOT/examples/dicom/dicom/qr.sal:215:11 send\n"
                "  implementation $ROOT/examples/dicom/dicom/qr_command.sal:24:11 request\n"
                "  implementation $ROOT/examples/dicom/dicom/qr_command.sal:39:11 response\n"
                "  implementation $ROOT/examples/dicom/dicom/qr_command.sal:65:11 pending\n"
                "  implementation $ROOT/examples/dicom/dicom/qr_command.sal:70:11 warning_status\n"
                "  implementation $ROOT/examples/dicom/dicom/qr_command.sal:75:11 parse\n"
                "  implementation $ROOT/examples/dicom/dicom/query.sal:10:11 maximum_identifier\n"
                "  implementation $ROOT/examples/dicom/dicom/query.sal:15:11 maximum_files\n"
                "  implementation $ROOT/examples/dicom/dicom/query.sal:157:11 parse\n"
                "  implementation $ROOT/examples/dicom/dicom/query.sal:216:11 valid_find_response\n"
                "  implementation $ROOT/examples/dicom/dicom/query.sal:301:11 matches\n"
                "  implementation $ROOT/examples/dicom/dicom/query.sal:315:11 instance\n"
                "  implementation $ROOT/examples/dicom/dicom/query.sal:320:11 response\n"
                "  implementation $ROOT/examples/dicom/dicom/query.sal:333:11 print_match\n"
                "  implementation $ROOT/examples/dicom/dicom/query.sal:346:11 append_failed\n"
                "  implementation $ROOT/examples/dicom/dicom/query.sal:351:11 failed_uids\n"
                "  implementation $ROOT/examples/dicom/dicom/query.sal:399:11 append_file\n"
                "  implementation $ROOT/examples/dicom/dicom/query.sal:431:11 read_row\n"
                "  implementation $ROOT/examples/dicom/dicom/query.sal:444:11 first_match\n"
                "  implementation $ROOT/examples/dicom/dicom/query.sal:465:11 read_find\n"
                "  implementation $ROOT/examples/dicom/dicom/query.sal:530:11 read_retrieve\n"
                "  implementation $ROOT/examples/dicom/dicom/retrieve.sal:15:11 read_destinations\n"
                "  implementation $ROOT/examples/dicom/dicom/retrieve.sal:37:11 destination_port\n"
                "  implementation $ROOT/examples/dicom/dicom/retrieve.sal:63:11 respond\n"
                "  implementation $ROOT/examples/dicom/dicom/retrieve.sal:114:11 empty_totals\n"
                "  implementation $ROOT/examples/dicom/dicom/retrieve.sal:119:11 record\n"
                "  implementation $ROOT/examples/dicom/dicom/retrieve.sal:140:11 finalize\n"
                "  implementation $ROOT/examples/dicom/dicom/retrieve.sal:154:11 perform\n"
                "  test $ROOT/examples/dicom/dicom/qr.sal:248:4 exchanges_get_and_store_in_memory\n"
                "  test $ROOT/examples/dicom/dicom/qr_command.sal:200:4 round_trips_all_query_retrieve_commands\n"
                "  test $ROOT/examples/dicom/dicom/qr_command.sal:244:4 rejects_inconsistent_retrieve_responses\n"
                "  test $ROOT/examples/dicom/dicom/qr_command.sal:290:4 accepts_optional_retrieve_failure_fields\n"
                "  test $ROOT/examples/dicom/dicom/qr_command.sal:327:4 ignores_remaining_in_final_retrieve_responses\n"
                "  test $ROOT/examples/dicom/dicom/query.sal:574:4 encodes_sorted_identifier_with_vr_padding\n"
                "  test $ROOT/examples/dicom/dicom/query.sal:616:4 matches_exact_universal_uid_list_and_wildcards\n"
                "  test $ROOT/examples/dicom/dicom/query.sal:637:4 rejects_missing_or_multiple_ancestor_uids\n"
                "  test $ROOT/examples/dicom/dicom/query.sal:694:4 deduplicates_at_the_selected_level\n"
                "  test $ROOT/examples/dicom/dicom/query.sal:716:4 extracts_archive_keys_and_encodes_missing_values\n"
                "  test $ROOT/examples/dicom/dicom/retrieve.sal:186:4 finalizes_retrieve_totals\n"
                "REQ-DCM-STORE [requirement]\n"
                "  implementation $ROOT/examples/dicom/dicom/dataset.sal:24:11 maximum_dataset\n"
                "  implementation $ROOT/examples/dicom/dicom/dataset.sal:30:11 ct_sop_class\n"
                "  implementation $ROOT/examples/dicom/dicom/dataset.sal:35:11 transfer_syntax\n"
                "  implementation $ROOT/examples/dicom/dicom/dataset.sal:44:11 read_uid\n"
                "  implementation $ROOT/examples/dicom/dicom/dataset.sal:110:11 element\n"
                "  implementation $ROOT/examples/dicom/dicom/dataset.sal:160:11 validate\n"
                "  implementation $ROOT/examples/dicom/dicom/dataset.sal:209:11 header\n"
                "  implementation $ROOT/examples/dicom/dicom/dataset.sal:230:11 text_element\n"
                "  implementation $ROOT/examples/dicom/dicom/dataset.sal:253:11 fixture_uid\n"
                "  implementation $ROOT/examples/dicom/dicom/dataset.sal:259:11 synthetic_ct\n"
                "  implementation $ROOT/examples/dicom/dicom/dataset.sal:280:11 synthetic_ct_with_keys\n"
                "  implementation $ROOT/examples/dicom/dicom/dataset.sal:327:11 publish\n"
                "  implementation $ROOT/examples/dicom/dicom/dataset.sal:356:11 load\n"
                "  implementation $ROOT/examples/dicom/dicom/dataset.sal:438:11 to_implicit\n"
                "  implementation $ROOT/examples/dicom/dicom/storage.sal:19:11 store_command\n"
                "  implementation $ROOT/examples/dicom/dicom/storage.sal:48:11 parse_store\n"
                "  implementation $ROOT/examples/dicom/dicom/storage.sal:128:11 save\n"
                "  implementation $ROOT/examples/dicom/dicom/storage.sal:149:11 serve\n"
                "  implementation $ROOT/examples/dicom/dicom/storage.sal:242:11 send\n"
                "  implementation $ROOT/examples/dicom/dicom/storage.sal:248:11 send_move\n"
                "  implementation $ROOT/examples/dicom/dicom/storage.sal:285:11 exchange\n"
                "  test $ROOT/examples/dicom/dicom/dataset.sal:456:4 validates_uid_in_both_transfer_syntaxes\n"
                "  test $ROOT/examples/dicom/dicom/dataset.sal:471:4 converts_flat_ct_to_matching_implicit_bytes_and_rejects_sq_and_un\n"
                "  test $ROOT/examples/dicom/dicom/dataset.sal:497:4 distinguishes_disallowed_and_unsupported_undefined_lengths\n"
                "  test $ROOT/examples/dicom/dicom/storage.sal:329:4 parses_store_command_and_optional_response_uids\n"
                "  test $ROOT/examples/dicom/dicom/storage.sal:349:4 encodes_suboperation_priority\n"
                "REQ-DCM-UL [requirement]\n"
                "  implementation $ROOT/examples/dicom/dicom/ul.sal:34:11 verification_sop_class\n"
                "  implementation $ROOT/examples/dicom/dicom/ul.sal:39:11 qr_sop_class\n"
                "  implementation $ROOT/examples/dicom/dicom/ul.sal:164:11 negotiated_syntax\n"
                "  implementation $ROOT/examples/dicom/dicom/ul.sal:179:11 is_accepted\n"
                "  implementation $ROOT/examples/dicom/dicom/ul.sal:286:11 parse_request\n"
                "  implementation $ROOT/examples/dicom/dicom/ul.sal:398:11 request\n"
                "  implementation $ROOT/examples/dicom/dicom/ul.sal:413:11 accept\n"
                "  implementation $ROOT/examples/dicom/dicom/ul.sal:418:11 accept_with_role\n"
                "  implementation $ROOT/examples/dicom/dicom/ul.sal:465:11 parse_accept\n"
                "  implementation $ROOT/examples/dicom/dicom/ul.sal:536:11 qr_request\n"
                "  implementation $ROOT/examples/dicom/dicom/ul.sal:554:11 context_service\n"
                "  implementation $ROOT/examples/dicom/dicom/ul.sal:565:11 storage_context\n"
                "  implementation $ROOT/examples/dicom/dicom/ul.sal:584:11 parse_qr_request\n"
                "  implementation $ROOT/examples/dicom/dicom/ul.sal:596:11 parse_qr_accept\n"
                "  implementation $ROOT/examples/dicom/dicom/ul.sal:660:11 send_control\n"
                "  test $ROOT/examples/dicom/dicom/ul.sal:673:4 negotiates_verification_context_and_received_maximum\n"
                "  test $ROOT/examples/dicom/dicom/ul.sal:694:4 round_trips_ct_role_selection\n"
                "  test $ROOT/examples/dicom/dicom/ul.sal:724:4 rejects_short_role_selection_before_a_valid_subitem\n"
                "  test $ROOT/examples/dicom/dicom/ul.sal:743:4 rejects_non_binary_roles_even_for_other_sop_classes\n"
                "  test $ROOT/examples/dicom/dicom/ul.sal:763:4 keeps_echo_and_store_accepts_for_zero_ct_roles\n"
                "  test $ROOT/examples/dicom/dicom/ul.sal:809:4 accepts_qr_requests_without_reverse_ct_roles\n"
                "  test $ROOT/examples/dicom/dicom/ul.sal:835:4 selects_implicit_for_a_qr_storage_context_offering_both_syntaxes\n"
                "  test $ROOT/examples/dicom/dicom/ul.sal:877:4 answers_all_contexts_in_a_large_associate_request\n"
                "  test $ROOT/examples/dicom/dicom/ul.sal:980:4 accepts_unordered_get_contexts_and_identical_ct_roles\n"
                "  test $ROOT/examples/dicom/dicom/ul.sal:994:4 rejects_conflicting_ct_roles\n"
                "  test $ROOT/examples/dicom/dicom/ul.sal:1005:4 rejects_unproposed_and_duplicate_get_context_ids\n"
                "  test $ROOT/examples/dicom/dicom/ul.sal:1021:4 prefers_primary_storage_context_in_unordered_accept\n"
                "REQ-DCM-WIRE [requirement]\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:9:11 maximum_pdu\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:18:11 remainder\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:24:11 integer\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:49:11 append_integer\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:63:11 append_slice\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:70:11 equals_slice\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:85:11 matches_text\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:93:11 append_zeros\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:123:11 receive_pdu\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:152:11 receive_header\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:162:11 receive_body\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:172:11 send_pdu\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:185:11 input_line\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:191:11 slice_text\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:200:11 printable_ascii\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:211:11 decimal\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:234:11 read_port\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:243:11 ae_title\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:264:11 read_ae_title\n"
                "  implementation $ROOT/examples/dicom/dicom/wire.sal:277:11 read_called_title\n"
                "  test $ROOT/examples/dicom/dicom/wire.sal:308:4 checks_signed_integer_boundary_in_both_byte_orders\n"
                "  test $ROOT/examples/dicom/dicom/wire.sal:338:4 preserves_non_text_bytes\n"
                "  test $ROOT/examples/dicom/dicom/wire.sal:352:4 bounds_associate_request_length_before_reading_the_body\n"
                "5 IDs, 0 issues (static links)\n"
                "passed validates_uid_in_both_transfer_syntaxes ($ROOT/examples/dicom/dicom/dataset.sal:456)\n"
                "passed converts_flat_ct_to_matching_implicit_bytes_and_rejects_sq_and_un ($ROOT/examples/dicom/dicom/dataset.sal:471)\n"
                "passed distinguishes_disallowed_and_unsupported_undefined_lengths ($ROOT/examples/dicom/dicom/dataset.sal:497)\n"
                "passed correlates_echo_command_and_response_by_message_id ($ROOT/examples/dicom/dicom/dimse.sal:402)\n"
                "passed exchanges_get_and_store_in_memory ($ROOT/examples/dicom/dicom/qr.sal:248)\n"
                "passed round_trips_all_query_retrieve_commands ($ROOT/examples/dicom/dicom/qr_command.sal:200)\n"
                "passed rejects_inconsistent_retrieve_responses ($ROOT/examples/dicom/dicom/qr_command.sal:244)\n"
                "passed accepts_optional_retrieve_failure_fields ($ROOT/examples/dicom/dicom/qr_command.sal:290)\n"
                "passed ignores_remaining_in_final_retrieve_responses ($ROOT/examples/dicom/dicom/qr_command.sal:327)\n"
                "passed encodes_sorted_identifier_with_vr_padding ($ROOT/examples/dicom/dicom/query.sal:574)\n"
                "passed matches_exact_universal_uid_list_and_wildcards ($ROOT/examples/dicom/dicom/query.sal:616)\n"
                "passed rejects_missing_or_multiple_ancestor_uids ($ROOT/examples/dicom/dicom/query.sal:637)\n"
                "passed deduplicates_at_the_selected_level ($ROOT/examples/dicom/dicom/query.sal:694)\n"
                "passed extracts_archive_keys_and_encodes_missing_values ($ROOT/examples/dicom/dicom/query.sal:716)\n"
                "passed finalizes_retrieve_totals ($ROOT/examples/dicom/dicom/retrieve.sal:186)\n"
                "passed parses_store_command_and_optional_response_uids ($ROOT/examples/dicom/dicom/storage.sal:329)\n"
                "passed encodes_suboperation_priority ($ROOT/examples/dicom/dicom/storage.sal:349)\n"
                "passed negotiates_verification_context_and_received_maximum ($ROOT/examples/dicom/dicom/ul.sal:673)\n"
                "passed round_trips_ct_role_selection ($ROOT/examples/dicom/dicom/ul.sal:694)\n"
                "passed rejects_short_role_selection_before_a_valid_subitem ($ROOT/examples/dicom/dicom/ul.sal:724)\n"
                "passed rejects_non_binary_roles_even_for_other_sop_classes ($ROOT/examples/dicom/dicom/ul.sal:743)\n"
                "passed keeps_echo_and_store_accepts_for_zero_ct_roles ($ROOT/examples/dicom/dicom/ul.sal:763)\n"
                "passed accepts_qr_requests_without_reverse_ct_roles ($ROOT/examples/dicom/dicom/ul.sal:809)\n"
                "passed selects_implicit_for_a_qr_storage_context_offering_both_syntaxes ($ROOT/examples/dicom/dicom/ul.sal:835)\n"
                "passed answers_all_contexts_in_a_large_associate_request ($ROOT/examples/dicom/dicom/ul.sal:877)\n"
                "passed accepts_unordered_get_contexts_and_identical_ct_roles ($ROOT/examples/dicom/dicom/ul.sal:980)\n"
                "passed rejects_conflicting_ct_roles ($ROOT/examples/dicom/dicom/ul.sal:994)\n"
                "passed rejects_unproposed_and_duplicate_get_context_ids ($ROOT/examples/dicom/dicom/ul.sal:1005)\n"
                "passed prefers_primary_storage_context_in_unordered_accept ($ROOT/examples/dicom/dicom/ul.sal:1021)\n"
                "passed checks_signed_integer_boundary_in_both_byte_orders ($ROOT/examples/dicom/dicom/wire.sal:308)\n"
                "passed preserves_non_text_bytes ($ROOT/examples/dicom/dicom/wire.sal:338)\n"
                "passed bounds_associate_request_length_before_reading_the_body ($ROOT/examples/dicom/dicom/wire.sal:352)\n"
                "32 passed, 0 failed, 0 errors\n", "")),
    Command("vital-monitor-project", "생체신호 조기경보 모니터 프로젝트의 진입점·검사 범위·요구사항 경로를 해석한다",
            "examples/vital_monitor/vital_monitor.salproj", ("project", VITAL),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/vital_monitor/main.sal",'
                '"checks":"$JSON_ROOT/examples/vital_monitor/",'
                '"requirements":"$JSON_ROOT/examples/vital_monitor/vital_monitor.requirements.txt"}\n', "")),
    Command("vital-monitor-project-check", "생체신호 조기경보 모니터 프로젝트를 검사한다",
            "examples/vital_monitor/vital_monitor.salproj", ("project", "--check", VITAL), QUIET),
    Command("vital-monitor-verify", "생체신호 모니터의 요구사항·위험 통제 8건과 테스트 5건을 세 엔진에서 검증한다",
            "examples/vital_monitor/README.md", ("verify", VITAL),
            (0, "RC-VM-ALERT [risk_control, hazard=HZ-VM-MISSED-ALERT]\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/alert.sal:20:11 classify\n"
                "  test $ROOT/examples/vital_monitor/main.sal:101:4 classifies_normal_urgent_and_critical_snapshots\n"
                "RC-VM-PHI [risk_control, hazard=HZ-VM-PHI-LEAK]\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/alert.sal:53:11 record_deidentified_audit\n"
                "  test $ROOT/examples/vital_monitor/main.sal:144:4 audits_alert_without_exposing_phi\n"
                "RC-VM-RANGE [risk_control, hazard=HZ-VM-SENSOR-RANGE]\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/types.sal:52:11 validate_heart_rate\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/types.sal:59:11 validate_spo2\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/types.sal:66:11 validate_systolic\n"
                "  test $ROOT/examples/vital_monitor/main.sal:74:4 rejects_out_of_range_sensor_readings\n"
                "REQ-VM-CODE [requirement]\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/types.sal:73:11 is_supported_vital_code\n"
                "  test $ROOT/examples/vital_monitor/main.sal:136:4 recognizes_supported_loinc_codes\n"
                "REQ-VM-PHI [requirement]\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/alert.sal:53:11 record_deidentified_audit\n"
                "  test $ROOT/examples/vital_monitor/main.sal:144:4 audits_alert_without_exposing_phi\n"
                "REQ-VM-RANGE [requirement]\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/types.sal:52:11 validate_heart_rate\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/types.sal:59:11 validate_spo2\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/types.sal:66:11 validate_systolic\n"
                "  test $ROOT/examples/vital_monitor/main.sal:74:4 rejects_out_of_range_sensor_readings\n"
                "REQ-VM-SCORE [requirement]\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/alert.sal:20:11 classify\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/alert.sal:40:11 format_alert\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/news2.sal:24:11 heart_rate_points\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/news2.sal:40:11 spo2_points\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/news2.sal:55:11 systolic_points\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/news2.sal:88:11 total_score\n"
                "  test $ROOT/examples/vital_monitor/main.sal:101:4 classifies_normal_urgent_and_critical_snapshots\n"
                "REQ-VM-TEMP [requirement]\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/news2.sal:11:11 fever_delta\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/news2.sal:17:11 to_fahrenheit\n"
                "  implementation $ROOT/examples/vital_monitor/vitals/news2.sal:72:11 temperature_points\n"
                "  test $ROOT/examples/vital_monitor/main.sal:91:4 computes_fever_delta_and_temperature_points\n"
                "8 IDs, 0 issues (static links)\n"
                "passed rejects_out_of_range_sensor_readings ($ROOT/examples/vital_monitor/main.sal:74)\n"
                "passed computes_fever_delta_and_temperature_points ($ROOT/examples/vital_monitor/main.sal:91)\n"
                "passed classifies_normal_urgent_and_critical_snapshots ($ROOT/examples/vital_monitor/main.sal:101)\n"
                "passed recognizes_supported_loinc_codes ($ROOT/examples/vital_monitor/main.sal:136)\n"
                "passed audits_alert_without_exposing_phi ($ROOT/examples/vital_monitor/main.sal:144)\n"
                "5 passed, 0 failed, 0 errors\n", "")),
    Command("lab-pipeline-project", "임상병리 검체 분석 파이프라인 프로젝트의 진입점·검사 범위·요구사항 경로를 해석한다",
            "examples/lab_pipeline/lab_pipeline.salproj", ("project", LAB),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/lab_pipeline/main.sal",'
                '"checks":"$JSON_ROOT/examples/lab_pipeline/",'
                '"requirements":"$JSON_ROOT/examples/lab_pipeline/lab_pipeline.requirements.txt"}\n', "")),
    Command("lab-pipeline-project-check", "임상병리 검체 분석 파이프라인 프로젝트를 검사한다",
            "examples/lab_pipeline/lab_pipeline.salproj", ("project", "--check", LAB), QUIET),
    Command("lab-pipeline-verify", "검체 분석 파이프라인의 요구사항·위험 통제 5건과 테스트 4건을 세 엔진에서 검증한다",
            "examples/lab_pipeline/README.md", ("verify", LAB),
            (0, "RC-LAB-DILUTION [risk_control, hazard=HZ-LAB-WRONG-CONCENTRATION]\n"
                "  implementation $ROOT/examples/lab_pipeline/lab/sample.sal:62:11 dilution_mg_per_ml\n"
                "  test $ROOT/examples/lab_pipeline/main.sal:33:4 computes_exact_dilution_and_mcg_conversion\n"
                "REQ-LAB-DILUTION [requirement]\n"
                "  implementation $ROOT/examples/lab_pipeline/lab/sample.sal:62:11 dilution_mg_per_ml\n"
                "  implementation $ROOT/examples/lab_pipeline/lab/sample.sal:72:11 microgram_to_milligram\n"
                "  test $ROOT/examples/lab_pipeline/main.sal:33:4 computes_exact_dilution_and_mcg_conversion\n"
                "REQ-LAB-FILTER [requirement]\n"
                "  implementation $ROOT/examples/lab_pipeline/lab/analyzer.sal:37:11 filter_and_sum\n"
                "  implementation $ROOT/examples/lab_pipeline/lab/analyzer.sal:56:11 drop_calibration_head\n"
                "  test $ROOT/examples/lab_pipeline/main.sal:49:4 filters_outliers_and_drops_calibration_head\n"
                "REQ-LAB-PIPE [requirement]\n"
                "  implementation $ROOT/examples/lab_pipeline/lab/analyzer.sal:17:11 add_offset\n"
                "  implementation $ROOT/examples/lab_pipeline/lab/analyzer.sal:23:11 scale_reading\n"
                "  implementation $ROOT/examples/lab_pipeline/lab/analyzer.sal:29:11 calibrate\n"
                "  test $ROOT/examples/lab_pipeline/main.sal:40:4 calibrates_readings_through_pipe\n"
                "REQ-LAB-SUMMARY [requirement]\n"
                "  implementation $ROOT/examples/lab_pipeline/lab/report.sal:11:11 note_or_default\n"
                "  implementation $ROOT/examples/lab_pipeline/lab/report.sal:18:11 format_batch_summary\n"
                "  implementation $ROOT/examples/lab_pipeline/lab/sample.sal:44:11 format_stat_repeat\n"
                "  implementation $ROOT/examples/lab_pipeline/lab/sample.sal:53:11 tagged_batch_id\n"
                "  test $ROOT/examples/lab_pipeline/main.sal:59:4 formats_summary_with_optional_note_and_zero_guard\n"
                "5 IDs, 0 issues (static links)\n"
                "passed computes_exact_dilution_and_mcg_conversion ($ROOT/examples/lab_pipeline/main.sal:33)\n"
                "passed calibrates_readings_through_pipe ($ROOT/examples/lab_pipeline/main.sal:40)\n"
                "passed filters_outliers_and_drops_calibration_head ($ROOT/examples/lab_pipeline/main.sal:49)\n"
                "passed formats_summary_with_optional_note_and_zero_guard ($ROOT/examples/lab_pipeline/main.sal:59)\n"
                "4 passed, 0 failed, 0 errors\n", "")),
    Command("ct-registration-project", "CT/MRI 3D 좌표 정합 프로젝트의 진입점·검사 범위·요구사항 경로를 해석한다",
            "examples/ct_registration/ct_registration.salproj", ("project", CTREG),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/ct_registration/main.sal",'
                '"checks":"$JSON_ROOT/examples/ct_registration/",'
                '"requirements":"$JSON_ROOT/examples/ct_registration/ct_registration.requirements.txt"}\n', "")),
    Command("ct-registration-project-check", "CT/MRI 3D 좌표 정합 프로젝트를 검사한다",
            "examples/ct_registration/ct_registration.salproj", ("project", "--check", CTREG), QUIET),
    Command("ct-registration-verify", "3D 좌표 정합의 요구사항·위험 통제 5건과 테스트 4건을 세 엔진에서 검증한다",
            "examples/ct_registration/README.md", ("verify", CTREG),
            (0, "RC-GEO-SPACE [risk_control, hazard=HZ-GEO-LR-FLIP]\n"
                "  implementation $ROOT/examples/ct_registration/geo/space.sal:9:11 ras_to_lps\n"
                "  implementation $ROOT/examples/ct_registration/geo/space.sal:17:11 registration_error_mm\n"
                "  test $ROOT/examples/ct_registration/main.sal:35:4 aligns_ras_to_lps_and_measures_distance\n"
                "REQ-GEO-QC [requirement]\n"
                "  implementation $ROOT/examples/ct_registration/geo/qc.sal:15:11 first_exceeding_index\n"
                "  implementation $ROOT/examples/ct_registration/geo/qc.sal:33:11 evaluate_landmarks\n"
                "  test $ROOT/examples/ct_registration/main.sal:66:4 finds_first_landmark_exceeding_threshold\n"
                "REQ-GEO-REPORT [requirement]\n"
                "  implementation $ROOT/examples/ct_registration/geo/qc.sal:49:11 format_verdict\n"
                "  test $ROOT/examples/ct_registration/main.sal:75:4 formats_all_qc_verdicts\n"
                "REQ-GEO-SLICE [requirement]\n"
                "  implementation $ROOT/examples/ct_registration/geo/slice.sal:14:11 series_span_mm\n"
                "  implementation $ROOT/examples/ct_registration/geo/slice.sal:28:11 series_span_cm\n"
                "  test $ROOT/examples/ct_registration/main.sal:46:4 validates_slice_span_and_rejects_invalid_inputs\n"
                "REQ-GEO-SPACE [requirement]\n"
                "  implementation $ROOT/examples/ct_registration/geo/space.sal:9:11 ras_to_lps\n"
                "  implementation $ROOT/examples/ct_registration/geo/space.sal:17:11 registration_error_mm\n"
                "  implementation $ROOT/examples/ct_registration/geo/space.sal:24:11 within_tolerance\n"
                "  test $ROOT/examples/ct_registration/main.sal:35:4 aligns_ras_to_lps_and_measures_distance\n"
                "5 IDs, 0 issues (static links)\n"
                "passed aligns_ras_to_lps_and_measures_distance ($ROOT/examples/ct_registration/main.sal:35)\n"
                "passed validates_slice_span_and_rejects_invalid_inputs ($ROOT/examples/ct_registration/main.sal:46)\n"
                "passed finds_first_landmark_exceeding_threshold ($ROOT/examples/ct_registration/main.sal:66)\n"
                "passed formats_all_qc_verdicts ($ROOT/examples/ct_registration/main.sal:75)\n"
                "4 passed, 0 failed, 0 errors\n", "")),
    Command("hl7-triage-project", "HL7 응급실 메시지 라우팅 프로젝트의 진입점·검사 범위·요구사항 경로를 해석한다",
            "examples/hl7_triage/hl7_triage.salproj", ("project", HL7),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/hl7_triage/main.sal",'
                '"checks":"$JSON_ROOT/examples/hl7_triage/",'
                '"requirements":"$JSON_ROOT/examples/hl7_triage/hl7_triage.requirements.txt"}\n', "")),
    Command("hl7-triage-project-check", "HL7 응급실 메시지 라우팅 프로젝트를 검사한다",
            "examples/hl7_triage/hl7_triage.salproj", ("project", "--check", HL7), QUIET),
    Command("hl7-triage-verify", "HL7 라우팅의 요구사항·위험 통제 6건과 동기·비동기 테스트 4건을 세 엔진에서 검증한다",
            "examples/hl7_triage/README.md", ("verify", HL7),
            (0, "RC-HL7-PARSE [risk_control, hazard=HZ-HL7-MALFORMED-MSG]\n"
                "  implementation $ROOT/examples/hl7_triage/hl7/parser.sal:25:11 parse_message\n"
                "  test $ROOT/examples/hl7_triage/main.sal:43:4 parses_valid_envelope_and_rejects_malformed_messages\n"
                "RC-HL7-SLA [risk_control, hazard=HZ-HL7-LATE-ACK]\n"
                "  implementation $ROOT/examples/hl7_triage/hl7/triage.sal:37:11 meets_ack_sla\n"
                "  test $ROOT/examples/hl7_triage/main.sal:87:10 enforces_ack_sla_and_deadline_cancellation\n"
                "REQ-HL7-ACK [requirement]\n"
                "  implementation $ROOT/examples/hl7_triage/hl7/parser.sal:50:11 build_ack\n"
                "  test $ROOT/examples/hl7_triage/main.sal:68:4 builds_aa_and_ae_acknowledgements\n"
                "REQ-HL7-DISPATCH [requirement]\n"
                "  implementation $ROOT/examples/hl7_triage/hl7/router.sal:26:17 score_batch_parallel\n"
                "  implementation $ROOT/examples/hl7_triage/hl7/triage.sal:9:11 priority_for\n"
                "  implementation $ROOT/examples/hl7_triage/hl7/triage.sal:20:11 triage_weight\n"
                "  test $ROOT/examples/hl7_triage/main.sal:77:10 computes_parallel_triage_weights\n"
                "REQ-HL7-PARSE [requirement]\n"
                "  implementation $ROOT/examples/hl7_triage/hl7/parser.sal:25:11 parse_message\n"
                "  test $ROOT/examples/hl7_triage/main.sal:43:4 parses_valid_envelope_and_rejects_malformed_messages\n"
                "REQ-HL7-SLA [requirement]\n"
                "  implementation $ROOT/examples/hl7_triage/hl7/router.sal:43:17 dispatch_with_deadline\n"
                "  implementation $ROOT/examples/hl7_triage/hl7/triage.sal:37:11 meets_ack_sla\n"
                "  test $ROOT/examples/hl7_triage/main.sal:87:10 enforces_ack_sla_and_deadline_cancellation\n"
                "6 IDs, 0 issues (static links)\n"
                "passed parses_valid_envelope_and_rejects_malformed_messages ($ROOT/examples/hl7_triage/main.sal:43)\n"
                "passed builds_aa_and_ae_acknowledgements ($ROOT/examples/hl7_triage/main.sal:68)\n"
                "passed computes_parallel_triage_weights ($ROOT/examples/hl7_triage/main.sal:77)\n"
                "passed enforces_ack_sla_and_deadline_cancellation ($ROOT/examples/hl7_triage/main.sal:87)\n"
                "4 passed, 0 failed, 0 errors\n", "")),
    Command("project-device-supervisor", "의료기기 감시자 프로젝트 설정을 JSON으로 해석한다",
            "examples/device_supervisor/device_supervisor.salproj", ("project", SUPERVISOR),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/device_supervisor/main.sal",'
                '"checks":"$JSON_ROOT/examples/device_supervisor/",'
                '"requirements":"$JSON_ROOT/examples/device_supervisor/device_supervisor.requirements.txt"}\n', "")),
    Command("project-check-device-supervisor", "의료기기 감시자 프로젝트 파일의 문법·경로가 유효하다",
            "examples/device_supervisor/device_supervisor.salproj", ("project", "--check", SUPERVISOR), QUIET),
    Command("verify-device-supervisor", "의료기기 감시자 요구사항·위험 통제 추적성과 세 엔진 테스트를 검증한다",
            "examples/device_supervisor/README.md", ("verify", SUPERVISOR),
            (0, "RC-SUP-AUDIT [risk_control, hazard=HAZ-SUP-AUDIT-GAP]\n"
                "  implementation $ROOT/examples/device_supervisor/sup/policy.sal:13:11 audit_fault\n"
                "  test $ROOT/examples/device_supervisor/main.sal:43:10 transient_and_spaced_faults_recover\n"
                "  test $ROOT/examples/device_supervisor/main.sal:63:10 burst_faults_escalate_to_safe_mode\n"
                "RC-SUP-ESCALATE [risk_control, hazard=HAZ-SUP-RESTART-LOOP]\n"
                "  implementation $ROOT/examples/device_supervisor/sup/policy.sal:31:17 supervise_burst\n"
                "  implementation $ROOT/examples/device_supervisor/sup/worker.sal:39:17 burst_fault_worker\n"
                "  test $ROOT/examples/device_supervisor/main.sal:63:10 burst_faults_escalate_to_safe_mode\n"
                "REQ-SUP-AUDIT [requirement]\n"
                "  implementation $ROOT/examples/device_supervisor/sup/policy.sal:13:11 audit_fault\n"
                "  implementation $ROOT/examples/device_supervisor/sup/policy.sal:49:11 verdict_label\n"
                "  test $ROOT/examples/device_supervisor/main.sal:43:10 transient_and_spaced_faults_recover\n"
                "  test $ROOT/examples/device_supervisor/main.sal:63:10 burst_faults_escalate_to_safe_mode\n"
                "REQ-SUP-CONFIG [requirement]\n"
                "  implementation $ROOT/examples/device_supervisor/sup/config.sal:27:11 make_config\n"
                "  implementation $ROOT/examples/device_supervisor/sup/config.sal:41:11 config_device_id\n"
                "  implementation $ROOT/examples/device_supervisor/sup/config.sal:47:11 config_max_restarts\n"
                "  implementation $ROOT/examples/device_supervisor/sup/config.sal:53:11 config_window_ticks\n"
                "  test $ROOT/examples/device_supervisor/main.sal:33:4 config_arc_shares_validated_fields\n"
                "REQ-SUP-ESCALATE [requirement]\n"
                "  implementation $ROOT/examples/device_supervisor/sup/policy.sal:31:17 supervise_burst\n"
                "  implementation $ROOT/examples/device_supervisor/sup/worker.sal:39:17 burst_fault_worker\n"
                "  test $ROOT/examples/device_supervisor/main.sal:63:10 burst_faults_escalate_to_safe_mode\n"
                "REQ-SUP-RECOVER [requirement]\n"
                "  implementation $ROOT/examples/device_supervisor/sup/policy.sal:21:17 supervise_transient\n"
                "  implementation $ROOT/examples/device_supervisor/sup/policy.sal:40:17 supervise_spaced\n"
                "  implementation $ROOT/examples/device_supervisor/sup/worker.sal:23:17 transient_sensor_worker\n"
                "  implementation $ROOT/examples/device_supervisor/sup/worker.sal:50:17 spaced_fault_worker\n"
                "  test $ROOT/examples/device_supervisor/main.sal:43:10 transient_and_spaced_faults_recover\n"
                "6 IDs, 0 issues (static links)\n"
                "passed config_arc_shares_validated_fields ($ROOT/examples/device_supervisor/main.sal:33)\n"
                "passed transient_and_spaced_faults_recover ($ROOT/examples/device_supervisor/main.sal:43)\n"
                "passed burst_faults_escalate_to_safe_mode ($ROOT/examples/device_supervisor/main.sal:63)\n"
                "3 passed, 0 failed, 0 errors\n", "")),
    Command("project-med-coding", "임상 용어 검증기 프로젝트 설정을 JSON으로 해석한다",
            "examples/med_coding/med_coding.salproj", ("project", MEDCOD),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/med_coding/main.sal",'
                '"checks":"$JSON_ROOT/examples/med_coding/",'
                '"requirements":"$JSON_ROOT/examples/med_coding/med_coding.requirements.txt"}\n', "")),
    Command("project-check-med-coding", "임상 용어 검증기 프로젝트 파일의 문법·경로가 유효하다",
            "examples/med_coding/med_coding.salproj", ("project", "--check", MEDCOD), QUIET),
    Command("verify-med-coding", "임상 용어 검증기 요구사항·위험 통제 추적성과 세 엔진 테스트를 검증한다",
            "examples/med_coding/README.md", ("verify", MEDCOD),
            (0, "RC-COD-AUDIT [risk_control, hazard=HAZ-COD-UNAUDITED-CODE]\n"
                "  implementation $ROOT/examples/med_coding/coding/registry.sal:12:11 audit_bundle\n"
                "  test $ROOT/examples/med_coding/main.sal:170:4 registry_audits_bundles_and_builds_tier_summary\n"
                "RC-COD-PARSE [risk_control, hazard=HAZ-COD-INVALID-TERM]\n"
                "  implementation $ROOT/examples/med_coding/coding/validator.sal:27:11 is_valid_loinc\n"
                "  implementation $ROOT/examples/med_coding/coding/validator.sal:37:11 is_valid_snomed\n"
                "  test $ROOT/examples/med_coding/main.sal:135:4 runtime_terminology_parsers_accept_valid_and_reject_corrupt_codes\n"
                "REQ-COD-AUDIT [requirement]\n"
                "  implementation $ROOT/examples/med_coding/coding/registry.sal:12:11 audit_bundle\n"
                "  implementation $ROOT/examples/med_coding/coding/registry.sal:37:11 build_summary\n"
                "  test $ROOT/examples/med_coding/main.sal:170:4 registry_audits_bundles_and_builds_tier_summary\n"
                "REQ-COD-CLONE [requirement]\n"
                "  implementation $ROOT/examples/med_coding/coding/protocol.sal:34:11 risk_tier\n"
                "  test $ROOT/examples/med_coding/main.sal:161:4 derived_clone_preserves_clinical_record_weight\n"
                "REQ-COD-CONCEPT [requirement]\n"
                "  implementation $ROOT/examples/med_coding/coding/protocol.sal:7:11 lab_weight\n"
                "  implementation $ROOT/examples/med_coding/coding/protocol.sal:16:11 diagnosis_weight\n"
                "  implementation $ROOT/examples/med_coding/coding/protocol.sal:25:11 procedure_weight\n"
                "  test $ROOT/examples/med_coding/main.sal:149:4 concept_polymorphism_evaluates_all_clinical_records\n"
                "REQ-COD-PARSE [requirement]\n"
                "  implementation $ROOT/examples/med_coding/coding/validator.sal:27:11 is_valid_loinc\n"
                "  implementation $ROOT/examples/med_coding/coding/validator.sal:37:11 is_valid_snomed\n"
                "  implementation $ROOT/examples/med_coding/coding/validator.sal:46:11 is_valid_kcd8\n"
                "  implementation $ROOT/examples/med_coding/coding/validator.sal:55:11 is_valid_kcd9\n"
                "  implementation $ROOT/examples/med_coding/coding/validator.sal:64:11 is_valid_order_id\n"
                "  test $ROOT/examples/med_coding/main.sal:135:4 runtime_terminology_parsers_accept_valid_and_reject_corrupt_codes\n"
                "6 IDs, 0 issues (static links)\n"
                "passed runtime_terminology_parsers_accept_valid_and_reject_corrupt_codes ($ROOT/examples/med_coding/main.sal:135)\n"
                "passed concept_polymorphism_evaluates_all_clinical_records ($ROOT/examples/med_coding/main.sal:149)\n"
                "passed derived_clone_preserves_clinical_record_weight ($ROOT/examples/med_coding/main.sal:161)\n"
                "passed registry_audits_bundles_and_builds_tier_summary ($ROOT/examples/med_coding/main.sal:170)\n"
                "4 passed, 0 failed, 0 errors\n", "")),
    Command("project-telemetry-frame", "이진 텔레메트리 패킷 프로젝트 설정을 JSON으로 해석한다",
            "examples/telemetry_frame/telemetry_frame.salproj", ("project", TELEMETRY),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/telemetry_frame/main.sal",'
                '"checks":"$JSON_ROOT/examples/telemetry_frame/",'
                '"requirements":"$JSON_ROOT/examples/telemetry_frame/telemetry_frame.requirements.txt"}\n', "")),
    Command("project-check-telemetry-frame", "이진 텔레메트리 패킷 프로젝트 파일의 문법·경로가 유효하다",
            "examples/telemetry_frame/telemetry_frame.salproj", ("project", "--check", TELEMETRY), QUIET),
    Command("verify-telemetry-frame", "이진 텔레메트리 패킷 요구사항·위험 통제 추적성과 세 엔진 테스트를 검증한다",
            "examples/telemetry_frame/README.md", ("verify", TELEMETRY),
            (0, "RC-TF-CHECKSUM [risk_control, hazard=HAZ-TF-CORRUPT-PACKET]\n"
                "  implementation $ROOT/examples/telemetry_frame/wire/codec.sal:42:11 checksum_prefix\n"
                "  implementation $ROOT/examples/telemetry_frame/wire/packet.sal:58:11 decode_frame\n"
                "  test $ROOT/examples/telemetry_frame/main.sal:73:4 tampered_checksum_and_short_frame_are_rejected\n"
                "REQ-TF-CHECKSUM [requirement]\n"
                "  implementation $ROOT/examples/telemetry_frame/wire/codec.sal:42:11 checksum_prefix\n"
                "  implementation $ROOT/examples/telemetry_frame/wire/packet.sal:87:11 tamper_checksum\n"
                "  test $ROOT/examples/telemetry_frame/main.sal:73:4 tampered_checksum_and_short_frame_are_rejected\n"
                "REQ-TF-DECODE [requirement]\n"
                "  implementation $ROOT/examples/telemetry_frame/wire/codec.sal:28:11 read_u16_be\n"
                "  implementation $ROOT/examples/telemetry_frame/wire/packet.sal:58:11 decode_frame\n"
                "  implementation $ROOT/examples/telemetry_frame/wire/packet.sal:108:11 error_code\n"
                "  test $ROOT/examples/telemetry_frame/main.sal:53:4 frame_roundtrip_preserves_all_fields\n"
                "REQ-TF-ENCODE [requirement]\n"
                "  implementation $ROOT/examples/telemetry_frame/wire/codec.sal:16:11 push_u16_be\n"
                "  implementation $ROOT/examples/telemetry_frame/wire/packet.sal:35:11 encode_frame\n"
                "  test $ROOT/examples/telemetry_frame/main.sal:53:4 frame_roundtrip_preserves_all_fields\n"
                "REQ-TF-WAVEFORM [requirement]\n"
                "  implementation $ROOT/examples/telemetry_frame/wire/waveform.sal:10:11 peak_to_peak\n"
                "  implementation $ROOT/examples/telemetry_frame/wire/waveform.sal:28:11 mean_mv\n"
                "  implementation $ROOT/examples/telemetry_frame/wire/waveform.sal:38:11 has_saturation\n"
                "  test $ROOT/examples/telemetry_frame/main.sal:102:4 waveform_window_computes_amplitude_mean_and_saturation\n"
                "5 IDs, 0 issues (static links)\n"
                "passed frame_roundtrip_preserves_all_fields ($ROOT/examples/telemetry_frame/main.sal:53)\n"
                "passed tampered_checksum_and_short_frame_are_rejected ($ROOT/examples/telemetry_frame/main.sal:73)\n"
                "passed waveform_window_computes_amplitude_mean_and_saturation ($ROOT/examples/telemetry_frame/main.sal:102)\n"
                "3 passed, 0 failed, 0 errors\n", "")),
    Command("project-infusion-pump", "주입 펌프 상태 머신 프로젝트 설정을 JSON으로 해석한다",
            "examples/infusion_pump/infusion_pump.salproj", ("project", PUMP),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/infusion_pump/main.sal",'
                '"checks":"$JSON_ROOT/examples/infusion_pump/",'
                '"requirements":"$JSON_ROOT/examples/infusion_pump/infusion_pump.requirements.txt"}\n', "")),
    Command("project-check-infusion-pump", "주입 펌프 상태 머신 프로젝트 파일의 문법·경로가 유효하다",
            "examples/infusion_pump/infusion_pump.salproj", ("project", "--check", PUMP), QUIET),
    Command("verify-infusion-pump", "주입 펌프 상태 머신 요구사항·위험 통제 추적성과 세 엔진 테스트를 검증한다",
            "examples/infusion_pump/README.md", ("verify", PUMP),
            (0, "RC-PUMP-INTERLOCK [risk_control, hazard=HAZ-PUMP-UNPRIMED-START]\n"
                "  implementation $ROOT/examples/infusion_pump/pump/state.sal:38:11 transition\n"
                "  test $ROOT/examples/infusion_pump/main.sal:67:4 state_machine_enforces_priming_and_alarm_interlocks\n"
                "RC-PUMP-OVERDOSE [risk_control, hazard=HAZ-PUMP-OVERINFUSION]\n"
                "  implementation $ROOT/examples/infusion_pump/pump/controller.sal:22:11 run_guarded_session\n"
                "  implementation $ROOT/examples/infusion_pump/pump/dosing.sal:46:11 evaluate_guardrail\n"
                "  test $ROOT/examples/infusion_pump/main.sal:56:4 ders_guardrail_distinguishes_normal_soft_and_hard_limits\n"
                "  test $ROOT/examples/infusion_pump/main.sal:98:4 guarded_controller_completes_valid_and_blocks_hard_limit\n"
                "REQ-PUMP-AUDIT [requirement]\n"
                "  implementation $ROOT/examples/infusion_pump/pump/controller.sal:22:11 run_guarded_session\n"
                "  test $ROOT/examples/infusion_pump/main.sal:98:4 guarded_controller_completes_valid_and_blocks_hard_limit\n"
                "REQ-PUMP-DOSE [requirement]\n"
                "  implementation $ROOT/examples/infusion_pump/pump/dosing.sal:17:11 total_dose_mg\n"
                "  implementation $ROOT/examples/infusion_pump/pump/dosing.sal:26:11 mass_rate_mg_per_h\n"
                "  implementation $ROOT/examples/infusion_pump/pump/dosing.sal:36:11 flow_rate_ml_per_h\n"
                "  test $ROOT/examples/infusion_pump/main.sal:45:4 compound_ucum_units_compute_exact_infusion_flow_rate\n"
                "REQ-PUMP-GUARD [requirement]\n"
                "  implementation $ROOT/examples/infusion_pump/pump/dosing.sal:46:11 evaluate_guardrail\n"
                "  implementation $ROOT/examples/infusion_pump/pump/dosing.sal:65:11 verdict_name\n"
                "  test $ROOT/examples/infusion_pump/main.sal:56:4 ders_guardrail_distinguishes_normal_soft_and_hard_limits\n"
                "REQ-PUMP-STATE [requirement]\n"
                "  implementation $ROOT/examples/infusion_pump/pump/state.sal:38:11 transition\n"
                "  implementation $ROOT/examples/infusion_pump/pump/state.sal:78:11 state_name\n"
                "  implementation $ROOT/examples/infusion_pump/pump/state.sal:91:11 error_name\n"
                "  test $ROOT/examples/infusion_pump/main.sal:67:4 state_machine_enforces_priming_and_alarm_interlocks\n"
                "6 IDs, 0 issues (static links)\n"
                "passed compound_ucum_units_compute_exact_infusion_flow_rate ($ROOT/examples/infusion_pump/main.sal:45)\n"
                "passed ders_guardrail_distinguishes_normal_soft_and_hard_limits ($ROOT/examples/infusion_pump/main.sal:56)\n"
                "passed state_machine_enforces_priming_and_alarm_interlocks ($ROOT/examples/infusion_pump/main.sal:67)\n"
                "passed guarded_controller_completes_valid_and_blocks_hard_limit ($ROOT/examples/infusion_pump/main.sal:98)\n"
                "4 passed, 0 failed, 0 errors\n", "")),
    Command("project-dicom-deid", "DICOM 비식별화 프로젝트 설정을 JSON으로 해석한다",
            "examples/dicom_deid/dicom_deid.salproj", ("project", DEID),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/dicom_deid/main.sal",'
                '"checks":"$JSON_ROOT/examples/dicom_deid/",'
                '"requirements":"$JSON_ROOT/examples/dicom_deid/dicom_deid.requirements.txt"}\n', "")),
    Command("project-check-dicom-deid", "DICOM 비식별화 프로젝트 파일의 문법·경로가 유효하다",
            "examples/dicom_deid/dicom_deid.salproj", ("project", "--check", DEID), QUIET),
    Command("verify-dicom-deid", "DICOM 비식별화 요구사항·위험 통제 추적성과 세 엔진 테스트를 검증한다",
            "examples/dicom_deid/README.md", ("verify", DEID),
            (0, "RC-DEID-DICM [risk_control, hazard=HAZ-DEID-CORRUPT-HEADER]\n"
                "  implementation $ROOT/examples/dicom_deid/deid/part10.sal:37:11 has_valid_dicm_magic\n"
                "  test $ROOT/examples/dicom_deid/main.sal:114:4 part10_preamble_builds_and_validates_dicm_magic\n"
                "RC-DEID-PHI [risk_control, hazard=HAZ-DEID-PHI-LEAK]\n"
                "  implementation $ROOT/examples/dicom_deid/deid/part10.sal:50:11 audit_ingest\n"
                "  implementation $ROOT/examples/dicom_deid/deid/profile.sal:29:11 deidentify_study\n"
                "  test $ROOT/examples/dicom_deid/main.sal:78:4 ps315_profile_pseudonymizes_and_rejects_unsupported_sop\n"
                "  test $ROOT/examples/dicom_deid/main.sal:131:4 audit_ingest_logs_deidentified_metadata_only\n"
                "RC-DEID-UID [risk_control, hazard=HAZ-DEID-MALFORMED-UID]\n"
                "  implementation $ROOT/examples/dicom_deid/deid/uid.sal:24:11 is_valid_uid\n"
                "  test $ROOT/examples/dicom_deid/main.sal:60:4 dicom_uid_and_sop_transfer_syntax_classification\n"
                "REQ-DEID-AUDIT [requirement]\n"
                "  implementation $ROOT/examples/dicom_deid/deid/part10.sal:50:11 audit_ingest\n"
                "  test $ROOT/examples/dicom_deid/main.sal:131:4 audit_ingest_logs_deidentified_metadata_only\n"
                "REQ-DEID-DICM [requirement]\n"
                "  implementation $ROOT/examples/dicom_deid/deid/part10.sal:22:11 build_part10_preamble\n"
                "  implementation $ROOT/examples/dicom_deid/deid/part10.sal:37:11 has_valid_dicm_magic\n"
                "  test $ROOT/examples/dicom_deid/main.sal:114:4 part10_preamble_builds_and_validates_dicm_magic\n"
                "REQ-DEID-PROFILE [requirement]\n"
                "  implementation $ROOT/examples/dicom_deid/deid/profile.sal:29:11 deidentify_study\n"
                "  implementation $ROOT/examples/dicom_deid/deid/profile.sal:64:11 deid_error_code\n"
                "  test $ROOT/examples/dicom_deid/main.sal:78:4 ps315_profile_pseudonymizes_and_rejects_unsupported_sop\n"
                "REQ-DEID-UID [requirement]\n"
                "  implementation $ROOT/examples/dicom_deid/deid/uid.sal:24:11 is_valid_uid\n"
                "  implementation $ROOT/examples/dicom_deid/deid/uid.sal:59:11 classify_sop_class\n"
                "  implementation $ROOT/examples/dicom_deid/deid/uid.sal:73:11 classify_transfer_syntax\n"
                "  implementation $ROOT/examples/dicom_deid/deid/uid.sal:85:11 sop_label\n"
                "  implementation $ROOT/examples/dicom_deid/deid/uid.sal:96:11 ts_label\n"
                "  test $ROOT/examples/dicom_deid/main.sal:60:4 dicom_uid_and_sop_transfer_syntax_classification\n"
                "7 IDs, 0 issues (static links)\n"
                "passed dicom_uid_and_sop_transfer_syntax_classification ($ROOT/examples/dicom_deid/main.sal:60)\n"
                "passed ps315_profile_pseudonymizes_and_rejects_unsupported_sop ($ROOT/examples/dicom_deid/main.sal:78)\n"
                "passed part10_preamble_builds_and_validates_dicm_magic ($ROOT/examples/dicom_deid/main.sal:114)\n"
                "passed audit_ingest_logs_deidentified_metadata_only ($ROOT/examples/dicom_deid/main.sal:131)\n"
                "4 passed, 0 failed, 0 errors\n", "")),
    Command("project-pacs-router", "PACS 연동 라우터 프로젝트 설정을 JSON으로 해석한다",
            "examples/pacs_router/pacs_router.salproj", ("project", PACS),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/pacs_router/main.sal",'
                '"checks":"$JSON_ROOT/examples/pacs_router/",'
                '"requirements":"$JSON_ROOT/examples/pacs_router/pacs_router.requirements.txt"}\n', "")),
    Command("project-check-pacs-router", "PACS 연동 라우터 프로젝트 파일의 문법·경로가 유효하다",
            "examples/pacs_router/pacs_router.salproj", ("project", "--check", PACS), QUIET),
    Command("verify-pacs-router", "PACS 연동 라우터 요구사항·위험 통제 추적성과 세 엔진 테스트를 검증한다",
            "examples/pacs_router/README.md", ("verify", PACS),
            (0, "RC-PACS-AET [risk_control, hazard=HAZ-PACS-INVALID-AET]\n"
                "  implementation $ROOT/examples/pacs_router/pacs/aet.sal:9:11 is_valid_ae_title\n"
                "  test $ROOT/examples/pacs_router/main.sal:64:4 ae_title_validation_and_routing_destinations\n"
                "RC-PACS-MISMATCH [risk_control, hazard=HAZ-PACS-WRONG-MODALITY]\n"
                "  implementation $ROOT/examples/pacs_router/pacs/worklist.sal:28:11 reconcile_worklist\n"
                "  test $ROOT/examples/pacs_router/main.sal:82:4 worklist_reconciliation_accepts_match_and_rejects_mismatch\n"
                "RC-PACS-RETRY [risk_control, hazard=HAZ-PACS-SILENT-DROP]\n"
                "  implementation $ROOT/examples/pacs_router/pacs/forwarder.sal:20:11 on_store_failure\n"
                "  implementation $ROOT/examples/pacs_router/pacs/forwarder.sal:54:17 forward_to_down_pacs\n"
                "  test $ROOT/examples/pacs_router/main.sal:104:10 cstore_supervisor_recovers_transient_and_escalates_outage\n"
                "RC-PACS-SLA [risk_control, hazard=HAZ-PACS-STAT-DELAY]\n"
                "  implementation $ROOT/examples/pacs_router/pacs/forwarder.sal:82:17 fanout_study\n"
                "  test $ROOT/examples/pacs_router/main.sal:120:10 fanout_completes_within_budget_and_cancels_slow_archive\n"
                "REQ-PACS-AET [requirement]\n"
                "  implementation $ROOT/examples/pacs_router/pacs/aet.sal:9:11 is_valid_ae_title\n"
                "  implementation $ROOT/examples/pacs_router/pacs/aet.sal:19:11 primary_destination\n"
                "  implementation $ROOT/examples/pacs_router/pacs/aet.sal:31:11 secondary_destination\n"
                "  test $ROOT/examples/pacs_router/main.sal:64:4 ae_title_validation_and_routing_destinations\n"
                "REQ-PACS-FANOUT [requirement]\n"
                "  implementation $ROOT/examples/pacs_router/pacs/forwarder.sal:82:17 fanout_study\n"
                "  test $ROOT/examples/pacs_router/main.sal:120:10 fanout_completes_within_budget_and_cancels_slow_archive\n"
                "REQ-PACS-RETRY [requirement]\n"
                "  implementation $ROOT/examples/pacs_router/pacs/forwarder.sal:20:11 on_store_failure\n"
                "  implementation $ROOT/examples/pacs_router/pacs/forwarder.sal:47:17 forward_with_retry\n"
                "  implementation $ROOT/examples/pacs_router/pacs/forwarder.sal:54:17 forward_to_down_pacs\n"
                "  test $ROOT/examples/pacs_router/main.sal:104:10 cstore_supervisor_recovers_transient_and_escalates_outage\n"
                "REQ-PACS-WORKLIST [requirement]\n"
                "  implementation $ROOT/examples/pacs_router/pacs/worklist.sal:28:11 reconcile_worklist\n"
                "  implementation $ROOT/examples/pacs_router/pacs/worklist.sal:60:11 worklist_error_code\n"
                "  test $ROOT/examples/pacs_router/main.sal:82:4 worklist_reconciliation_accepts_match_and_rejects_mismatch\n"
                "8 IDs, 0 issues (static links)\n"
                "passed ae_title_validation_and_routing_destinations ($ROOT/examples/pacs_router/main.sal:64)\n"
                "passed worklist_reconciliation_accepts_match_and_rejects_mismatch ($ROOT/examples/pacs_router/main.sal:82)\n"
                "passed cstore_supervisor_recovers_transient_and_escalates_outage ($ROOT/examples/pacs_router/main.sal:104)\n"
                "passed fanout_completes_within_budget_and_cancels_slow_archive ($ROOT/examples/pacs_router/main.sal:120)\n"
                "4 passed, 0 failed, 0 errors\n", "")),
    Command("project-embedded-pid", "embedded_pid.salproj의 경로를 JSON으로 푼다",
            "examples/embedded_pid/embedded_pid.salproj", ("project", PID),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/embedded_pid/main.sal",'
                '"checks":"$JSON_ROOT/examples/embedded_pid/",'
                '"requirements":"$JSON_ROOT/examples/embedded_pid/embedded_pid.requirements.txt"}\n', "")),
    Command("project-check-embedded-pid", "embedded_pid.salproj 형식을 조용히 확인한다",
            "examples/embedded_pid/embedded_pid.salproj", ("project", "--check", PID), QUIET),
    Command("verify-embedded-pid", "embedded_pid 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/embedded_pid/README.md", ("verify", PID),
            (0, "RC-PID-OVERTEMP [risk_control, hazard=HAZ-PID-THERMAL-BURN]\n"
                "  implementation $ROOT/examples/embedded_pid/pid/clamp.sal:38:11 apply_overtemp_cutoff\n"
                "  test $ROOT/examples/embedded_pid/main.sal:68:4 overtemp_forces_zero_duty_and_clears_integral\n"
                "RC-PID-SAFE-STEP [risk_control, hazard=HAZ-PID-CONTROL-LOSS]\n"
                "  implementation $ROOT/examples/embedded_pid/pid/step.sal:34:11 compute_duty\n"
                "  test $ROOT/examples/embedded_pid/main.sal:78:4 invalid_timestep_fails_safe_to_zero\n"
                "REQ-PID-001 [requirement]\n"
                "  implementation $ROOT/examples/embedded_pid/pid/gains.sal:8:11 incubator_kp\n"
                "  implementation $ROOT/examples/embedded_pid/pid/gains.sal:14:11 incubator_ki\n"
                "  implementation $ROOT/examples/embedded_pid/pid/gains.sal:20:11 incubator_kd\n"
                "  implementation $ROOT/examples/embedded_pid/pid/step.sal:34:11 compute_duty\n"
                "  test $ROOT/examples/embedded_pid/main.sal:49:4 warming_produces_positive_duty\n"
                "REQ-PID-002 [requirement]\n"
                "  implementation $ROOT/examples/embedded_pid/pid/clamp.sal:7:11 clamp_range\n"
                "  implementation $ROOT/examples/embedded_pid/pid/clamp.sal:19:11 clamp_duty\n"
                "  implementation $ROOT/examples/embedded_pid/pid/clamp.sal:28:11 clamp_integral\n"
                "  implementation $ROOT/examples/embedded_pid/pid/gains.sal:26:11 incubator_integral_limit\n"
                "  implementation $ROOT/examples/embedded_pid/pid/gains.sal:32:11 incubator_max_duty\n"
                "  implementation $ROOT/examples/embedded_pid/pid/step.sal:12:11 next_integral\n"
                "  implementation $ROOT/examples/embedded_pid/pid/step.sal:34:11 compute_duty\n"
                "  test $ROOT/examples/embedded_pid/main.sal:57:4 saturation_and_anti_windup_hold\n"
                "REQ-PID-003 [requirement]\n"
                "  implementation $ROOT/examples/embedded_pid/pid/clamp.sal:38:11 apply_overtemp_cutoff\n"
                "  implementation $ROOT/examples/embedded_pid/pid/gains.sal:38:11 incubator_cutoff_temp\n"
                "  implementation $ROOT/examples/embedded_pid/pid/step.sal:12:11 next_integral\n"
                "  implementation $ROOT/examples/embedded_pid/pid/step.sal:34:11 compute_duty\n"
                "  test $ROOT/examples/embedded_pid/main.sal:68:4 overtemp_forces_zero_duty_and_clears_integral\n"
                "  test $ROOT/examples/embedded_pid/main.sal:78:4 invalid_timestep_fails_safe_to_zero\n"
                "5 IDs, 0 issues (static links)\n"
                "passed warming_produces_positive_duty ($ROOT/examples/embedded_pid/main.sal:49)\n"
                "passed saturation_and_anti_windup_hold ($ROOT/examples/embedded_pid/main.sal:57)\n"
                "passed overtemp_forces_zero_duty_and_clears_integral ($ROOT/examples/embedded_pid/main.sal:68)\n"
                "passed invalid_timestep_fails_safe_to_zero ($ROOT/examples/embedded_pid/main.sal:78)\n"
                "4 passed, 0 failed, 0 errors\n", "")),
    Command("project-clinical-math-lib", "clinical_math_lib.salproj의 경로를 JSON으로 푼다",
            "examples/clinical_math_lib/clinical_math_lib.salproj", ("project", PKLIB),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/clinical_math_lib/demo.sal",'
                '"checks":"$JSON_ROOT/examples/clinical_math_lib/",'
                '"requirements":"$JSON_ROOT/examples/clinical_math_lib/clinical_math_lib.requirements.txt"}\n', "")),
    Command("project-check-clinical-math-lib", "clinical_math_lib.salproj 형식을 조용히 확인한다",
            "examples/clinical_math_lib/clinical_math_lib.salproj", ("project", "--check", PKLIB), QUIET),
    Command("verify-clinical-math-lib", "clinical_math_lib 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/clinical_math_lib/README.md", ("verify", PKLIB),
            (0, "RC-PK-MAX-LOAD [risk_control, hazard=HAZ-PK-OVERDOSE]\n"
                "  implementation $ROOT/examples/clinical_math_lib/pk/dosing.sal:10:11 vancomycin_loading\n"
                "  test $ROOT/examples/clinical_math_lib/demo.sal:74:4 vancomycin_loading_cap_and_interval_adjust_for_renal_function\n"
                "RC-PK-RENAL-BOUNDS [risk_control, hazard=HAZ-PK-NEPHROTOXICITY]\n"
                "  implementation $ROOT/examples/clinical_math_lib/pk/clearance.sal:11:11 cockcroft_gault\n"
                "  test $ROOT/examples/clinical_math_lib/demo.sal:56:4 cockcroft_gault_distinguishes_sex_and_renal_tiers\n"
                "REQ-PK-001 [requirement]\n"
                "  implementation $ROOT/examples/clinical_math_lib/demo.sal:15:11 evaluate_patient_tier\n"
                "  implementation $ROOT/examples/clinical_math_lib/pk/bsa.sal:9:11 approx_sqrt\n"
                "  implementation $ROOT/examples/clinical_math_lib/pk/bsa.sal:38:11 mosteller_bsa\n"
                "  implementation $ROOT/examples/clinical_math_lib/pk/bsa.sal:51:11 devine_ibw\n"
                "  test $ROOT/examples/clinical_math_lib/demo.sal:41:4 mosteller_bsa_and_ibw_match_clinical_reference\n"
                "REQ-PK-002 [requirement]\n"
                "  implementation $ROOT/examples/clinical_math_lib/demo.sal:15:11 evaluate_patient_tier\n"
                "  implementation $ROOT/examples/clinical_math_lib/pk/clearance.sal:11:11 cockcroft_gault\n"
                "  implementation $ROOT/examples/clinical_math_lib/pk/clearance.sal:34:11 renal_tier\n"
                "  test $ROOT/examples/clinical_math_lib/demo.sal:56:4 cockcroft_gault_distinguishes_sex_and_renal_tiers\n"
                "REQ-PK-003 [requirement]\n"
                "  implementation $ROOT/examples/clinical_math_lib/demo.sal:15:11 evaluate_patient_tier\n"
                "  implementation $ROOT/examples/clinical_math_lib/pk/dosing.sal:10:11 vancomycin_loading\n"
                "  implementation $ROOT/examples/clinical_math_lib/pk/dosing.sal:24:11 recommended_interval\n"
                "  implementation $ROOT/examples/clinical_math_lib/pk/dosing.sal:40:11 maintenance_rate\n"
                "  test $ROOT/examples/clinical_math_lib/demo.sal:74:4 vancomycin_loading_cap_and_interval_adjust_for_renal_function\n"
                "5 IDs, 0 issues (static links)\n"
                "passed mosteller_bsa_and_ibw_match_clinical_reference ($ROOT/examples/clinical_math_lib/demo.sal:41)\n"
                "passed cockcroft_gault_distinguishes_sex_and_renal_tiers ($ROOT/examples/clinical_math_lib/demo.sal:56)\n"
                "passed vancomycin_loading_cap_and_interval_adjust_for_renal_function ($ROOT/examples/clinical_math_lib/demo.sal:74)\n"
                "3 passed, 0 failed, 0 errors\n", "")),
    Command("project-audit-stream-cli", "audit_stream_cli.salproj의 경로를 JSON으로 푼다",
            "examples/audit_stream_cli/audit_stream_cli.salproj", ("project", AUDCLI),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/audit_stream_cli/main.sal",'
                '"checks":"$JSON_ROOT/examples/audit_stream_cli/",'
                '"requirements":"$JSON_ROOT/examples/audit_stream_cli/audit_stream_cli.requirements.txt"}\n', "")),
    Command("project-check-audit-stream-cli", "audit_stream_cli.salproj 형식을 조용히 확인한다",
            "examples/audit_stream_cli/audit_stream_cli.salproj", ("project", "--check", AUDCLI), QUIET),
    Command("verify-audit-stream-cli", "audit_stream_cli 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/audit_stream_cli/README.md", ("verify", AUDCLI),
            (0, "RC-AUD-CRIT-ESCALATE [risk_control, hazard=HAZ-AUD-MISSED-ALARM]\n"
                "  implementation $ROOT/examples/audit_stream_cli/stream/rules.sal:18:11 classify\n"
                "  test $ROOT/examples/audit_stream_cli/main.sal:65:4 escalates_critical_alarms_and_denied_access\n"
                "REQ-AUD-001 [requirement]\n"
                "  implementation $ROOT/examples/audit_stream_cli/stream/parser.sal:16:11 strip_newline\n"
                "  implementation $ROOT/examples/audit_stream_cli/stream/parser.sal:22:11 parse_line\n"
                "  test $ROOT/examples/audit_stream_cli/main.sal:49:4 parses_valid_and_rejects_malformed_lines\n"
                "REQ-AUD-002 [requirement]\n"
                "  implementation $ROOT/examples/audit_stream_cli/stream/rules.sal:18:11 classify\n"
                "  implementation $ROOT/examples/audit_stream_cli/stream/rules.sal:46:11 action_label\n"
                "  test $ROOT/examples/audit_stream_cli/main.sal:65:4 escalates_critical_alarms_and_denied_access\n"
                "REQ-AUD-003 [requirement]\n"
                "  implementation $ROOT/examples/audit_stream_cli/stream/stats.sal:17:11 empty\n"
                "  implementation $ROOT/examples/audit_stream_cli/stream/stats.sal:29:11 record\n"
                "  implementation $ROOT/examples/audit_stream_cli/stream/stats.sal:64:11 format_summary\n"
                "  test $ROOT/examples/audit_stream_cli/main.sal:81:4 aggregates_stream_summary_counts\n"
                "4 IDs, 0 issues (static links)\n"
                "passed parses_valid_and_rejects_malformed_lines ($ROOT/examples/audit_stream_cli/main.sal:49)\n"
                "passed escalates_critical_alarms_and_denied_access ($ROOT/examples/audit_stream_cli/main.sal:65)\n"
                "passed aggregates_stream_summary_counts ($ROOT/examples/audit_stream_cli/main.sal:81)\n"
                "3 passed, 0 failed, 0 errors\n", "")),
    Command("project-mllp-bridge", "mllp_bridge.salproj의 경로를 JSON으로 푼다",
            "examples/mllp_bridge/mllp_bridge.salproj", ("project", MLLP),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/mllp_bridge/server.sal",'
                '"checks":"$JSON_ROOT/examples/mllp_bridge/",'
                '"requirements":"$JSON_ROOT/examples/mllp_bridge/mllp_bridge.requirements.txt"}\n', "")),
    Command("project-check-mllp-bridge", "mllp_bridge.salproj 형식을 조용히 확인한다",
            "examples/mllp_bridge/mllp_bridge.salproj", ("project", "--check", MLLP), QUIET),
    Command("verify-mllp-bridge", "mllp_bridge 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/mllp_bridge/README.md", ("verify", MLLP),
            (0, "RC-MLLP-ACK-VERIFY [risk_control, hazard=HAZ-MLLP-SILENT-DROP]\n"
                "  implementation $ROOT/examples/mllp_bridge/mllp/ack.sal:45:11 build_ack\n"
                "  test $ROOT/examples/mllp_bridge/mllp/ack.sal:102:4 builds_aa_for_supported_messages_and_ae_for_invalid_ones\n"
                "  test $ROOT/examples/mllp_bridge/mllp/ack.sal:120:4 parses_multisegment_hl7_with_phi_isolation_without_leaking_pid\n"
                "RC-MLLP-FRAME-BOUNDARY [risk_control, hazard=HAZ-MLLP-FRAME-SMUGGLE]\n"
                "  implementation $ROOT/examples/mllp_bridge/mllp/frame.sal:45:11 decode\n"
                "  test $ROOT/examples/mllp_bridge/mllp/frame.sal:76:4 encodes_and_decodes_mllp_and_rejects_smuggled_delimiters\n"
                "REQ-MLLP-001 [requirement]\n"
                "  implementation $ROOT/examples/mllp_bridge/mllp/frame.sal:17:11 encode\n"
                "  implementation $ROOT/examples/mllp_bridge/mllp/frame.sal:45:11 decode\n"
                "  test $ROOT/examples/mllp_bridge/mllp/frame.sal:76:4 encodes_and_decodes_mllp_and_rejects_smuggled_delimiters\n"
                "REQ-MLLP-002 [requirement]\n"
                "  implementation $ROOT/examples/mllp_bridge/mllp/ack.sal:45:11 build_ack\n"
                "  implementation $ROOT/examples/mllp_bridge/mllp/ack.sal:95:11 is_accepted_ack\n"
                "  test $ROOT/examples/mllp_bridge/mllp/ack.sal:102:4 builds_aa_for_supported_messages_and_ae_for_invalid_ones\n"
                "  test $ROOT/examples/mllp_bridge/mllp/ack.sal:120:4 parses_multisegment_hl7_with_phi_isolation_without_leaking_pid\n"
                "REQ-MLLP-003 [requirement]\n"
                "  implementation $ROOT/examples/mllp_bridge/mllp/transport.sal:18:11 read_line_trimmed\n"
                "  implementation $ROOT/examples/mllp_bridge/mllp/transport.sal:28:11 parse_port\n"
                "  implementation $ROOT/examples/mllp_bridge/mllp/transport.sal:47:11 send_message\n"
                "  implementation $ROOT/examples/mllp_bridge/mllp/transport.sal:61:11 recv_frame\n"
                "  implementation $ROOT/examples/mllp_bridge/mllp/transport.sal:130:11 recv_message\n"
                "  test $ROOT/examples/mllp_bridge/mllp/transport.sal:140:4 parses_valid_and_rejects_invalid_tcp_ports\n"
                "5 IDs, 0 issues (static links)\n"
                "passed builds_aa_for_supported_messages_and_ae_for_invalid_ones ($ROOT/examples/mllp_bridge/mllp/ack.sal:102)\n"
                "passed parses_multisegment_hl7_with_phi_isolation_without_leaking_pid ($ROOT/examples/mllp_bridge/mllp/ack.sal:120)\n"
                "passed encodes_and_decodes_mllp_and_rejects_smuggled_delimiters ($ROOT/examples/mllp_bridge/mllp/frame.sal:76)\n"
                "passed parses_valid_and_rejects_invalid_tcp_ports ($ROOT/examples/mllp_bridge/mllp/transport.sal:140)\n"
                "4 passed, 0 failed, 0 errors\n", "")),
    Command("project-report-vault", "report_vault.salproj의 경로를 JSON으로 푼다",
            "examples/report_vault/report_vault.salproj", ("project", VAULT),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/report_vault/main.sal",'
                '"checks":"$JSON_ROOT/examples/report_vault/",'
                '"requirements":"$JSON_ROOT/examples/report_vault/report_vault.requirements.txt"}\n', "")),
    Command("project-check-report-vault", "report_vault.salproj 형식을 조용히 확인한다",
            "examples/report_vault/report_vault.salproj", ("project", "--check", VAULT), QUIET),
    Command("verify-report-vault", "report_vault 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/report_vault/README.md", ("verify", VAULT),
            (0, "RC-VLT-ATOMIC-NO-OVERWRITE [risk_control, hazard=HAZ-VLT-RECORD-OVERWRITE]\n"
                "  implementation $ROOT/examples/report_vault/vault/storage.sal:21:11 publish_report\n"
                "  test $ROOT/examples/report_vault/main.sal:151:4 rejects_empty_path_or_empty_payload_before_disk_io\n"
                "RC-VLT-TAMPER-DETECT [risk_control, hazard=HAZ-VLT-CORRUPT-RECORD]\n"
                "  implementation $ROOT/examples/report_vault/vault/format.sal:55:11 unpack_report\n"
                "  test $ROOT/examples/report_vault/main.sal:80:4 rejects_corrupted_checksum_and_wrong_magic\n"
                "REQ-VLT-001 [requirement]\n"
                "  implementation $ROOT/examples/report_vault/vault/checksum.sal:6:11 mod_u8\n"
                "  implementation $ROOT/examples/report_vault/vault/checksum.sal:30:11 byte_at_u32\n"
                "  implementation $ROOT/examples/report_vault/vault/checksum.sal:53:11 crc32\n"
                "  implementation $ROOT/examples/report_vault/vault/format.sal:20:11 pack_report\n"
                "  test $ROOT/examples/report_vault/main.sal:55:4 packs_and_unpacks_valid_slvr_report\n"
                "REQ-VLT-002 [requirement]\n"
                "  implementation $ROOT/examples/report_vault/vault/format.sal:55:11 unpack_report\n"
                "  test $ROOT/examples/report_vault/main.sal:80:4 rejects_corrupted_checksum_and_wrong_magic\n"
                "REQ-VLT-003 [requirement]\n"
                "  implementation $ROOT/examples/report_vault/vault/storage.sal:9:11 read_line_trimmed\n"
                "  implementation $ROOT/examples/report_vault/vault/storage.sal:21:11 publish_report\n"
                "  implementation $ROOT/examples/report_vault/vault/storage.sal:38:11 load_and_verify\n"
                "  test $ROOT/examples/report_vault/main.sal:151:4 rejects_empty_path_or_empty_payload_before_disk_io\n"
                "5 IDs, 0 issues (static links)\n"
                "passed packs_and_unpacks_valid_slvr_report ($ROOT/examples/report_vault/main.sal:55)\n"
                "passed rejects_corrupted_checksum_and_wrong_magic ($ROOT/examples/report_vault/main.sal:80)\n"
                "passed rejects_empty_path_or_empty_payload_before_disk_io ($ROOT/examples/report_vault/main.sal:151)\n"
                "3 passed, 0 failed, 0 errors\n", "")),
    Command("project-signal-batch", "signal_batch.salproj의 경로를 JSON으로 푼다",
            "examples/signal_batch/signal_batch.salproj", ("project", SIGBATCH),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/signal_batch/main.sal",'
                '"checks":"$JSON_ROOT/examples/signal_batch/",'
                '"requirements":"$JSON_ROOT/examples/signal_batch/signal_batch.requirements.txt"}\n', "")),
    Command("project-check-signal-batch", "signal_batch.salproj 형식을 조용히 확인한다",
            "examples/signal_batch/signal_batch.salproj", ("project", "--check", SIGBATCH), QUIET),
    Command("verify-signal-batch", "signal_batch 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/signal_batch/README.md", ("verify", SIGBATCH),
            (0, "RC-SIG-CRIT-THRESHOLD [risk_control, hazard=HAZ-SIG-MISSED-ARRHYTHMIA]\n"
                "  implementation $ROOT/examples/signal_batch/dsp/detector.sal:8:11 classify_amplitude\n"
                "  test $ROOT/examples/signal_batch/main.sal:50:4 classifies_normal_warn_and_critical_amplitudes\n"
                "REQ-SIG-001 [requirement]\n"
                "  implementation $ROOT/examples/signal_batch/dsp/window.sal:7:11 peak_to_peak\n"
                "  implementation $ROOT/examples/signal_batch/dsp/window.sal:23:11 total_variation\n"
                "  test $ROOT/examples/signal_batch/main.sal:41:4 computes_window_amplitude_and_variation\n"
                "REQ-SIG-002 [requirement]\n"
                "  implementation $ROOT/examples/signal_batch/dsp/detector.sal:8:11 classify_amplitude\n"
                "  implementation $ROOT/examples/signal_batch/dsp/detector.sal:21:11 severity_label\n"
                "  test $ROOT/examples/signal_batch/main.sal:50:4 classifies_normal_warn_and_critical_amplitudes\n"
                "REQ-SIG-003 [requirement]\n"
                "  implementation $ROOT/examples/signal_batch/dsp/summary.sal:8:11 format_batch\n"
                "  test $ROOT/examples/signal_batch/main.sal:59:10 collects_priority_jobs_deterministically_in_submission_order\n"
                "4 IDs, 0 issues (static links)\n"
                "passed computes_window_amplitude_and_variation ($ROOT/examples/signal_batch/main.sal:41)\n"
                "passed classifies_normal_warn_and_critical_amplitudes ($ROOT/examples/signal_batch/main.sal:50)\n"
                "passed collects_priority_jobs_deterministically_in_submission_order ($ROOT/examples/signal_batch/main.sal:59)\n"
                "3 passed, 0 failed, 0 errors\n", "")),
    Command("project-med-ops-tui", "med_ops_tui.salproj의 경로를 JSON으로 푼다",
            "examples/med_ops_tui/med_ops_tui.salproj", ("project", MEDOPS_TUI),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/med_ops_tui/main.sal",'
                '"checks":"$JSON_ROOT/examples/med_ops_tui/",'
                '"requirements":"$JSON_ROOT/examples/med_ops_tui/med_ops_tui.requirements.txt"}\n', "")),
    Command("project-check-med-ops-tui", "med_ops_tui.salproj 형식을 조용히 확인한다",
            "examples/med_ops_tui/med_ops_tui.salproj", ("project", "--check", MEDOPS_TUI), QUIET),
    Command("verify-med-ops-tui", "med_ops_tui 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/med_ops_tui/README.md", ("verify", MEDOPS_TUI),
            (0, "RC-MOPS-CONFIRM-GATE [risk_control, hazard=HAZ-MOPS-WRONG-ASSIGN]\n"
                "  implementation $ROOT/examples/med_ops_tui/tui/model.sal:66:11 apply_command\n"
                "  test $ROOT/examples/med_ops_tui/main.sal:62:4 requires_explicit_confirmation_and_rejects_wildcard_release\n"
                "RC-MOPS-IDLE-LOCK [risk_control, hazard=HAZ-MOPS-UNATTENDED-PHI]\n"
                "  implementation $ROOT/examples/med_ops_tui/tui/model.sal:66:11 apply_command\n"
                "  test $ROOT/examples/med_ops_tui/main.sal:77:4 idle_lock_hides_clinical_identifiers_until_unlocked\n"
                "RC-MOPS-PHI-MASK [risk_control, hazard=HAZ-MOPS-PHI-LEAK]\n"
                "  implementation $ROOT/examples/med_ops_tui/tui/model.sal:32:11 safe_display_token\n"
                "  test $ROOT/examples/med_ops_tui/main.sal:49:4 masks_phi_and_renders_side_by_side_proxy_identifiers\n"
                "REQ-MOPS-001 [requirement]\n"
                "  implementation $ROOT/examples/med_ops_tui/tui/model.sal:18:11 initial_state\n"
                "  implementation $ROOT/examples/med_ops_tui/tui/model.sal:32:11 safe_display_token\n"
                "  implementation $ROOT/examples/med_ops_tui/tui/model.sal:39:11 image_proxy_id\n"
                "  implementation $ROOT/examples/med_ops_tui/tui/model.sal:49:11 order_proxy_id\n"
                "  implementation $ROOT/examples/med_ops_tui/tui/render.sal:80:11 render_frame\n"
                "  implementation $ROOT/examples/med_ops_tui/tui/render.sal:129:11 render_fullscreen\n"
                "  test $ROOT/examples/med_ops_tui/main.sal:49:4 masks_phi_and_renders_side_by_side_proxy_identifiers\n"
                "  test $ROOT/examples/med_ops_tui/main.sal:93:4 ansi_renderer_emits_escape_prefix_deterministically\n"
                "REQ-MOPS-002 [requirement]\n"
                "  implementation $ROOT/examples/med_ops_tui/tui/model.sal:66:11 apply_command\n"
                "  test $ROOT/examples/med_ops_tui/main.sal:62:4 requires_explicit_confirmation_and_rejects_wildcard_release\n"
                "REQ-MOPS-003 [requirement]\n"
                "  implementation $ROOT/examples/med_ops_tui/tui/model.sal:66:11 apply_command\n"
                "  implementation $ROOT/examples/med_ops_tui/tui/render.sal:80:11 render_frame\n"
                "  implementation $ROOT/examples/med_ops_tui/tui/render.sal:129:11 render_fullscreen\n"
                "  test $ROOT/examples/med_ops_tui/main.sal:77:4 idle_lock_hides_clinical_identifiers_until_unlocked\n"
                "6 IDs, 0 issues (static links)\n"
                "passed masks_phi_and_renders_side_by_side_proxy_identifiers ($ROOT/examples/med_ops_tui/main.sal:49)\n"
                "passed requires_explicit_confirmation_and_rejects_wildcard_release ($ROOT/examples/med_ops_tui/main.sal:62)\n"
                "passed idle_lock_hides_clinical_identifiers_until_unlocked ($ROOT/examples/med_ops_tui/main.sal:77)\n"
                "passed ansi_renderer_emits_escape_prefix_deterministically ($ROOT/examples/med_ops_tui/main.sal:93)\n"
                "4 passed, 0 failed, 0 errors\n", "")),
    Command("project-icu-dashboard-tui", "icu_dashboard_tui.salproj의 경로를 JSON으로 푼다",
            "examples/icu_dashboard_tui/icu_dashboard_tui.salproj", ("project", ICU_TUI),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/icu_dashboard_tui/main.sal",'
                '"checks":"$JSON_ROOT/examples/icu_dashboard_tui/",'
                '"requirements":"$JSON_ROOT/examples/icu_dashboard_tui/icu_dashboard_tui.requirements.txt"}\n', "")),
    Command("project-check-icu-dashboard-tui", "icu_dashboard_tui.salproj 형식을 조용히 확인한다",
            "examples/icu_dashboard_tui/icu_dashboard_tui.salproj", ("project", "--check", ICU_TUI), QUIET),
    Command("verify-icu-dashboard-tui", "icu_dashboard_tui 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/icu_dashboard_tui/README.md", ("verify", ICU_TUI),
            (0, "RC-ICU-CRIT-PRIORITY [risk_control, hazard=HAZ-ICU-MISSED-DESAT]\n"
                "  implementation $ROOT/examples/icu_dashboard_tui/dash/beds.sal:39:11 severity_level\n"
                "  test $ROOT/examples/icu_dashboard_tui/main.sal:49:4 classifies_bed_severities_and_counts_unacked_criticals\n"
                "RC-ICU-REALARM [risk_control, hazard=HAZ-ICU-STALE-ACK]\n"
                "  implementation $ROOT/examples/icu_dashboard_tui/dash/beds.sal:79:11 apply_action\n"
                "  test $ROOT/examples/icu_dashboard_tui/main.sal:60:4 ack_clears_unacked_count_and_new_deterioration_realarms\n"
                "REQ-ICU-001 [requirement]\n"
                "  implementation $ROOT/examples/icu_dashboard_tui/dash/beds.sal:24:11 initial_dashboard\n"
                "  implementation $ROOT/examples/icu_dashboard_tui/dash/beds.sal:39:11 severity_level\n"
                "  test $ROOT/examples/icu_dashboard_tui/main.sal:49:4 classifies_bed_severities_and_counts_unacked_criticals\n"
                "REQ-ICU-002 [requirement]\n"
                "  implementation $ROOT/examples/icu_dashboard_tui/dash/beds.sal:51:11 unacked_critical_count\n"
                "  implementation $ROOT/examples/icu_dashboard_tui/dash/beds.sal:79:11 apply_action\n"
                "  test $ROOT/examples/icu_dashboard_tui/main.sal:60:4 ack_clears_unacked_count_and_new_deterioration_realarms\n"
                "REQ-ICU-003 [requirement]\n"
                "  implementation $ROOT/examples/icu_dashboard_tui/dash/layout.sal:8:11 display_width\n"
                "  implementation $ROOT/examples/icu_dashboard_tui/dash/layout.sal:70:11 render_bed_row\n"
                "  implementation $ROOT/examples/icu_dashboard_tui/dash/layout.sal:112:11 render_header\n"
                "  implementation $ROOT/examples/icu_dashboard_tui/dash/layout.sal:119:11 render_fullscreen\n"
                "  test $ROOT/examples/icu_dashboard_tui/main.sal:78:4 computes_utf8_cjk_display_width_and_renders_badges\n"
                "5 IDs, 0 issues (static links)\n"
                "passed classifies_bed_severities_and_counts_unacked_criticals ($ROOT/examples/icu_dashboard_tui/main.sal:49)\n"
                "passed ack_clears_unacked_count_and_new_deterioration_realarms ($ROOT/examples/icu_dashboard_tui/main.sal:60)\n"
                "passed computes_utf8_cjk_display_width_and_renders_badges ($ROOT/examples/icu_dashboard_tui/main.sal:78)\n"
                "3 passed, 0 failed, 0 errors\n", "")),
    Command("project-viewer-state-tui", "viewer_state_tui.salproj의 경로를 JSON으로 푼다",
            "examples/viewer_state_tui/viewer_state_tui.salproj", ("project", VIEWER_TUI),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/viewer_state_tui/main.sal",'
                '"checks":"$JSON_ROOT/examples/viewer_state_tui/",'
                '"requirements":"$JSON_ROOT/examples/viewer_state_tui/viewer_state_tui.requirements.txt"}\n', "")),
    Command("project-check-viewer-state-tui", "viewer_state_tui.salproj 형식을 조용히 확인한다",
            "examples/viewer_state_tui/viewer_state_tui.salproj", ("project", "--check", VIEWER_TUI), QUIET),
    Command("verify-viewer-state-tui", "viewer_state_tui 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/viewer_state_tui/README.md", ("verify", VIEWER_TUI),
            (0, "RC-VWR-CONTEXT-BLANK [risk_control, hazard=HAZ-VWR-WRONG-PATIENT]\n"
                "  implementation $ROOT/examples/viewer_state_tui/view/viewport.sal:63:11 apply_event\n"
                "  test $ROOT/examples/viewer_state_tui/main.sal:69:4 blanks_all_clinical_panels_on_patient_context_switch_until_verified\n"
                "RC-VWR-FRAME-EXPLICIT [risk_control, hazard=HAZ-VWR-LR-FLIP]\n"
                "  implementation $ROOT/examples/viewer_state_tui/view/viewport.sal:40:11 crosshair_ras\n"
                "  test $ROOT/examples/viewer_state_tui/main.sal:42:4 converts_shared_crosshair_explicitly_between_lps_and_ras\n"
                "REQ-VWR-001 [requirement]\n"
                "  implementation $ROOT/examples/viewer_state_tui/view/display_list.sal:75:11 render_display_list\n"
                "  implementation $ROOT/examples/viewer_state_tui/view/display_list.sal:88:11 render_fullscreen\n"
                "  implementation $ROOT/examples/viewer_state_tui/view/viewport.sal:18:11 initial_state\n"
                "  implementation $ROOT/examples/viewer_state_tui/view/viewport.sal:33:11 crosshair_lps\n"
                "  implementation $ROOT/examples/viewer_state_tui/view/viewport.sal:40:11 crosshair_ras\n"
                "  test $ROOT/examples/viewer_state_tui/main.sal:42:4 converts_shared_crosshair_explicitly_between_lps_and_ras\n"
                "REQ-VWR-002 [requirement]\n"
                "  implementation $ROOT/examples/viewer_state_tui/view/viewport.sal:63:11 apply_event\n"
                "  test $ROOT/examples/viewer_state_tui/main.sal:54:4 updates_window_level_presets_and_axial_slice_position\n"
                "REQ-VWR-003 [requirement]\n"
                "  implementation $ROOT/examples/viewer_state_tui/view/display_list.sal:75:11 render_display_list\n"
                "  implementation $ROOT/examples/viewer_state_tui/view/display_list.sal:88:11 render_fullscreen\n"
                "  implementation $ROOT/examples/viewer_state_tui/view/viewport.sal:63:11 apply_event\n"
                "  test $ROOT/examples/viewer_state_tui/main.sal:69:4 blanks_all_clinical_panels_on_patient_context_switch_until_verified\n"
                "5 IDs, 0 issues (static links)\n"
                "passed converts_shared_crosshair_explicitly_between_lps_and_ras ($ROOT/examples/viewer_state_tui/main.sal:42)\n"
                "passed updates_window_level_presets_and_axial_slice_position ($ROOT/examples/viewer_state_tui/main.sal:54)\n"
                "passed blanks_all_clinical_panels_on_patient_context_switch_until_verified ($ROOT/examples/viewer_state_tui/main.sal:69)\n"
                "3 passed, 0 failed, 0 errors\n", "")),
    Command("project-hybrid-tui", "hybrid_tui.salproj의 경로를 JSON으로 푼다",
            "examples/hybrid_tui/hybrid_tui.salproj", ("project", HYBRID_TUI),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/hybrid_tui/main.sal",'
                '"checks":"$JSON_ROOT/examples/hybrid_tui/",'
                '"requirements":"$JSON_ROOT/examples/hybrid_tui/hybrid_tui.requirements.txt"}\n', "")),
    Command("project-check-hybrid-tui", "hybrid_tui.salproj 형식을 조용히 확인한다",
            "examples/hybrid_tui/hybrid_tui.salproj", ("project", "--check", HYBRID_TUI), QUIET),
    Command("verify-hybrid-tui", "hybrid_tui 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/hybrid_tui/README.md", ("verify", HYBRID_TUI),
            (0, "REQ-HYBRID-TUI-001 [requirement]\n"
                "  implementation $ROOT/examples/hybrid_tui/app/deploy.sal:94:11 resolve_note\n"
                "  implementation $ROOT/examples/hybrid_tui/app/deploy.sal:102:11 format_result\n"
                "  implementation $ROOT/examples/hybrid_tui/app/deploy.sal:107:11 format_cancelled\n"
                "  implementation $ROOT/examples/hybrid_tui/app/deploy.sal:299:11 run_headless_with_caps\n"
                "  implementation $ROOT/examples/hybrid_tui/app/deploy.sal:370:11 run_headless\n"
                "  test $ROOT/examples/hybrid_tui/main.sal:95:4 resolves_hybrid_cli_and_tui_modes\n"
                "REQ-HYBRID-TUI-002 [requirement]\n"
                "  implementation $ROOT/examples/hybrid_tui/app/deploy.sal:19:11 target_name\n"
                "  implementation $ROOT/examples/hybrid_tui/app/deploy.sal:131:11 render_deploy\n"
                "  implementation $ROOT/examples/hybrid_tui/app/deploy.sal:268:11 step_deploy\n"
                "  test $ROOT/examples/hybrid_tui/main.sal:105:4 headless_picker_focus_and_text_input_produce_deploy_command\n"
                "  test $ROOT/examples/hybrid_tui/main.sal:125:4 resize_reflow_and_esc_cancel_fail_closed\n"
                "  test $ROOT/examples/hybrid_tui/main.sal:142:4 compact_layout_and_dumb_no_color_ascii_fallback_work\n"
                "REQ-HYBRID-TUI-003 [requirement]\n"
                "  implementation $ROOT/examples/hybrid_tui/app/deploy.sal:131:11 render_deploy\n"
                "  implementation $ROOT/examples/hybrid_tui/app/deploy.sal:299:11 run_headless_with_caps\n"
                "  implementation $ROOT/examples/hybrid_tui/app/deploy.sal:370:11 run_headless\n"
                "  test $ROOT/examples/hybrid_tui/main.sal:105:4 headless_picker_focus_and_text_input_produce_deploy_command\n"
                "  test $ROOT/examples/hybrid_tui/main.sal:125:4 resize_reflow_and_esc_cancel_fail_closed\n"
                "  test $ROOT/examples/hybrid_tui/main.sal:142:4 compact_layout_and_dumb_no_color_ascii_fallback_work\n"
                "3 IDs, 0 issues (static links)\n"
                "passed resolves_hybrid_cli_and_tui_modes ($ROOT/examples/hybrid_tui/main.sal:95)\n"
                "passed headless_picker_focus_and_text_input_produce_deploy_command ($ROOT/examples/hybrid_tui/main.sal:105)\n"
                "passed resize_reflow_and_esc_cancel_fail_closed ($ROOT/examples/hybrid_tui/main.sal:125)\n"
                "passed compact_layout_and_dumb_no_color_ascii_fallback_work ($ROOT/examples/hybrid_tui/main.sal:142)\n"
                "4 passed, 0 failed, 0 errors\n", "")),
    Command("project-dicom-mwl", "dicom_mwl.salproj의 경로를 JSON으로 푼다",
            "examples/dicom_mwl/dicom_mwl.salproj", ("project", DICOM_MWL),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/dicom_mwl/main.sal",'
                '"checks":"$JSON_ROOT/examples/dicom_mwl/",'
                '"requirements":"$JSON_ROOT/examples/dicom_mwl/dicom_mwl.requirements.txt"}\n', "")),
    Command("project-check-dicom-mwl", "dicom_mwl.salproj 형식을 조용히 확인한다",
            "examples/dicom_mwl/dicom_mwl.salproj", ("project", "--check", DICOM_MWL), QUIET),
    Command("verify-dicom-mwl", "dicom_mwl 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/dicom_mwl/README.md", ("verify", DICOM_MWL),
            (0, "RC-MWL-CHARSET [risk_control, hazard=HAZ-MWL-MOJIBAKE-MISID]\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/worklist.sal:23:11 classify_charset\n"
                "  test $ROOT/examples/dicom_mwl/mwl/worklist.sal:160:4 test_charset_classification\n"
                "RC-MWL-HOMONYM [risk_control, hazard=HAZ-MWL-WRONG-PATIENT]\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/reconcile.sal:54:11 reconcile_patient\n"
                "  test $ROOT/examples/dicom_mwl/mwl/reconcile.sal:138:4 test_homonym_different_dob_is_rejected\n"
                "RC-MWL-PHI-SCOPE [risk_control, hazard=HAZ-MWL-BULK-PHI-LEAK]\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/worklist.sal:77:11 validate_query\n"
                "  test $ROOT/examples/dicom_mwl/mwl/worklist.sal:181:4 test_rejects_unbounded_wildcard_and_empty_query\n"
                "REQ-MWL-CHARSET [requirement]\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:417:11 normalize_charset\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:486:11 encode_iso2022_kr\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:544:11 decode_iso2022_kr\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/worklist.sal:23:11 classify_charset\n"
                "  test $ROOT/examples/dicom_mwl/mwl/wire.sal:2881:4 test_mwl_wire_korean_iso2022_and_utf8_roundtrip\n"
                "  test $ROOT/examples/dicom_mwl/mwl/worklist.sal:160:4 test_charset_classification\n"
                "REQ-MWL-KEYS [requirement]\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/worklist.sal:8:11 sop_class_uid\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/worklist.sal:103:11 has_prefix\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/worklist.sal:128:11 matches_entry\n"
                "  test $ROOT/examples/dicom_mwl/mwl/worklist.sal:217:4 test_date_range_and_korean_prefix_matching\n"
                "REQ-MWL-RECONCILE [requirement]\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/reconcile.sal:37:11 decision_label\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/reconcile.sal:54:11 reconcile_patient\n"
                "  test $ROOT/examples/dicom_mwl/mwl/reconcile.sal:138:4 test_homonym_different_dob_is_rejected\n"
                "  test $ROOT/examples/dicom_mwl/mwl/reconcile.sal:164:4 test_missing_accession_and_duplicate_order_are_quarantined\n"
                "REQ-MWL-WILDCARD [requirement]\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/worklist.sal:77:11 validate_query\n"
                "  test $ROOT/examples/dicom_mwl/mwl/wire.sal:2935:4 test_mwl_wire_rejects_malformed_sq_and_wildcard\n"
                "  test $ROOT/examples/dicom_mwl/mwl/worklist.sal:181:4 test_rejects_unbounded_wildcard_and_empty_query\n"
                "REQ-MWL-WIRE [requirement]\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:103:11 maximum_pdu\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:108:11 maximum_command\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:113:11 maximum_identifier\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:118:11 application_context\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:123:11 transfer_syntax\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:132:11 remainder\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:137:11 read_int\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:161:11 append_int\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:258:11 input_line\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:264:11 parse_decimal\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:291:11 read_port\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:300:11 valid_ae_string\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:322:11 read_called_title\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:368:11 receive_header\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:378:11 receive_body\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:388:11 receive_pdu\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:402:11 send_pdu\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:486:11 encode_iso2022_kr\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:544:11 decode_iso2022_kr\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:723:11 negotiated_syntax\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:834:11 parse_mwl_associate_rq\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:917:11 build_associate_ac\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:937:11 build_mwl_associate_rq\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:963:11 parse_mwl_associate_ac\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:1143:11 encode_cfind_request_cmd\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:1155:11 encode_cfind_response_cmd\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:1222:11 parse_cfind_cmd\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:1590:11 encode_mwl_response\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:1643:11 encode_mwl_query\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:1852:11 decode_mwl_request\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:2171:11 decode_mwl_response\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:2594:11 serve_mwl\n"
                "  implementation $ROOT/examples/dicom_mwl/mwl/wire.sal:2682:11 send_mwl_find\n"
                "  test $ROOT/examples/dicom_mwl/mwl/wire.sal:2794:4 test_mwl_wire_roundtrip_explicit_and_implicit\n"
                "  test $ROOT/examples/dicom_mwl/mwl/wire.sal:2881:4 test_mwl_wire_korean_iso2022_and_utf8_roundtrip\n"
                "  test $ROOT/examples/dicom_mwl/mwl/wire.sal:2935:4 test_mwl_wire_rejects_malformed_sq_and_wildcard\n"
                "8 IDs, 0 issues (static links)\n"
                "passed test_homonym_different_dob_is_rejected ($ROOT/examples/dicom_mwl/mwl/reconcile.sal:138)\n"
                "passed test_missing_accession_and_duplicate_order_are_quarantined ($ROOT/examples/dicom_mwl/mwl/reconcile.sal:164)\n"
                "passed test_mwl_wire_roundtrip_explicit_and_implicit ($ROOT/examples/dicom_mwl/mwl/wire.sal:2794)\n"
                "passed test_mwl_wire_korean_iso2022_and_utf8_roundtrip ($ROOT/examples/dicom_mwl/mwl/wire.sal:2881)\n"
                "passed test_mwl_wire_rejects_malformed_sq_and_wildcard ($ROOT/examples/dicom_mwl/mwl/wire.sal:2935)\n"
                "passed test_charset_classification ($ROOT/examples/dicom_mwl/mwl/worklist.sal:160)\n"
                "passed test_rejects_unbounded_wildcard_and_empty_query ($ROOT/examples/dicom_mwl/mwl/worklist.sal:181)\n"
                "passed test_date_range_and_korean_prefix_matching ($ROOT/examples/dicom_mwl/mwl/worklist.sal:217)\n"
                "8 passed, 0 failed, 0 errors\n", "")),
    Command("project-dicom-stgcmt", "dicom_stgcmt.salproj의 경로를 JSON으로 푼다",
            "examples/dicom_stgcmt/dicom_stgcmt.salproj", ("project", DICOM_STGCMT),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/dicom_stgcmt/main.sal",'
                '"checks":"$JSON_ROOT/examples/dicom_stgcmt/",'
                '"requirements":"$JSON_ROOT/examples/dicom_stgcmt/dicom_stgcmt.requirements.txt"}\n', "")),
    Command("project-check-dicom-stgcmt", "dicom_stgcmt.salproj 형식을 조용히 확인한다",
            "examples/dicom_stgcmt/dicom_stgcmt.salproj", ("project", "--check", DICOM_STGCMT), QUIET),
    Command("verify-dicom-stgcmt", "dicom_stgcmt 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/dicom_stgcmt/README.md", ("verify", DICOM_STGCMT),
            (0, "RC-STGCMT-DELETE-GATE [risk_control, hazard=HAZ-STGCMT-PREMATURE-DELETE]\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:138:11 can_delete_local_instance\n"
                "  test $ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:169:4 test_partial_failure_blocks_deletion_of_failed_instance_only\n"
                "RC-STGCMT-FSYNC [risk_control, hazard=HAZ-STGCMT-VOLATILE-ACK]\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:39:11 evaluate_instance\n"
                "  test $ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:151:4 test_unflushed_instance_is_never_committed\n"
                "RC-STGCMT-PARTIAL [risk_control, hazard=HAZ-STGCMT-PARTIAL-LOSS]\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:83:11 build_event_report\n"
                "  test $ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:169:4 test_partial_failure_blocks_deletion_of_failed_instance_only\n"
                "RC-STGCMT-RECOVERY [risk_control, hazard=HAZ-STGCMT-ORPHAN-TX]\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/recovery.sal:53:11 reconcile_event_report\n"
                "  test $ROOT/examples/dicom_stgcmt/stgcmt/recovery.sal:146:4 test_delayed_reply_within_window_and_expired_retry\n"
                "  test $ROOT/examples/dicom_stgcmt/stgcmt/recovery.sal:175:4 test_restart_recovery_and_duplicate_idempotency\n"
                "REQ-STGCMT-DELAYED [requirement]\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/recovery.sal:38:11 phase_label\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/recovery.sal:53:11 reconcile_event_report\n"
                "  test $ROOT/examples/dicom_stgcmt/stgcmt/recovery.sal:146:4 test_delayed_reply_within_window_and_expired_retry\n"
                "REQ-STGCMT-FSYNC [requirement]\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:8:11 sop_class_uid\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:14:11 sop_instance_uid\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:39:11 evaluate_instance\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2308:11 adler32_bytes\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2372:11 durable_publish_instance\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2433:11 evaluate_archived_instance\n"
                "  test $ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:151:4 test_unflushed_instance_is_never_committed\n"
                "  test $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:3682:4 test_adler32_checksum_and_wire_reconciliation_parity\n"
                "REQ-STGCMT-PARTIAL [requirement]\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:54:11 status_code\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:65:11 is_committed_code\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:83:11 build_event_report\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:138:11 can_delete_local_instance\n"
                "  test $ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:169:4 test_partial_failure_blocks_deletion_of_failed_instance_only\n"
                "REQ-STGCMT-RESTART [requirement]\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/recovery.sal:53:11 reconcile_event_report\n"
                "  test $ROOT/examples/dicom_stgcmt/stgcmt/recovery.sal:175:4 test_restart_recovery_and_duplicate_idempotency\n"
                "REQ-STGCMT-WIRE [requirement]\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:161:11 maximum_pdu\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:166:11 maximum_command\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:171:11 maximum_identifier\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:176:11 application_context\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:181:11 transfer_syntax\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:190:11 remainder\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:199:11 read_int\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:223:11 append_int\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:286:11 valid_uid\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:338:11 input_line\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:344:11 parse_decimal\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:371:11 read_port\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:380:11 valid_ae_string\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:402:11 read_called_title\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:464:11 receive_header\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:474:11 receive_body\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:484:11 receive_pdu\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:498:11 send_pdu\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:656:11 negotiated_syntax\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:759:11 parse_associate_rq\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:881:11 build_associate_ac\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:920:11 build_stgcmt_associate_rq\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:964:11 parse_stgcmt_associate_ac\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:1054:11 abort_association\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:1062:11 receive_failure\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:1073:11 reject_association\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:1095:11 accept_release\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:1114:11 initiate_release\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:1161:11 encode_n_action_rq_cmd\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:1180:11 encode_n_action_rsp_cmd\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:1201:11 encode_n_event_report_rq_cmd\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:1220:11 encode_n_event_report_rsp_cmd\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:1274:11 parse_dimse_n_cmd\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:1490:11 receive_message\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:1566:11 send_fragments\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:1760:11 encode_action_request\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:1790:11 encode_event_report\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2076:11 decode_action_request\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2131:11 decode_event_report\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2308:11 adler32_bytes\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2372:11 durable_publish_instance\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2399:11 is_supported_storage_class\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2433:11 evaluate_archived_instance\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2516:11 failure_reason_for_status\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2526:11 status_code_for_reason\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2537:11 evaluate_action_against_archive\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2578:11 save_scp_journal\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2600:11 load_scp_journal\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2704:11 save_scu_journal\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2709:11 load_scu_journal\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2815:11 reconcile_wire_report\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2904:11 print_event_items\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:2940:11 serve_storage_commitment\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:3131:11 notify_event_report\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:3226:11 send_action_request_session\n"
                "  implementation $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:3390:11 listen_event_report\n"
                "  test $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:3550:4 test_n_action_and_n_event_report_command_roundtrip\n"
                "  test $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:3580:4 test_dataset_explicit_implicit_definite_and_undefined_sq_roundtrip\n"
                "  test $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:3656:4 test_role_selection_negotiation_and_fail_closed_validation\n"
                "  test $ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:3682:4 test_adler32_checksum_and_wire_reconciliation_parity\n"
                "9 IDs, 0 issues (static links)\n"
                "passed test_unflushed_instance_is_never_committed ($ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:151)\n"
                "passed test_partial_failure_blocks_deletion_of_failed_instance_only ($ROOT/examples/dicom_stgcmt/stgcmt/protocol.sal:169)\n"
                "passed test_delayed_reply_within_window_and_expired_retry ($ROOT/examples/dicom_stgcmt/stgcmt/recovery.sal:146)\n"
                "passed test_restart_recovery_and_duplicate_idempotency ($ROOT/examples/dicom_stgcmt/stgcmt/recovery.sal:175)\n"
                "passed test_n_action_and_n_event_report_command_roundtrip ($ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:3550)\n"
                "passed test_dataset_explicit_implicit_definite_and_undefined_sq_roundtrip ($ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:3580)\n"
                "passed test_role_selection_negotiation_and_fail_closed_validation ($ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:3656)\n"
                "passed test_adler32_checksum_and_wire_reconciliation_parity ($ROOT/examples/dicom_stgcmt/stgcmt/wire.sal:3682)\n"
                "8 passed, 0 failed, 0 errors\n", "")),
    Command("project-fhir-ig", "fhir_ig_validator.salproj의 경로를 JSON으로 푼다",
            "examples/fhir_ig_validator/fhir_ig_validator.salproj", ("project", FHIR_IG),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/fhir_ig_validator/main.sal",'
                '"checks":"$JSON_ROOT/examples/fhir_ig_validator/",'
                '"requirements":"$JSON_ROOT/examples/fhir_ig_validator/fhir_ig_validator.requirements.txt"}\n', "")),
    Command("project-check-fhir-ig", "fhir_ig_validator.salproj 형식을 조용히 확인한다",
            "examples/fhir_ig_validator/fhir_ig_validator.salproj", ("project", "--check", FHIR_IG), QUIET),
    Command("verify-fhir-ig", "fhir_ig_validator 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/fhir_ig_validator/README.md", ("verify", FHIR_IG),
            (0, "RC-FHIR-MODIFIER-EXT [risk_control, hazard=HAZ-FHIR-SILENT-MODEXT]\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/r4_base.sal:55:11 validate_patient_base_r4\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/r4_base.sal:74:11 validate_observation_base_r4\n"
                "  test $ROOT/examples/fhir_ig_validator/ig/r4_base.sal:96:4 test_base_r4_accepts_minimal_patient_and_rejects_modifier_ext\n"
                "  test $ROOT/examples/fhir_ig_validator/ig/r4_base.sal:151:4 test_parse_patient_json_roundtrip_and_modifier_extension\n"
                "RC-IG-CARDINALITY [risk_control, hazard=HAZ-IG-INCOMPLETE-PATIENT]\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/profile.sal:36:11 validate_krcore_patient\n"
                "  test $ROOT/examples/fhir_ig_validator/ig/profile.sal:157:4 test_patient_passes_base_r4_but_fails_krcore_cardinality\n"
                "RC-IG-LOINC-BINDING [risk_control, hazard=HAZ-IG-UNBOUND-CODE]\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/profile.sal:95:11 validate_krcore_vitals\n"
                "  test $ROOT/examples/fhir_ig_validator/ig/profile.sal:175:4 test_observation_passes_base_r4_but_fails_loinc_binding\n"
                "REQ-IG-BASE-R4 [requirement]\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/r4_base.sal:33:11 is_valid_r4_gender\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/r4_base.sal:43:11 is_valid_r4_obs_status\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/r4_base.sal:55:11 validate_patient_base_r4\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/r4_base.sal:74:11 validate_observation_base_r4\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/r4_base.sal:120:11 parse_patient_json\n"
                "  test $ROOT/examples/fhir_ig_validator/ig/r4_base.sal:96:4 test_base_r4_accepts_minimal_patient_and_rejects_modifier_ext\n"
                "  test $ROOT/examples/fhir_ig_validator/ig/r4_base.sal:151:4 test_parse_patient_json_roundtrip_and_modifier_extension\n"
                "REQ-IG-BINDING [requirement]\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/profile.sal:22:11 krcore_vitals_profile\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/profile.sal:28:11 is_krcore_identifier_system\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/profile.sal:95:11 validate_krcore_vitals\n"
                "  test $ROOT/examples/fhir_ig_validator/ig/profile.sal:175:4 test_observation_passes_base_r4_but_fails_loinc_binding\n"
                "REQ-IG-KRCORE [requirement]\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/profile.sal:17:11 krcore_patient_profile\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/profile.sal:36:11 validate_krcore_patient\n"
                "  test $ROOT/examples/fhir_ig_validator/ig/profile.sal:157:4 test_patient_passes_base_r4_but_fails_krcore_cardinality\n"
                "REQ-IG-MODEXT [requirement]\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/r4_base.sal:55:11 validate_patient_base_r4\n"
                "  implementation $ROOT/examples/fhir_ig_validator/ig/r4_base.sal:74:11 validate_observation_base_r4\n"
                "  test $ROOT/examples/fhir_ig_validator/ig/r4_base.sal:96:4 test_base_r4_accepts_minimal_patient_and_rejects_modifier_ext\n"
                "  test $ROOT/examples/fhir_ig_validator/ig/r4_base.sal:151:4 test_parse_patient_json_roundtrip_and_modifier_extension\n"
                "7 IDs, 0 issues (static links)\n"
                "passed test_patient_passes_base_r4_but_fails_krcore_cardinality ($ROOT/examples/fhir_ig_validator/ig/profile.sal:157)\n"
                "passed test_observation_passes_base_r4_but_fails_loinc_binding ($ROOT/examples/fhir_ig_validator/ig/profile.sal:175)\n"
                "passed test_base_r4_accepts_minimal_patient_and_rejects_modifier_ext ($ROOT/examples/fhir_ig_validator/ig/r4_base.sal:96)\n"
                "passed test_parse_patient_json_roundtrip_and_modifier_extension ($ROOT/examples/fhir_ig_validator/ig/r4_base.sal:151)\n"
                "4 passed, 0 failed, 0 errors\n", "")),
    Command("project-volume-3d", "volume_3d_measure.salproj의 경로를 JSON으로 푼다",
            "examples/volume_3d_measure/volume_3d_measure.salproj", ("project", VOL3D),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/volume_3d_measure/main.sal",'
                '"checks":"$JSON_ROOT/examples/volume_3d_measure/",'
                '"requirements":"$JSON_ROOT/examples/volume_3d_measure/volume_3d_measure.requirements.txt"}\n', "")),
    Command("project-check-volume-3d", "volume_3d_measure.salproj 형식을 조용히 확인한다",
            "examples/volume_3d_measure/volume_3d_measure.salproj", ("project", "--check", VOL3D), QUIET),
    Command("verify-volume-3d", "volume_3d_measure 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/volume_3d_measure/README.md", ("verify", VOL3D),
            (0, "RC-VOL-FRAME-EXPLICIT [risk_control, hazard=HAZ-VOL-LR-FLIP]\n"
                "  implementation $ROOT/examples/volume_3d_measure/vol/geometry.sal:57:11 lps_to_ras\n"
                "  test $ROOT/examples/volume_3d_measure/vol/geometry.sal:152:4 test_3d_distance_within_0_1_mm_and_explicit_lps_to_ras\n"
                "RC-VOL-GANTRY-TILT [risk_control, hazard=HAZ-VOL-TILT-DISTORTION]\n"
                "  implementation $ROOT/examples/volume_3d_measure/vol/geometry.sal:22:11 validate_stack\n"
                "  test $ROOT/examples/volume_3d_measure/vol/geometry.sal:80:4 test_stack_validation_detects_tilt_and_spacing_hazards\n"
                "RC-VOL-SPACING [risk_control, hazard=HAZ-VOL-MISSING-SLICE]\n"
                "  implementation $ROOT/examples/volume_3d_measure/vol/geometry.sal:22:11 validate_stack\n"
                "  test $ROOT/examples/volume_3d_measure/vol/geometry.sal:80:4 test_stack_validation_detects_tilt_and_spacing_hazards\n"
                "REQ-VOL-DISTANCE-3D [requirement]\n"
                "  implementation $ROOT/examples/volume_3d_measure/vol/geometry.sal:50:11 measure_distance_lps\n"
                "  implementation $ROOT/examples/volume_3d_measure/vol/geometry.sal:57:11 lps_to_ras\n"
                "  test $ROOT/examples/volume_3d_measure/vol/geometry.sal:152:4 test_3d_distance_within_0_1_mm_and_explicit_lps_to_ras\n"
                "REQ-VOL-GANTRY-TILT [requirement]\n"
                "  implementation $ROOT/examples/volume_3d_measure/vol/geometry.sal:22:11 validate_stack\n"
                "  test $ROOT/examples/volume_3d_measure/vol/geometry.sal:80:4 test_stack_validation_detects_tilt_and_spacing_hazards\n"
                "REQ-VOL-IPP-ORDER [requirement]\n"
                "  implementation $ROOT/examples/volume_3d_measure/vol/geometry.sal:22:11 validate_stack\n"
                "  implementation $ROOT/examples/volume_3d_measure/vol/geometry.sal:205:11 validate_iop_ipp_stack\n"
                "  test $ROOT/examples/volume_3d_measure/vol/geometry.sal:80:4 test_stack_validation_detects_tilt_and_spacing_hazards\n"
                "REQ-VOL-LESION-VOLUME [requirement]\n"
                "  implementation $ROOT/examples/volume_3d_measure/vol/geometry.sal:63:11 lesion_volume_ml\n"
                "  test $ROOT/examples/volume_3d_measure/vol/geometry.sal:170:4 test_lesion_volume_calculation\n"
                "7 IDs, 0 issues (static links)\n"
                "passed test_stack_validation_detects_tilt_and_spacing_hazards ($ROOT/examples/volume_3d_measure/vol/geometry.sal:80)\n"
                "passed test_3d_distance_within_0_1_mm_and_explicit_lps_to_ras ($ROOT/examples/volume_3d_measure/vol/geometry.sal:152)\n"
                "passed test_lesion_volume_calculation ($ROOT/examples/volume_3d_measure/vol/geometry.sal:170)\n"
                "3 passed, 0 failed, 0 errors\n", "")),
    Command("project-dicom-mpps", "dicom_mpps.salproj의 경로를 JSON으로 푼다",
            "examples/dicom_mpps/dicom_mpps.salproj", ("project", DICOM_MPPS),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/dicom_mpps/main.sal",'
                '"checks":"$JSON_ROOT/examples/dicom_mpps/",'
                '"requirements":"$JSON_ROOT/examples/dicom_mpps/dicom_mpps.requirements.txt"}\n', "")),
    Command("project-check-dicom-mpps", "dicom_mpps.salproj 형식을 조용히 확인한다",
            "examples/dicom_mpps/dicom_mpps.salproj", ("project", "--check", DICOM_MPPS), QUIET),
    Command("verify-dicom-mpps", "dicom_mpps 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/dicom_mpps/README.md", ("verify", DICOM_MPPS),
            (0, "RC-MPPS-COMPLETION-GATE [requirement]\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:127:11 eval_n_set\n"
                "  test $ROOT/examples/dicom_mpps/main.sal:154:4 test_completion_and_discontinue_gates\n"
                "RC-MPPS-DUP-ORDER [requirement]\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:79:11 eval_n_create\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:127:11 eval_n_set\n"
                "  test $ROOT/examples/dicom_mpps/main.sal:203:4 test_out_of_order_set_rejected\n"
                "RC-MPPS-STATE-TRANSITION [requirement]\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:56:11 empty_instance\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:79:11 eval_n_create\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:127:11 eval_n_set\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:221:11 apply_create\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:257:11 apply_set\n"
                "  test $ROOT/examples/dicom_mpps/main.sal:129:4 test_create_and_duplicate_rejection\n"
                "RC-MPPS-TERMINAL-LOCK [requirement]\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/audit.sal:24:11 record_transition_audit\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:127:11 eval_n_set\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:257:11 apply_set\n"
                "  test $ROOT/examples/dicom_mpps/main.sal:221:4 test_terminal_state_immutable\n"
                "REQ-MPPS-01 [requirement]\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:50:11 mpps_sop_class_uid\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:56:11 empty_instance\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:79:11 eval_n_create\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:221:11 apply_create\n"
                "  test $ROOT/examples/dicom_mpps/main.sal:129:4 test_create_and_duplicate_rejection\n"
                "REQ-MPPS-02 [requirement]\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:127:11 eval_n_set\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:221:11 apply_create\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:257:11 apply_set\n"
                "  test $ROOT/examples/dicom_mpps/main.sal:154:4 test_completion_and_discontinue_gates\n"
                "REQ-MPPS-03 [requirement]\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:79:11 eval_n_create\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:127:11 eval_n_set\n"
                "  test $ROOT/examples/dicom_mpps/main.sal:203:4 test_out_of_order_set_rejected\n"
                "REQ-MPPS-04 [requirement]\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/audit.sal:15:11 new_patient_context\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/audit.sal:24:11 record_transition_audit\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:127:11 eval_n_set\n"
                "  implementation $ROOT/examples/dicom_mpps/mpps/state_machine.sal:257:11 apply_set\n"
                "  test $ROOT/examples/dicom_mpps/main.sal:221:4 test_terminal_state_immutable\n"
                "8 IDs, 0 issues (static links)\n"
                "passed test_create_and_duplicate_rejection ($ROOT/examples/dicom_mpps/main.sal:129)\n"
                "passed test_completion_and_discontinue_gates ($ROOT/examples/dicom_mpps/main.sal:154)\n"
                "passed test_out_of_order_set_rejected ($ROOT/examples/dicom_mpps/main.sal:203)\n"
                "passed test_terminal_state_immutable ($ROOT/examples/dicom_mpps/main.sal:221)\n"
                "4 passed, 0 failed, 0 errors\n", "")),
    Command("project-fhirpath-subset", "fhirpath_subset.salproj의 경로를 JSON으로 푼다",
            "examples/fhirpath_subset/fhirpath_subset.salproj", ("project", FHIRPATH_SUBSET),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/fhirpath_subset/main.sal",'
                '"checks":"$JSON_ROOT/examples/fhirpath_subset/",'
                '"requirements":"$JSON_ROOT/examples/fhirpath_subset/fhirpath_subset.requirements.txt"}\n', "")),
    Command("project-check-fhirpath-subset", "fhirpath_subset.salproj 형식을 조용히 확인한다",
            "examples/fhirpath_subset/fhirpath_subset.salproj", ("project", "--check", FHIRPATH_SUBSET), QUIET),
    Command("verify-fhirpath-subset", "fhirpath_subset 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/fhirpath_subset/README.md", ("verify", FHIRPATH_SUBSET),
            (0, "RC-FP-BOUNDED-DEPTH [requirement]\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/diagnostics.sal:15:11 max_eval_depth\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/diagnostics.sal:70:11 check_depth\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:103:11 eval_invariant\n"
                "  test $ROOT/examples/fhirpath_subset/main.sal:151:4 test_bounded_depth_limit\n"
                "RC-FP-FAIL-CLOSED [requirement]\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/diagnostics.sal:21:11 check_operator\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:103:11 eval_invariant\n"
                "  test $ROOT/examples/fhirpath_subset/main.sal:127:4 test_unsupported_operators_fail_closed\n"
                "RC-FP-THREE-VALUED [requirement]\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:26:11 fp_or\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:42:11 fp_and\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:60:11 fp_implies\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:103:11 eval_invariant\n"
                "  test $ROOT/examples/fhirpath_subset/main.sal:113:4 test_three_valued_logic_and_empty_propagation\n"
                "RC-FP-TYPE-SAFE [requirement]\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:79:11 fp_gt_optional\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:103:11 eval_invariant\n"
                "  test $ROOT/examples/fhirpath_subset/main.sal:85:4 test_ig_invariants_pass_and_fail\n"
                "REQ-FP-01 [requirement]\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:103:11 eval_invariant\n"
                "  test $ROOT/examples/fhirpath_subset/main.sal:85:4 test_ig_invariants_pass_and_fail\n"
                "REQ-FP-02 [requirement]\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:26:11 fp_or\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:42:11 fp_and\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:60:11 fp_implies\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:79:11 fp_gt_optional\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:103:11 eval_invariant\n"
                "  test $ROOT/examples/fhirpath_subset/main.sal:113:4 test_three_valued_logic_and_empty_propagation\n"
                "REQ-FP-03 [requirement]\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/diagnostics.sal:21:11 check_operator\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:103:11 eval_invariant\n"
                "  test $ROOT/examples/fhirpath_subset/main.sal:127:4 test_unsupported_operators_fail_closed\n"
                "REQ-FP-04 [requirement]\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/diagnostics.sal:15:11 max_eval_depth\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/diagnostics.sal:70:11 check_depth\n"
                "  implementation $ROOT/examples/fhirpath_subset/fp/evaluator.sal:103:11 eval_invariant\n"
                "  test $ROOT/examples/fhirpath_subset/main.sal:151:4 test_bounded_depth_limit\n"
                "8 IDs, 0 issues (static links)\n"
                "passed test_ig_invariants_pass_and_fail ($ROOT/examples/fhirpath_subset/main.sal:85)\n"
                "passed test_three_valued_logic_and_empty_propagation ($ROOT/examples/fhirpath_subset/main.sal:113)\n"
                "passed test_unsupported_operators_fail_closed ($ROOT/examples/fhirpath_subset/main.sal:127)\n"
                "passed test_bounded_depth_limit ($ROOT/examples/fhirpath_subset/main.sal:151)\n"
                "4 passed, 0 failed, 0 errors\n", "")),
    Command("project-fhir-r5-compat", "fhir_r5_compat.salproj의 경로를 JSON으로 푼다",
            "examples/fhir_r5_compat/fhir_r5_compat.salproj", ("project", FHIR_R5_COMPAT),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/fhir_r5_compat/main.sal",'
                '"checks":"$JSON_ROOT/examples/fhir_r5_compat/",'
                '"requirements":"$JSON_ROOT/examples/fhir_r5_compat/fhir_r5_compat.requirements.txt"}\n', "")),
    Command("project-check-fhir-r5-compat", "fhir_r5_compat.salproj 형식을 조용히 확인한다",
            "examples/fhir_r5_compat/fhir_r5_compat.salproj", ("project", "--check", FHIR_R5_COMPAT), QUIET),
    Command("verify-fhir-r5-compat", "fhir_r5_compat 프로젝트의 정적 검사·요구사항 추적·세 엔진 테스트를 확인한다",
            "examples/fhir_r5_compat/README.md", ("verify", FHIR_R5_COMPAT),
            (0, "RC-R5-BREAKING-DIFF [requirement]\n"
                "  implementation $ROOT/examples/fhir_r5_compat/r5/version_diff.sal:33:11 evaluate_resource_compat\n"
                "  test $ROOT/examples/fhir_r5_compat/main.sal:145:4 test_breaking_resource_diffs\n"
                "  test $ROOT/examples/fhir_r5_compat/r5/version_diff.sal:180:4 test_parse_r4_r5_json_envelopes_and_compat\n"
                "RC-R5-MODEXT-LOCK [requirement]\n"
                "  implementation $ROOT/examples/fhir_r5_compat/r5/version_diff.sal:33:11 evaluate_resource_compat\n"
                "  test $ROOT/examples/fhir_r5_compat/main.sal:199:4 test_modifier_extension_fail_closed\n"
                "  test $ROOT/examples/fhir_r5_compat/r5/version_diff.sal:180:4 test_parse_r4_r5_json_envelopes_and_compat\n"
                "RC-R5-NO-SILENT-COERCE [requirement]\n"
                "  implementation $ROOT/examples/fhir_r5_compat/r5/negotiate.sal:23:11 negotiate_version\n"
                "  implementation $ROOT/examples/fhir_r5_compat/r5/version_diff.sal:33:11 evaluate_resource_compat\n"
                "  test $ROOT/examples/fhir_r5_compat/main.sal:172:4 test_r4_invariants_preserved_without_silent_coercion\n"
                "RC-R5-VERSION-GUARD [requirement]\n"
                "  implementation $ROOT/examples/fhir_r5_compat/r5/negotiate.sal:15:11 is_known_version\n"
                "  implementation $ROOT/examples/fhir_r5_compat/r5/negotiate.sal:23:11 negotiate_version\n"
                "  test $ROOT/examples/fhir_r5_compat/main.sal:128:4 test_version_negotiation_guard\n"
                "REQ-R5-01 [requirement]\n"
                "  implementation $ROOT/examples/fhir_r5_compat/r5/negotiate.sal:15:11 is_known_version\n"
                "  implementation $ROOT/examples/fhir_r5_compat/r5/negotiate.sal:23:11 negotiate_version\n"
                "  test $ROOT/examples/fhir_r5_compat/main.sal:128:4 test_version_negotiation_guard\n"
                "REQ-R5-02 [requirement]\n"
                "  implementation $ROOT/examples/fhir_r5_compat/r5/version_diff.sal:33:11 evaluate_resource_compat\n"
                "  implementation $ROOT/examples/fhir_r5_compat/r5/version_diff.sal:131:11 parse_envelope_json\n"
                "  test $ROOT/examples/fhir_r5_compat/main.sal:145:4 test_breaking_resource_diffs\n"
                "  test $ROOT/examples/fhir_r5_compat/r5/version_diff.sal:180:4 test_parse_r4_r5_json_envelopes_and_compat\n"
                "REQ-R5-03 [requirement]\n"
                "  implementation $ROOT/examples/fhir_r5_compat/r5/negotiate.sal:23:11 negotiate_version\n"
                "  implementation $ROOT/examples/fhir_r5_compat/r5/version_diff.sal:33:11 evaluate_resource_compat\n"
                "  test $ROOT/examples/fhir_r5_compat/main.sal:172:4 test_r4_invariants_preserved_without_silent_coercion\n"
                "REQ-R5-04 [requirement]\n"
                "  implementation $ROOT/examples/fhir_r5_compat/r5/version_diff.sal:33:11 evaluate_resource_compat\n"
                "  implementation $ROOT/examples/fhir_r5_compat/r5/version_diff.sal:131:11 parse_envelope_json\n"
                "  test $ROOT/examples/fhir_r5_compat/main.sal:199:4 test_modifier_extension_fail_closed\n"
                "  test $ROOT/examples/fhir_r5_compat/r5/version_diff.sal:180:4 test_parse_r4_r5_json_envelopes_and_compat\n"
                "8 IDs, 0 issues (static links)\n"
                "passed test_version_negotiation_guard ($ROOT/examples/fhir_r5_compat/main.sal:128)\n"
                "passed test_breaking_resource_diffs ($ROOT/examples/fhir_r5_compat/main.sal:145)\n"
                "passed test_r4_invariants_preserved_without_silent_coercion ($ROOT/examples/fhir_r5_compat/main.sal:172)\n"
                "passed test_modifier_extension_fail_closed ($ROOT/examples/fhir_r5_compat/main.sal:199)\n"
                "passed test_parse_r4_r5_json_envelopes_and_compat ($ROOT/examples/fhir_r5_compat/r5/version_diff.sal:180)\n"
                "5 passed, 0 failed, 0 errors\n", "")),
    Command("project-hospital-gateway", "hospital_gateway.salproj의 경로를 JSON으로 푼다",
            "examples/hospital_gateway/hospital_gateway.salproj", ("project", HOSPITAL_GATEWAY),
            (0, '{"salusProject":1,"entry":"$JSON_ROOT/examples/hospital_gateway/main.sal",'
                '"checks":"$JSON_ROOT/examples/hospital_gateway/",'
                '"requirements":"$JSON_ROOT/examples/hospital_gateway/hospital_gateway.requirements.txt"}\n', "")),
    Command("verify-hospital-gateway", "hospital_gateway 프로젝트의 정적 검사·요구사항 추적·테스트를 확인한다",
            "examples/hospital_gateway/README.md", ("verify", HOSPITAL_GATEWAY),
            (0, "RC-GW-PHI-ISOLATION [risk_control, hazard=HAZ-GW-PHI-LEAK]\n"
                "  implementation $ROOT/examples/hospital_gateway/gw/ingest.sal:46:11 ingest_hl7_to_fhir\n"
                "  test $ROOT/examples/hospital_gateway/main.sal:40:4 ingests_hl7_into_deidentified_fhir_json_without_leaking_phi\n"
                "RC-GW-RETRY-BOUND [risk_control, hazard=HAZ-GW-RETRY-STORM]\n"
                "  implementation $ROOT/examples/hospital_gateway/gw/policy.sal:9:11 bounded_retry_ms\n"
                "  test $ROOT/examples/hospital_gateway/main.sal:121:4 enforces_workflow_transitions_and_bounded_retry_backoff\n"
                "RC-GW-STATE-LOCK [risk_control, hazard=HAZ-GW-ILLEGAL-TRANSITION]\n"
                "  implementation $ROOT/examples/hospital_gateway/gw/policy.sal:19:11 can_advance_state\n"
                "  test $ROOT/examples/hospital_gateway/main.sal:121:4 enforces_workflow_transitions_and_bounded_retry_backoff\n"
                "REQ-GW-AUDIT [requirement]\n"
                "  implementation $ROOT/examples/hospital_gateway/gw/ingest.sal:127:11 audit_resource_id\n"
                "  test $ROOT/examples/hospital_gateway/main.sal:40:4 ingests_hl7_into_deidentified_fhir_json_without_leaking_phi\n"
                "REQ-GW-INGEST [requirement]\n"
                "  implementation $ROOT/examples/hospital_gateway/gw/ingest.sal:46:11 ingest_hl7_to_fhir\n"
                "  implementation $ROOT/examples/hospital_gateway/gw/ingest.sal:133:11 summarize_fhir_json\n"
                "  test $ROOT/examples/hospital_gateway/main.sal:40:4 ingests_hl7_into_deidentified_fhir_json_without_leaking_phi\n"
                "  test $ROOT/examples/hospital_gateway/main.sal:88:4 rejects_malformed_and_unsupported_hl7_messages\n"
                "REQ-GW-PHI [requirement]\n"
                "  implementation $ROOT/examples/hospital_gateway/gw/ingest.sal:46:11 ingest_hl7_to_fhir\n"
                "  test $ROOT/examples/hospital_gateway/main.sal:40:4 ingests_hl7_into_deidentified_fhir_json_without_leaking_phi\n"
                "REQ-GW-POLICY [requirement]\n"
                "  implementation $ROOT/examples/hospital_gateway/gw/policy.sal:9:11 bounded_retry_ms\n"
                "  implementation $ROOT/examples/hospital_gateway/gw/policy.sal:19:11 can_advance_state\n"
                "  implementation $ROOT/examples/hospital_gateway/gw/policy.sal:36:11 delivery_idempotency_key\n"
                "  implementation $ROOT/examples/hospital_gateway/gw/policy.sal:45:11 is_terminal_code\n"
                "  test $ROOT/examples/hospital_gateway/main.sal:121:4 enforces_workflow_transitions_and_bounded_retry_backoff\n"
                "7 IDs, 0 issues (static links)\n"
                "passed ingests_hl7_into_deidentified_fhir_json_without_leaking_phi ($ROOT/examples/hospital_gateway/main.sal:40)\n"
                "passed rejects_malformed_and_unsupported_hl7_messages ($ROOT/examples/hospital_gateway/main.sal:88)\n"
                "passed enforces_workflow_transitions_and_bounded_retry_backoff ($ROOT/examples/hospital_gateway/main.sal:121)\n"
                "3 passed, 0 failed, 0 errors\n", "")),
)

# ----- 정식 서식 -----------------------------------------------------------------------------------
# fmt FILE의 출력이 원본과 바이트 단위로 같고 fmt --check가 (0, "", "")인 예제다.
CANONICAL = (
    "arrays.sal", "atomic.sal", "batch_latency.sal", "branches.sal", "channel.sal", "cleanup_panic.sal",
    "contracts.sal", "cpu_jobs.sal", "enum.sal", "fibonacci.sal",
    "hello.sal", "logic.sal", "loops.sal", "match.sal", "pattern_bindings.sal", "prototype.sal",
    "reply_balance.sal", "string_patterns.sal",
    "temperature.sal", "traceability.sal", "windowed_jobs.sal", "modules/app.sal",
    "modules/dose/limit.sal", "modules/dose/order.sal", "modules/dose/pump.sal",
    "modules/dose/rate.sal", "modules/dose/round.sal", "bag_timer/main.sal", "bag_timer/pump/bag.sal", "bag_timer/pump/settings.sal",
    "language/cold_storage.sal", "language/inspection_log.sal", "language/packing_plan.sal",
    "dicom/dicom/dataset.sal", "dicom/dicom/dimse.sal", "dicom/dicom/storage.sal", "dicom/dicom/ul.sal",
    "dicom/dicom/verification.sal", "dicom/dicom/wire.sal", "dicom/ct_fixture.sal",
    "dicom/dicom/qr.sal", "dicom/dicom/qr_command.sal", "dicom/dicom/query.sal", "dicom/dicom/retrieve.sal",
    "dicom/echo_scp.sal", "dicom/echo_scu.sal", "dicom/find_scu.sal", "dicom/get_scu.sal", "dicom/move_scu.sal",
    "dicom/pacs_scp.sal", "dicom/pacs_scu.sal",
    "dicom/qr_fixture.sal", "dicom/qr_scp.sal", "dicom/store_scp.sal", "dicom/store_scu.sal",
    "vital_monitor/main.sal", "vital_monitor/vitals/types.sal", "vital_monitor/vitals/news2.sal",
    "vital_monitor/vitals/alert.sal",
    "lab_pipeline/main.sal", "lab_pipeline/lab/sample.sal", "lab_pipeline/lab/analyzer.sal",
    "lab_pipeline/lab/report.sal",
    "ct_registration/main.sal", "ct_registration/geo/space.sal", "ct_registration/geo/slice.sal",
    "ct_registration/geo/qc.sal",
    "hl7_triage/main.sal", "hl7_triage/hl7/parser.sal", "hl7_triage/hl7/triage.sal",
    "hl7_triage/hl7/router.sal",
    "device_supervisor/main.sal", "device_supervisor/sup/config.sal", "device_supervisor/sup/worker.sal",
    "device_supervisor/sup/policy.sal",
    "med_coding/main.sal", "med_coding/coding/validator.sal", "med_coding/coding/protocol.sal",
    "med_coding/coding/registry.sal",
    "telemetry_frame/main.sal", "telemetry_frame/wire/codec.sal", "telemetry_frame/wire/packet.sal",
    "telemetry_frame/wire/waveform.sal",
    "infusion_pump/main.sal", "infusion_pump/pump/dosing.sal", "infusion_pump/pump/state.sal",
    "infusion_pump/pump/controller.sal",
    "dicom_deid/main.sal", "dicom_deid/deid_cli.sal", "dicom_deid/deid/uid.sal", "dicom_deid/deid/profile.sal",
    "dicom_deid/deid/part10.sal",
    "pacs_router/main.sal", "pacs_router/pacs/aet.sal", "pacs_router/pacs/worklist.sal",
    "pacs_router/pacs/forwarder.sal",
    "embedded_pid/main.sal", "embedded_pid/standalone_cutoff.sal", "embedded_pid/pid/gains.sal",
    "embedded_pid/pid/clamp.sal", "embedded_pid/pid/step.sal",
    "clinical_math_lib/demo.sal", "clinical_math_lib/pk/bsa.sal", "clinical_math_lib/pk/clearance.sal",
    "clinical_math_lib/pk/dosing.sal",
    "audit_stream_cli/main.sal", "audit_stream_cli/stream/parser.sal", "audit_stream_cli/stream/rules.sal",
    "audit_stream_cli/stream/stats.sal",
    "mllp_bridge/server.sal", "mllp_bridge/client.sal", "mllp_bridge/mllp/frame.sal",
    "mllp_bridge/mllp/ack.sal", "mllp_bridge/mllp/transport.sal",
    "report_vault/main.sal", "report_vault/publish_cli.sal", "report_vault/verify_cli.sal",
    "report_vault/vault/checksum.sal", "report_vault/vault/format.sal", "report_vault/vault/storage.sal",
    "signal_batch/main.sal", "signal_batch/dsp/window.sal", "signal_batch/dsp/detector.sal",
    "signal_batch/dsp/summary.sal",
    "med_ops_tui/main.sal", "med_ops_tui/tui_app.sal", "med_ops_tui/tui/model.sal", "med_ops_tui/tui/render.sal",
    "icu_dashboard_tui/main.sal", "icu_dashboard_tui/tui_app.sal", "icu_dashboard_tui/dash/beds.sal", "icu_dashboard_tui/dash/layout.sal",
    "viewer_state_tui/main.sal", "viewer_state_tui/tui_app.sal", "viewer_state_tui/view/viewport.sal", "viewer_state_tui/view/display_list.sal",
    "dicom_mwl/main.sal", "dicom_mwl/mwl_scp.sal", "dicom_mwl/mwl_scu.sal",
    "dicom_mwl/mwl/worklist.sal", "dicom_mwl/mwl/reconcile.sal", "dicom_mwl/mwl/wire.sal",
    "dicom_stgcmt/main.sal", "dicom_stgcmt/journal_cli.sal", "dicom_stgcmt/stgcmt_scp.sal", "dicom_stgcmt/stgcmt_scu.sal",
    "dicom_stgcmt/stgcmt/protocol.sal", "dicom_stgcmt/stgcmt/recovery.sal", "dicom_stgcmt/stgcmt/wire.sal",
    "fhir_ig_validator/main.sal", "fhir_ig_validator/ig/r4_base.sal", "fhir_ig_validator/ig/profile.sal",
    "volume_3d_measure/main.sal", "volume_3d_measure/vol/geometry.sal",
    "dicom_mpps/main.sal", "dicom_mpps/mpps/state_machine.sal", "dicom_mpps/mpps/audit.sal",
    "fhirpath_subset/main.sal", "fhirpath_subset/fp/diagnostics.sal", "fhirpath_subset/fp/evaluator.sal",
    "fhir_r5_compat/main.sal", "fhir_r5_compat/r5/negotiate.sal", "fhir_r5_compat/r5/version_diff.sal",
    "hospital_gateway/main.sal", "hospital_gateway/gateway_server.sal", "hospital_gateway/gateway_client.sal",
    "hospital_gateway/gw/ingest.sal", "hospital_gateway/gw/policy.sal",
    "hybrid_tui/main.sal", "hybrid_tui/app/deploy.sal",
)


class Format(NamedTuple):
    target: str                # examples/ 기준 경로
    pins: str
    basis: str
    changes: Tuple[str, ...]   # 원본 → fmt 출력의 통합 diff(문맥 0행, 머리 두 줄 제외)


# 정식 서식과 다른 예제다. fmt --check는 (1, "", "")이다. 현재 상태를 사실대로 적었다.
# 예제의 주석·문서가 이 행·열(예: arrays.sal의 4:5)을 인용하므로 예제를 고쳐 맞추지 않는다.
NOT_CANONICAL = (
    Format("guards.sal", "한 줄로 쓴 소멸자 본문과 함수 본문을 fmt가 여러 줄로 펼친다. 예제는 정식 서식이 아닌 채로 둔다",
           "docs/usage.md#소스-서식-지정하기", (
        "@@ -5 +5,3 @@",
        "-    ~Guard() { trace::audit(self.label); } // 이 값을 소유한 바인딩의 수명이 끝나면 레이블을 감사 스트림에 남긴다.",
        "+    ~Guard() {",
        "+        trace::audit(self.label);",
        "+    } // 이 값을 소유한 바인딩의 수명이 끝나면 레이블을 감사 스트림에 남긴다.",
        "@@ -8 +10,3 @@",
        "-fn hand_off(guard: Guard) -> Guard { guard } // 받은 가드를 그대로 돌려준다. 호출자는 반환값으로 소유권을 되찾는다.",
        "+fn hand_off(guard: Guard) -> Guard {",
        "+    guard",
        "+} // 받은 가드를 그대로 돌려준다. 호출자는 반환값으로 소유권을 되찾는다.",
    )),
    Format("integers.sal", "한 줄로 쓴 함수 본문(앞뒤 빈 줄 추가)을 fmt가 여러 줄로 펼친다. 예제는 정식 서식이 아닌 채로 둔다",
           "docs/usage.md#소스-서식-지정하기", (
        "@@ -2 +2,5 @@",
        "-fn half(n: i32) -> i32 { n / 2 } // 반환 타입이 i32이므로 음수의 몫도 0을 향해 절삭한다. 매개변수와 반환 타입을 f64로 바꾸면 "
        "첫 출력도 -3.5가 된다.",
        "+",
        "+fn half(n: i32) -> i32 {",
        "+    n / 2",
        "+} // 반환 타입이 i32이므로 음수의 몫도 0을 향해 절삭한다. 매개변수와 반환 타입을 f64로 바꾸면 첫 출력도 -3.5가 된다.",
        "+",
    )),
    Format("lost_update.sal", "한 줄로 쓴 async 함수 본문을 fmt가 여러 줄로 펼친다. 예제는 정식 서식이 아닌 채로 둔다",
           "docs/usage.md#소스-서식-지정하기", (
        "@@ -8 +8,3 @@",
        "-async fn update(cell: AtomicI32) { increment(cell); }",
        "+async fn update(cell: AtomicI32) {",
        "+    increment(cell);",
        "+}",
    )),
    Format("timeout.sal", "한 줄로 쓴 소멸자 본문과 if 블록을 fmt가 여러 줄로 펼친다. 예제는 정식 서식이 아닌 채로 둔다",
           "docs/usage.md#소스-서식-지정하기", (
        "@@ -4 +4,3 @@",
        "-    ~Guard() { trace::audit(\"drop-child\"); } // 취소로 수명이 끝나도 감사 스트림에 drop-child가 남는다.",
        "+    ~Guard() {",
        "+        trace::audit(\"drop-child\");",
        "+    } // 취소로 수명이 끝나도 감사 스트림에 drop-child가 남는다.",
        "@@ -17 +19,3 @@",
        "-    if !completed { io::println(\"timeout\"); } // 취소 뒤에도 원래 기상 시각까지 진행해 자식의 late 출력이 없는지 확인한다.",
        "+    if !completed {",
        "+        io::println(\"timeout\");",
        "+    } // 취소 뒤에도 원래 기상 시각까지 진행해 자식의 late 출력이 없는지 확인한다.",
    )),
)
# 설계 예제 3개는 fmt도 구문 오류로 거부하며 REJECTS의 "fmt --check"가 그 진단을 고정한다.


class FormatSize(NamedTuple):
    target: str
    pins: str
    basis: str
    quote: str                   # docs/usage.md에 적힌 문구 그대로. 문서에 정확히 한 번 나와야 한다.
    documented: Tuple[int, int]  # quote의 마지막 'N줄·M바이트'(문서가 적은 줄 수, 바이트 수)
    actual: Tuple[int, int]      # 현재 fmt 출력의 (줄 수, 바이트 수). wc -lc와 같은 셈이다.


# 문서가 fmt 출력의 크기를 적은 곳이다. 세 곳 모두 현재 값과 달라 문서 불일치로 보고하고, 현재 값을 고정한다.
# quote와 documented는 docs/usage.md에서 실제로 읽어 대조한다. 문서를 고치면 quote를 찾지 못해 실패하므로, 그때 불일치
# 표시(pins)를 지우거나 새 문구로 바꾸는 검토 신호가 된다.
FORMAT_SIZES = (
    FormatSize("windowed_jobs.sal", "문서 불일치: '현재 버전'의 fmt 출력이라고 적은 37줄·1,045바이트와 다르다",
               "docs/usage.md:1043,1047", "현재 버전의 37줄·1,045바이트", (37, 1045), (50, 2454)),
    FormatSize("batch_latency.sal", "문서 불일치(측정 당시 값으로 보임): 변경 후 37줄·848바이트라고 적었으나 주석이 늘어난 지금과 다르다",
               "docs/usage.md:809", "배치 예제는 40줄·935바이트에서 37줄·848바이트", (37, 848), (44, 2424)),
    FormatSize("cpu_jobs.sal", "문서 불일치(측정 당시 값으로 보임): 변경 후 38줄·1,139바이트라고 적었으나 지금과 다르다",
               "docs/usage.md:809", "CPU 타일 예제는 40줄·1,196바이트에서 38줄·1,139바이트", (38, 1139), (47, 3626)),
)


# ----- 표 등록부 ------------------------------------------------------------------------------------
# 시험 메서드 이름 → 그 메서드가 실행하는 사례 표.
#   test_case_tables_are_registered  모듈의 사례 표는 모두 정확히 한 번 여기에 있고, 여기의 이름은 모두 unittest가 수집하는
#                                    시험 메서드다(새 TestLoader의 getTestCaseNames. -k 실행 필터를 받지 않는다).
#   row·exact·tearDown               실행 시점에 센다. 행마다 정해진 수만큼 정확 대조를 했는지 그 행의 끝에서 보고, 시험
#                                    메서드가 끝나면 등록한 표의 행이 모두 차례대로 대조됐는지 본다(case_key로 행을 가린다).
# 형식으로 알아볼 수 없는 문자열 표(NO_TESTS, CANONICAL)는 STRING_TABLES에 이름으로 적는다.
SUITES = {
    "test_runs": (RUNS,),
    "test_rejected_sources": (REJECTS,),
    "test_libraries": (LIBRARIES,),
    "test_test_commands": (TEST_COMMANDS, NO_TESTS),
    "test_project_commands": (PROJECT_COMMANDS,),
    "test_formatting": (CANONICAL, NOT_CANONICAL),
    "test_documented_format_sizes": (FORMAT_SIZES,),
}
STRING_TABLES = ("NO_TESTS", "CANONICAL")
CASE_KINDS = (Run, Reject, Library, Command, Format, FormatSize)


def case_tables():
    """모듈 전역의 사례 표(비어 있지 않고 원소가 모두 사례 NamedTuple인 튜플)와 STRING_TABLES를 이름과 함께 돌려준다."""
    found = {name: value for name, value in globals().items()
             if isinstance(value, tuple) and value and all(isinstance(item, CASE_KINDS) for item in value)}
    return dict(found, **{name: globals()[name] for name in STRING_TABLES})


def case_key(case):
    """실행 계수와 실패 메시지에 쓰는 행 이름이다. 문자열 표의 행은 그 문자열, Format·FormatSize는 대상 경로, 나머지는 id다."""
    return case if isinstance(case, str) else getattr(case, "id", None) or case.target


def json_text(text):
    """JSON 문자열 값 안에 쓰는 형태다(바깥 따옴표 없음). salus는 큰따옴표와 역슬래시 앞에 역슬래시를 붙이고
    0x20 미만의 제어 문자와 DEL을 \\u00xx로 쓰며, 나머지 바이트(UTF-8 포함)는 그대로 둔다(compiler/prototype/editor_text.hpp:42).
    tests/prototype/test_cli_contract.py의 json_text와 같은 규칙이다."""
    return "".join("\\" + c if c in '"\\' else f"\\u{ord(c):04x}" if ord(c) < 0x20 or ord(c) == 0x7F else c
                   for c in text)


def expand(text, root=None):
    """원본의 `$ROOT`(경로 원문)와 `$JSON_ROOT`(JSON 문자열 값 안의 경로)만 한 번에 바꾼다. 넣은 경로 안의 같은 글자는
    다시 바꾸지 않는다. root는 기본이 저장소 루트이고, 메타 시험이 특수 문자가 든 가짜 루트를 넣어 본다."""
    root = str(ROOT if root is None else root)
    places = {"$JSON_ROOT": json_text(root), "$ROOT": root}
    return re.sub(r"\$JSON_ROOT|\$ROOT", lambda match: places[match.group()], text)


def caller_tool(value):
    """시험을 시작한 환경이 고른 도구 경로를, 작업 디렉터리를 저장소 루트로 바꾼 뒤에도 같은 파일을 가리키게 한다.
    경로 구분자가 든 상대 경로는 시작한 디렉터리 기준 절대 경로로 바꾸고, 구분자가 없는 이름은 PATH에서 찾게 둔다
    (salus는 SALUS_CLANGXX를 posix_spawnp로 실행한다. compiler/prototype/native_build.cpp:85)."""
    separators = {os.sep, os.altsep} - {None}
    return os.path.join(os.getcwd(), value) if any(s in value for s in separators) else value


class Examples(unittest.TestCase):
    maxDiff = None

    @classmethod
    def setUpClass(cls):
        cls.scratch = tempfile.TemporaryDirectory(prefix="salus examples ")
        cls.dir = Path(cls.scratch.name)
        # 실행 기록을 쓰지 않지만, 어떤 명령도 사용자의 기록 키 디렉터리를 건드리지 않게 상태 디렉터리를 돌린다.
        cls.env = dict(os.environ, XDG_STATE_HOME=str(cls.dir / "state"))
        if cls.env.get("SALUS_CLANGXX"):  # 명령은 저장소 루트에서 실행한다. 호출자가 고른 드라이버를 그대로 쓴다.
            cls.env["SALUS_CLANGXX"] = caller_tool(cls.env["SALUS_CLANGXX"])
        cls.builds = {}

    @classmethod
    def tearDownClass(cls):
        cls.scratch.cleanup()

    def setUp(self):
        self.compared, self.entered, self.verified = 0, 0, []  # 실행 계수(row·exact·tearDown)

    # ----- 실행 계수: 표의 각 행을 실제로 대조했는지 실행 시점에 센다 -----
    def tearDown(self):
        # 실패한 행이 있으면(failfast로 멈춘 경우 포함) 그 실패가 원인이므로 다시 세지 않는다. 행 밖에서 난 실패는
        # 이 검사가 한 번 더 셀 수 있다.
        if self.entered == len(self.verified):
            want = [case_key(case) for table in SUITES.get(self._testMethodName, ()) for case in table]
            self.assertEqual(self.verified, want, "등록한 표의 행을 모두 정확 대조하지 않았다")

    @contextlib.contextmanager
    def row(self, case, need):
        """사례 한 행을 subTest로 감싼다. 본문이 실패 없이 끝나면 그 안의 정확 대조(exact) 횟수가 need(1 이상)와 같은지
        보고 그 행을 대조한 것으로 적는다. 문자열 표(STRING_TABLES)의 행은 pins·basis가 없다."""
        self.entered += 1
        notes = {} if isinstance(case, str) else {"pins": case.pins, "basis": case.basis}
        with self.subTest(case_key(case), **notes):
            start = self.compared
            yield
            done = self.compared - start
            self.assertTrue(need >= 1 and done == need, f"정확 대조 {done}회, 기대 {need}회(1회 이상)")
            self.verified.append(case_key(case))

    def exact(self, got, want, msg=None):
        """컴파일러·실행 파일 출력의 정확 대조다. row가 행마다 횟수를 센다."""
        self.assertEqual(got, want, msg)
        self.compared += 1

    def test_case_tables_are_registered(self):
        """정의만 하고 실행하지 않는 사례 표가 없다. 모듈의 사례 표는 SUITES에 정확히 한 번 등록되어 있고,
        SUITES의 모든 표는 모듈 전역 표이며, SUITES의 이름은 모두 이 클래스의 시험 메서드다."""
        tables = case_tables()
        registered = [table for tables_of in SUITES.values() for table in tables_of]
        for name, table in tables.items():
            with self.subTest(name):
                self.assertEqual(sum(table is t for t in registered), 1, "SUITES에 정확히 한 번 등록한다")
        self.assertEqual(len(registered), len(tables), "SUITES에 모듈 전역 사례 표가 아닌 것이 있다")
        self.assertLessEqual(set(SUITES), set(unittest.TestLoader().getTestCaseNames(type(self))),
                             "SUITES의 이름이 unittest가 수집하는 시험 메서드가 아니다")

    def test_json_expectations_escape_root(self):
        """JSON으로 끝나는 기대 stdout의 경로는 $JSON_ROOT로 적는다. 큰따옴표·역슬래시·제어 문자가 든 가짜 루트로 바꿔도
        기대값이 JSON으로 읽히고 경로가 원래 값으로 돌아와야 한다($ROOT를 원문 그대로 넣으면 여기서 실패한다)."""
        fake = '/r "q" \\ \x01 $ROOT'
        rows = [case for case in PROJECT_COMMANDS + TEST_COMMANDS if case.expect[1].startswith("{")]
        self.assertEqual(len(rows), 33)
        for case in rows:
            with self.subTest(case.id):
                text = expand(case.expect[1], fake)
                self.assertTrue(text.endswith("}\n"))
                data = json.loads(text)
                found = [v for v in (data.get("entry"), data.get("checks"), data.get("requirements")) if v]
                found += [c["file"] for c in data.get("cases", [])]
                self.assertTrue(found and all(v.startswith(fake + "/examples/") for v in found), found)

    def call(self, argv, stdin=b"", merge=False):
        r = subprocess.run([str(a) for a in argv], cwd=ROOT, input=stdin, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT if merge else subprocess.PIPE, env=self.env, timeout=60)
        return r.returncode, r.stdout.decode(), (r.stderr or b"").decode()

    @staticmethod
    def expand(outcome):
        rc, out, err = outcome
        return rc, expand(out), expand(err)

    def native(self, target, flags):
        """같은 대상·옵션의 실행 파일은 한 번만 빌드한다. 빌드는 출력 없이 성공해야 한다."""
        key = (target, flags)
        if key not in self.builds:
            exe = self.dir / f"native-{len(self.builds)}"
            self.assertEqual(self.call([BINARY, "build", "-o", exe, *flags, target]), QUIET, f"build {flags} {target}")
            self.builds[key] = exe
        return self.builds[key]

    def engine_argv(self, case, engine):
        if engine == "ast":
            return [BINARY, "run", "--engine", "ast", *case.flags, case.target]
        if engine == "mir":
            return [BINARY, "run", "--engine", "mir", *case.flags, case.target]
        return [self.native(case.target, case.flags), *case.native_args]

    def test_inventory(self):
        """examples/의 파일 목록이 INVENTORY와 정확히 같고, 각 역할의 파일이 해당 표에 빠짐없이 있다."""
        # .claude/ 아래는 편집 도구가 만드는 작업 디렉터리라서 예제 목록에서 뺀다. 운영체제·편집기가 만드는 잡파일도 파일
        # 이름이 아래 규칙(fnmatchcase)에 맞을 때만 뺀다: Finder의 .DS_Store, Windows 탐색기의 Thumbs.db, 편집기 백업
        # (이름 끝 ~), vim 교체 파일(.이름.swp). 그 밖의 파일(다른 숨김 파일 포함)은 모두 INVENTORY에 있어야 한다.
        junk = (".DS_Store", "Thumbs.db", "*~", ".*.swp")
        found = sorted(p.relative_to(EXAMPLES).as_posix() for p in EXAMPLES.rglob("*")
                       if p.is_file() and ".claude" not in p.relative_to(EXAMPLES).parts
                       and not any(fnmatch.fnmatchcase(p.name, rule) for rule in junk))
        expected = dict(INVENTORY)
        for rel, role in list(INVENTORY.items()):
            if role == "docs" and rel.endswith(".md") and not rel.endswith(".ko.md"):
                ko_rel = rel[:-3] + ".ko.md"
                if (EXAMPLES / ko_rel).is_file():
                    expected[ko_rel] = "docs"
        self.assertEqual(found, sorted(expected))
        self.assertEqual(sum(1 for k in INVENTORY if "/" not in k and k.endswith(".sal")), TOP_LEVEL_SAL)
        covered = {
            "run": {c.target for c in RUNS},
            "library": {c.target for c in LIBRARIES},
            "project": {a for c in PROJECT_COMMANDS for a in c.argv},
            "requirements": {line for c in PROJECT_COMMANDS for line in c.expect[1].split('"')},
            "design": {c.target for c in REJECTS},
            "network": set(NETWORK_SOURCES),
        }
        root_readme = (ROOT / "README.md").read_text(encoding="utf-8")
        root_readme_ko = (ROOT / "README.ko.md").read_text(encoding="utf-8")
        examples_readme = (EXAMPLES / "README.md").read_text(encoding="utf-8")
        examples_readme_ko = (EXAMPLES / "README.ko.md").read_text(encoding="utf-8")
        for rel, role in expected.items():
            with self.subTest(rel, role=role):
                path = f"examples/{rel}"
                if role == "docs":
                    if rel == "README.md":
                        self.assertIn(f"({path})", root_readme)
                    elif rel == "README.ko.md":
                        self.assertIn(f"({path})", root_readme_ko)
                    elif rel.endswith(".ko.md"):
                        self.assertIn(f"({rel})", examples_readme_ko)
                    else:
                        self.assertIn(f"({rel})", examples_readme)
                else:
                    self.assertIn(f"$JSON_ROOT/{path}" if role == "requirements" else path, covered[role])
        self.assertEqual(sorted(CANONICAL + tuple(f.target for f in NOT_CANONICAL)),
                         sorted(k for k, role in INVENTORY.items() if k.endswith(".sal") and role != "design"))
        tests = {c.argv[-1] for c in TEST_COMMANDS} | set(NO_TESTS)
        for c in RUNS:
            if c.target.startswith("examples/") and c.target.endswith(".sal") and c.target.count("/") == 1:
                self.assertIn(c.target, tests, "테스트 유무를 TEST_COMMANDS나 NO_TESTS에 적는다")

    def test_run_engine_selection(self):
        """실행 표의 행마다 대조할 엔진이 하나 이상이고 겹치지 않는다. partial이 비어 있는 행은 세 엔진 동등성이 목적이므로
        세 엔진을 모두 쓰고, 일부만 쓰는 행은 partial에 나머지 엔진을 빼는 이유를 적는다."""
        self.assertTrue(RUNS)
        for case in RUNS:
            with self.subTest(case.id, engines=case.engines):
                self.assertTrue(case.engines, "엔진이 없으면 test_runs가 이 행을 한 번도 대조하지 않는다")
                self.assertEqual(len(set(case.engines)), len(case.engines), "같은 엔진을 두 번 적었다")
                self.assertLessEqual(set(case.engines), set(ENGINES), "알 수 없는 엔진 이름")
                if case.partial:
                    self.assertNotEqual(set(case.engines), set(ENGINES), "세 엔진을 모두 쓰면 partial을 지운다")
                else:
                    self.assertEqual(case.engines, ENGINES, "엔진을 일부만 쓰려면 partial에 이유를 적는다")

    def test_runnable_examples_check_quietly(self):
        for target in sorted({c.target for c in RUNS}.union(NETWORK_SOURCES)):
            with self.subTest(target):
                self.assertEqual(self.call([BINARY, "check", target]), QUIET)

    def test_runs(self):
        for case in RUNS:  # 엔진마다 정확 대조 한 번, merged가 있으면 2>&1 대조 한 번 더
            with self.row(case, len(case.engines) * (1 if case.merged is None else 2)):
                want = self.expand(case.expect)
                for engine in case.engines:
                    self.exact(self.call(self.engine_argv(case, engine), case.stdin), want, engine)
                    if case.merged is not None:
                        got = self.call(self.engine_argv(case, engine), case.stdin, merge=True)
                        self.exact(got, (want[0], self.expand((0, case.merged, ""))[1], ""), f"{engine} 2>&1")

    def test_rejected_sources(self):
        for case in REJECTS:
            with self.row(case, len(case.commands)):
                want = self.expand(case.expect)
                for command in case.commands:
                    if command == "build":
                        exe = self.dir / f"{case.id}-exe"
                        self.exact(self.call([BINARY, "build", "-o", exe, case.target]), want, command)
                        self.assertFalse(exe.exists(), "실패한 빌드는 산출물을 남기지 않는다")
                    else:
                        self.exact(self.call([BINARY, *command.split(), case.target]), want, command)

    def test_libraries(self):
        for case in LIBRARIES:
            with self.row(case, 2):
                self.exact(self.call([BINARY, "check", "--library", "--project", case.project, case.target]), QUIET)
                self.exact(self.call([BINARY, "check", case.target]), self.expand(case.alone), "alone")

    def test_test_commands(self):
        for case in TEST_COMMANDS:
            with self.row(case, 1):
                self.exact(self.call([BINARY, *case.argv]), self.expand(case.expect))
        for target in NO_TESTS:
            with self.row(target, 1):
                rc, out, err = NO_TESTS_EXPECT
                self.exact(self.call([BINARY, "test", target]), (rc, out, err.format(target)), "no-tests")

    def test_project_commands(self):
        for case in PROJECT_COMMANDS:
            with self.row(case, 1):
                self.exact(self.call([BINARY, *case.argv]), self.expand(case.expect))

    def test_formatting(self):
        # 원본은 바이트 그대로 읽는다(read_text는 CRLF를 LF로 바꿔 줄 끝의 차이를 감춘다).
        for rel in CANONICAL:
            with self.row(rel, 2):
                target = f"examples/{rel}"
                source = (ROOT / target).read_bytes().decode("utf-8")
                self.exact(self.call([BINARY, "fmt", target]), (0, source, ""), "fmt")
                self.exact(self.call([BINARY, "fmt", "--check", target]), QUIET, "fmt --check")
        for case in NOT_CANONICAL:  # fmt의 (종료 코드, stderr)·diff·줄 끝, --check, 재정렬
            with self.row(case, 5):
                target = f"examples/{case.target}"
                source = (ROOT / target).read_bytes().decode("utf-8")
                rc, out, err = self.call([BINARY, "fmt", target])
                self.exact((rc, err), (0, ""))
                diff = tuple(difflib.unified_diff(source.splitlines(), out.splitlines(), n=0, lineterm=""))[2:]
                self.exact(diff, case.changes)
                # 줄 단위 diff는 줄 끝 문자를 보지 않는다. 위 diff가 줄 내용을 정하고, 아래가 그 줄들을 LF 하나씩으로만
                # 끝맺었는지(마지막 줄의 LF 포함, CR·다른 줄 구분 문자 없음) 정해 출력 바이트 전체를 고정한다.
                self.exact(out, "".join(line + "\n" for line in out.splitlines()), "fmt 출력은 줄마다 LF 하나로 끝나야 한다")
                self.exact(self.call([BINARY, "fmt", "--check", target]), (1, "", ""), "fmt --check")
                # 한 번 정렬한 출력은 다시 정렬해도 같다.
                again = subprocess.run([str(BINARY), "fmt", "--stdin"], input=out.encode(), capture_output=True,
                                       cwd=ROOT, env=self.env, timeout=60)
                self.exact((again.returncode, again.stdout.decode(), again.stderr.decode()), (0, out, ""), "재정렬")

    def test_documented_format_sizes(self):
        for case in FORMAT_SIZES:  # 문서 대조는 세지 않는다. fmt의 (종료 코드, stderr)와 출력 크기를 센다.
            with self.row(case, 2):
                usage_path = ROOT / "docs/usage.ko.md" if (ROOT / "docs/usage.ko.md").is_file() else ROOT / "docs/usage.md"
                usage = usage_path.read_text(encoding="utf-8")
                self.assertEqual(usage.count(case.quote), 1, "문서의 문구가 바뀌었다. 불일치 표시를 검토하고 이 행을 고친다")
                lines, size = re.findall(r"(\d+)줄·([\d,]+)바이트", case.quote)[-1]
                self.assertEqual((int(lines), int(size.replace(",", ""))), case.documented)
                rc, out, err = self.call([BINARY, "fmt", f"examples/{case.target}"])
                self.exact((rc, err), (0, ""))
                got = (out.count("\n"), len(out.encode("utf-8")))
                self.exact(got, case.actual)
                self.assertNotEqual(got, case.documented, "문서와 같아졌다면 문서 불일치 표시를 지운다")


if __name__ == "__main__":
    # 첫 인수가 있는 파일이면 컴파일러 경로다. 그 밖의 인수(시험 이름·-k 등)는 unittest에 그대로 넘긴다. 첫 인수가 옵션이
    # 아니고 경로 구분자가 들었는데 파일이 아니면 시험 이름으로 넘기지 않고(unittest의 AttributeError 대신) 이유를 말하고 멈춘다.
    if len(sys.argv) > 1 and Path(sys.argv[1]).is_file():
        BINARY = Path(sys.argv.pop(1)).resolve()
    elif len(sys.argv) > 1 and not sys.argv[1].startswith("-") and "/" in sys.argv[1]:
        sys.exit(f"컴파일러 실행 파일이 아니다(없거나 디렉터리다): {sys.argv[1]}")
    unittest.main(verbosity=2)
