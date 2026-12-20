#!/usr/bin/env bash
# dcmtk-docker 이미지의 Test SCU 및 PACS 역할과 Salus를 같은 루프백에 둔다.
# C-ECHO, C-STORE에 이어 Study Root 조회·전송(C-FIND, C-MOVE, C-GET)을 양방향으로 확인한다.
set -euo pipefail

toolchain=${SALUS_DOCKER_TOOLCHAIN:?Set SALUS_DOCKER_TOOLCHAIN to a C++20, clang++, make, and Python 3 image}
external=${SALUS_DCMTK_IMAGE:?Set SALUS_DCMTK_IMAGE to the built kcenon/dcmtk-docker image}
repo=$(cd "$(dirname "$0")/../.." && pwd)
prefix="salus-dicom-$$"
namespace="$prefix-namespace"
pacs="$prefix-pacs"
client="$prefix-client"
scratch=$(mktemp -d)
cleanup() {
    docker rm -f "$client" "$pacs" "$namespace" >/dev/null 2>&1 || true
    rm -rf "$scratch"
}
trap cleanup EXIT

docker run --rm -d --name "$namespace" --network none --entrypoint sleep "$toolchain" infinity >/dev/null
docker exec "$namespace" mkdir /salus
COPYFILE_DISABLE=1 tar --format=ustar -C "$repo" --exclude=build --exclude='build-*' --exclude=.DS_Store \
    -cf - compiler runtime examples tests/dicom |
    docker exec -i "$namespace" tar -xf - -C /salus
docker exec "$namespace" make -j "${SALUS_BUILD_JOBS:-3}" -C /salus/compiler/prototype

docker run --rm -d --name "$client" --network "container:$namespace" -e ROLE=test-client "$external" >/dev/null
pacs_archive=/dicom/db/DCMTK_PACS
start_pacs() {
    docker run --rm -d --name "$pacs" --network "container:$namespace" -e ROLE=pacs-server \
        -e GENERATE_TEST_DATA=false "$external" >/dev/null
    docker exec "$pacs" /usr/local/bin/wait-for-pacs.sh 127.0.0.1 11112 DCMTK_PACS 15 1
}
stop_pacs() {
    docker rm -f "$pacs" >/dev/null
}

docker exec "$client" echoscu --version
start_pacs

salus=(compiler/prototype/build/salus)
programs=(echo_scp echo_scu ct_fixture store_scp store_scu qr_fixture qr_scp find_scu move_scu get_scu)
for app in "${programs[@]}"; do
    docker exec -w /salus "$namespace" "${salus[@]}" build -o "/tmp/$app" "examples/dicom/$app.sal"
done
docker exec -w /salus "$namespace" "${salus[@]}" build -o /tmp/mwl_scp examples/dicom_mwl/mwl_scp.sal

run_program() {
    local engine=$1 app=$2
    shift 2
    local src="examples/dicom/$app.sal"
    if [[ $app == mwl_scp ]]; then
        src="examples/dicom_mwl/$app.sal"
    fi
    if [[ $engine == native ]]; then
        docker exec -i -w /salus "$namespace" "/tmp/$app" "$@"
    else
        docker exec -i -w /salus "$namespace" "${salus[@]}" run --engine "$engine" "$src" "$@"
    fi
}

await_salus_port() {
    local pid=$1 port= attempt
    for ((attempt=0; attempt<100; attempt++)); do
        port=$(sed -n 's/^ready \([1-9][0-9]*\)$/\1/p' "$scratch/scp.out")
        if [[ -n $port ]]; then
            printf '%s\n' "$port"
            return
        fi
        if ! kill -0 "$pid" 2>/dev/null; then
            break
        fi
        sleep .05
    done
    cat "$scratch/scp.err" >&2
    return 1
}

check_salus_release() {
    wait "$1"
    test ! -s "$scratch/scp.err"
    test "$(tail -n 1 "$scratch/scp.out")" = released
}

for engine in ast mir native; do
    run_program "$engine" echo_scp </dev/null >"$scratch/scp.out" 2>"$scratch/scp.err" &
    server_pid=$!
    port=$(await_salus_port "$server_pid")
    # DCMTK가 성공 DIMSE 상태와 정상 release를 직접 보고한다.
    docker exec "$client" echoscu -v -aet TEST_SCU -aec SALUS -to 4 -ta 4 -td 4 \
        127.0.0.1 "$port" >"$scratch/client.log" 2>&1 || { cat "$scratch/client.log" >&2; exit 1; }
    grep -F 'Received Echo Response (Success)' "$scratch/client.log"
    grep -F 'Releasing Association' "$scratch/client.log"
    check_salus_release "$server_pid"

    # 반대 방향에서는 Salus SCU가 응답의 ID와 release 응답을 확인한다.
    result=$(printf '11112\nDCMTK_PACS\n' | run_program "$engine" echo_scu)
    test "$result" = 'status 0 id 51966 released'
    printf '%s: C-ECHO %s\n' "$engine" "$result"
done
stop_pacs

ct_class=1.2.840.10008.5.1.4.1.1.2
ct_instance=2.25.251823734814795433188356063467571808540

copy_to_client() {
    docker cp "$1:$2" "$scratch/image.dcm"
    chmod 0644 "$scratch/image.dcm"
    docker cp "$scratch/image.dcm" "$client:$3"
}

check_ct_image() {
    local path=$1 transfer=$2 dump entry tag expected
    # DCMTK 도구로 Part 10 메타와 데이터셋을 따로 확인하고 픽셀을 리틀 엔디언 원시 파일로 뽑는다.
    dump=$(docker exec "$client" dcmdump +fo -Un \
        +P 0002,0002 +P 0002,0003 +P 0002,0010 +P 0008,0016 +P 0008,0018 \
        +P 0020,0032 +P 0020,0037 +P 0028,0010 +P 0028,0011 "$path")
    for entry in "0002,0002:$ct_class" "0002,0003:$ct_instance" "0002,0010:$transfer" \
                 "0008,0016:$ct_class" "0008,0018:$ct_instance"; do
        tag=${entry%%:*}
        expected=${entry#*:}
        printf '%s\n' "$dump" | grep -F "($tag) UI [$expected]" >/dev/null
    done
    printf '%s\n' "$dump" | grep -F '(0020,0032) DS [10\20\30]' >/dev/null
    printf '%s\n' "$dump" | grep -F '(0020,0037) DS [1\0\0\0\1\0]' >/dev/null
    printf '%s\n' "$dump" | grep -E '^\(0028,0010\) US 2 ' >/dev/null
    printf '%s\n' "$dump" | grep -E '^\(0028,0011\) US 2 ' >/dev/null
    docker exec "$client" sh -eu -c '
        pixels=$(mktemp -d)
        cleanup_pixels() { rm -rf "$pixels"; }
        trap cleanup_pixels EXIT
        dcmdump +fo +W "$pixels" "$1" >/dev/null
        set -- "$pixels"/*.raw
        test "$#" = 1
        test "$(od -An -tx1 "$1" | tr -d " \n")" = 00007f008000ffff
    ' sh "$path"
}

for syntax in implicit explicit; do
    if [[ $syntax == implicit ]]; then
        transfer=1.2.840.10008.1.2
        proposal=-xi
    else
        transfer=1.2.840.10008.1.2.1
        proposal=-xe
    fi
    fixture="/tmp/fixture-$syntax.dcm"
    result=$(printf '%s\n%s\n' "$fixture" "$syntax" | run_program native ct_fixture)
    test "$result" = 'fixture written'
    copy_to_client "$namespace" "$fixture" "$fixture"
    check_ct_image "$fixture" "$transfer"

    for engine in ast mir native; do
        archive="/tmp/salus-store-$engine-$syntax"
        docker exec "$namespace" mkdir "$archive"
        printf '%s\n' "$archive" >"$scratch/scp.in"
        run_program "$engine" store_scp <"$scratch/scp.in" >"$scratch/scp.out" 2>"$scratch/scp.err" &
        server_pid=$!
        port=$(await_salus_port "$server_pid")
        docker exec "$client" storescu -v -R "$proposal" -aet TEST_SCU -aec SALUS -to 4 -ta 4 -td 4 \
            127.0.0.1 "$port" "$fixture" >"$scratch/client.log" 2>&1 ||
            { cat "$scratch/client.log" >&2; exit 1; }
        grep -F 'Received Store Response (Success)' "$scratch/client.log"
        grep -F 'Releasing Association' "$scratch/client.log"
        check_salus_release "$server_pid"
        test "$(docker exec "$namespace" ls -A "$archive")" = "$ct_instance.dcm"
        copy_to_client "$namespace" "$archive/$ct_instance.dcm" /tmp/received.dcm
        check_ct_image /tmp/received.dcm "$transfer"

        # 새 PACS 저장소에서만 실행하여 이전 요청의 파일을 이번 결과로 세지 않는다.
        start_pacs
        result=$(printf '11112\nDCMTK_PACS\n%s\n' "$fixture" | run_program "$engine" store_scu)
        test "$result" = 'status 0 id 51966 released'
        stored=$(docker exec "$pacs" find "$pacs_archive" -type f ! -name index.dat)
        if [[ -z $stored || $stored == *$'\n'* ]]; then
            printf 'DCMTK PACS에서 CT 파일 한 개가 필요합니다. 검색 결과 %q\n' "$stored" >&2
            exit 1
        fi
        copy_to_client "$pacs" "$stored" /tmp/received.dcm
        check_ct_image /tmp/received.dcm "$transfer"
        stop_pacs

        printf '%s: C-STORE %s, 양방향 성공 및 UID·전송 구문·픽셀 일치\n' "$engine" "$syntax"
    done
done

# ---- Study Root 조회·전송 -------------------------------------------------------------------------
# 합성 보관소: Study 2개, Series 3개, 인스턴스 4개. 첫 Series(2.25.903.1)에 인스턴스 두 개가 있다.
qr_study=2.25.902.1
qr_series=2.25.903.1
qr_first=2.25.901.1
qr_second=2.25.901.2
qr_archive=/tmp/qr-archive
docker exec "$namespace" mkdir "$qr_archive"
printf '%s\nimplicit\n' "$qr_archive" | run_program native qr_fixture >"$scratch/qr.paths"
test "$(wc -l <"$scratch/qr.paths" | tr -d ' ')" = 4
docker exec "$client" mkdir /tmp/qr-src
while IFS= read -r path; do
    copy_to_client "$namespace" "$path" "/tmp/qr-src/$(basename "$path")"
done <"$scratch/qr.paths"

check_qr_instance() {
    local path=$1 instance=$2 series=$3 dump
    # 받은 파일이 요청한 인스턴스이고 픽셀이 원본과 같은지 DCMTK 도구로 확인한다.
    dump=$(docker exec "$client" dcmdump +P 0008,0016 +P 0008,0018 +P 0020,000d +P 0020,000e "$path")
    printf '%s\n' "$dump" | grep -F "(0008,0016) UI =CTImageStorage" >/dev/null
    printf '%s\n' "$dump" | grep -F "(0008,0018) UI [$instance]" >/dev/null
    printf '%s\n' "$dump" | grep -F "(0020,000d) UI [$qr_study]" >/dev/null
    printf '%s\n' "$dump" | grep -F "(0020,000e) UI [$series]" >/dev/null
    docker exec "$client" sh -eu -c '
        pixels=$(mktemp -d)
        cleanup_pixels() { rm -rf "$pixels"; }
        trap cleanup_pixels EXIT
        dcmdump +fo +W "$pixels" "$1" >/dev/null
        set -- "$pixels"/*.raw
        test "$#" = 1
        test "$(od -An -tx1 "$1" | tr -d " \n")" = 00007f008000ffff
    ' sh "$path"
}

start_qr_scp() {
    # 인자: 엔진, 목적지 표(줄 수와 AE·포트 줄들). qr_scp는 연결 하나를 처리하고 끝난다.
    { printf '4\n'; cat "$scratch/qr.paths"; printf '%s' "$2"; } >"$scratch/scp.in"
    run_program "$1" qr_scp <"$scratch/scp.in" >"$scratch/scp.out" 2>"$scratch/scp.err" &
    server_pid=$!
    port=$(await_salus_port "$server_pid")
}

dcmtk() {
    # DCMTK 도구를 실행하고 실패하면 그 로그를 보인다.
    docker exec "$client" "$@" >"$scratch/client.log" 2>&1 || { cat "$scratch/client.log" >&2; exit 1; }
}

# 방향 1: DCMTK findscu·movescu·getscu → Salus Q/R SCP
for engine in ast mir native; do
    # C-FIND: Study 두 건이 Pending으로 오고 응답 식별자에 Retrieve AE Title이 있다.
    start_qr_scp "$engine" $'0\n'
    dcmtk findscu -v -S -aet TEST_SCU -aec SALUS -to 4 -ta 4 -td 4 \
        -k QueryRetrieveLevel=STUDY -k StudyInstanceUID -k PatientID 127.0.0.1 "$port"
    grep -F 'Find Response: 2 (Pending)' "$scratch/client.log" >/dev/null
    if grep -F 'Find Response: 3 (Pending)' "$scratch/client.log" >/dev/null; then
        cat "$scratch/client.log" >&2; exit 1
    fi
    grep -F '(0008,0054) AE [SALUS' "$scratch/client.log" >/dev/null
    grep -F "(0020,000d) UI [$qr_study]" "$scratch/client.log" >/dev/null
    grep -F '(0020,000d) UI [2.25.902.2]' "$scratch/client.log" >/dev/null
    grep -F 'Received Final Find Response (Success)' "$scratch/client.log" >/dev/null
    check_salus_release "$server_pid"

    # C-MOVE: movescu가 자기 포트에서 하위 C-STORE를 받는다. Salus는 목적지 표에서 MOVE_DEST를 찾는다.
    docker exec "$client" sh -c 'rm -rf /tmp/qr-moved && mkdir /tmp/qr-moved'
    start_qr_scp "$engine" $'1\nMOVE_DEST\n11113\n'
    dcmtk movescu -v -S -aet TEST_SCU -aec SALUS -aem MOVE_DEST +P 11113 -to 4 -ta 4 -td 4 -od /tmp/qr-moved \
        -k QueryRetrieveLevel=IMAGE -k "StudyInstanceUID=$qr_study" -k "SeriesInstanceUID=$qr_series" \
        -k "SOPInstanceUID=$qr_first" 127.0.0.1 "$port"
    grep -F 'Received Final Move Response (Success)' "$scratch/client.log" >/dev/null
    check_salus_release "$server_pid"
    test "$(docker exec "$client" ls -A /tmp/qr-moved)" = "CT.$qr_first"
    check_qr_instance "/tmp/qr-moved/CT.$qr_first" "$qr_first" "$qr_series"

    # C-MOVE의 미등록 목적지: 하위 작업 없이 거절한다.
    start_qr_scp "$engine" $'0\n'
    docker exec "$client" movescu -v -S -aet TEST_SCU -aec SALUS -aem NOWHERE +P 11113 -to 4 -ta 4 -td 4 -od /tmp/qr-moved \
        -k QueryRetrieveLevel=IMAGE -k "StudyInstanceUID=$qr_study" -k "SeriesInstanceUID=$qr_series" \
        -k "SOPInstanceUID=$qr_first" 127.0.0.1 "$port" >"$scratch/client.log" 2>&1 || true
    grep -F 'MoveDestinationUnknown' "$scratch/client.log" >/dev/null
    check_salus_release "$server_pid"

    # C-GET: getscu는 기본으로 Storage 표현 문맥 120개와 역할 선택을 제안한다(연결 요청이 16,384바이트를 넘는다).
    docker exec "$client" sh -c 'rm -rf /tmp/qr-got && mkdir /tmp/qr-got'
    start_qr_scp "$engine" $'0\n'
    dcmtk getscu -v -S -aet TEST_SCU -aec SALUS -to 4 -ta 4 -td 4 -od /tmp/qr-got \
        -k QueryRetrieveLevel=SERIES -k "StudyInstanceUID=$qr_study" -k "SeriesInstanceUID=$qr_series" 127.0.0.1 "$port"
    grep -F 'Number of Completed Suboperations : 2' "$scratch/client.log" >/dev/null
    grep -F 'Number of Failed Suboperations    : 0' "$scratch/client.log" >/dev/null
    check_salus_release "$server_pid"
    test "$(docker exec "$client" ls -A /tmp/qr-got | sort | tr '\n' ' ')" = "CT.$qr_first CT.$qr_second "
    check_qr_instance "/tmp/qr-got/CT.$qr_first" "$qr_first" "$qr_series"
    check_qr_instance "/tmp/qr-got/CT.$qr_second" "$qr_second" "$qr_series"

    printf '%s: DCMTK → Salus C-FIND·C-MOVE·C-GET 성공 및 UID·픽셀 일치\n' "$engine"
done

# 방향 2: Salus find_scu·move_scu·get_scu → DCMTK PACS(dcmqrscp)
# PACS의 C-MOVE 목적지는 dcmtk-docker의 EXTRA_PEERS로 등록한다. 목적지는 DCMTK storescp다.
docker run --rm -d --name "$pacs" --network "container:$namespace" -e ROLE=pacs-server \
    -e GENERATE_TEST_DATA=false -e EXTRA_PEERS="salusdest=MOVE_DEST:localhost:11114" "$external" >/dev/null
docker exec "$pacs" /usr/local/bin/wait-for-pacs.sh 127.0.0.1 11112 DCMTK_PACS 15 1
dcmtk sh -c 'storescu -aet TEST_SCU -aec DCMTK_PACS 127.0.0.1 11112 /tmp/qr-src/*.dcm'
docker exec "$client" mkdir /tmp/qr-dest
docker exec -d "$client" storescp -aet MOVE_DEST -od /tmp/qr-dest 11114

for engine in ast mir native; do
    # C-FIND: DCMTK PACS의 응답에는 Retrieve AE Title이 있고 Salus SCU가 그것을 출력한다.
    result=$(printf '11112\nDCMTK_PACS\nSTUDY\nPatientID=\n\n' | run_program "$engine" find_scu)
    expected="match QueryRetrieveLevel=STUDY RetrieveAETitle=DCMTK_PACS PatientID=SYNTHETIC-1 StudyInstanceUID=$qr_study
match QueryRetrieveLevel=STUDY RetrieveAETitle=DCMTK_PACS PatientID=SYNTHETIC-2 StudyInstanceUID=2.25.902.2
status 0 released"
    test "$result" = "$expected"

    # C-GET: 같은 연결에서 두 인스턴스를 받는다.
    received="/tmp/qr-received-$engine"
    docker exec "$namespace" mkdir "$received"
    result=$(printf '11112\nDCMTK_PACS\n%s\nSERIES\n%s\n%s\n' "$received" "$qr_study" "$qr_series" | run_program "$engine" get_scu)
    test "$result" = 'status 0 completed 2 failed 0 warning 0 released'
    test "$(docker exec "$namespace" ls -A "$received" | sort | tr '\n' ' ')" = "$qr_first.dcm $qr_second.dcm "
    for instance in "$qr_first" "$qr_second"; do
        copy_to_client "$namespace" "$received/$instance.dcm" /tmp/received.dcm
        check_qr_instance /tmp/received.dcm "$instance" "$qr_series"
    done

    # C-MOVE: PACS가 등록된 목적지(DCMTK storescp)로 두 인스턴스를 보낸다.
    docker exec "$client" sh -c 'rm -f /tmp/qr-dest/*'
    result=$(printf '11112\nDCMTK_PACS\nMOVE_DEST\nSERIES\n%s\n%s\n' "$qr_study" "$qr_series" | run_program "$engine" move_scu)
    test "$result" = 'status 0 completed 2 failed 0 warning 0 released'
    test "$(docker exec "$client" ls -A /tmp/qr-dest | sort | tr '\n' ' ')" = "CT.$qr_first CT.$qr_second "
    check_qr_instance "/tmp/qr-dest/CT.$qr_first" "$qr_first" "$qr_series"
    check_qr_instance "/tmp/qr-dest/CT.$qr_second" "$qr_second" "$qr_series"

    # C-MOVE의 미등록 목적지: PACS의 A801H를 Salus SCU가 그대로 보고한다.
    result=$(printf '11112\nDCMTK_PACS\nNOWHERE\nSERIES\n%s\n%s\n' "$qr_study" "$qr_series" | run_program "$engine" move_scu)
    case $result in
        'status 43009 released' | 'status 43009 completed 0 failed 0 warning 0 released') ;;
        *) printf '미등록 목적지의 출력이 A801H가 아닙니다: %q\n' "$result" >&2; exit 1 ;;
    esac

    printf '%s: Salus → DCMTK PACS C-FIND·C-GET·C-MOVE 성공 및 UID·픽셀 일치\n' "$engine"
done
stop_pacs

# ---- Modality Worklist (MWL C-FIND -W) -----------------------------------------------------------
for syntax in implicit explicit; do
    if [[ $syntax == implicit ]]; then
        proposal=-xi
    else
        proposal=-xe
    fi
    for engine in ast mir native; do
        run_program "$engine" mwl_scp </dev/null >"$scratch/scp.out" 2>"$scratch/scp.err" &
        server_pid=$!
        port=$(await_salus_port "$server_pid")
        dcmtk findscu -v -W "$proposal" -aet TEST_SCU -aec SALUS -to 4 -ta 4 -td 4 \
            -k 'SpecificCharacterSet=ISO_IR 192' \
            -k '(0040,0100)[0].Modality=CT' \
            -k '(0040,0100)[0].ScheduledStationAETitle=CT_SCANNER_01' \
            -k '(0040,0100)[0].ScheduledProcedureStepStartDate=20261211-20261212' \
            -k '(0040,0100)[0].ScheduledProcedureStepID' -k PatientName -k PatientID \
            127.0.0.1 "$port"
        grep -F 'Find Response: 2 (Pending)' "$scratch/client.log" >/dev/null
        if grep -F 'Find Response: 3 (Pending)' "$scratch/client.log" >/dev/null; then
            cat "$scratch/client.log" >&2; exit 1
        fi
        grep -F '(0040,0009) SH [SPS-1001]' "$scratch/client.log" >/dev/null
        grep -F '(0040,0009) SH [SPS-1002]' "$scratch/client.log" >/dev/null
        grep -F 'Received Final Find Response (Success)' "$scratch/client.log" >/dev/null
        check_salus_release "$server_pid"

        run_program "$engine" mwl_scp </dev/null >"$scratch/scp.out" 2>"$scratch/scp.err" &
        server_pid=$!
        port=$(await_salus_port "$server_pid")
        dcmtk findscu -v -W "$proposal" -aet TEST_SCU -aec SALUS -to 4 -ta 4 -td 4 \
            -k 'SpecificCharacterSet=\ISO 2022 IR 149' \
            -k '(0040,0100)[0].Modality=MR' \
            -k 'PatientName=PARK^*' \
            -k '(0040,0100)[0].ScheduledProcedureStepID' -k PatientID \
            127.0.0.1 "$port"
        grep -F 'Find Response: 1 (Pending)' "$scratch/client.log" >/dev/null
        if grep -F 'Find Response: 2 (Pending)' "$scratch/client.log" >/dev/null; then
            cat "$scratch/client.log" >&2; exit 1
        fi
        grep -F '(0040,0009) SH [SPS-1003]' "$scratch/client.log" >/dev/null
        grep -F 'Received Final Find Response (Success)' "$scratch/client.log" >/dev/null
        check_salus_release "$server_pid"

        run_program "$engine" mwl_scp </dev/null >"$scratch/scp.out" 2>"$scratch/scp.err" &
        server_pid=$!
        port=$(await_salus_port "$server_pid")
        docker exec "$client" findscu -v -W "$proposal" -aet TEST_SCU -aec SALUS -to 4 -ta 4 -td 4 \
            -k '(0040,0100)[0].Modality=CT' -k 'PatientID=*' \
            127.0.0.1 "$port" >"$scratch/client.log" 2>&1 || true
        grep -E 'UnableToProcess|0xc001' "$scratch/client.log" >/dev/null
        check_salus_release "$server_pid"

        printf '%s: DCMTK findscu -W (%s) MWL 조회·한글·와일드카드 차단 성공\n' "$engine" "$syntax"
    done
done
