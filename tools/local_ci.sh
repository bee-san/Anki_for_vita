#!/usr/bin/env bash
# tools/local_ci.sh [--rev REV] [--out DIR] [JOB ...]: CI's jobs (ci/run.sh) for one commit, each in
# its pinned container, on a clean export of the commit (`git archive`: uncommitted changes are not
# tested). GitHub Actions runs this same script (.github/workflows/ci.yml), so a job's steps and its
# container are the same in both places; Actions may not run on this private repository and does
# not run on draft pull requests, so a pull request's CI evidence is this script's summary
# (AGENTS.md).
#
#   --rev REV   the commit (default HEAD)
#   --out DIR   logs: DIR/<job>.log, DIR/summary.txt (default build/local-ci/<commit>)
#   JOB ...     the jobs (default: every job `ci/run.sh --list` names at that commit)
#
# Containers: job J runs in the image built from the commit's ci/Dockerfile.J when that file exists,
# else from ci/Dockerfile (both start FROM an image pinned by digest). The build context is the
# exported tree; the image's tag is the hash of the Dockerfile and of every file its COPY lines name,
# so a change of packages or of a copied script builds a new image. Jobs run as the calling user,
# with HOME=/tmp. Exit status: 0 every job passed, 1 a job failed, 2 nothing was run (a usage error,
# no container engine, an image that does not build).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
REV=HEAD; OUT=; JOBS=()
while [ $# -gt 0 ]; do
  case $1 in
    --rev) REV=${2:?--rev REV}; shift 2 ;;
    --out) OUT=${2:?--out DIR}; shift 2 ;;
    -h|--help) sed -n '2,19p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    -*) echo "local_ci: unknown option $1" >&2; exit 2 ;;
    *) JOBS+=("$1"); shift ;;
  esac
done
engine=${CONTAINER_ENGINE:-docker}
"$engine" info >/dev/null 2>&1 || { echo "local_ci: $engine does not run (CONTAINER_ENGINE picks another)" >&2; exit 2; }
commit=$(git -C "$ROOT" rev-parse --verify --quiet "$REV^{commit}") || { echo "local_ci: not a commit: $REV" >&2; exit 2; }
OUT=${OUT:-$ROOT/build/local-ci/${commit:0:12}}
mkdir -p "$OUT"; OUT=$(cd "$OUT" && pwd)
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
git -C "$ROOT" archive --format=tar "$commit" | tar -x -C "$work"
if [ ${#JOBS[@]} -eq 0 ]; then read -r -a JOBS <<< "$(bash "$work/ci/run.sh" --list)"; fi

# image_for JOB: builds (once) and prints the tag of the job's image
image_for() {
  local job=$1 df=ci/Dockerfile
  [ -f "$work/ci/Dockerfile.$job" ] && df=ci/Dockerfile.$job
  local key
  key=$( { cat "$work/$df"
           # the files its COPY lines take from the context (not --from=… stages), in order
           sed -n 's/^[[:space:]]*COPY[[:space:]]\{1,\}//Ip' "$work/$df" | grep -v -- '--from' |
             awk '{ for (i = 1; i < NF; i++) print $i }' | while read -r src; do
               [ -e "$work/$src" ] && (cd "$work" && find "$src" -type f -print0 | sort -z | xargs -0 sha256sum)
             done
         } | sha256sum | cut -c1-16)
  local tag="afv-ci-$(basename "$df" | tr 'A-Z.' 'a-z-'):$key"
  if ! "$engine" image inspect "$tag" >/dev/null 2>&1; then
    echo "local_ci: building $tag from $df" >&2
    timeout "${AFV_CI_BUILD_TIMEOUT:-3600}" "$engine" build -q -t "$tag" -f "$work/$df" "$work" < /dev/null >/dev/null ||
      { echo "local_ci: $df does not build" >&2; return 2; }
  fi
  echo "$tag"
}

summary=$OUT/summary.txt
echo "local_ci: $commit ($(git -C "$ROOT" log -1 --format=%cI "$commit"))" > "$summary"
status=0
for job in "${JOBS[@]}"; do
  image=$(image_for "$job") || { echo "$job: FAIL (its image does not build)" >> "$summary"; status=1; continue; }
  start=$(date +%s)
  name=afv-ci-$job-$$
  set +e
  git -C "$ROOT" archive --format=tar "$commit" | timeout "${AFV_CI_TIMEOUT:-3600}" "$engine" run --rm -i --init \
    --name "$name" --network "${AFV_CI_NETWORK:-host}" --user "$(id -u):$(id -g)" -e HOME=/tmp "$image" \
    bash -c "mkdir -p /tmp/w && cd /tmp/w && tar -x && bash ci/run.sh '$job'" > "$OUT/$job.log" 2>&1
  rc=$?
  set -e
  "$engine" rm -f "$name" >/dev/null 2>&1 || true   # a timeout leaves no container behind
  secs=$(( $(date +%s) - start ))
  if [ $rc = 0 ]; then echo "$job: PASS (${secs} s; image $image)" >> "$summary"
  else echo "$job: FAIL (exit $rc, ${secs} s; image $image; $OUT/$job.log)" >> "$summary"; status=1; fi
done
cat "$summary"
exit $status
