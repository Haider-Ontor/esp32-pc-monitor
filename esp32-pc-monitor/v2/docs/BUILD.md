# Building and flashing

## Toolchain

1. Install the ESP-IDF Installation Manager (EIM):

   ```powershell
   winget install --id Espressif.EIM-CLI -e
   ```

2. Install ESP-IDF v5.5.7 for the ESP32-P4 (about 2 GB):

   ```powershell
   eim install -i v5.5.7 -t esp32p4 -n true -a true
   ```

3. Open an ESP-IDF shell:

   ```powershell
   . C:\Espressif\tools\Microsoft.v5.5.7.PowerShell_profile.ps1
   ```

**Keep the project path short**, for example `C:\dev\p4-deck`. ESP-IDF's managed components and CMake's object paths break past Windows' 260-character limit. The errors look unrelated: *loading 'CMakeFiles/rules.ninja': The system cannot find the path specified*, or *.component_hash ... does not exist*.

## Firmware

```powershell
cd firmware
idf.py set-target esp32p4        # first time only
idf.py build
idf.py -p COM12 flash monitor    # COM port of the USB TO UART connector
```

The first build downloads the managed components (LVGL 9.5, Waveshare BSP, TinyUSB, esp_lvgl_adapter) and takes several minutes.

If you change `sdkconfig.defaults`, delete `sdkconfig` (or run `idf.py fullclean`) so the new defaults apply.

### Updating without the UART cable

Once a board runs 2.2.0 or later, `build/p4_deck.bin` can go over the PC link instead: tray menu → **Update firmware…**. Boards on an older version need one UART flash first, because 2.2.0 changed the partition table to two app slots.

### VS Code

Install the **ESP-IDF** extension, point it at the EIM installation (`C:\Espressif\tools\eim_idf.json`), open the `firmware` folder, set the target to `esp32p4` and the port to the UART COM port, then use *Build, Flash and Monitor*.

## Companion

Requires the .NET 8 SDK.

```powershell
cd companion
dotnet publish -c Release -r win-x64 --self-contained false -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true -o publish
```

This produces `publish\P4Deck.exe` (about 5 MB, needs the .NET 8 Desktop Runtime). For a build with no runtime dependency, use `--self-contained true` (about 70 MB).

Debug without the board:

```powershell
publish\P4Deck.exe --selftest out
```

This writes every launcher and shortcut icon as a PNG (decoded from the exact bytes the board receives), plus `report.txt` listing the mixer sessions and output devices.
