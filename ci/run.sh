#!/usr/bin/env bash
# ci/run.sh JOB: one CI job's steps, run inside the job's container. A job is the script
# ci/jobs/JOB.sh; tools/local_ci.sh starts its container (from ci/Dockerfile.JOB, else ci/Dockerfile)
# on a clean export of a commit, and GitHub Actions (.github/workflows/ci.yml) runs tools/local_ci.sh
# too, so both run the same steps in the same image.
#
#   bash ci/run.sh --list      the jobs, on one line
#   bash ci/run.sh JOB         run ci/jobs/JOB.sh from the repository's root
#
# A change adds a job by adding its file (one file per job, so branches that add jobs do not touch
# the same file) and, when the job needs more than ci/Dockerfile has, its own ci/Dockerfile.JOB, FROM
# an image pinned by digest: for a Vita job vitasdk/vitasdk:2026.08's,
# sha256:fd82d88ff456d118eef16533ebf9a3a6ae0e292684fb8a3a35f15f0707b4692d. A job runs with no
# network (loopback only): what it needs from the internet goes into its image when the image is
# built. A job that cannot do without says so in a line `# ci-network: host` in its file.
set -euo pipefail
cd "$(dirname "$0")/.."
list() { shopt -s nullglob; for f in ci/jobs/*.sh; do basename "$f" .sh; done | tr '\n' ' ' | sed 's/ $//'; echo; }
case "${1:-}" in
  --list) list ;;
  "") echo "ci/run.sh: which job? (the jobs: $(list))" >&2; exit 2 ;;
  *)
    if [[ ! "$1" =~ ^[a-z0-9-]+$ ]] || [ ! -f "ci/jobs/$1.sh" ]; then
      echo "ci/run.sh: unknown job '$1' (the jobs: $(list))" >&2; exit 2
    fi
    exec bash "ci/jobs/$1.sh" ;;
esac
