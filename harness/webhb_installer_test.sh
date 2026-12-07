#!/bin/sh
# Verifies the pinned public-source fallback when the release URL is unavailable.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

mkdir -p "$TMP/archive/source/webhb" "$TMP/archive/source/tools" "$TMP/archive/source/unrelated" "$TMP/stubs"
cat > "$TMP/archive/source/webhb/routes.c" <<'ROUTES'
static void on_listening(int port)
{
    /* Said, not done: installing goes through the app-install service, and
       that only ever happens because the user asked for it. */
    if (tile_exists() && !tile_is_current(port))
        write_log(g_log_path, "Tile: the home-screen shortcut is out of date - "
                              "update it under Menu > Settings");
}
ROUTES
printf 'all:;\n' > "$TMP/archive/source/webhb/webhb.mk"
printf '#!/bin/sh\r\nset -eu\r\n' > "$TMP/archive/source/tools/inline.sh"
printf '#!/bin/sh\r\nset -eu\r\n' > "$TMP/archive/source/tools/bin2c.sh"
printf 'unrelated\n' > "$TMP/archive/source/unrelated/should-not-install.txt"
chmod +x "$TMP/archive/source/tools/inline.sh" "$TMP/archive/source/tools/bin2c.sh"
tar -czf "$TMP/fallback.tar.gz" -C "$TMP/archive" source
SHA="$(sha256sum "$TMP/fallback.tar.gz" | cut -d' ' -f1)"

cat > "$TMP/webhb.lock" <<EOF
version=0.4.1
url=https://github.com/slopmaster33/webhb/releases/download/v0.4.1/webhb-0.4.1.tar.gz
sha256=0000000000000000000000000000000000000000000000000000000000000000
fallback_version=compat-fixture
fallback_url=https://github.com/EchoStretch/ps5-app-dumper/archive/5c688a21fa4e439eba3dbe727bb411fd31e542f1.tar.gz
fallback_sha256=$SHA
EOF

cat > "$TMP/stubs/curl" <<'EOF'
#!/bin/sh
set -eu
out=""
url=""
while [ "$#" -gt 0 ]; do
    case "$1" in
        -o) out="$2"; shift 2 ;;
        *) url="$1"; shift ;;
    esac
done
case "$url" in
    https://github.com/slopmaster33/webhb/releases/download/v0.4.1/*) exit 22 ;;
    https://github.com/EchoStretch/ps5-app-dumper/archive/5c688a21fa4e439eba3dbe727bb411fd31e542f1.tar.gz)
        cp "$WEBHB_TEST_ARCHIVE" "$out" ;;
    *) echo "unexpected URL: $url" >&2; exit 64 ;;
esac
EOF
cat > "$TMP/stubs/gh" <<'EOF'
#!/bin/sh
exit 1
EOF
chmod +x "$TMP/stubs/curl" "$TMP/stubs/gh"

PATH="$TMP/stubs:$PATH" WEBHB_TEST_ARCHIVE="$TMP/fallback.tar.gz" \
    sh "$ROOT/tools/get-webhb.sh" "$TMP/webhb.lock" "$TMP/ext/webhb"
[ "$(cat "$TMP/ext/webhb/VERSION")" = "compat-fixture" ]
[ -f "$TMP/ext/webhb/webhb/webhb.mk" ]
[ -f "$TMP/ext/webhb/tools/inline.sh" ]
grep -q 'whb_config_int("home_tile", 1)' "$TMP/ext/webhb/webhb/routes.c"
[ ! -e "$TMP/ext/webhb/unrelated" ]
"$TMP/ext/webhb/tools/inline.sh"
sed 's/^fallback_sha256=.*/fallback_sha256=0000000000000000000000000000000000000000000000000000000000000000/' \
    "$TMP/webhb.lock" > "$TMP/bad.lock"
if PATH="$TMP/stubs:$PATH" WEBHB_TEST_ARCHIVE="$TMP/fallback.tar.gz" \
    sh "$ROOT/tools/get-webhb.sh" "$TMP/bad.lock" "$TMP/ext/bad" > "$TMP/bad.log" 2>&1; then
    echo "installer accepted a mismatched fallback checksum" >&2
    exit 1
fi
[ ! -e "$TMP/ext/bad/VERSION" ]
echo "webhb installer fallback test passed"
