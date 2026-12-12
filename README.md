# lhdc_streamer: LHDC v5 from Windows to your earbuds

`lhdc_streamer.exe` sends whatever Windows plays to LHDC v5 headphones (for example OnePlus Buds Pro 2 on current firmware), using a **USB Bluetooth dongle that this program controls directly**. Windows' own Bluetooth stack is not involved, so no kernel driver or driver signing is needed.

```
Windows apps ──► playback device ──(WASAPI loopback)──► lhdc_streamer ──► LHDC v5 encoder ──► BTstack ──► USB dongle ──► earbuds
```

Source version **v0.9.4**. Source and releases: https://github.com/Akeksi/lhdc-streamer. Free for personal, non-commercial use only (due to BTstack); independent project not affiliated with Savitech (LHDC), OnePlus, OPPO, MediaTek, Realtek, or Intel. Tested against OnePlus Buds Pro 2: streams LHDC v5 at 48 kHz / 24-bit / 500–1000 kbps with battery readout, noise control, dark-theme native GUI, and built-in WinUSB driver setup/restore wizard.

## What you need

- A USB Bluetooth dongle used **only** for this. Your built-in Bluetooth keeps working for your mouse, other headphones and so on.
- The earbuds on the latest firmware (update them in the HeyMelody app). LHDC 5.0 support for Buds Pro 2 arrived in a firmware update.
- Recommended: a virtual audio cable, e.g. *VB-Audio Virtual Cable* (free). Without one, you would also hear everything through your speakers.

## Setup (once)

1. **Virtual cable (recommended).** Install VB-Audio Virtual Cable. In *Sound settings → More sound settings → Playback*, set **CABLE Input** as the default device. Then go to *Properties → Advanced* and choose **24 bit, 48000 Hz** (or 96000 Hz if you want 96 kHz LHDC).
2. **Give the dongle to the program.** Download **Zadig** from zadig.akeo.ie and run it. Choose *Options → List All Devices*, select **your USB dongle** (make sure it's not the built-in adapter: unplug the dongle and see which entry disappears), pick **WinUSB**, then *Replace Driver*.
   - To undo, see [Restore Windows Bluetooth](#restore-windows-bluetooth).
3. **Pair mode.** Put both buds in the case, leave the lid open, and hold the button on the case until the light flashes.

## Run

Open a terminal in the folder with `lhdc_streamer.exe`:

```
lhdc_streamer.exe --pair --device "CABLE Input"
```

You should see roughly this:

```
Capturing "CABLE Input (VB-Audio Virtual Cable)" at 48000 Hz.
Bluetooth dongle ready (xx:xx:xx:xx:xx:xx).
Choose a device in the LHDC Streamer window. You can also press its number
(1-9) after the search, or --send "connect AA:BB:CC:DD:EE:FF".
Search finished: 2 device(s), 2 of them audio.
  1) AA:BB:CC:DD:EE:FF  OnePlus Buds Pro 2
  2) 11:22:33:44:55:66  (no name)
            (you press 1)
Connecting to AA:BB:CC:DD:EE:FF ...
Connected, reading the headphones' codec list...
Headphones offer LHDC v5: rates 44.1k/48.0k/96.0k, ...
Headphones support: SBC, AAC, LHDC v5
Configured: ...
LHDC v5 encoder: 48000 Hz, 24-bit, 1000 kbps (range 64-1000), ...
Streaming LHDC v5. Play something on "CABLE Input ...". Ctrl-C to quit.
```

After the first run the headphones are remembered in `lhdc_prefs.ini`, so plain `lhdc_streamer.exe` (or Start.bat, or the tray) reconnects without searching. `--name TEXT` skips the choice and takes the first search result whose name contains TEXT.

### Tray icon (everyday use)

Run **Start in background.bat** or use the tray icon while the streamer is running. The headphones icon is gray when disconnected, orange when connected, and green when streaming. Hover over it for a quick status check.

- Left-click to open the **LHDC Streamer** window. See the connected device, actual bitrate and battery levels, and use **Search**, **Connect**, **Reconnect**, the bitrate and noise control selectors, **Hi-res codec**, **Game mode**, and **Volume mixer**.
- Open **Settings** in the window or right-click the tray icon for **Bluetooth adapter**, **Preferences**, **Start with Windows**, **Check for updates**, **Open log**, and **Quit**.

In tray mode the streamer also checks for a newer release once, a minute after it starts, and only says something when there is one. It never installs anything; it opens the release page.

The tray also pops up a notification when the buds connect or disconnect, and when a bud drops to 15% battery. Only one copy runs at a time. Tray mode writes run_log.txt and keeps the previous session in run_log.previous.txt. Tray mode retries controller startup once after 15 seconds. On the MediaTek MT7925, it checks 3 seconds after firmware preparation and retries early if no command has completed in the last 2 seconds. The second attempt gets the full 15 seconds. If it still fails, select the same adapter again under **Settings → Bluetooth adapter** to retry. Switching adapters restarts the streamer and reopens the main window if it was open.

### Options

| Option | Meaning |
|---|---|
| `--device TEXT` | part of the playback device name to capture (default: Windows default device) |
| `--list-devices` | list playback devices |
| `--name TEXT` | search and take the first headphones whose name contains TEXT (default: you pick from the search results) |
| `--addr AA:BB:..` | connect to this address directly |
| `--pair` | search and pick headphones, even if some are remembered |
| `--bitrate N` | fixed 400 / 500 / 900 / 1000 kbps. Default is adaptive (see Bitrate) |
| `--tray` | tray icon, no console window (see above) |
| `--send "CMD"` | send a command to the running streamer (see below) |
| `--volume MODE` | `auto` (default): the buds follow the **LHDC buds** slider (see below), or software volume if the buds can't. `software`: always scale the audio here. `off`: no volume control |
| `--max-bitrate N` | **experimental**: ask for a higher max bitrate than the buds advertise |
| `--meter` | no Bluetooth: print the captured level and the LHDC buds slider, to check the audio setup |
| `--get-firmware [HEX]` | download an adapter's firmware now and exit: Realtek into `realtek` (default chip 8771), MediaTek (`7925`, `7922`, `7961`) into `mediatek` |
| `--list-dongles` | list the Bluetooth adapters in this PC and which driver each one has |
| `--dongle V:P` | use this adapter (USB id like `0a12:0001`) this time |
| `--realtek-pid HEX` | Realtek dongles only: which chip's firmware to load, if the automatic choice is wrong (see Realtek dongles) |
| `--log` | write a Bluetooth packet log `hci_dump.pklg` (open with Wireshark), useful when something fails |

### Volume

VB-Cable ignores Windows' volume for CABLE Input (measured: the captured level does not change), so the buds get their own volume:

- While the streamer runs, Windows lists **LHDC buds** in the Volume Mixer (and in the taskbar volume flyout, next to the other apps). That slider is the buds' volume. Windows remembers it between runs. It starts at 40% the first time.
- The streamer sends it to the buds with Bluetooth *absolute volume*, so the buds turn down in their own amplifier and no audio detail is lost.
- Changing the volume on the buds (gesture) moves the slider too.
- Your speakers and CABLE Input's own volume are not touched.
- If some headphones don't support absolute volume, the streamer scales the audio itself (24-bit, so it stays clean).

### Battery, noise control, hi-res, game mode

The streamer also opens the buds' own control channel. It is the OPPO/OnePlus protocol that HeyMelody uses, the same one Gadgetbridge implements for OPPO Enco buds. It prints and keeps track of:

- the battery of each bud (and of the case when the buds report it),
- the noise control mode,
- the hi-res codec setting, game mode and dual connection,
- the firmware version.

Everything is also written to `lhdc_status.txt`.

To change things while it runs, use one of these:

- **Double-click a launcher:** `Noise cancelling.bat`, `Transparency.bat`, `Noise control off.bat`, `Buds status.bat`.
- **From any terminal:** `lhdc_streamer.exe --send "anc transparency"`. The commands are:
  - `status`
  - `battery`
  - `anc off | transparency | on | low | medium | smart`
  - `hires on | off`
  - `game on | off`
  - `scan`, then `devices` (search results), `connect AA:BB:CC:DD:EE:FF`, `forget`
  - `bitrate auto | 400 | 500 | 900 | 1000`, `reconnect`, `autostart on | off`, `update`, `quit`
- **In the Start.bat window, press a key:**
  - `n` noise cancelling, `s` smart, `t` transparency, `o` off
  - `b` battery
  - `h`/`H` hi-res on/off, `g`/`G` game mode on/off
  - `?` status

The buds refuse noise control changes (status 0x0e) while they are in the case. The mode codes come from Gadgetbridge (off 0x01, transparency 0x02, on 0x08) and have not been confirmed with the buds in the ears yet.

### Bitrate

The buds' **hi-res codec** setting decides what they offer:

| Hi-res | What the buds offer |
|---|---|
| off | 44.1/48 kHz, at most 400 kbps |
| on (set Dec 8 2026 with `hires on`) | 44.1/48/96 kHz, up to 1000 kbps |

The buds store the setting, and they reconnect by themselves after a change.

With this CSR8510 clone dongle, measured at 48 kHz / 24-bit:

| Bitrate | Result |
|---|---|
| 500 kbps | no drops |
| 900 kbps | about 50 drops per second (roughly 800 kbps gets through) |
| 1000 kbps | more drops still |

The dongle reports small Bluetooth buffers (ACL 310 bytes x 10), which is the likely limit.

The adaptive bitrate starts at 500 kbps and tries a higher rate after 10 s. Each failed increase doubles the wait, up to 60 seconds. A new stream or a higher bitrate that stays clear of congestion for 30 seconds restores the 10-second wait. `--bitrate 900` or `1000` forces a fixed rate. `--max-bitrate` asks for more than the buds offer, and isn't needed with hi-res on.

### Headphones: history, switching, pairing new ones

The **Headphones** list includes the devices the streamer remembers. Select one and click **Connect** to switch.

To add new headphones:

1. Put them in pairing mode.
2. Click the tray icon and choose **Search**. The list shows devices as the search finds them. A scan usually takes about 13 seconds.
3. Select your headphones and click **Connect**. The streamer switches to them and remembers them once streaming starts. The window stays open so you can switch devices or use **Search again**.

At start the streamer connects to the **preferred** headphones (**Settings > Preferences > Prefer the current headphones**), or else to the most recently used ones. Remembered headphones can also connect by themselves when you take them out of the case. Other Bluetooth Classic devices that send a connection request appear as **Incoming request**, with the saved name when the streamer or Windows knows it. Otherwise they appear by Bluetooth address. You can select your headphones there even if they did not show up in the search. If they need a new pairing, put them in pairing mode.

**Settings > Preferences > Forget the current headphones** removes their pairing key and their entry, then switches to the next remembered pair, if any.

From a terminal: `--send scan`, `--send devices`, `--send "connect AA:BB:CC:DD:EE:FF"`, `--send prefer` / `"prefer off"`, `--send forget`.

### Preferences

Preferences and the headphones list are saved in `lhdc_prefs.ini` next to the exe. Tray → **Preferences → Edit all preferences...** opens it in Notepad. The streamer picks up changes as soon as you save.

| Setting | Values | Meaning |
|---|---|---|
| `codecs` | e.g. `lhdc,ldac,aac,sbc` | codec preference order. aptX is left out on purpose. Only LHDC v5 is implemented so far; the order takes effect once LDAC/AAC/SBC are added |
| `bitrate` | `auto`, 400, 500, 900, 1000 | also set by the Bitrate menu |
| `volume` | `auto`, `software`, `off` | also in the Preferences menu (see Volume) |
| `capture` | part of a playback device name | what to send; empty = Windows default device. Takes effect after a restart |
| `rate` | 48000 (default), 96000 (experimental) | WASAPI capture rate in Hz. The headphones must offer the same LHDC rate. Takes effect after a restart |
| `auto_search` | `on`, `off` | search by itself when no headphones are known |

`--send prefs` shows them; `--send "pref volume software"` sets one. Command-line options (`--bitrate`, `--volume`, `--device`) override the file for that run only.

Right now the streamer only sends LHDC v5. Headphones without LHDC v5 connect, but no audio plays; LDAC, AAC and SBC are next on the roadmap.

### Which Bluetooth adapters work

| Adapter chip | Typical products | Firmware | Tested |
|---|---|---|---|
| CSR8510 | cheap BT 4.0 sticks | none needed | **yes** (this PC's dongle) |
| Realtek RTL8761B/BU | TP-Link UB500, ASUS BT500 and many "BT 5.x" sticks | downloaded on first use | no |
| Realtek RTL8761CU | some "BT 5.4" sticks, e.g. ASUS USB-BT600 | downloaded on first use | no |
| MediaTek MT7925 / MT7922 / MT7921 | built-in Wi-Fi + Bluetooth cards (this PC has an MT7925, BT 5.4) | downloaded on first use, after asking | **MT7925 yes** (up to 1000 kbps), others no |
| Barrot BR8554 | very cheap "BT 5.4" sticks | none needed | no |
| Intel | built-in laptop cards | warm start and experimental firmware loading for supported bootloaders | warm start on Dell 8087:0026 |
| Qualcomm | built-in laptop cards | not supported | |

**Roomfix and keyboard volume.** Click the volume keys button until it reads **Volume keys: Windows**. Volume up, down and mute then pass through to Windows and utilities such as Roomfix during playback. Choose **Volume keys: Buds** to route them back to the headphones. The preference persists.

**Choosing.** With more than one adapter on WinUSB, pick one in the tray's **Bluetooth adapter** menu (the streamer restarts itself), or set `dongle=` in the preferences. Automatic prefers plug-in dongles over built-in cards. Pairings belong to the adapter, so headphones must be paired again after a switch.

### Using the built-in Bluetooth card

Read this first: while the built-in card is on WinUSB, **Windows has no Bluetooth through it**. A Bluetooth mouse, keyboard, game controllers or a TV remote link paired with Windows stop working unless another adapter serves Windows. Wi-Fi is not affected. A separate dongle for the streamer avoids all of this.

1. Run **Zadig** → *Options → List All Devices*.
2. Select **MediaTek Bluetooth Adapter (Interface 0)** (USB ID `2C7C 7009` on this PC). Do not pick the Wi-Fi card or another interface.
3. Choose **WinUSB** → *Replace Driver*.
4. Start the streamer, choose the card under **Bluetooth adapter**, and answer **Yes** when it asks to download the firmware. Then pair the headphones.

### Restore Windows Bluetooth

Open **Settings → Bluetooth adapter → Driver setup**. Match the device instance ID, select the WinUSB adapter and click **Restore to Windows**. Confirmation ends playback and asks for administrator approval. The helper waits for the streamer to exit, requests Windows driver rollback for that instance and checks for the Windows Bluetooth service (BTHUSB). Restart if prompted.

If Windows has no rollback driver, open Device Manager and match **Properties → Details → Device instance path**. Choose **Update driver → Browse my computer → Let me pick** and select a compatible Bluetooth driver. If none appears, install the adapter or laptop manufacturer's Bluetooth driver. Other adapters can share the same driver package, so avoid deleting shared packages.

### Realtek dongles (TP-Link UB500/UB600, ASUS BT500 and similar)

These dongles start without firmware; Windows' driver normally loads it. With WinUSB, the streamer loads it itself from the `realtek` folder next to the exe. The app offers to download the matching files from the Linux firmware collection into that folder (`rtl_bt`), with `.bin` dropped from the names.

- The log shows `USB dongle vvvv:pppp.` and then `Realtek dongle: loading firmware from ...`.
- If the files are missing or damaged, the streamer asks before downloading them from the Linux firmware collection (gitlab.com/kernel-firmware, under 100 KB). Downloads are checked for Realtek's file signatures before use. To fetch them ahead of time: `lhdc_streamer.exe --get-firmware`.
- Rebranded sticks (TP-Link, ASUS, Edimax and other vendor IDs) are assumed to be RTL8761BU, which is the chip in almost all of them.
- If a dongle needs a different chip's file, use `--realtek-pid` with the Realtek product ID from BTstack's table, e.g. `--realtek-pid 8771`.
- Not tested on a real Realtek dongle yet. The CSR dongle (`0a12:0001`) is untouched by this.
- RTL8761CU chips are recognised by asking the chip for its revision, and get `rtl8761cu_fw`. If the firmware download fails, send me the log.

## Troubleshooting

- **"LHDC v5 is not offered" and the codec list shows `LHDC v3/v4`**: the earbuds' firmware only has the older LHDC version. Update the firmware in HeyMelody. LHDC v3/v4 isn't supported here because Google's open-source encoder covers v5 only.
- **"Starting Bluetooth on the USB dongle..." then nothing**: the dongle isn't on WinUSB (redo Zadig), or it needs firmware that Windows normally loads. Realtek-based dongles get their firmware from the `realtek` folder (see Realtek dongles); keep that folder next to the exe. CSR8510-based dongles and many Broadcom/Cypress ones need no firmware. Tell me your dongle model and the `USB dongle` line from the log if this happens.
- **Pairing fails**: the earbuds may remember an old pairing with this dongle from when Windows used it. Put them in pairing mode again and run with `--pair`.
- **Choppy audio**: try `--bitrate 900` or `--bitrate 500`. Move the dongle away from USB 3 ports and cables (a short USB 2 extension cable helps a lot, because USB 3 interferes with 2.4 GHz). The `[stats]` line every 10 s shows dropped packets.
- **Headphones do not support the configured capture rate.** Set `rate=48000` in `lhdc_prefs.ini` and restart. Use `rate=96000` only if the headphones offer 96 kHz in LHDC mode.

## Since v0.9.0

- Noise control modes fixed for Buds Pro 2 (transparency now works; strong, medium, light and smart levels).
- The keyboard volume keys control the buds while they stream (Preferences menu to turn off).
- One silent notification when the buds connect, none on disconnect.

## What's new in v0.9

- MediaTek Bluetooth (MT7921/7922/7925, including many built-in cards) and Realtek RTL8761CU support. The MT7925 is tested; the other chips are not.
- Bluetooth adapter list in the tray and `--list-dongles`; choose which one to use.
- Built-in (combined) adapters on WinUSB are now found.

## What's new in v0.8

- Headphones history: every connected pair is remembered and listed in the menu; click to switch. Preferred headphones connect first.
- No more built-in "Buds" name filter: the first start searches and lets you pick (tray menu, or keys 1-9 in the console).
- Preferences saved in `lhdc_prefs.ini` (codec order, bitrate, volume mode, capture device, auto search), editable from the tray. `lhdc_device.txt` is migrated automatically.

## Microphone and calls

Not supported. The streamer only plays (A2DP), so a call app on the PC uses the PC's own microphone while the buds keep LHDC quality. That is usually the better-sounding setup.

The bad sound in "call mode" on Windows comes from the Bluetooth hands-free profile (HFP). While the microphone is open, the whole link switches to a narrow voice codec: CVSD (8 kHz) or at best mSBC (16 kHz), in both directions. Music and call audio then sound like a phone call. That is a limit of classic Bluetooth, not of a driver. Adding HFP here would give the same result.

Bluetooth LE Audio (LC3) fixes this, with stereo and a microphone at up to 32 kHz at the same time. That needs a dongle with LE Audio support and headphones that support it, and it would be a separate big piece of work.

## What's new in v0.7

- Missing Realtek firmware is offered for download (with a prompt), or fetched with `--get-firmware`.
- **Check for updates** in the tray (and a quiet check at startup) against the GitHub releases. The repository is private, so the check uses the GitHub CLI (`gh`) when the anonymous check can't see it; otherwise it opens the releases page.

## Updating the headphones' own firmware

Use the HeyMelody app on a phone. The dongle is only the radio; OnePlus's update protocol and files aren't public, and a wrong guess could leave the buds unusable. The update stays on the buds, so the PC connection uses it too.

## What's new in v0.6

- Realtek dongles: firmware loading (RTL8761B/BU), so a TP-Link UB500/UB600-class stick works on WinUSB.
- Pairing menu in the tray: search, pick other headphones, forget. Also as `--send scan | devices | connect ADDR | forget`.
- The headphones' name is remembered.

## What's new in v0.5

- Tray icon with status, menu, notifications, and Start with Windows.
- More `--send` commands: `bitrate auto|400|500|900|1000`, `reconnect`, `autostart on|off`, `quit`.
- Only one copy runs at a time.

## What's new in v0.4

- Buds control channel: battery, noise control, hi-res codec, game mode, firmware (`--send`, keys, .bat launchers, `lhdc_status.txt`).
- With hi-res on, the buds offer 96 kHz and 1000 kbps. The adaptive bitrate starts at 500 kbps and backs off from failed climbs.

## What's new in v0.3

- Own buds volume: the **LHDC buds** slider in the Volume Mixer drives the buds' amplifier (absolute volume), and the buds' volume gesture moves it back.
- `--meter`, `--volume`, `--max-bitrate` (experimental).
- Fix: adaptive bitrate now steps down while the radio stays congested (before, it could stay stuck at the top rate while dropping packets).

## What's new in v0.2

- The earbuds' touch controls (play/pause, next, previous) press the Windows media keys.
- Auto-reconnect: take the buds out of the case and they connect again.
- Workarounds for clone CSR8510 dongles (outgoing search/connect).
- Launchers: Start.bat, Start in background.bat, Stop.bat, Pair and start.bat.

## Known limitations

- No microphone / calls (that would need HFP, which is a separate profile).
- Latency is roughly 100–200 ms: fine for music, video may be slightly out of sync.
- Stereo only. Windows converts the playback device to the configured capture rate, and the Bluetooth link uses that same rate.

## Building from source

With MinGW (WinLibs) and CMake installed: run `source\build.bat`. It builds and copies `lhdc_streamer.exe` here. Run `source\package.bat` to build the Windows installer and portable ZIP. Both include the setup guide and third-party notices. Firmware (Realtek, MediaTek, Intel) downloads automatically on demand.

Other options:


Windows: Visual Studio 2022 with *Desktop development with C++*. Open this folder (CMake project) and build `lhdc_streamer`. Or use MSYS2/MinGW: `cmake -B build -G "MinGW Makefiles" && cmake --build build`.

Linux cross-compile: `cmake -B build-win -DCMAKE_TOOLCHAIN_FILE=mingw-toolchain.cmake -DCMAKE_BUILD_TYPE=Release && cmake --build build-win`

Host tests (Linux/macOS): see `test/test_lhdc.c`. They cover codec negotiation, header layout, and encoder bitrate and packet sanity.

## Where the parts come from

- **LHDC v5 encoder**: `third_party/lhdcv5-encoder`, WillyBilly06's C99 port of the Rust LHDC v5 encoder in Android 17 (AOSP, Apache-2.0). The porter reports bit-exact output against the Rust original. I did not re-run that comparison.
- **Codec negotiation and packet format**: follows PipeWire's `a2dp-codec-lhdc.c` (MIT) and the AOSP Bluetooth stack.
- **MediaTek firmware loading** (`src/mtk_fw.c`): follows the Linux driver `btmtk.c` (ISC license, Copyright (C) 2021 MediaTek Inc.).
- **Bluetooth stack**: `third_party/btstack`, BTstack by BlueKitchen GmbH. **Free for non-commercial use only**; see its LICENSE.
- LHDC is a Savitech technology. This project is for personal interoperability use. Commercial products that advertise LHDC need Savitech's licensing and certification.
