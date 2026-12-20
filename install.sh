#!/bin/sh
set -eu

usage() {
    cat <<'EOF'
Usage: ./install.sh [--prefix DIR]
Install PrettyGit in DIR/bin (default: $PREFIX or $HOME/.local).
With curl | sh, download the latest verified release binary (macOS arm64
or Linux x86_64), falling back to building from source on unsupported
platforms. Use DESTDIR to stage the installation under a separate root.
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

work=
tmp=
cleanup() {
    if [ -n "${tmp-}" ]; then
        rm -f -- "$tmp"
    fi
    if [ -n "${work-}" ]; then
        rm -rf -- "$work"
    fi
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

require_source_tools() {
    for tool in git make strip cc; do
        command -v "$tool" >/dev/null 2>&1 || {
            echo "install.sh: missing required tool: $tool" >&2
            exit 1
        }
    done
}

release_platform() {
    case "$(uname -s)" in
        Darwin)
            case "$(uname -m)" in
                arm64)
                    printf '%s\n' macos-arm64
                    return 0
                    ;;
            esac
            ;;
        Linux)
            case "$(uname -m)" in
                x86_64|amd64)
                    id=
                    id_like=
                    if [ -r /etc/os-release ]; then
                        id=$(sed -n 's/^ID=//p' /etc/os-release | head -n 1 | sed "s/[\"']//g")
                        id_like=$(sed -n 's/^ID_LIKE=//p' /etc/os-release | head -n 1 | sed "s/[\"']//g")
                    fi
                    case " $id $id_like " in
                        *" arch "*) printf '%s\n' linux-arch-x86_64 ;;
                        *) printf '%s\n' linux-x86_64 ;;
                    esac
                    return 0
                    ;;
            esac
            ;;
    esac
    return 1
}

install_from_file() {
    file=$1
    bin=${DESTDIR-}${prefix%/}/bin
    target=$bin/prettygit
    if [ -d "$target" ]; then
        echo "install.sh: destination is a directory: $target" >&2
        exit 1
    fi
    "$file" --version >/dev/null
    mkdir -p "$bin"
    tmp=$(mktemp "$bin/.prettygit.XXXXXXXX")
    cp "$file" "$tmp"
    chmod 755 "$tmp"
    "$tmp" --version >/dev/null
    mv -f "$tmp" "$target"
    tmp=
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
}

install_release_binary() {
    platform=$1
    for tool in curl tar; do
        command -v "$tool" >/dev/null 2>&1 || {
            echo "install.sh: missing required tool: $tool" >&2
            exit 1
        }
    done
    if command -v sha256sum >/dev/null 2>&1; then
        checksum_tool=sha256sum
    elif command -v shasum >/dev/null 2>&1; then
        checksum_tool=shasum
    else
        echo "install.sh: missing required tool: sha256sum or shasum" >&2
        exit 1
    fi

    work=$(mktemp -d "${TMPDIR:-/tmp}/prettygit.XXXXXXXX")
    base=${PRETTYGIT_RELEASE_DOWNLOAD_BASE:-https://github.com/jonathanobino/prettygit/releases/latest/download}
    curl -fsSL "$base/SHA256SUMS" -o "$work/SHA256SUMS"

    entry=$(awk -v suffix="-$platform.tar.gz" '
        {
            name = $2
            sub(/^\*/, "", name)
            if (substr(name, length(name) - length(suffix) + 1) == suffix && name ~ /^prettygit-/) {
                print $1 " " name
                found = 1
                exit
            }
        }
        END { if (!found) exit 1 }
    ' "$work/SHA256SUMS") || {
        echo "install.sh: no checksum entry for $platform in SHA256SUMS" >&2
        exit 1
    }
    expected=${entry%% *}
    asset=${entry#* }
    case "$asset" in
        prettygit-*-"$platform".tar.gz) ;;
        *) echo "install.sh: invalid asset name in SHA256SUMS: $asset" >&2; exit 1 ;;
    esac
    case "$asset" in
        */*) echo "install.sh: invalid asset name in SHA256SUMS: $asset" >&2; exit 1 ;;
    esac

    curl -fsSL "$base/$asset" -o "$work/$asset"
    if [ "$checksum_tool" = sha256sum ]; then
        actual=$(sha256sum "$work/$asset" | awk '{print $1}')
    else
        actual=$(shasum -a 256 "$work/$asset" | awk '{print $1}')
    fi
    if [ "$actual" != "$expected" ]; then
        echo "install.sh: checksum mismatch for $asset" >&2
        exit 1
    fi

    tar -xzf "$work/$asset" -C "$work"
    if [ ! -x "$work/prettygit" ]; then
        echo "install.sh: release archive does not contain an executable prettygit" >&2
        exit 1
    fi
    install_from_file "$work/prettygit"
}

# With curl | sh there is no script directory. Never build the caller's
# working tree, even if it happens to contain a Makefile.
case "${0##*/}" in
    sh|bash|dash)
        if platform=$(release_platform); then
            install_release_binary "$platform"
        else
            printf 'install.sh: no prebuilt release for this platform; building from source\n' >&2
            require_source_tools
            work=$(mktemp -d "${TMPDIR:-/tmp}/prettygit.XXXXXXXX")
            GIT_TERMINAL_PROMPT=0 git clone --quiet --depth 1 --branch main \
                https://github.com/jonathanobino/prettygit.git "$work/src" </dev/null
            sh "$work/src/install.sh" "$@" </dev/null
        fi
        exit 0
        ;;
esac

require_source_tools
src=$(CDPATH= cd -P "$(dirname "$0")" && pwd)
# Build the release target directly so an existing debug build stays intact.
make -s -B -C "$src" BUILD_DIR=build-release RELEASE=1 build-release/prettygit
install_from_file "$src/build-release/prettygit"
