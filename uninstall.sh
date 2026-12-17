#!/bin/sh
set -eu

usage() {
    cat <<'EOF'
Usage: ./uninstall.sh [--prefix DIR]
Remove DIR/bin/prettygit (default prefix: $PREFIX or $HOME/.local).
Use the same DESTDIR as install.sh for a staged installation.
EOF
}

case "$#:${1-}" in
    0:) prefix=${PREFIX:-${HOME:?Set HOME or specify --prefix}/.local} ;;
    1:-h|1:--help) usage; exit 0 ;;
    2:--prefix) prefix=$2 ;;
    *) usage >&2; exit 2 ;;
esac
case "$prefix" in
    /*) ;;
    *) echo "uninstall.sh: prefix must be an absolute path" >&2; exit 2 ;;
esac

target=${DESTDIR-}${prefix%/}/bin/prettygit
if [ ! -e "$target" ] && [ ! -L "$target" ]; then
    printf 'PrettyGit is not installed at %s\n' "$target"
    exit 0
fi

rm -f -- "$target"
printf 'Removed %s\n' "$target"
