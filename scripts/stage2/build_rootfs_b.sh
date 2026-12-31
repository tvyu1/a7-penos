#!/usr/bin/env bash
# A7-PenOS Stage 2 whitelisted minimal uClibc B-slot ext4 rootfs builder.
# Runs in WSL (root). NEVER writes to any device flash/eMMC partition.
#
# Usage:
#   bash scripts/stage2/build_rootfs_b.sh [--serial <ADB_SERIAL>] [--refresh-cache] [--size 256M]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

SERIAL=""
REFRESH_CACHE=0
IMG_SIZE="256M"

while [ $# -gt 0 ]; do
    case "$1" in
        --serial)
            SERIAL="$2"
            shift 2
            ;;
        --refresh-cache)
            REFRESH_CACHE=1
            shift
            ;;
        --size)
            IMG_SIZE="$2"
            shift 2
            ;;
        *)
            echo "Unknown option: $1" >&2
            exit 1
            ;;
    esac
done

CACHE_DIR="/root/a7penos_stage2_cache"
ROOTFS_A="$CACHE_DIR/rootfs_a"
STAGING="$CACHE_DIR/staging"
OVERLAY_DIR="$REPO_ROOT/rootfs-overlay"
OUT_DIR="$REPO_ROOT/build/stage2"
OUT_IMG="$OUT_DIR/rootfs_b.ext4"

READELF="/root/openfalcon_build/build/r3-toolchain/bin/arm-linux-readelf"
STRIP="/root/openfalcon_build/build/r3-toolchain/bin/arm-linux-strip"

for tool in "$READELF" "$STRIP" mke2fs e2fsck dumpe2fs; do
    if ! command -v "$tool" >/dev/null 2>&1 && [ ! -x "$tool" ]; then
        echo "ERROR: required tool not found: $tool" >&2
        exit 1
    fi
done

if command -v adb.exe >/dev/null 2>&1; then
    ADB_CMD="adb.exe"
    ADB_IS_WIN=1
elif command -v adb >/dev/null 2>&1; then
    ADB_CMD="adb"
    ADB_IS_WIN=0
else
    ADB_CMD=""
    ADB_IS_WIN=0
fi

mkdir -p "$CACHE_DIR" "$OUT_DIR"

# ---------------------------------------------------------------------------
# Step 1: Extract read-only stock rootfs_a subset into WSL cache
# ---------------------------------------------------------------------------
extract_rootfs_a_cache() {
    if [ -z "$ADB_CMD" ]; then
        echo "ERROR: adb / adb.exe not found; cannot populate $ROOTFS_A cache." >&2
        exit 1
    fi

    if [ -z "$SERIAL" ]; then
        SERIAL="$("$ADB_CMD" devices | tr -d '\r' | awk '$2=="device"{print $1; exit}')"
        if [ -z "$SERIAL" ]; then
            echo "ERROR: no authorized ADB device found; pass --serial <SERIAL>." >&2
            exit 1
        fi
    fi

    echo "[1/7] Pulling read-only stock rootfs_a subset from device $SERIAL into $ROOTFS_A..."
    local state
    state="$("$ADB_CMD" -s "$SERIAL" get-state | tr -d '\r\n')"
    if [ "$state" != "device" ]; then
        echo "ERROR: ADB device $SERIAL not ready (state='$state')" >&2
        exit 1
    fi

    local cmdline
    cmdline="$("$ADB_CMD" -s "$SERIAL" shell "cat /proc/cmdline" | tr -d '\r\n')"
    if ! printf '%s\n' "$cmdline" | grep -Eq '(^|[[:space:]])androidboot\.slot_suffix=_a([[:space:]]|$)'; then
        echo "ERROR: Device is not booted on slot _a! cmdline=$cmdline" >&2
        exit 1
    fi
    if ! printf '%s\n' "$cmdline" | grep -Eq '(^|[[:space:]])root=/dev/mmcblk0p9([[:space:]]|$)'; then
        echo "ERROR: Device root is not /dev/mmcblk0p9! cmdline=$cmdline" >&2
        exit 1
    fi

    local remote_tgz="/userdisk/a7os/.rootfs_a_subset.tar.gz"
    local local_tgz="$CACHE_DIR/rootfs_a_subset.tar.gz"
    local win_tmp_tgz="$OUT_DIR/.rootfs_a_subset.tar.gz"

    cleanup_remote() {
        "$ADB_CMD" -s "$SERIAL" shell "rm -f $remote_tgz" >/dev/null 2>&1 || true
        rm -f "$win_tmp_tgz"
    }
    trap cleanup_remote EXIT

    # Archive only core system directories + shared libs + selected /etc configs
    # (skipping 145MB /etc/miniapp, 8MB /etc/udev, 30MB /usr/lib/perl5 bloat)
    "$ADB_CMD" -s "$SERIAL" shell '
        set -e
        mkdir -p /userdisk/a7os
        ITEMS="/bin /sbin /lib /usr/bin /usr/sbin"
        for f in /usr/lib/*.so*; do
            [ -e "$f" ] || [ -L "$f" ] && ITEMS="$ITEMS $f"
        done
        for f in /etc/passwd /etc/group /etc/shadow /etc/shells /etc/nsswitch.conf \
                 /etc/services /etc/protocols /etc/wpa_supplicant.conf /etc/dhcpcd.conf \
                 /etc/asound.conf /etc/alsa; do
            [ -e "$f" ] || [ -L "$f" ] && ITEMS="$ITEMS $f"
        done
        tar -cf - $ITEMS 2>/dev/null | gzip -1 > /userdisk/a7os/.rootfs_a_subset.tar.gz
        sync
    '

    if [ "$ADB_IS_WIN" -eq 1 ]; then
        rm -f "$win_tmp_tgz"
        local win_dst
        win_dst="$(wslpath -w "$win_tmp_tgz")"
        "$ADB_CMD" -s "$SERIAL" pull "$remote_tgz" "$win_dst"
        mv -f "$win_tmp_tgz" "$local_tgz"
    else
        rm -f "$local_tgz"
        "$ADB_CMD" -s "$SERIAL" pull "$remote_tgz" "$local_tgz"
    fi

    "$ADB_CMD" -s "$SERIAL" shell "rm -f $remote_tgz" >/dev/null 2>&1 || true
    trap - EXIT

    rm -rf "$ROOTFS_A"
    mkdir -p "$ROOTFS_A"
    tar -xzf "$local_tgz" -C "$ROOTFS_A"
    rm -f "$local_tgz"
    touch "$ROOTFS_A/.extracted_ok"
    echo "  Cached stock rootfs_a subset in $ROOTFS_A ($(du -sh "$ROOTFS_A" | awk '{print $1}'))"
}

if [ "$REFRESH_CACHE" -eq 1 ] || [ ! -f "$ROOTFS_A/.extracted_ok" ]; then
    extract_rootfs_a_cache
else
    echo "[1/7] Using cached stock rootfs_a subset at $ROOTFS_A ($(du -sh "$ROOTFS_A" | awk '{print $1}'))"
fi

# ---------------------------------------------------------------------------
# Step 2: Ensure freshly stripped build/arm/a7-shell exists
# ---------------------------------------------------------------------------
echo "[2/7] Building freshly stripped ARMv7 A7-PenOS v2.1 binaries..."
make -C "$REPO_ROOT" -j"$(nproc)" strip
A7_SHELL_BIN="$REPO_ROOT/build/arm/a7-shell"
if [ ! -f "$A7_SHELL_BIN" ]; then
    echo "ERROR: missing $A7_SHELL_BIN after make strip" >&2
    exit 1
fi

# ---------------------------------------------------------------------------
# Step 3: Whitelist-copy minimal uClibc base into clean staging directory
# ---------------------------------------------------------------------------
echo "[3/7] Assembling whitelisted minimal uClibc rootfs in $STAGING..."
rm -rf "$STAGING"
mkdir -p \
    "$STAGING/bin" \
    "$STAGING/sbin" \
    "$STAGING/lib" \
    "$STAGING/usr/bin" \
    "$STAGING/usr/sbin" \
    "$STAGING/usr/lib" \
    "$STAGING/etc/init.d" \
    "$STAGING/proc" \
    "$STAGING/sys" \
    "$STAGING/dev" \
    "$STAGING/tmp" \
    "$STAGING/var" \
    "$STAGING/run" \
    "$STAGING/userdata" \
    "$STAGING/userdisk" \
    "$STAGING/mnt" \
    "$STAGING/root"

ln -snf userdata "$STAGING/data"

copy_if_exists() {
    local rel="$1"
    if [ -e "$ROOTFS_A/$rel" ] || [ -L "$ROOTFS_A/$rel" ]; then
        mkdir -p "$STAGING/$(dirname "$rel")"
        cp -a "$ROOTFS_A/$rel" "$STAGING/$rel"
    fi
}

# 3a. /bin: BusyBox, bash, mount/umount/ping/gzip/chattr/lsattr, and all symlinks
for entry in "$ROOTFS_A/bin/"*; do
    name="$(basename "$entry")"
    case "$name" in
        make_meta|compile_et|mk_cmds)
            continue
            ;;
        *)
            cp -a "$entry" "$STAGING/bin/$name"
            ;;
    esac
done

# 3b. /sbin: all BusyBox symlinks + selected e2fs/network utilities (exclude udevd)
for entry in "$ROOTFS_A/sbin/"*; do
    name="$(basename "$entry")"
    if [ -L "$entry" ]; then
        target="$(readlink "$entry")"
        case "$target" in
            *busybox*|e2fsck|mke2fs|tune2fs|fsck)
                cp -a "$entry" "$STAGING/sbin/$name"
                ;;
        esac
    else
        case "$name" in
            dhcpcd|e2fsck|resize2fs|fsck|mke2fs|tune2fs|dumpe2fs|iwconfig|badblocks|mklost+found)
                cp -a "$entry" "$STAGING/sbin/$name"
                ;;
        esac
    fi
done
# Ensure fsck.ext4 exists (symlink to e2fsck if absent)
if [ ! -e "$STAGING/sbin/fsck.ext4" ] && [ -e "$STAGING/sbin/e2fsck" ]; then
    ln -snf e2fsck "$STAGING/sbin/fsck.ext4"
fi

# 3c. /lib: uClibc base runtime, kernel modules, firmware, dhcpcd hooks
for pattern in \
    "ld-uClibc*" "libuClibc*" "libc.so*" "libm*.so*" "libpthread*.so*" \
    "libdl*.so*" "librt*.so*" "libutil*.so*" "libcrypt*.so*" \
    "libresolv*.so*" "libnsl*.so*" "libgcc_s*.so*" "libatomic*.so*" \
    "libstdc++*.so*"; do
    for f in "$ROOTFS_A/lib/"$pattern; do
        [ -e "$f" ] || [ -L "$f" ] || continue
        case "$f" in
            *-gdb.py) continue ;;
        esac
        cp -a "$f" "$STAGING/lib/"
    done
done
copy_if_exists "lib/modules"
copy_if_exists "lib/firmware"
copy_if_exists "lib/dhcpcd"

# 3d. Selected /usr/bin and /usr/sbin binaries + all busybox/coreutils symlinks
for rel in \
    "usr/bin/adbd" \
    "usr/bin/curl" \
    "usr/bin/vendor_storage" \
    "usr/bin/tinymix" \
    "usr/bin/update_engine" \
    "usr/bin/get_pcba_version" \
    "usr/bin/dropbearkey" \
    "usr/bin/dropbearconvert" \
    "usr/bin/coreutils" \
    "usr/sbin/dropbear" \
    "usr/sbin/wpa_supplicant" \
    "usr/sbin/wpa_cli"; do
    if [ ! -e "$ROOTFS_A/$rel" ] && [ ! -L "$ROOTFS_A/$rel" ]; then
        echo "ERROR: required stock binary missing from cache: /$rel" >&2
        exit 1
    fi
    copy_if_exists "$rel"
done

for dir in usr/bin usr/sbin; do
    for entry in "$ROOTFS_A/$dir/"*; do
        [ -L "$entry" ] || continue
        target="$(readlink "$entry")"
        case "$target" in
            *busybox*|coreutils|*/coreutils)
                cp -a "$entry" "$STAGING/$dir/$(basename "$entry")"
                ;;
        esac
    done
done

# 3e. Selected /etc base configs from stock
for rel in \
    "etc/passwd" \
    "etc/group" \
    "etc/shadow" \
    "etc/shells" \
    "etc/nsswitch.conf" \
    "etc/services" \
    "etc/protocols" \
    "etc/wpa_supplicant.conf" \
    "etc/dhcpcd.conf" \
    "etc/asound.conf" \
    "etc/alsa"; do
    copy_if_exists "$rel"
done
# Never copy live device Wi-Fi credentials into rootfs_b.ext4; write a clean template instead.
cat > "$STAGING/etc/wpa_supplicant.conf" <<'EOF'
ctrl_interface=/var/run/wpa_supplicant
ap_scan=1
update_config=1
EOF
chmod 0600 "$STAGING/etc/wpa_supplicant.conf"
ln -snf ../tmp/resolv.conf "$STAGING/etc/resolv.conf"

# 3f. Install freshly stripped a7-shell, CLI tools, CA certs, and first-party apps
cp -f "$A7_SHELL_BIN" "$STAGING/usr/bin/a7-shell"
chmod 0755 "$STAGING/usr/bin/a7-shell"
for tool_bin in a7-ctl a7-doctor a7-ocr a7-asr a7-ai; do
    if [ -f "$REPO_ROOT/build/arm/$tool_bin" ]; then
        cp -f "$REPO_ROOT/build/arm/$tool_bin" "$STAGING/usr/bin/$tool_bin"
        chmod 0755 "$STAGING/usr/bin/$tool_bin"
    fi
done

install_builtin_app() {
    local app_id="$1"
    local src_dir="$2"
    if [ -f "$REPO_ROOT/build/arm/$app_id" ] && [ -f "$REPO_ROOT/apps/$src_dir/app.json" ]; then
        mkdir -p "$STAGING/usr/share/a7os/apps/$app_id"
        cp -f "$REPO_ROOT/build/arm/$app_id" "$STAGING/usr/share/a7os/apps/$app_id/$app_id"
        tr -d '\r' < "$REPO_ROOT/apps/$src_dir/app.json" > "$STAGING/usr/share/a7os/apps/$app_id/app.json"
        chmod 0755 "$STAGING/usr/share/a7os/apps/$app_id/$app_id"
        chmod 0644 "$STAGING/usr/share/a7os/apps/$app_id/app.json"
    fi
}
# Lean OS: only install the core scan-voice demo app; user apps (bilipen, music) live in /userdisk/a7os/apps/
install_builtin_app "demo-scan-voice" "demo_scan_voice"
if [ -f /etc/ssl/certs/ca-certificates.crt ]; then
    mkdir -p "$STAGING/etc/ssl/certs"
    cp -f /etc/ssl/certs/ca-certificates.crt "$STAGING/etc/ssl/certs/ca-certificates.crt"
    chmod 0644 "$STAGING/etc/ssl/certs/ca-certificates.crt"
fi

# ---------------------------------------------------------------------------
# Step 4: Transitive DT_NEEDED ELF shared-library closure resolver
# ---------------------------------------------------------------------------
echo "[4/7] Resolving transitive DT_NEEDED shared libraries..."

copy_lib_chain() {
    local soname="$1"
    local src_dir=""
    if [ -e "$ROOTFS_A/lib/$soname" ] || [ -L "$ROOTFS_A/lib/$soname" ]; then
        src_dir="lib"
    elif [ -e "$ROOTFS_A/usr/lib/$soname" ] || [ -L "$ROOTFS_A/usr/lib/$soname" ]; then
        src_dir="usr/lib"
    else
        return 1
    fi

    local cur="$soname"
    local hops=0
    while [ "$hops" -lt 16 ]; do
        local src="$ROOTFS_A/$src_dir/$cur"
        local dst="$STAGING/$src_dir/$cur"
        if [ ! -e "$src" ] && [ ! -L "$src" ]; then
            return 1
        fi
        if [ ! -e "$dst" ] && [ ! -L "$dst" ]; then
            cp -a "$src" "$dst"
        fi
        if [ -L "$src" ]; then
            local link_target
            link_target="$(readlink "$src")"
            case "$link_target" in
                /*)
                    local rel_target="${link_target#/}"
                    src_dir="$(dirname "$rel_target")"
                    cur="$(basename "$rel_target")"
                    ;;
                */*)
                    local resolved
                    resolved="$(realpath -m "/$src_dir/$link_target")"
                    resolved="${resolved#/}"
                    src_dir="$(dirname "$resolved")"
                    cur="$(basename "$resolved")"
                    ;;
                *)
                    cur="$link_target"
                    ;;
            esac
            hops=$((hops + 1))
        else
            break
        fi
    done
    return 0
}

is_elf_file() {
    local f="$1"
    [ -f "$f" ] && [ ! -L "$f" ] || return 1
    local magic
    magic="$(dd if="$f" bs=4 count=1 2>/dev/null | od -An -tx1 | tr -d ' \n')"
    [ "$magic" = "7f454c46" ]
}

extract_needed() {
    "$READELF" -d "$1" 2>/dev/null | awk '/\(NEEDED\)/ { gsub(/^.*\[|\].*$/, "", $0); print }'
}

extract_interp() {
    "$READELF" -l "$1" 2>/dev/null | awk '/Requesting program interpreter:/ { gsub(/^.*: |\]$/, "", $0); print }'
}

# Ensure open-source runtime libs needed by native Slot B apps (BiliPen, zlib PNG, FreeType)
# are present in /usr/lib so Step 4's closure loop also pulls their DT_NEEDED deps.
for extra_lib in libsqlite3.so.0 libfreetype.so.6 libz.so.1; do
    copy_lib_chain "$extra_lib" || echo "WARN: optional $extra_lib not found in rootfs_a cache" >&2
done

pass=0
while true; do
    pass=$((pass + 1))
    added=0
    missing=0

    while IFS= read -r -d '' f; do
        is_elf_file "$f" || continue

        # Check PT_INTERP dynamic loader
        interp="$(extract_interp "$f" || true)"
        if [ -n "$interp" ]; then
            interp_rel="${interp#/}"
            if [ ! -e "$STAGING/$interp_rel" ]; then
                if copy_lib_chain "$(basename "$interp_rel")"; then
                    added=$((added + 1))
                else
                    echo "ERROR: Missing PT_INTERP $interp required by ${f#$STAGING}" >&2
                    missing=$((missing + 1))
                fi
            fi
        fi

        while IFS= read -r lib; do
            [ -n "$lib" ] || continue
            if [ -e "$STAGING/lib/$lib" ] || [ -e "$STAGING/usr/lib/$lib" ]; then
                continue
            fi
            if copy_lib_chain "$lib"; then
                added=$((added + 1))
            else
                echo "ERROR: Missing DT_NEEDED $lib required by ${f#$STAGING}" >&2
                missing=$((missing + 1))
            fi
        done < <(extract_needed "$f")
    done < <(find "$STAGING/bin" "$STAGING/sbin" "$STAGING/lib" "$STAGING/usr/bin" "$STAGING/usr/sbin" "$STAGING/usr/lib" "$STAGING/usr/share/a7os/apps" \
        -path "$STAGING/lib/modules" -prune -o \
        -path "$STAGING/lib/firmware" -prune -o \
        -type f -print0)

    echo "  Closure pass $pass: added=$added missing=$missing"
    if [ "$missing" -gt 0 ]; then
        echo "FAIL: Unresolved shared library dependencies detected!" >&2
        exit 1
    fi
    if [ "$added" -eq 0 ]; then
        break
    fi
done

# Final strict verification pass across every ELF binary and shared library
elf_count=0
dep_count=0
verify_missing=0
while IFS= read -r -d '' f; do
    is_elf_file "$f" || continue
    elf_count=$((elf_count + 1))
    while IFS= read -r lib; do
        [ -n "$lib" ] || continue
        dep_count=$((dep_count + 1))
        if [ ! -e "$STAGING/lib/$lib" ] && [ ! -e "$STAGING/usr/lib/$lib" ]; then
            echo "ERROR: Final verification missing $lib for ${f#$STAGING}" >&2
            verify_missing=$((verify_missing + 1))
        fi
    done < <(extract_needed "$f")
done < <(find "$STAGING/bin" "$STAGING/sbin" "$STAGING/lib" "$STAGING/usr/bin" "$STAGING/usr/sbin" "$STAGING/usr/lib" "$STAGING/usr/share/a7os/apps" \
    -path "$STAGING/lib/modules" -prune -o \
    -path "$STAGING/lib/firmware" -prune -o \
    -type f -print0)

if [ "$verify_missing" -gt 0 ]; then
    echo "FAIL: $verify_missing missing DT_NEEDED dependencies in final verification!" >&2
    exit 1
fi
echo "  ELF closure verified: $elf_count ELF files, $dep_count DT_NEEDED edges, 0 missing."

# ---------------------------------------------------------------------------
# Step 5: Apply rootfs-overlay with LF normalization & strict permissions
# ---------------------------------------------------------------------------
echo "[5/7] Applying rootfs-overlay/ (normalizing LF & permissions)..."
if [ ! -d "$OVERLAY_DIR" ]; then
    echo "ERROR: missing overlay directory $OVERLAY_DIR" >&2
    exit 1
fi

while IFS= read -r -d '' src; do
    rel="${src#$OVERLAY_DIR/}"
    dst="$STAGING/$rel"
    mkdir -p "$(dirname "$dst")"
    tr -d '\r' < "$src" > "$dst"
done < <(find "$OVERLAY_DIR" -type f -print0)

# Enforce permissions
chmod 0755 "$STAGING/etc/init.d/"* "$STAGING/usr/bin/adbd_auth.sh" "$STAGING/usr/bin/a7-watchdog.sh" \
           "$STAGING/usr/bin/a7-timesync.sh" "$STAGING/usr/bin/a7-pkg"
for cfg in inittab fstab hostname hosts TZ profile passwd group shells services protocols dhcpcd.conf wpa_supplicant.conf asound.conf; do
    [ -f "$STAGING/etc/$cfg" ] && chmod 0644 "$STAGING/etc/$cfg"
done
[ -f "$STAGING/etc/shadow" ] && chmod 0600 "$STAGING/etc/shadow"
chmod 1777 "$STAGING/tmp" "$STAGING/var"
chmod 0700 "$STAGING/root"
chmod 0755 "$STAGING/proc" "$STAGING/sys" "$STAGING/dev" "$STAGING/run" "$STAGING/userdata" "$STAGING/userdisk" "$STAGING/mnt"

# ---------------------------------------------------------------------------
# Step 6: Safety, bloat exclusion, and dangling symlink assertions
# ---------------------------------------------------------------------------
echo "[6/7] Running safety, bloat exclusion, and symlink checks..."

# 6a. NEVER allow update_engine --misc=now in boot scripts!
if grep -rnE '^[^#]*update_engine.*--misc=now' "$STAGING/etc/init.d/" >/dev/null 2>&1; then
    echo "ERROR: SAFETY VIOLATION: update_engine --misc=now found in /etc/init.d/!" >&2
    exit 1
fi

# 6b. Verify CRLF is absent from all overlay/init files
if grep -rn $'\r' "$STAGING/etc/inittab" "$STAGING/etc/fstab" "$STAGING/etc/hostname" "$STAGING/etc/TZ" "$STAGING/etc/profile" "$STAGING/etc/init.d/" "$STAGING/usr/bin/adbd_auth.sh" >/dev/null 2>&1; then
    echo "ERROR: CRLF detected in staging init/config files!" >&2
    exit 1
fi

# 6c. Verify excluded stock bloat is completely absent
EXCLUDED_BLOAT=(
    "oem"
    "usr/bin/miniapp"
    "usr/bin/runDictPen"
    "usr/bin/CaptureFrame"
    "usr/bin/SoundPlayer"
    "usr/bin/SoundRecord"
    "usr/bin/ota_mgr"
    "usr/sbin/bluetoothd"
    "usr/bin/bluetoothd"
    "usr/bin/bluealsa"
    "usr/bin/bt-manager"
    "usr/bin/dbus-daemon"
    "usr/sbin/ubusd"
    "usr/bin/ubusd"
    "usr/bin/mtp-server"
    "usr/bin/wifi-manager"
    "usr/bin/sysconfig-manager"
    "usr/bin/input_subsytem_monitor"
    "usr/bin/ueventmon"
)
for bad in "${EXCLUDED_BLOAT[@]}"; do
    if [ -e "$STAGING/$bad" ] || [ -L "$STAGING/$bad" ]; then
        echo "ERROR: Forbidden bloat present in staging: /$bad" >&2
        exit 1
    fi
done

# 6d. Verify no dangling symlinks in /bin, /sbin, /usr/bin, /usr/sbin
dangling=0
for dir in bin sbin usr/bin usr/sbin; do
    for link in "$STAGING/$dir/"*; do
        [ -L "$link" ] || continue
        target="$(readlink "$link")"
        case "$target" in
            /*) resolved="$STAGING$target" ;;
            *)  resolved="$(realpath -m "$(dirname "$link")/$target")" ;;
        esac
        if [ ! -e "$resolved" ]; then
            echo "ERROR: Dangling symlink: ${link#$STAGING} -> $target" >&2
            dangling=$((dangling + 1))
        fi
    done
done
if [ "$dangling" -gt 0 ]; then
    echo "FAIL: $dangling dangling symlinks in executable directories!" >&2
    exit 1
fi

# ---------------------------------------------------------------------------
# Step 7: Build ext4 image and verify with e2fsck -fn
# ---------------------------------------------------------------------------
echo "[7/7] Building $OUT_IMG ($IMG_SIZE, ext4, -O ^metadata_csum) and running e2fsck -fn..."
rm -f "$OUT_IMG"
mke2fs -F -t ext4 -L a7penos_b -O ^metadata_csum -d "$STAGING" "$OUT_IMG" "$IMG_SIZE"

echo "Running e2fsck -fn $OUT_IMG..."
e2fsck -fn "$OUT_IMG"

echo ""
echo "=== Build Summary ==="
echo "Output image : $OUT_IMG ($(ls -lh "$OUT_IMG" | awk '{print $5}'))"
echo "Staging size : $(du -sh "$STAGING" | awk '{print $1}') ($(find "$STAGING" | wc -l) entries)"
echo "Ext4 features: $(dumpe2fs -h "$OUT_IMG" 2>/dev/null | awk -F': ' '/Filesystem features:/ {gsub(/^[[:space:]]+/, "", $2); print $2}')"
echo "Init scripts :"
ls -la "$STAGING/etc/init.d/"
echo "Included non-symlink binaries (/bin, /sbin, /usr/bin, /usr/sbin):"
find "$STAGING/bin" "$STAGING/sbin" "$STAGING/usr/bin" "$STAGING/usr/sbin" -maxdepth 1 -type f | sed "s|^$STAGING||" | sort
echo "Shared libraries (/lib, /usr/lib):"
find "$STAGING/lib" "$STAGING/usr/lib" -maxdepth 1 \( -type f -o -type l \) | sed "s|^$STAGING||" | sort
echo "BUILD SUCCEEDED."
