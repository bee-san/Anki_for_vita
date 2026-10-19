#!/usr/bin/env bash
# ci/run.sh JOB: one CI job's steps. The same steps run in GitHub Actions (.github/workflows/ci.yml)
# and locally: tools/local_ci.sh runs them in the job's pinned container on a clean export of a commit.
#
#   bash ci/run.sh --list      the jobs, one line
#   bash ci/run.sh docs        docs/interface.md's examples against its own rules (tests/docs)
#
# A change that adds a build adds its job here (for example `host`: the host build and its tests
# against a local sync server; `vita`: the Vita build and its checks), and the job's container in
# tools/local_ci.sh (jobs other than `vita` run in ci/Dockerfile's image).
set -euo pipefail
cd "$(dirname "$0")/.."
JOBS="docs"
case "${1:-}" in
  --list) echo "$JOBS" ;;
  docs) python3 -m unittest discover -s tests/docs -p 'test_*.py' -v ;;
  *) echo "ci/run.sh: unknown job '${1:-}' (the jobs: $JOBS)" >&2; exit 2 ;;
esac
