#!/bin/sh
# Add dropbear, an authorized_keys file, rc40 and rc41 to a dumped rootfs.
#   DROPBEAR=<dropbearmulti> build-rootfs.sh <rootfs-dump.bin> <authorized_keys> <output.bin>
# Runs in the builder container (tools/build-ssh-firmware.sh).
set -eu
IN=$1; KEYS=$2; OUT=$3
PART=$((0x274000))   # r0/r1 partition size (2512 KiB)
R=/var/tmp/root
rm -rf $R && unsquashfs -d $R "$IN" >/dev/null

install -m 755 "${DROPBEAR:?}" $R/bin/dropbearmulti
ln -sf dropbearmulti $R/bin/dropbear
ln -sf dropbearmulti $R/bin/dropbearkey

# dropbear refuses keys if the key directory or its parent is group/other writable
chmod 755 $R/etc
mkdir -p $R/etc/dropbear
chmod 700 $R/etc/dropbear
tr -d '\r' < "$KEYS" > $R/etc/dropbear/authorized_keys
chmod 600 $R/etc/dropbear/authorized_keys

tr -d '\r' < /repo/stick/rc40 > $R/etc/init.d/rc40
tr -d '\r' < /repo/stick/rc41 > $R/etc/init.d/rc41
chmod 755 $R/etc/init.d/rc40 $R/etc/init.d/rc41

mksquashfs $R "$OUT" -comp lzma -b 1048576 -always-use-fragments \
	-all-root -no-xattrs -noappend >/dev/null
size=$(stat -c %s "$OUT")
echo "image: $size bytes (partition $PART, $((PART - size)) free)"
[ "$size" -le "$PART" ] || { echo "image too large" >&2; exit 1; }
python3 -c "import hashlib,sys; b=open(sys.argv[1],'rb').read(); b+=b'\xff'*(int(sys.argv[2])-len(b)); print('expected padded md5:', hashlib.md5(b).hexdigest())" \
	"$OUT" "$PART"
