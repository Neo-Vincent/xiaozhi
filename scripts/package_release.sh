#!/usr/bin/env bash
# package_release.sh - assemble a self-contained, redistributable release zip.
#
# The archive contains the prebuilt R1/ReSpeaker/host binaries, the APK, wake
# models, prompts, deployment scripts and the READMEs. It intentionally does
# NOT contain any config.json with credentials, build trees, .git, keystores or
# the internal review notes.
#
# Usage:
#   scripts/package_release.sh [options]
#
# Options:
#   --version <ver>       release version (default: git describe --tags --always)
#   -o, --output <dir>    output directory (default: <repo>/dist)
#   --name <name>         archive/top-level directory name
#                         (default: xiaozhi-cli-<version>)
#   --no-sanitize         keep internal LAN IPs / usernames / home paths
#   --replace OLD=>NEW    extra sanitization rule (repeatable)
#   --no-sanitize-apk     do not patch + re-sign the APK
#   --no-strip            keep debug symbols in the binaries
#   --no-host             omit the x86-64 Linux host binary
#   --with-tools          also include the aec_calib / wake_test APKs
#   --no-docs             omit docs/
#   --keep-staging        keep the temporary staging tree
#   -h, --help            show this help
#
# Sanitization:
#   By default the script rewrites home directories, user@IP targets and
#   "--user <name>" examples. Add project-specific rules with --replace or the
#   SANITIZE_RULES environment variable (one OLD=>NEW rule per line), e.g.:
#     SANITIZE_RULES='10.0.0.=>192.168.1.' scripts/package_release.sh
#
# Examples:
#   scripts/package_release.sh --version 1.2.0
#   VERSION=1.2.0 scripts/package_release.sh -o /tmp/releases
#   scripts/package_release.sh --no-sanitize   # internal distribution
#
# Exit status is non-zero if a required artifact is missing, if a config file
# with a non-empty token/WiFi password is found, or if APK re-signing fails when
# explicitly requested.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

die()  { echo "ERROR: $*" >&2; exit 1; }
warn() { echo "WARN: $*" >&2; }
info() { echo "==> $*"; }

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
VERSION=""
OUT_DIR="$ROOT/dist"
NAME=""
DO_SANITIZE=1
DO_SANITIZE_APK=auto
DO_STRIP=1
WITH_HOST=1
WITH_TOOLS=0
WITH_DOCS=1
KEEP_STAGING=0
CUSTOM_RULES=()

# Optional extra rules from the environment, one OLD=>NEW per line.
if [[ -n "${SANITIZE_RULES:-}" ]]; then
    while IFS= read -r _line; do
        [[ -n "$_line" ]] && CUSTOM_RULES+=("$_line")
    done <<< "$SANITIZE_RULES"
    unset _line
fi

usage() { awk 'NR==1{next} /^set -euo/{exit} {sub(/^# ?/,""); print}' "$0"; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --version)       VERSION="${2:?--version needs a value}"; shift 2 ;;
        -o|--output)     OUT_DIR="${2:?--output needs a value}"; shift 2 ;;
        --name)          NAME="${2:?--name needs a value}"; shift 2 ;;
        --replace)       CUSTOM_RULES+=("${2:?--replace needs OLD=>NEW}"); shift 2 ;;
        --no-sanitize)   DO_SANITIZE=0; DO_SANITIZE_APK=0; shift ;;
        --no-sanitize-apk) DO_SANITIZE_APK=0; shift ;;
        --sanitize-apk)  DO_SANITIZE_APK=1; shift ;;
        --no-strip)      DO_STRIP=0; shift ;;
        --no-host)       WITH_HOST=0; shift ;;
        --with-tools)    WITH_TOOLS=1; shift ;;
        --no-docs)       WITH_DOCS=0; shift ;;
        --keep-staging)  KEEP_STAGING=1; shift ;;
        -h|--help)       usage; exit 0 ;;
        *)               die "unknown option: $1 (try --help)" ;;
    esac
done

# ---------------------------------------------------------------------------
# Version / name
# ---------------------------------------------------------------------------
GIT_COMMIT="unknown"
GIT_DIRTY="unknown"
if git -C "$ROOT" rev-parse --git-dir >/dev/null 2>&1; then
    GIT_COMMIT="$(git -C "$ROOT" rev-parse --short=12 HEAD 2>/dev/null || echo unknown)"
    if [[ -n "$(git -C "$ROOT" status --porcelain 2>/dev/null)" ]]; then
        GIT_DIRTY="yes"
    else
        GIT_DIRTY="no"
    fi
fi
if [[ -z "$VERSION" ]]; then
    if git -C "$ROOT" rev-parse --git-dir >/dev/null 2>&1; then
        VERSION="$(git -C "$ROOT" describe --tags --always --dirty 2>/dev/null || date +%Y%m%d)"
    else
        VERSION="$(date +%Y%m%d)"
    fi
fi
VERSION="${VERSION//\//_}"
NAME="${NAME:-xiaozhi-cli-$VERSION}"
[[ "$NAME" != */* ]] || die "--name must not contain '/'"

# Reproducible timestamps (and manifest timestamp). Override with the standard
# SOURCE_DATE_EPOCH variable.
if [[ -n "${SOURCE_DATE_EPOCH:-}" ]]; then
    EPOCH="$SOURCE_DATE_EPOCH"
elif git -C "$ROOT" rev-parse --git-dir >/dev/null 2>&1; then
    EPOCH="$(git -C "$ROOT" show -s --format=%ct HEAD 2>/dev/null || date +%s)"
else
    EPOCH="$(date +%s)"
fi
BUILT_AT="$(date -u -d "@$EPOCH" +%Y-%m-%dT%H:%M:%SZ 2>/dev/null || date -u +%Y-%m-%dT%H:%M:%SZ)"

# ---------------------------------------------------------------------------
# Required tools
# ---------------------------------------------------------------------------
for t in zip unzip sha256sum; do
    command -v "$t" >/dev/null 2>&1 || die "required tool not found: $t"
done

find_tool() {
    local name="$1"; shift
    local cand
    for cand in "$@"; do
        [[ -n "$cand" && -x "$cand" ]] && { printf '%s\n' "$cand"; return 0; }
    done
    command -v "$name" 2>/dev/null || true
}

# llvm-strip handles both Android and Debian ARM ELF binaries.
LLVM_STRIP=""
for ndk in "${ANDROID_NDK:-}" "${ANDROID_NDK_HOME:-}" "$HOME"/android-ndk-*; do
    [[ -n "$ndk" ]] || continue
    cand="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip"
    [[ -x "$cand" ]] && { LLVM_STRIP="$cand"; break; }
done
HOST_STRIP="$(command -v strip 2>/dev/null || true)"

APKSIGNER="$(find_tool apksigner \
    "${ANDROID_BUILD_TOOLS:-}/apksigner" \
    "$HOME"/android-*/apksigner)"
ZIPALIGN="$(find_tool zipalign \
    "${ANDROID_BUILD_TOOLS:-}/zipalign" \
    "$HOME"/android-*/zipalign)"
KEYSTORE="$ROOT/android/debug.keystore"

if [[ "$DO_STRIP" == 1 && -z "$LLVM_STRIP" ]]; then
    warn "llvm-strip not found (set ANDROID_NDK); ARM binaries will keep debug info"
fi

# ---------------------------------------------------------------------------
# Staging
# ---------------------------------------------------------------------------
STAGE="$(mktemp -d "${TMPDIR:-/tmp}/xiaozhi-release.XXXXXX")"
DEST="$STAGE/$NAME"
mkdir -p "$DEST"

cleanup() {
    if [[ "$KEEP_STAGING" == 1 ]]; then
        echo "staging tree kept at: $STAGE"
    else
        rm -rf "$STAGE"
    fi
}
trap cleanup EXIT

need_file() { [[ -f "$1" ]] || die "missing required file: $1 (build it first)"; }
need_exec() { [[ -x "$1" ]] || die "missing executable: $1 (build it first)"; }
need_dir()  { [[ -d "$1" ]] || die "missing required directory: $1"; }

copy_file() {
    local src="$1" dst="$2"
    [[ -f "$src" ]] || die "missing file: $src"
    mkdir -p "$DEST/$(dirname "$dst")"
    cp -p "$src" "$DEST/$dst"
}

copy_optional() {
    local src="$1" dst="$2"
    if [[ -f "$src" ]]; then
        copy_file "$src" "$dst"
    else
        warn "optional file missing, skipped: $src"
    fi
}

copy_tree() {
    local src="$1" dst="$2"
    [[ -d "$src" ]] || die "missing directory: $src"
    mkdir -p "$DEST/$(dirname "$dst")"
    cp -a "$src" "$DEST/$dst"
}

# ---------------------------------------------------------------------------
# Sanitization helpers
# ---------------------------------------------------------------------------
sanitize_binary_paths() {
    # Equal-length replacement: safe to apply in-place to ELF strings. Mostly
    # hits OpenSSL's compiled-in default directory.
    [[ "$DO_SANITIZE" == 1 ]] || return 0
    local f="$1"
    command -v perl >/dev/null 2>&1 || return 0
    perl -0pi -e 's{(/home/[A-Za-z0-9._-]+)}{ my $s = $1; "/tmp/" . ("x" x (length($s) - 5)) }ge' \
        "$f" 2>/dev/null || true
}

strip_binary() {
    local f="$1" tool="$2"
    if [[ "$DO_STRIP" == 1 && -n "$tool" && -x "$tool" ]]; then
        "$tool" --strip-unneeded "$f" 2>/dev/null || warn "strip failed: $f"
    fi
    sanitize_binary_paths "$f"
}

copy_binary() {
    local src="$1" dst="$2" tool="$3"
    need_exec "$src"
    copy_file "$src" "$dst"
    chmod 755 "$DEST/$dst"
    strip_binary "$DEST/$dst" "$tool"
}

sanitize_text_tree() {
    local f rule old new
    local -a rules=(
        # Any /home/<user> path -> /home/user.
        -e 's#/home/[^/[:space:]]\+#/home/user#g'
        # user@192.168.x.y -> user@192.168.x.y (hide the login name).
        -e 's#\b[A-Za-z0-9._-]\+@\([0-9]\{1,3\}\(\.[0-9]\{1,3\}\)\{3\}\)#user@\1#g'
        # --user <name> examples.
        -e 's#--user [A-Za-z0-9._-]\+#--user user#g'
        # 用户 `name` prose.
        -e 's#用户 `[^`]\+`#用户 `user`#g'
        # Local-only convenience claim.
        -e 's#SSH 免密#可通过 SSH 部署#g'
        # Harness-specific scratch directory.
        -e 's#/tmp/opencode#/tmp/r1libs#g'
    )
    for rule in "${CUSTOM_RULES[@]}"; do
        [[ "$rule" == *"=>"* ]] || die "bad sanitization rule (expected OLD=>NEW): $rule"
        old="${rule%%=>*}"
        new="${rule#*=>}"
        rules+=(-e "s#${old}#${new}#g")
    done
    while IFS= read -r -d '' f; do
        # Skip binary/non-text files (grep -I treats NUL-containing files as binary).
        grep -Iq . "$f" 2>/dev/null || continue
        sed -i "${rules[@]}" "$f"
    done < <(find "$DEST" -type f -print0)
}

sanitize_apk() {
    local src="$1" dst="$2"
    local tmp cfg
    mkdir -p "$(dirname "$dst")"
    tmp="$(mktemp -d "${TMPDIR:-/tmp}/xiaozhi-apk.XXXXXX")"
    cfg="$tmp/assets/config.json"
    mkdir -p "$tmp/assets"

    if ! unzip -p "$src" assets/config.json > "$cfg" 2>/dev/null; then
        warn "APK has no assets/config.json; copying unchanged"
        cp -p "$src" "$dst"
        rm -rf "$tmp"
        return 0
    fi

    if grep -Eq '"(token|wifi_password|password)"[[:space:]]*:[[:space:]]*"[^"]+"' "$cfg"; then
        rm -rf "$tmp"
        die "APK config contains a non-empty token/password; refusing to package it"
    fi
    sed -i 's#192\.168\.9\.#192.168.1.#g' "$cfg"

    local -a libs=()
    local e
    while IFS= read -r e; do
        [[ -n "$e" ]] || continue
        libs+=("$e")
        mkdir -p "$tmp/$(dirname "$e")"
        unzip -p "$src" "$e" > "$tmp/$e"
        strip_binary "$tmp/$e" "$LLVM_STRIP"
    done < <(unzip -Z1 "$src" | grep -E '^lib/[^/]+/.*\.so$' || true)

    cp -p "$src" "$tmp/patched.apk"
    if ((${#libs[@]})); then
        ( cd "$tmp" && zip -q -X "$tmp/patched.apk" assets/config.json "${libs[@]}" )
    else
        ( cd "$tmp" && zip -q -X "$tmp/patched.apk" assets/config.json )
    fi
    # Drop the old signature files; apksigner recreates them.
    zip -q -d "$tmp/patched.apk" 'META-INF/*.SF' 'META-INF/*.RSA' 'META-INF/*.MF' 2>/dev/null || true

    "$ZIPALIGN" -f -p 4 "$tmp/patched.apk" "$tmp/aligned.apk"
    rm -f "$dst"
    "$APKSIGNER" sign \
        --ks "$KEYSTORE" \
        --ks-pass pass:android \
        --key-pass pass:android \
        --ks-key-alias androiddebugkey \
        --min-sdk-version 22 \
        --out "$dst" "$tmp/aligned.apk"
    "$APKSIGNER" verify "$dst" >/dev/null 2>&1 || { rm -rf "$tmp"; die "APK signature verification failed"; }
    # apksigner may emit a v4 .idsig file; not needed for Android 5.1.
    rm -f "${dst}.idsig"
    rm -rf "$tmp"
}

# ---------------------------------------------------------------------------
# Collect artifacts
# ---------------------------------------------------------------------------
info "version: $VERSION (commit $GIT_COMMIT, dirty=$GIT_DIRTY)"

# Primary binaries.
need_exec "build-android/xiaozhi_cli"
need_exec "build-respeaker/xiaozhi_cli"
copy_binary "build-android/xiaozhi_cli" "build-android/xiaozhi_cli" "$LLVM_STRIP"
copy_binary "build-respeaker/xiaozhi_cli" "build-respeaker/xiaozhi_cli" "$LLVM_STRIP"

if [[ "$WITH_HOST" == 1 ]]; then
    if [[ -x "build/xiaozhi_cli" ]]; then
        copy_binary "build/xiaozhi_cli" "build/xiaozhi_cli" "$HOST_STRIP"
    else
        warn "host binary build/xiaozhi_cli missing; skipped"
    fi
fi

# R1 on-device helpers (built by scripts/build_android.sh).
for f in build-android/led_driver build-android/uni4mic_helper build-android/xz_i2creg; do
    if [[ -f "$f" ]]; then
        copy_binary "$f" "$f" "$LLVM_STRIP"
    else
        warn "optional R1 helper missing, skipped: $f"
    fi
done

# libc++_shared.so is required by the R1 CLI and is not present on stock Android.
LIBCXX=""
if [[ -f "build-android/libc++_shared.so" ]]; then
    LIBCXX="build-android/libc++_shared.so"
else
    for ndk in "${ANDROID_NDK:-}" "${ANDROID_NDK_HOME:-}" "$HOME"/android-ndk-*; do
        [[ -n "$ndk" ]] || continue
        cand="$ndk/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/arm-linux-androideabi/libc++_shared.so"
        [[ -f "$cand" ]] && { LIBCXX="$cand"; break; }
    done
fi
[[ -n "$LIBCXX" ]] || die "libc++_shared.so not found; set ANDROID_NDK or put it in build-android/"
info "libc++_shared.so: $LIBCXX"
copy_file "$LIBCXX" "build-android/libc++_shared.so"
chmod 644 "$DEST/build-android/libc++_shared.so"

# APK.
need_file "android/out/xiaozhi.apk"
if [[ "$DO_SANITIZE_APK" != 0 ]] && [[ -n "$APKSIGNER" && -n "$ZIPALIGN" && -f "$KEYSTORE" ]]; then
    info "patching + re-signing APK"
    sanitize_apk "android/out/xiaozhi.apk" "$DEST/android/out/xiaozhi.apk"
elif [[ "$DO_SANITIZE_APK" == 1 ]]; then
    die "APK sanitization requested but apksigner/zipalign/debug.keystore is missing"
else
    warn "apksigner/zipalign/debug.keystore missing; APK packaged unchanged"
    mkdir -p "$DEST/android/out"
    cp -p "android/out/xiaozhi.apk" "$DEST/android/out/xiaozhi.apk"
fi
chmod 644 "$DEST/android/out/xiaozhi.apk"

# Runtime assets.
need_dir "models/kws-zipformer-wenetspeech-3.3M-MNN"
need_file "models/silero_vad.mnn"
copy_tree "models/kws-zipformer-wenetspeech-3.3M-MNN" "models/kws-zipformer-wenetspeech-3.3M-MNN"
copy_file "models/silero_vad.mnn" "models/silero_vad.mnn"
for w in prompts/*.wav; do
    [[ -f "$w" ]] || continue
    copy_file "$w" "prompts/$(basename "$w")"
done

# Config templates. Never copy a runtime config.json.
need_file "config.json.example"
copy_file "config.json.example" "config.json.example"
need_file "respeaker/config.json"
copy_file "respeaker/config.json" "respeaker/config.json"
# Refuse to ship non-empty credentials.
for cfg in "$DEST/config.json.example" "$DEST/respeaker/config.json"; do
    if grep -Eq '"(token|wifi_password|password)"[[:space:]]*:[[:space:]]*"[^"]+"' "$cfg"; then
        die "refusing to package $cfg: it contains a non-empty token/password"
    fi
done

# README / docs.
need_file "README.md"
copy_file "README.md" "README.md"
if [[ -f "$ROOT/../readme.md" ]]; then
    copy_file "$ROOT/../readme.md" "PROJECT.md"
fi
for f in \
    docs/r1-builtin-aec-and-mic-reuse.md \
    r1-deploy/README.md \
    r1-deploy/uni4mic/README.md \
    respeaker/README.md
do
    if [[ "$WITH_DOCS" == 1 ]]; then
        copy_file "$f" "$f"
    fi
done

# Deployment scripts.
for f in \
    scripts/deploy_r1.sh \
    scripts/deploy_led_driver.sh \
    r1-deploy/patch_uni4mic.sh \
    r1-deploy/restore-uni4mic.sh \
    r1-deploy/uni4mic/install.sh \
    respeaker/deploy.sh \
    respeaker/install.sh \
    respeaker/run.sh \
    respeaker/xiaozhi.service
do
    copy_file "$f" "$f"
    chmod 755 "$DEST/$f"
done

# The patched library is needed by r1-deploy/patch_uni4mic.sh.
for f in r1-deploy/libuni4michal.so.stock r1-deploy/libuni4michal.so.patched; do
    copy_optional "$f" "$f"
done

# Optional debug APKs.
if [[ "$WITH_TOOLS" == 1 ]]; then
    for f in tools/aec_calib/out/aec_calib.apk tools/wake_test/out/wake_test.apk; do
        if [[ -f "$f" ]]; then
            copy_file "$f" "tools/$(basename "$f")"
        else
            warn "optional tools APK missing: $f"
        fi
    done
fi

# Third-party license texts (best effort; binaries link these components).
mkdir -p "$DEST/licenses"
copy_optional "third_party/cJSON/LICENSE" "licenses/cJSON-LICENSE"
copy_optional "third_party/opus-src/COPYING" "licenses/opus-COPYING"
copy_optional "third_party/webrtc-audio-processing/COPYING" "licenses/webrtc-audio-processing-COPYING"
copy_optional "third_party/openssl-src/LICENSE.txt" "licenses/openssl-LICENSE.txt"
if [[ -f "build-android/_deps/mnn-src/LICENSE.txt" ]]; then
    copy_file "build-android/_deps/mnn-src/LICENSE.txt" "licenses/MNN-LICENSE.txt"
fi
if [[ -f "third_party/minimp3/minimp3.h" ]]; then
    cat > "$DEST/licenses/minimp3-NOTICE.txt" <<'EOF'
minimp3 is released under CC0-1.0 (public domain dedication).
Upstream: https://github.com/lieff/minimp3
EOF
fi
if [[ -d "$DEST/licenses" ]]; then
    cat > "$DEST/licenses/README.md" <<'EOF'
# Third-party components

The prebuilt binaries in this archive link or embed these components:

| Component | License | License text |
|---|---|---|
| cJSON | MIT | cJSON-LICENSE |
| Opus | BSD-3-Clause | opus-COPYING |
| WebRTC audio processing | BSD-3-Clause | webrtc-audio-processing-COPYING |
| OpenSSL | Apache-2.0 | openssl-LICENSE.txt |
| MNN | Apache-2.0 | MNN-LICENSE.txt |
| minimp3 | CC0-1.0 | minimp3-NOTICE.txt |
| libc++ (Android NDK) | Apache-2.0 with LLVM exceptions | see the Android NDK |

The project source itself is not included in this binary release.
EOF
fi

# ---------------------------------------------------------------------------
# INSTALL.md
# ---------------------------------------------------------------------------
cat > "$DEST/INSTALL.md" <<'EOF'
# xiaozhi-cli release

Version: @VERSION@
Commit:  @GIT_COMMIT@

This archive contains prebuilt binaries, the wake-word/VAD models, prompts and
deployment scripts. **No server token, WiFi password or private key is
included**: `config.json.example` and `respeaker/config.json` have empty
credential fields.

## Layout

```
build-android/xiaozhi_cli      ARMv7 Android CLI (Phicomm R1)
build-android/libc++_shared.so runtime library for the R1 CLI
build-android/led_driver       R1 LED root daemon (optional)
build-android/uni4mic_helper   R1 4-mic root helper (optional)
build-respeaker/xiaozhi_cli    ARMv7 Debian CLI (Seeed ReSpeaker Core v2)
build/xiaozhi_cli              x86-64 Linux host binary (no audio)
android/out/xiaozhi.apk        Android APK for the R1
models/                        KWS + Silero VAD models
prompts/                       wake / network / alarm prompt WAVs
scripts/                       R1 deploy scripts
r1-deploy/                     R1 4-mic helper + HAL log patch
respeaker/                     ReSpeaker deploy/install/run scripts
docs/                          hardware/AEC notes
licenses/                      third-party license texts
```

## Phicomm R1 (Android 5.1, armv7)

```sh
# Deploy the CLI over adb and run it (R1_IP defaults to 192.168.1.237:5555)
ADB=adb R1_IP=<r1-ip>:5555 ./scripts/deploy_r1.sh run

# Or install the APK
adb install -r android/out/xiaozhi.apk
```

- `libc++_shared.so` is bundled next to the binary, so no Android NDK is needed
  on the deploying machine.
- The APK's default `server_url` is a placeholder (`ws://192.168.1.100:8001`);
  change it on the device's web page or rebuild the APK for your server.
- Optional LED daemon / 4-mic capture: see `r1-deploy/README.md`.

## Seeed ReSpeaker Core v2 (Debian 9, armv7)

```sh
BOARD=user@<board-ip> REMOTE_DIR=/home/user/xiaozhi-cli \
    ./respeaker/deploy.sh --binary
ssh user@<board-ip> 'sudo bash /home/user/xiaozhi-cli/respeaker/install.sh'
```

`--binary` uses the prebuilt `build-respeaker/xiaozhi_cli`; it does not need the
GCC 6.3 cross toolchain. The board must provide `librespeaker`, ALSA and
PulseAudio as described in `respeaker/README.md`.

## Linux host (protocol / MCP debugging)

```sh
./build/xiaozhi_cli --config config.json.example --no-audio
```

## Configuration

Copy `config.json.example` to `config.json` and set `server_url` / `token`.
Never commit the resulting `config.json`; it can contain your server token and
WiFi credentials.

## Verify the archive

```sh
sha256sum -c SHA256SUMS
```
EOF
sed -i \
    -e "s/@VERSION@/$VERSION/g" \
    -e "s/@GIT_COMMIT@/$GIT_COMMIT/g" \
    "$DEST/INSTALL.md"

# ---------------------------------------------------------------------------
# Sanitize text files (after all copies, before checksums)
# ---------------------------------------------------------------------------
if [[ "$DO_SANITIZE" == 1 ]]; then
    info "sanitizing internal IPs / usernames / home paths"
    sanitize_text_tree
fi

# ---------------------------------------------------------------------------
# Manifest / checksums / zip
# ---------------------------------------------------------------------------
{
    echo "name: $NAME"
    echo "version: $VERSION"
    echo "git_commit: $GIT_COMMIT"
    echo "git_dirty: $GIT_DIRTY"
    echo "built_at_utc: $BUILT_AT"
    echo "files:"
    ( cd "$DEST" && find . -type f ! -name MANIFEST.txt ! -name SHA256SUMS \
        -printf '%P\t%s bytes\n' | sort )
} > "$DEST/MANIFEST.txt"

( cd "$DEST" && find . -type f ! -name SHA256SUMS -print0 \
    | sort -z | xargs -0 sha256sum ) > "$DEST/SHA256SUMS"

# Deterministic timestamps.
find "$DEST" -exec touch -h -d "@$EPOCH" {} + 2>/dev/null || true

mkdir -p "$OUT_DIR"
ZIP="$OUT_DIR/$NAME.zip"
rm -f "$ZIP"
( cd "$STAGE" && find "$NAME" -print | sort | zip -X -q "$ZIP" -@ )

( cd "$OUT_DIR" && sha256sum "$(basename "$ZIP")" > "$(basename "$ZIP").sha256" )

info "created: $ZIP"
info "size:    $(du -h "$ZIP" | cut -f1)"
info "sha256:  $(cut -d' ' -f1 "$ZIP.sha256")"
info "files:   $(find "$DEST" -type f | wc -l)"
