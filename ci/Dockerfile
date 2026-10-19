# The container of every CI job but `vita` (tools/local_ci.sh): Ubuntu 24.04, as GitHub's
# ubuntu-24.04 runner, pinned by digest, with ci/apt-packages.txt (the packages ci.yml installs).
FROM ubuntu@sha256:534baea6a22c03a63003dbc8dbe78fe34bc0d7e595d9a9dc9834884ff530eb55
COPY ci/apt-packages.txt /tmp/apt-packages.txt
RUN apt-get update \
    && DEBIAN_FRONTEND=noninteractive xargs -a /tmp/apt-packages.txt apt-get install -y --no-install-recommends \
    && rm -rf /var/lib/apt/lists/*
