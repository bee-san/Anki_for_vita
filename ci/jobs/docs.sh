#!/usr/bin/env bash
# docs/interface.md's examples against the document's own rules (tests/docs).
set -euo pipefail
python3 -m unittest discover -s tests/docs -p 'test_*.py' -v
