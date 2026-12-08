# EEPROM write diagnostics in QEMU

This manual diagnostic exercises `WriteFru` against a regular file in a
disposable QEMU guest.

## Limitations

- This is not an automated integration test. It does not test EEPROM hardware,
  the I2C driver, or kernel-generated short writes.
- Focused unit tests cover simulated short writes and syscall failures,
  including seek and `fstat` errors.
- An automated test at the device or kernel boundary would be separate work,
  requiring agreement on scope, CI runtime, and triggers.

## Prerequisites

- A disposable guest with an image copy or snapshot drive and a matching QEMU
  machine type.
- An entity-manager version that rejects writes exceeding a known EEPROM
  capacity.
- Root access, a POSIX shell, `busctl`, `journalctl`, `dd`, and `cmp`.
- A bus and address that do not collide with devices in the guest. The example
  uses bus 99 and address 80 (hexadecimal `0x50`).

Build and boot a matching image using the [OpenBMC development
guide][qemu-guide] and, if needed, include local changes using the [devtool
tutorial][devtool-guide]. Record the image and entity-manager revisions, build
configuration, machine, QEMU version, and forwarded ports.

## Set up the fixture

Run the following as root in a disposable guest. The bind mount temporarily
hides all real I2C devices from processes in the guest. Never use it on a
production BMC. Stop if any command fails. Perform the cleanup below before
restarting the guest service. The capacity-rejection D-Bus call is the one
expected failure.

```sh
export SERVICE=xyz.openbmc_project.FruDevice.service
export FIXTURE=/tmp/eeprom-test
export EEPROM=$FIXTURE/99-0050/eeprom
test ! -e "$FIXTURE" && ! mountpoint -q /sys/bus/i2c/devices
systemctl stop "$SERVICE"
mkdir -p "$FIXTURE/99-0050"
mount --bind "$FIXTURE" /sys/bus/i2c/devices
```

The following valid 176-byte FRU payload was used for the QEMU diagnostic:

```sh
FRU_BYTES='1 0 0 1 11 0 0 243 1 10 25 31 15 230 198 78
86 73 68 73 65 197 80 51 56 48 57 205 49 53 56 51
51 50 52 56 48 48 49 53 48 210 54 57 57 45 49 51
56 48 57 45 48 52 48 52 45 54 48 48 192 1 1 214
77 65 67 58 32 51 67 58 54 68 58 54 54 58 49 52
58 67 56 58 55 65 193 59 1 9 25 198 78 86 73 68
73 65 201 80 51 56 48 57 45 66 77 67 210 54 57 57
45 49 51 56 48 57 45 48 52 48 52 45 54 48 48 196
65 69 46 49 205 49 53 56 51 51 50 52 56 48 48 49
53 48 192 196 118 48 46 49 193 0 0 0 0 0 0 180
255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255'
set -f
set -- $FRU_BYTES
test "$#" -eq 176
for byte do printf "\\$(printf '%03o' "$byte")"; done > "$FIXTURE/payload"
```

## Run the checks

For each case, stop FruDevice, reset the file to zero bytes of the selected
size, save a copy, and restart the service. First use `SIZE=176` for the
full-write case, then repeat with `SIZE=175` for capacity rejection. Keep the
payload bytes in the positional parameters (`"$@"`) set above.

```sh
SIZE=176
systemctl stop "$SERVICE"
dd if=/dev/zero of="$EEPROM" bs=1 count="$SIZE"
cp "$EEPROM" "$FIXTURE/before"
systemctl reset-failed "$SERVICE"
systemctl start "$SERVICE"
busctl --timeout=30 call \
    xyz.openbmc_project.FruDevice /xyz/openbmc_project/FruDevice \
    xyz.openbmc_project.FruDeviceManager WriteFru qyay 99 80 176 "$@"
systemctl is-active "$SERVICE"
journalctl -u "$SERVICE" -n 25 --no-pager
```

For `SIZE=176`, expect D-Bus success and compare the file with the payload:
`cmp "$EEPROM" "$FIXTURE/payload"`. For `SIZE=175`, expect D-Bus failure and
compare the file with its original contents: `cmp "$EEPROM" "$FIXTURE/before"`.
Both cases should leave FruDevice active. An unchanged file alone does not prove
that no write was attempted.

Record command exit statuses, D-Bus responses, comparisons, and relevant logs.
An incomplete write can modify part of an EEPROM. Reporting an error does not
roll back those bytes or necessarily refresh published FRU data.

## Cleanup

```sh
systemctl stop "$SERVICE"
umount /sys/bus/i2c/devices
systemctl reset-failed "$SERVICE"
systemctl start "$SERVICE"
```

Stop the disposable guest when finished. Do not interpret these regular-file
results as evidence that the EEPROM driver or hardware produces a short write.

[qemu-guide]:
  https://github.com/openbmc/docs/blob/master/development/dev-environment.md#download-and-start-qemu-session
[devtool-guide]:
  https://github.com/openbmc/docs/blob/master/development/devtool-hello-world.md
