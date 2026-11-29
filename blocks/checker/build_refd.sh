#!/bin/bash
# build_refd.sh — see build_refd.py.
set -eu
exec python3 "$(dirname "$0")/build_refd.py"
