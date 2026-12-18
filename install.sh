#!/bin/sh
set -eu

usage() {
    cat <<'EOF'
Usage: ./install.sh [--prefix DIR]
Build and install PrettyGit in DIR/bin (default: $PREFIX or $HOME/.local).
Use DESTDIR to stage the installation under a separate root.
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
    *) echo "install.sh: prefix must be an absolute path" >&2; exit 2 ;;
esac

for tool in git make strip cc; do
    command -v "$tool" >/dev/null 2>&1 || {
        echo "install.sh: missing required tool: $tool" >&2
        exit 1
    }
done

# With curl | sh there is no script directory. Never build the caller's
# working tree, even if it happens to contain a Makefile.
case "${0##*/}" in
    sh|bash|dash)
        work=$(mktemp -d "${TMPDIR:-/tmp}/prettygit.XXXXXXXX")
        trap 'rm -rf -- "$work"' EXIT
        trap 'exit 1' HUP INT TERM
        GIT_TERMINAL_PROMPT=0 git clone --quiet --depth 1 --branch main \
            https://github.com/jonathanobino/prettygit.git "$work/src" </dev/null
        sh "$work/src/install.sh" "$@" </dev/null
        exit 0
        ;;
esac

src=$(CDPATH= cd -P "$(dirname "$0")" && pwd)
bin=${DESTDIR-}${prefix%/}/bin
target=$bin/prettygit
if [ -d "$target" ]; then
    echo "install.sh: destination is a directory: $target" >&2
    exit 1
fi

# Build the release target directly so an existing debug build stays intact.
make -s -B -C "$src" BUILD_DIR=build-release RELEASE=1 build-release/prettygit
mkdir -p "$bin"
tmp=$(mktemp "$bin/.prettygit.XXXXXXXX")
trap 'rm -f "$tmp"' EXIT
trap 'exit 1' HUP INT TERM
cp "$src/build-release/prettygit" "$tmp"
chmod 755 "$tmp"
"$tmp" --version >/dev/null
mv -f "$tmp" "$target"
trap - EXIT
printf 'Installed %s\n' "$target"
if [ -z "${DESTDIR-}" ]; then
    case ":${PATH-}:" in
        *:"$bin":*) ;;
        *) printf 'Add %s to your PATH to run prettygit.\n' "$bin"
           if [ "$bin" = "${HOME-}/.local/bin" ]; then
               printf '%s\n' 'For zsh or bash, add this line to ~/.zshrc or ~/.bashrc respectively, then open a new terminal:' \
                   'export PATH="$HOME/.local/bin:$PATH"'
           fi ;;
    esac
fi
