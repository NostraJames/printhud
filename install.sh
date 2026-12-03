#!/usr/bin/env bash
# Installs Print HUD for the current user: https://github.com/NostraJames/printhud
#
#   curl -fsSL https://raw.githubusercontent.com/NostraJames/printhud/main/install.sh | bash
#
# Read it before you run it:
#
#   curl -fsSL https://raw.githubusercontent.com/NostraJames/printhud/main/install.sh | less
#
# What it does, and nothing more:
#   1. Installs the build tools and Qt packages that are missing, with
#      `sudo pacman -S --needed` (it shows the list and pacman asks first).
#   2. Downloads the latest tagged release of Print HUD's source from GitHub into
#      ~/.cache/printhud/src, builds it, and installs it into ~/.local
#      (the program, its launcher entry and icon). No root for this part.
#
# Options:
#   --uninstall   Remove what the install put in place (keeps your settings).
#   --purge       With --uninstall, also remove ~/.config/printhud.
#   --yes         Answer yes to every question (for unattended installs).
#
# Environment:
#   PRINTHUD_VERSION  A tag or branch to install instead of the latest release.
#   PRINTHUD_SOURCE   A local checkout to build instead of downloading one.
#
# Everything is inside main(), which runs on the last line: if the download
# is cut short, nothing runs at all.

set -euo pipefail

main() {
    local app=printhud
    local repo="https://github.com/NostraJames/printhud"
    local prefix="$HOME/.local"
    local cache="${XDG_CACHE_HOME:-$HOME/.cache}/$app"
    local src="$cache/src"
    local deps=(base-devel cmake git qt6-base qt6-declarative qt6-quick3d qt6-shadertools
                qt6-svg qt6-wayland curl libarchive)

    local uninstall=0 purge=0
    ASSUME_YES=0
    for arg in "$@"; do
        case "$arg" in
            --uninstall) uninstall=1 ;;
            --purge) purge=1 ;;
            --yes|-y) ASSUME_YES=1 ;;
            -h|--help) sed -n '2,30p' "${BASH_SOURCE[0]:-/dev/null}" 2>/dev/null | sed 's/^# \{0,1\}//'
                       [[ -n "${BASH_SOURCE[0]:-}" ]] || say "See the top of install.sh in $repo"
                       return 0 ;;
            *) die "Unknown option: $arg (try --help)" ;;
        esac
    done

    [[ $EUID -ne 0 ]] || die "Run this as your own user, not root. It asks for sudo only to install packages."

    if (( uninstall )); then
        remove_install "$app" "$src" "$prefix"
        if (( purge )); then
            rm -rf -- "${XDG_CONFIG_HOME:-$HOME/.config}/$app" "$cache"
            say "Removed your Print HUD settings and cache."
        fi
        return 0
    fi

    command -v pacman >/dev/null \
        || die "This installer is for Arch-based systems like Omarchy. See $repo#build-it-yourself to build by hand."

    step "Checking what Print HUD builds with"
    local missing
    missing=$(pacman -T "${deps[@]}" || true)
    if [[ -n "$missing" ]]; then
        # shellcheck disable=SC2086  # one package name per word
        say "These packages are missing:" $missing
        confirm "Install them with sudo pacman?" yes || die "Print HUD can't build without them."
        # shellcheck disable=SC2024,SC2046,SC2086  # names split on purpose; stdin is the terminal
        sudo pacman -S --needed $( (( ASSUME_YES )) && echo --noconfirm ) $missing <"$(input)"
    else
        say "Everything is already installed."
    fi

    step "Getting the source"
    if [[ -n "${PRINTHUD_SOURCE:-}" ]]; then
        src="$(cd "$PRINTHUD_SOURCE" && pwd)"
        say "Building your checkout in $src"
    else
        local ref="${PRINTHUD_VERSION:-}"
        if [[ -z "$ref" ]]; then
            ref=$(git ls-remote --tags --refs --sort=-v:refname "$repo" 'v*' 2>/dev/null \
                  | head -n1 | sed 's|.*refs/tags/||')
            [[ -n "$ref" ]] || ref=main
        fi
        say "Version: $ref"
        rm -rf -- "$src"
        mkdir -p "$cache"
        # A shallow clone of a release tag warns that the tag "is not a commit";
        # it's harmless, so only that line is hidden.
        git -c advice.detachedHead=false clone --quiet --depth 1 --branch "$ref" "$repo.git" "$src" \
            2> >(grep -v 'is not a commit!' >&2)
    fi

    step "Building (a minute or two)"
    cmake -S "$src" -B "$src/build" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix" >/dev/null
    cmake --build "$src/build" --target "$app" -j"$(nproc)"

    step "Installing into $prefix"
    cmake --install "$src/build" >/dev/null
    if command -v update-desktop-database >/dev/null; then
        update-desktop-database -q "$prefix/share/applications" || true
    fi
    gtk-update-icon-cache -q -t "$prefix/share/icons/hicolor" 2>/dev/null || true
    say "Installed $prefix/bin/$app"
    case ":$PATH:" in
        *":$prefix/bin:"*) ;;
        *) say "Note: $prefix/bin isn't on your PATH. The app launcher finds Print HUD anyway." ;;
    esac

    step "Done"
    say "Open Print HUD from the app launcher, or run: printhud"
    say "Press S in Print HUD to connect your printer, or run 'printhud --demo' to see it without one."
    say "To uninstall: curl -fsSL https://raw.githubusercontent.com/NostraJames/printhud/main/install.sh | bash -s -- --uninstall"
}



# Removes only the files this app's install recorded, and only under ~/.local.
remove_install() {
    local app=$1 src=$2 prefix=$3 manifest="$2/build/install_manifest.txt" file
    if [[ -f "$manifest" ]]; then
        while IFS= read -r file; do
            [[ "$file" == "$prefix"/* ]] && rm -f -- "$file"
        done < "$manifest"
    else
        rm -f -- "$prefix/bin/$app" "$prefix/share/applications/$app.desktop" \
                 "$prefix/share/icons/hicolor/scalable/apps/$app.svg"
        rm -rf -- "$prefix/share/licenses/$app"
    fi
    rm -rf -- "$src"
    say "Removed $app from $prefix."
}

step() { printf '\n\033[1m==> %s\033[0m\n' "$*"; }
say() { printf '    %s\n' "$*"; }
die() { printf '\n\033[31merror:\033[0m %s\n' "$*" >&2; exit 1; }

# The terminal, when there is one; stdin is this script when piped to bash.
has_tty() { { : </dev/tty; } 2>/dev/null; }
input() { if has_tty; then echo /dev/tty; else echo /dev/null; fi; }

# Asks on the terminal, not stdin, which is this script when piped to bash.
confirm() {
    local question=$1 default=$2 answer
    (( ASSUME_YES )) && return 0
    if ! has_tty; then
        [[ "$default" == yes ]]
        return
    fi
    if [[ "$default" == yes ]]; then
        read -r -p "    $question [Y/n] " answer </dev/tty || true
        [[ -z "$answer" || "$answer" =~ ^[Yy] ]]
    else
        read -r -p "    $question [y/N] " answer </dev/tty || true
        [[ "$answer" =~ ^[Yy] ]]
    fi
}

main "$@"
