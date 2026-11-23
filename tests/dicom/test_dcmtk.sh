#!/usr/bin/env bash
# dcmtk-docker 이미지의 Test SCU 및 PACS 역할과 Salus를 같은 루프백에 둔다.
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
    -cf - compiler examples tests/dicom |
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
programs=(echo_scp echo_scu ct_fixture store_scp store_scu)
for app in "${programs[@]}"; do
    docker exec -w /salus "$namespace" "${salus[@]}" build -o "/tmp/$app" "examples/dicom/$app.sal"
done

run_program() {
    local engine=$1 app=$2
    shift 2
    if [[ $engine == native ]]; then
        docker exec -i -w /salus "$namespace" "/tmp/$app" "$@"
    else
        docker exec -i -w /salus "$namespace" "${salus[@]}" run --engine "$engine" "examples/dicom/$app.sal" "$@"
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
