// VS Code는 ProcessExecution 인수 배열에서도 작업 변수를 치환한다.
// 리터럴 경로는 별도의 argv 데이터로 유지한다. 고정된 POSIX 프로그램이 치환 후
// 이를 다시 합치고 터미널을 연결한 채로 대상을 exec한다.
const joinArguments = `remaining=$1
shift
while [ "$remaining" -gt 0 ]; do
  parts=$1
  value=$2
  shift 2
  while [ "$parts" -gt 1 ]; do
    value="$value"'$''{'"$1"
    shift
    parts=$((parts - 1))
  done
  set -- "$@" "$value"
  remaining=$((remaining - 1))
done
cd "$1" || exit 2
if [ -n "$2" ]; then export SALUS_CLANGXX="$2"; fi
shift 2
exec "$@"`;

// 파일 이름에 포함된 달러 기호가 VS Code 변수로 치환되지 않도록 실제 인수를 분리한다. 사용자 파일 이름을 셸 프로그램 자체에 삽입하지 않는다.
function taskProcess(command, args, cwd, clang) {
  const values = [cwd, clang || "", command, ...args];
  if (!values.some(value => value.includes("${")))
    return {command, args, options: {cwd, ...(clang ? {env: {SALUS_CLANGXX: clang}} : {})}};
  const parts = [];
  for (const value of values) {
    const fragments = value.split("${");
    parts.push(String(fragments.length), ...fragments);
  }
  return {command: "/bin/sh", args: ["-c", joinArguments, "salus", String(values.length), ...parts], options: {cwd: "/"}};
}

module.exports = { taskProcess };
