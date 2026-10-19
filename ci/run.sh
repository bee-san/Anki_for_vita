#!/usr/bin/env bash
# ci/run.sh JOB: one CI job's steps, run inside the job's container. tools/local_ci.sh starts that
# container (from ci/Dockerfile.JOB, else ci/Dockerfile) on a clean export of a commit; GitHub Actions
# (.github/workflows/ci.yml) runs tools/local_ci.sh too, so both run the same steps in the same image.
#
#   bash ci/run.sh --list      the jobs, one line
#   bash ci/run.sh docs        docs/interface.md's examples against its own rules (tests/docs)
#
# A change that adds a build adds its job here (for example `host`: the host build and its tests
# against a local sync server; `vita`: the Vita build and its checks) and, when the job needs more
# than ci/Dockerfile has, its own ci/Dockerfile.<job> (FROM an image pinned by digest; for `vita`,
# vitasdk/vitasdk:2026.08's, sha256:fd82d88ff456d118eef16533ebf9a3a6ae0e292684fb8a3a35f15f0707b4692d).
set -euo pipefail
cd "$(dirname "$0")/.."
JOBS="docs"
case "${1:-}" in
  --list) echo "$JOBS" ;;
  docs) python3 -m unittest discover -s tests/docs -p 'test_*.py' -v ;;
  *) echo "ci/run.sh: unknown job '${1:-}' (the jobs: $JOBS)" >&2; exit 2 ;;
esac
