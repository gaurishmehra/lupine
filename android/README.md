# btssh for Android

An Android client for the Bluetooth SSH bridge. It is deliberately **not** an
SSH client: it opens the box's RFCOMM channel and exposes it as a loopback TCP
port, so the ssh you already use on the phone does the work.

```
Termux / ConnectBot  ->  127.0.0.1:2222  ->  this app  ->  RFCOMM ch 22  ->  box sshd
```

That means real ssh - keys, pty, resize, scp, tmux - with no terminal emulator,
no cipher code and no private keys inside this app. It is the same shape as the
`btssh` client on a laptop.

## Why an app at all

Android apps cannot open raw `AF_BLUETOOTH` sockets (SELinux confines that to
the Bluetooth stack), so a Termux script cannot dial the channel. The framework
offers `BluetoothSocket` instead, which is a Java API - hence an app. The box
publishes no SDP record (its BlueZ has no reachable local SDP server, `sdptool
add` fails with rc=255), so the app dials the channel number directly through
`createRfcommSocket(int)`, reached by reflection the way every SPP terminal app
does it. If the box ever advertises SPP, the app falls back to the SDP UUID
path automatically.

## Build

Everything is done with the SDK tools directly - `aapt2`, `javac`, `d8`,
`zipalign`, `apksigner` - so there is no Gradle, no Android Gradle Plugin and no
network access:

```
./build.sh                      # -> ./btssh.apk
ANDROID_SDK_ROOT=/path ./build.sh
BUILD_TOOLS=$SDK/build-tools/35.0.0 PLATFORM=$SDK/platforms/android-34/android.jar ./build.sh
```

`btssh.keystore` is generated once and reused; keep it, or the phone refuses an
in-place upgrade (delete the app first if you lose it). Password for the key is
`btssh-app`. It is a sideload key, not a release key.

## Install

```
adb install -r btssh.apk        # or copy the file to the phone and tap it
```

minSdk 23, targetSdk 34. Wants the `BLUETOOTH_CONNECT` and (on 13+)
notification permissions the first time it runs.

## Use it

1. On the box, open a pairing window: `lupine-btssh pair on` (120 s).
2. On the phone: Settings -> Bluetooth -> pair with `lupine`.
3. On the box, admit the phone and authorise its key:

   ```
   lupine-btssh allow <phone-bdaddr>          # the daemon logs refused addresses
   echo '<phone pubkey>' | lupine-btssh addkey
   ```

   On the phone the key comes from `ssh-keygen -t ed25519` in Termux.
4. In the app: pick the box, port `2222`, channel `22`, **Start bridge**.
5. On the phone, any ssh client:

   ```
   ssh -p 2222 root@127.0.0.1        # Termux
   ```

   ConnectBot: host `127.0.0.1`, port `2222`.

Leave the bridge running and the notification will keep it alive; the box
enforces the rest (paired link, allow list, key-only ssh).

## Troubleshooting

**`Connection reset by peer` the moment you connect.** The app accepted the TCP
connection and then closed it, which means its RFCOMM dial threw. The app's
`Last error:` line names the exception - read it. The box is the other half of
the diagnosis: if `lupine-btssh status` and `/var/log/btssh.log` show no
`connect from <your-phone>`, the failure never reached the radio and is entirely
app-side.

Version 1.0 failed every dial this way: its first act was
`BluetoothAdapter.isDiscovering()`, and on Android 12+ that needs
`BLUETOOTH_SCAN`, which 1.0 neither declared nor requested - so it threw
`SecurityException` per connection with the listener perfectly healthy. 1.1
declares and requests `BLUETOOTH_SCAN`, treats discovery as optional, retries
the hidden method through `getDeclaredMethod`, and prints every attempt's
exception instead of only the last one.

**Nothing in the app's device spinner.** The permission prompt was declined, or
the phone is not bonded to the box. `lupine-btssh pair on` on the box, then pair
from Android settings.

## Limits, stated plainly

- **Not run on hardware yet.** It compiles, signs, and the APK is valid
  (`apksigner verify`, `aapt2 dump badging`); it has not been started on a
  phone, because no device was attached to the machine it was built on. The
  protocol it speaks is the one the laptop client exercises over the same
  channels every day, but treat the first run as the test.
- `createRfcommSocket(int)` is a hidden API. It is greylisted, not blacklisted,
  on current Android and works for SPP apps; if a future release blocks it, the
  fix is an SDP record on the box, not a change here.
- One RFCOMM channel per connection, walking 22-25, so up to four concurrent
  sessions. A fifth waits for one to close.
- The app holds no shell and no keys; if the box's sshd is down the connection
  just fails, which is the correct behaviour.
