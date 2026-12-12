# LHDC Streamer 0.9.4 private test

Use Windows, LHDC v5 earbuds, and a spare compatible USB Bluetooth dongle. The
streamer uses the spare dongle directly through WinUSB. Keep your regular
Bluetooth adapter on its current Windows driver.

## Set up the first test

1. Run the test installer or extract the entire portable ZIP to a writable
   folder. Read THIRD-PARTY-NOTICES.txt and the licenses directory.
2. Open Zadig, choose **Options > List All Devices**, and identify the spare
   USB dongle by unplugging it and seeing which entry disappears. Plug it
   back in and install **WinUSB** for that entry. The streamer's **Settings >
   Bluetooth adapter > Driver setup** window shows the exact Windows device
   instance ID for each detected adapter.
3. Put your earbuds in pairing mode. Open **Start in background.bat** or
   launch **LHDC Streamer** from the Start menu. If your adapter needs
   firmware, the app offers to download it from the Linux firmware collection.
4. Click the tray icon. Choose the spare dongle under **Settings > Bluetooth
   adapter**, then use **Search** in the main window. Select your earbuds and
   click **Connect**. Earbuds that contact the adapter can also appear as
   **Incoming request**, named when the streamer or Windows has a saved name.
   The window should show **Streaming** and **LHDC v5**.
5. Play audio for a few minutes. The app captures the default Windows playback
   device. Then put the buds in the case, take them out, and check if audio
   resumes. Test adapter switching after this baseline works.

If playback continues on the speakers as well, see the optional virtual audio
cable setup in README.md.

## Report a problem

Send the adapter and earbud models, what you were doing, and the relevant
lines from **Open log** in the tray. On a CSR8510 clone, try 400 kbps if
Automatic drops audio. If the log stops before **Bluetooth dongle ready**,
quit the streamer and reconnect the spare USB dongle before trying once more.

## Experimental Intel test

With the original Windows driver still installed, run the following in
PowerShell on the test laptop and record the hardware ID:

    Get-PnpDevice -Class Bluetooth -PresentOnly |
      Where-Object InstanceId -Like 'USB\VID_8087*' |
      Format-List FriendlyName,InstanceId

This build can use a built-in Intel controller with operational firmware.
It can also try loading Linux firmware on supported Intel bootloader
revisions. Cold-start loading is experimental. On a test laptop, first make
sure you can restore the original OEM Bluetooth driver. Binding the built-in Bluetooth interface to WinUSB transfers control
to the streamer, so Windows Bluetooth peripherals using that interface will
disconnect. Use the laptop's keyboard and touchpad during the test.

After selecting only that Intel Bluetooth interface in Zadig and installing
WinUSB, quit other copies of LHDC Streamer and run:

    .\lhdc_streamer.exe --probe-intel

Keep the output, including the USB hardware ID and image type. The probe only
reads the firmware state. Use the USB ID from the probe in place of
8087:XXXX to try pairing and playback:

    .\lhdc_streamer.exe --dongle 8087:XXXX

If the controller is in the bootloader, the streamer checks for a matching
firmware image in the local intel folder and offers to download it when
needed. If no supported image is found or loading fails, use the original
Bluetooth driver to initialize the controller.

To go back to Windows Bluetooth, open **Settings > Bluetooth adapter >
Driver setup**. Match the device instance ID and select **Restore to Windows**.
Confirm to quit the streamer and approve driver rollback. Restart if requested.
If Windows has no backup, use Device Manager on the same instance and choose
**Update driver > Browse my computer > Let me pick**. Select a compatible
Bluetooth driver or install the manufacturer's Bluetooth driver.
