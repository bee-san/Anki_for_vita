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
# exported tree; the image's tag is the hash of the Dockerfile and of every file its COPY and ADD
# lines take from the context, so a change of packages or of a copied script builds a new image.
# The summary names each image's ID too: its apt packages are the archive's on the day it was built.
#
# Network: a job runs with no network (`--network none`: loopback only), so nothing in it can reach
# the internet, AnkiWeb included. A job that needs more says so in a line `# ci-network: host` in
# its ci/jobs/<job>.sh; AFV_CI_NETWORK overrides both. Building an image may use the network.
# Jobs run as the calling user, with HOME=/tmp.
#
# Exit status: 0 every job passed; 1 a job failed or its image did not build; 2 nothing was run (a
# usage error, no container engine, no ci/run.sh or no job at that commit); 130/143 interrupted
# (the job's container and the export are removed).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
REV=HEAD; OUT=; JOBS=()
while [ $# -gt 0 ]; do
  case $1 in
    --rev) REV=${2:?--rev REV}; shift 2 ;;
    --out) OUT=${2:?--out DIR}; shift 2 ;;
    -h|--help) sed -n '2,27p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    -*) echo "local_ci: unknown option $1" >&2; exit 2 ;;
    *) JOBS+=("$1"); shift ;;
  esac
done
engine=${CONTAINER_ENGINE:-docker}
"$engine" info >/dev/null 2>&1 || { echo "local_ci: $engine does not run (CONTAINER_ENGINE picks another)" >&2; exit 2; }
commit=$(git -C "$ROOT" rev-parse --verify --quiet "$REV^{commit}") || { echo "local_ci: not a commit: $REV" >&2; exit 2; }
OUT=${OUT:-$ROOT/build/local-ci/${commit:0:12}}
mkdir -p "$OUT"; OUT=$(cd "$OUT" && pwd)
work=$(mktemp -d)
current=   # the running job's container
jobpid=    # and the process that runs it
cleanup() {
  [ -n "$current" ] && "$engine" rm -f "$current" >/dev/null 2>&1 || true
  [ -n "$jobpid" ] && kill "$jobpid" 2>/dev/null || true
  rm -rf "$work"
}
trap cleanup EXIT
trap 'cleanup; trap - EXIT; exit 130' INT
trap 'cleanup; trap - EXIT; exit 143' TERM HUP
git -C "$ROOT" archive --format=tar "$commit" | tar -x -C "$work"
[ -f "$work/ci/run.sh" ] || { echo "local_ci: $commit has no ci/run.sh" >&2; exit 2; }
if [ ${#JOBS[@]} -eq 0 ]; then read -r -a JOBS <<< "$(bash "$work/ci/run.sh" --list)"; fi
[ ${#JOBS[@]} -gt 0 ] || { echo "local_ci: $commit has no CI job" >&2; exit 2; }

# the context files a Dockerfile's COPY and ADD lines take (shell and JSON forms, continued lines;
# not --from=… stages, not URLs), one per line
context_sources() {
  python3 - "$1" <<'PY'
import json, re, shlex, sys
text = re.sub(r"\\\n", " ", open(sys.argv[1]).read())
for line in text.splitlines():
    m = re.match(r"\s*(COPY|ADD)\s+(.*)$", line, re.I)
    if not m:
        continue
    rest = m.group(2).strip()
    args = []
    while rest.startswith("--"):
        flag, _, rest = rest.partition(" ")
        if flag.startswith("--from"):
            args = None
            break
        rest = rest.strip()
    if args is None:
        continue
    args = json.loads(rest) if rest.startswith("[") else shlex.split(rest)
    for src in args[:-1]:
        if "://" not in src:
            print(src)
PY
}

# image_for JOB: builds (once) the job's image and sets IMAGE to its tag. Called directly, not in a
# command substitution, so that a signal during the build runs the trap at once.
image_for() {
  local job=$1 df=ci/Dockerfile
  [ -f "$work/ci/Dockerfile.$job" ] && df=ci/Dockerfile.$job
  local key
  key=$( { cat "$work/$df"
           context_sources "$work/$df" | while read -r src; do
             (cd "$work" && shopt -s nullglob && for f in $src; do
                find "$f" -type f -print0 | sort -z | xargs -0 -r sha256sum; done)
           done
         } | sha256sum | cut -c1-16)
  local tag="afv-ci-$(basename "$df" | tr 'A-Z.' 'a-z-'):$key"
  IMAGE=$tag
  if ! "$engine" image inspect "$tag" >/dev/null 2>&1; then
    echo "local_ci: building $tag from $df" >&2
    timeout "${AFV_CI_BUILD_TIMEOUT:-3600}" "$engine" build -q -t "$tag" -f "$work/$df" "$work" < /dev/null >/dev/null &
    jobpid=$!
    if ! wait "$jobpid"; then jobpid=; echo "local_ci: $df does not build" >&2; return 1; fi
    jobpid=
  fi
}

network_for() {
  local job=$1
  if [ -n "${AFV_CI_NETWORK:-}" ]; then echo "$AFV_CI_NETWORK"; return; fi
  sed -n 's/^#[[:space:]]*ci-network:[[:space:]]*\([a-z]*\).*$/\1/p' "$work/ci/jobs/$job.sh" 2>/dev/null | head -1 | grep . || echo none
}

summary=$OUT/summary.txt
echo "local_ci: $commit ($(git -C "$ROOT" log -1 --format=%cI "$commit"))" > "$summary"
status=0
for job in "${JOBS[@]}"; do
  if [[ ! "$job" =~ ^[a-z0-9-]+$ ]] || [ ! -f "$work/ci/jobs/$job.sh" ]; then
    echo "local_ci: $commit has no job '$job' (its jobs: $(bash "$work/ci/run.sh" --list))" >&2; exit 2
  fi
done
for job in "${JOBS[@]}"; do
  if ! image_for "$job"; then echo "$job: FAIL (its image does not build)" >> "$summary"; status=1; continue; fi
  image=$IMAGE
  id=$("$engine" image inspect --format '{{.Id}}' "$image" | cut -c8-19)
  net=$(network_for "$job")
  start=$(date +%s)
  current=afv-ci-$job-$$
  # in the background, waited for: bash runs a trap at once during `wait`, but only after a
  # foreground command has ended, which would leave the container running after Ctrl-C or a kill
  set +e
  ( git -C "$ROOT" archive --format=tar "$commit" | timeout "${AFV_CI_TIMEOUT:-3600}" "$engine" run --rm -i --init \
      --name "$current" --network "$net" --user "$(id -u):$(id -g)" -e HOME=/tmp "$image" \
      bash -c 'mkdir -p /tmp/w && cd /tmp/w && tar -x && bash ci/run.sh "$1"' ci-job "$job" ) > "$OUT/$job.log" 2>&1 &
  jobpid=$!
  wait "$jobpid"
  rc=$?
  jobpid=
  set -e
  "$engine" rm -f "$current" >/dev/null 2>&1 || true   # a timeout leaves no container behind
  current=
  secs=$(( $(date +%s) - start ))
  if [ $rc = 0 ]; then echo "$job: PASS (${secs} s; image $image, id $id; network $net)" >> "$summary"
  else echo "$job: FAIL (exit $rc, ${secs} s; image $image, id $id; network $net; $OUT/$job.log)" >> "$summary"; status=1; fi
done
cat "$summary"
exit $status
