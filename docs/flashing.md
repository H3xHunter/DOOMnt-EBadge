# Building and flashing

This is what worked for me. Electronic Cats' own docs (`docs/ota-howto.md` and the build guide in their repo) are the authority, so read them first.

**Read this before you flash.** The badge has no serial port and no USB recovery, and it only updates over BLE. A bad flash or a hang can leave it unusable until the battery drains. Use it on hardware you own, and flash at your own risk.

## Build

From the root of Electronic Cats' `jieli-ble-badge-research`, after the game files are installed (see `integration.md`):

```sh
./scripts/setup-badge-build.sh --skip-toolchain   # only if post-build tools are missing
./scripts/build-badge-fw.sh --board e87 --ota
```

This game is for the two-button E87 only. `--board e87` is Electronic Cats' default, and it already uses the right chipkey for that board, so you don't need `--chipkey`. Pass it only if your unit's key differs, using the value their docs list for your board. Never build this game with `--board dg01`: that wristband has one button and a different panel, touch controller and flash command.

The script writes `firmware-builds/custom-fw-ac707n-<UTC timestamp>.ufw`. Find the newest with `ls -t firmware-builds/*.ufw | head -1`.

Notes:
- The script expects the toolchain at `/opt/jieli/pi32v2`. If that is a symlink into your repo folder, it breaks when you move the folder.
- Their build refuses to start when the committed patch no longer matches the SDK tree. Regenerate the patch after any change to SDK files.
- The patch must exclude three files that regenerate on every clean build: `fileList.dumy`, `data.bin` and `text.bin`.
- After a build, check the size of `app.bin` against the 995,616 byte OTA slot.

## Flash over BLE

Install the client from their repo with `pip install -e tools/qix-ble`, inside a virtual environment.

Before you start:
- Battery high, or the cable connected.
- Phone Bluetooth fully off. The badge accepts one connection.
- The badge on Settings, then Update, showing `EC-BADGE`.
- Your laptop must not suspend. About 1 MB takes several minutes, so don't move the badge.

```sh
source venv/bin/activate

sudo rfkill block bluetooth
sudo rfkill unblock bluetooth
sleep 2
sudo systemctl restart bluetooth
sleep 2
hciconfig            # the adapter should read UP RUNNING

qix scan             # needed even if it finds nothing

QIX_CONNECT_VIA_DBUS=1 QIX_FLASH_PAIR=1 QIX_CONNECT_ATTEMPTS=4 QIX_CONNECT_TIMEOUT=40 \
  qix flash <BADGE_MAC> firmware-builds/<your-build>.ufw --oem --req-timeout 60
```

What the variables do is partly inferred from their names, so check `qix --help` and their docs:
- `QIX_FLASH_PAIR=1` lets `qix flash` handle pairing itself.
- `QIX_CONNECT_ATTEMPTS` and `QIX_CONNECT_TIMEOUT` set connection retries and the timeout.

## If it fails

- **Flashing a custom build over a custom build times out on the final write:** the `qix` client waits only 5 s for the write to the `FD02` characteristic. What fixed it for me was changing that wait to 15 s in Electronic Cats' `tools/qix-ble/qix_ble/transport.py`, in `send_raw()`: `fut.result(timeout=5.0)` becomes `fut.result(timeout=15.0)`. This is a local change, not part of their repo as of `1802a88`, so you have to make it yourself.
- **"failed to connect":** repeat the reset sequence, then remove the stale pairing with `bluetoothctl remove <BADGE_MAC>`.
- **Fails midway:** it is probably 2.4 GHz interference. Retry the same `.ufw` somewhere quieter. Passing the badge's address means the wrong device cannot receive it.
- **Badge hangs:** there is no power-off. Wait for the battery to drain.