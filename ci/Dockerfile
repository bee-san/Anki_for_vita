# The image of every CI job without a ci/Dockerfile.<job> of its own (tools/local_ci.sh): Ubuntu 24.04,
# as GitHub's ubuntu-24.04 runner, pinned by digest, with ci/apt-packages.txt and the pinned anki
# package in /opt/venv-anki (ci/requirements-anki.txt: the tests' local sync server and reference
# client, tests/infra). A job's own Dockerfile may start FROM the same digest and add to it.
FROM ubuntu@sha256:534baea6a22c03a63003dbc8dbe78fe34bc0d7e595d9a9dc9834884ff530eb55
COPY ci/apt-packages.txt /tmp/apt-packages.txt
RUN apt-get update \
    && DEBIAN_FRONTEND=noninteractive xargs -a /tmp/apt-packages.txt apt-get install -y --no-install-recommends \
    && rm -rf /var/lib/apt/lists/*
COPY ci/requirements-anki.txt /tmp/requirements-anki.txt
RUN python3 -m venv /opt/venv-anki \
    && /opt/venv-anki/bin/pip install --no-cache-dir --require-hashes --only-binary=:all: -r /tmp/requirements-anki.txt \
    && /opt/venv-anki/bin/python -c "import anki.buildinfo as b; assert b.version == '26.09.3', b.version"
