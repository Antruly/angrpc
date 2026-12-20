#!/usr/bin/env bash
# Build-time clang wrapper: replace anlangc's default -O2 with -O3 while
# preserving the --cpu selected -march= flag. No compiler sources are modified.
args=()
for a in "$@"; do
  case "$a" in
    -O0|-O2|-O3|-Os|-Oz) ;;
    *) args+=("$a") ;;
  esac
done
exec clang "${args[@]}" -O3
