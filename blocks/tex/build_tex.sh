#!/bin/bash
# build_tex.sh — see build_tex.py (derives the TEX build from the fork build).
set -eu
exec python3 "$(dirname "$0")/build_tex.py"
