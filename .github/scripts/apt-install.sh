#!/usr/bin/env bash
# Installs apt packages on a CI runner.
# Package mirrors fail now and then, so the install is retried up to
# 3 times before giving up.
#
# Usage: bash .github/scripts/apt-install.sh <package>...
set -euo pipefail

readonly max_attempts=3
readonly pause_seconds=10

if [ "$#" -eq 0 ]; then
  echo "usage: $0 <package>..." >&2
  exit 2
fi

for attempt in $(seq 1 "${max_attempts}"); do
  if sudo apt-get update && sudo apt-get install -y "$@"; then
    exit 0
  fi
  echo "apt-get failed (attempt ${attempt} of ${max_attempts})" >&2
  if [ "${attempt}" -lt "${max_attempts}" ]; then
    sleep "${pause_seconds}"
  fi
done

echo "apt-get failed ${max_attempts} times, giving up" >&2
exit 1
