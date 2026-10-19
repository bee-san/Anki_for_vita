#!/usr/bin/env bash
# tools/local_ci.sh [--rev REV] [--out DIR] [JOB ...]: CI's jobs (ci/run.sh) for one commit, each in
# its pinned container, on a clean export of the commit (`git archive`: uncommitted changes are not
# tested). GitHub Actions may not run on this private repository and does not run on draft pull
# requests, so a pull request's CI evidence is this script's summary (AGENTS.md).
#
#   --rev REV   the commit (default HEAD)
#   --out DIR   logs: DIR/<job>.log, DIR/summary.txt (default build/local-ci/<commit>)
#   JOB ...     the jobs (default: every job `ci/run.sh --list` names at that commit)
#
# Containers: `vita` runs in vitasdk/vitasdk:2026.08 by digest (the image Rubi's CI uses); every
# other job in the image ci/Dockerfile builds from that commit (tagged by the hash of ci/Dockerfile
# and ci/apt-packages.txt, so a change of packages makes a new image). Jobs run as the calling user.
# Exit status: 0 every job passed, 1 a job failed, 2 nothing was run (a usage error, no engine).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
REV=HEAD; OUT=; JOBS=()
VITA_IMAGE=${AFV_VITA_IMAGE:-docker.io/vitasdk/vitasdk@sha256:fd82d88ff456d118eef16533ebf9a3a6ae0e292684fb8a3a35f15f0707b4692d}
while [ $# -gt 0 ]; do
  case $1 in
    --rev) REV=${2:?--rev REV}; shift 2 ;;
    --out) OUT=${2:?--out DIR}; shift 2 ;;
    -h|--help) sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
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
# the host image of this commit
tag=afv-ci-host:$(cat "$work/ci/Dockerfile" "$work/ci/apt-packages.txt" | sha256sum | cut -c1-16)
if ! "$engine" image inspect "$tag" >/dev/null 2>&1; then
  echo "local_ci: building $tag" >&2
  timeout 1800 "$engine" build -q -t "$tag" -f "$work/ci/Dockerfile" "$work" < /dev/null >/dev/null
fi
summary=$OUT/summary.txt
echo "local_ci: $commit ($(git -C "$ROOT" log -1 --format=%cI "$commit")); host image $tag; vita image $VITA_IMAGE" > "$summary"
status=0
for job in "${JOBS[@]}"; do
  image=$tag; [ "$job" = vita ] && image=$VITA_IMAGE
  start=$(date +%s)
  set +e
  git -C "$ROOT" archive --format=tar "$commit" | timeout "${AFV_CI_TIMEOUT:-3600}" "$engine" run --rm -i --init \
    --network "${AFV_CI_NETWORK:-host}" --user "$(id -u):$(id -g)" -e HOME=/tmp "$image" \
    bash -c "mkdir -p /tmp/w && cd /tmp/w && tar -x && bash ci/run.sh '$job'" > "$OUT/$job.log" 2>&1
  rc=$?
  set -e
  secs=$(( $(date +%s) - start ))
  if [ $rc = 0 ]; then echo "$job: PASS (${secs} s)" >> "$summary"; else echo "$job: FAIL (exit $rc, ${secs} s; $OUT/$job.log)" >> "$summary"; status=1; fi
done
cat "$summary"
exit $status
