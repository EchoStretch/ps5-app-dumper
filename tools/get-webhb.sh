#!/bin/sh
# Installs the pinned webhb release into ext/webhb. Copy this file into the
# project (tools/new-app.sh does) next to a webhb.lock. A lock may also name a
# checksum-pinned public source snapshot as a fallback for an unavailable
# release. To work on webhb and a project side by side, use make WEBHB_DIR=../webhb.
#
#   usage: tools/get-webhb.sh [lock file] [target dir] (WEBHB_TARBALL=<file> uses a local release archive)
set -eu
LOCK="${1:-webhb.lock}"; DEST="${2:-ext/webhb}"
SCRIPT_DIR="$(CDPATH= cd "$(dirname "$0")" && pwd)"
val() { sed -n "s/^$1=//p" "$LOCK" | head -1 | tr -d '\r'; }
VERSION="$(val version)"; URL="$(val url)"; SHA="$(val sha256)"
FALLBACK_VERSION="$(val fallback_version)"
FALLBACK_URL="$(val fallback_url)"
FALLBACK_SHA="$(val fallback_sha256)"
[ -n "$VERSION" ] && [ -n "$SHA" ] || { echo "get-webhb: $LOCK needs version= and sha256=" >&2; exit 1; }
if [ -n "$FALLBACK_VERSION$FALLBACK_URL$FALLBACK_SHA" ] &&
   { [ -z "$FALLBACK_VERSION" ] || [ -z "$FALLBACK_URL" ] || [ -z "$FALLBACK_SHA" ]; }; then
    echo "get-webhb: fallback_version=, fallback_url= and fallback_sha256= must be set together" >&2
    exit 1
fi

if [ -f "$DEST/VERSION" ]; then
    INSTALLED="$(tr -d '\r\n' < "$DEST/VERSION")"
    if [ "$INSTALLED" = "$VERSION" ] ||
       { [ -n "$FALLBACK_VERSION" ] && [ "$INSTALLED" = "$FALLBACK_VERSION" ]; }; then
        echo "get-webhb: webhb $INSTALLED is in $DEST already"; exit 0
    fi
fi

TMP="$(mktemp -d)"; trap 'rm -rf "$TMP"' EXIT
USED_FALLBACK=0
if [ -n "${WEBHB_TARBALL:-}" ]; then
    cp "$WEBHB_TARBALL" "$TMP/webhb.tar.gz"
else
    if ! curl -fsSL -o "$TMP/webhb.tar.gz" "$URL"; then
        DOWNLOADED=0
        # A private release can still be fetched by an authenticated gh CLI.
        REPO="$(echo "$URL" | sed -nE 's#https://github.com/([^/]+/[^/]+)/releases/download/(v[^/]+)/.*#\1#p')"
        TAG="$(echo "$URL" | sed -nE 's#https://github.com/[^/]+/[^/]+/releases/download/(v[^/]+)/.*#\1#p')"
        if [ -n "$REPO" ] && command -v gh >/dev/null 2>&1; then
            echo "get-webhb: direct download failed - asking gh for $REPO $TAG"
            if gh release download "$TAG" -R "$REPO" -p "$(basename "$URL")" -O "$TMP/webhb.tar.gz"; then
                DOWNLOADED=1
            fi
        fi
        if [ "$DOWNLOADED" -eq 0 ]; then
            [ -n "$FALLBACK_URL" ] || { echo "get-webhb: download failed and $LOCK has no pinned source fallback" >&2; exit 1; }
            echo "get-webhb: release unavailable; fetching pinned source snapshot $FALLBACK_VERSION"
            curl -fsSL -o "$TMP/webhb.tar.gz" "$FALLBACK_URL" || { echo "get-webhb: source fallback download failed" >&2; exit 1; }
            VERSION="$FALLBACK_VERSION"
            SHA="$FALLBACK_SHA"
            USED_FALLBACK=1
        fi
    fi
fi

if command -v sha256sum >/dev/null 2>&1; then GOT="$(sha256sum "$TMP/webhb.tar.gz" | cut -d' ' -f1)"
else GOT="$(shasum -a 256 "$TMP/webhb.tar.gz" | cut -d' ' -f1)"; fi
[ "$GOT" = "$SHA" ] || { echo "get-webhb: checksum mismatch - expected $SHA, got $GOT" >&2; exit 1; }

mkdir -p "$TMP/x" && tar -xzf "$TMP/webhb.tar.gz" -C "$TMP/x"
ROOT="$(find "$TMP/x" -mindepth 1 -maxdepth 1 -type d | head -1)"
[ -n "$ROOT" ] && [ -f "$ROOT/webhb/webhb.mk" ] || { echo "get-webhb: this archive is not a webhb release/source snapshot" >&2; exit 1; }
if [ "$USED_FALLBACK" -eq 1 ]; then
    [ -f "$ROOT/tools/inline.sh" ] && [ -f "$ROOT/tools/bin2c.sh" ] || { echo "get-webhb: source snapshot is missing required build tools" >&2; exit 1; }
    mkdir -p "$TMP/install/tools"
    cp -R "$ROOT/webhb" "$TMP/install/webhb"
    cp "$ROOT/tools/inline.sh" "$ROOT/tools/bin2c.sh" "$TMP/install/tools/"
    chmod +x "$TMP/install/tools/inline.sh" "$TMP/install/tools/bin2c.sh"
    ROOT="$TMP/install"
fi

# Source archives may preserve Windows CRLF; make/exec on POSIX hosts needs LF.
find "$ROOT" -type f \( -name '*.c' -o -name '*.h' -o -name '*.mk' -o -name '*.sh' \
    -o -name '*.html' -o -name '*.css' -o -name '*.js' \) -exec sh -c '
    for f do
        tr -d "\r" < "$f" > "$f.lf"
        mv "$f.lf" "$f"
    done
' sh {} +
if [ "$USED_FALLBACK" -eq 1 ]; then
    PATCH_FILE="$SCRIPT_DIR/webhb-compat-5c688a2.patch"
    [ -r "$PATCH_FILE" ] || { echo "get-webhb: compatibility patch is missing: $PATCH_FILE" >&2; exit 1; }
    command -v patch >/dev/null 2>&1 || { echo "get-webhb: the patch utility is required for the pinned compatibility snapshot" >&2; exit 1; }
    patch -d "$ROOT" -p1 < "$PATCH_FILE"
fi
find "$ROOT" -type f -name '*.sh' -exec chmod +x {} +
printf '%s\n' "$VERSION" > "$ROOT/VERSION"
rm -rf "$DEST"; mkdir -p "$(dirname "$DEST")"; mv "$ROOT" "$DEST"
echo "get-webhb: webhb $VERSION installed in $DEST"
