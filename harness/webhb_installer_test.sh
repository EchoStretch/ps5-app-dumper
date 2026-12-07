#!/bin/sh
# Verifies the pinned public-source fallback when the release URL is unavailable.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

mkdir -p "$TMP/archive/source/webhb/web" "$TMP/archive/source/tools" "$TMP/archive/source/unrelated" "$TMP/stubs"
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
printf 'function whbBoot(){\n}\n' > "$TMP/archive/source/webhb/web/whb.js"
printf 'WHB_OUT=build\nWHB_PAGE=web/index.html\nWHB_ROOT=.\nWHB_ID=fixture\n$(WHB_OUT)/web_assets.c: $(WHB_PAGE) $(wildcard $(WHB)/web/*) $(WHB_ROOT)/tools/inline.sh $(WHB_ROOT)/tools/bin2c.sh\n\t@mkdir -p $(WHB_OUT)\n\t$(WHB_ROOT)/tools/inline.sh $(WHB_PAGE) $(WHB)/web | sed "s/@BUILD@/$(WHB_ID)/g" > $(WHB_OUT)/index.html\n\t$(WHB_ROOT)/tools/bin2c.sh $(WHB_OUT)/index.html web_index_html > $@\n' > "$TMP/archive/source/webhb/webhb.mk"
printf '#!/bin/sh\r\nset -eu\r\n' > "$TMP/archive/source/tools/inline.sh"
printf '#!/bin/sh\r\nset -eu\r\n' > "$TMP/archive/source/tools/bin2c.sh"
printf 'unrelated\n' > "$TMP/archive/source/unrelated/should-not-install.txt"
chmod +x "$TMP/archive/source/tools/inline.sh" "$TMP/archive/source/tools/bin2c.sh"
tar -czf "$TMP/fallback.tar.gz" -C "$TMP/archive" source
SHA="$(sha256sum "$TMP/fallback.tar.gz" | cut -d' ' -f1)"

PRODUCTION_FALLBACK_VERSION="$(sed -n 's/^fallback_version=//p' "$ROOT/webhb.lock" | head -1)"
cat > "$TMP/webhb.lock" <<EOF
version=0.4.1
url=https://github.com/slopmaster33/webhb/releases/download/v0.4.1/webhb-0.4.1.tar.gz
sha256=0000000000000000000000000000000000000000000000000000000000000000
fallback_version=$PRODUCTION_FALLBACK_VERSION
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

mkdir -p "$TMP/ext/webhb" "$TMP/tools"
cp "$ROOT/tools/webhb-dir.mk" "$ROOT/tools/get-webhb.sh" \
   "$ROOT/tools/webhb-compat-5c688a2.patch" "$TMP/tools/"
printf '%s\n' 'compat-5c688a2-home-tile' > "$TMP/ext/webhb/VERSION"
cp "$ROOT/Makefile" "$TMP/Makefile"
PATH="$TMP/stubs:$PATH" WEBHB_TEST_ARCHIVE="$TMP/fallback.tar.gz" \
    make -C "$TMP" -n PS5_PAYLOAD_SDK= > "$TMP/no-sdk.log" 2>&1
grep -q 'PS5_PAYLOAD_SDK is undefined' "$TMP/no-sdk.log"
[ "$(cat "$TMP/ext/webhb/VERSION")" = 'compat-5c688a2-home-tile' ]
printf 'include tools/webhb-dir.mk\ncheck:; @test -s $(WEBHB_DIR)/webhb/web/picker.html\n' > "$TMP/Makefile"
PATH="$TMP/stubs:$PATH" WEBHB_TEST_ARCHIVE="$TMP/fallback.tar.gz" \
    make -C "$TMP" check
[ "$(cat "$TMP/ext/webhb/VERSION")" = "$PRODUCTION_FALLBACK_VERSION" ]
[ -f "$TMP/ext/webhb/webhb/webhb.mk" ]
grep -q 'index.raw.html' "$TMP/ext/webhb/webhb/webhb.mk"
if grep -q '| sed ' "$TMP/ext/webhb/webhb/webhb.mk"; then
    echo "inline generation still hides failure in a pipeline" >&2
    exit 1
fi
[ -f "$TMP/ext/webhb/tools/inline.sh" ]
grep -q 'whb_config_int("home_tile", 1)' "$TMP/ext/webhb/webhb/routes.c"
[ -s "$TMP/ext/webhb/webhb/web/qr-card.html" ]
grep -q 'does not implement the optional QR card' "$TMP/ext/webhb/webhb/web/qr-card.html"
[ -s "$TMP/ext/webhb/webhb/web/picker.html" ]
grep -q 'id="whb-picker"' "$TMP/ext/webhb/webhb/web/picker.html"
grep -q 'function whbPickFolder' "$TMP/ext/webhb/webhb/web/whb.js"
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
