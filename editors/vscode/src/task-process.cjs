// VS Code substitutes task variables even in ProcessExecution argument arrays.
// Keep literal paths as separate argv data. The fixed POSIX program rejoins
// them after substitution and execs the target with the terminal still attached.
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
