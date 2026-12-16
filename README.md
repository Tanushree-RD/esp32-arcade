# ESP32-ARCADE — 2-Player Local Wi-Fi Gaming Console

A 100% offline, standalone 2-player multiplayer arcade running on a **DOIT ESP32 DevKit V1** (4MB Flash, 520KB SRAM). Two smartphones connect directly to the ESP32's Wi-Fi Access Point, open the lobby automatically via a DNS Captive Portal, and play 10 real-time games over WebSockets (`/ws`).

## Folder Structure

```text
iep/
├── platformio.ini          # PlatformIO config (DOIT ESP32 DevKit V1, LittleFS)
├── README.md
├── src/
│   └── main.cpp            # AP, Captive Portal, WebSocket relay & millis() timers
└── data/                   # LittleFS web assets (100% offline, zero external CDNs)
    ├── index.html          # Arcade Lobby (game voting, ready-up, live scores)
    ├── common.css          # Dark neon arcade UI & mobile touch rules
    ├── ws.js               # Shared WebSocket client, role persistence & topbar
    ├── sfx.js              # Web Audio API retro sound synthesizer
    └── games/
        ├── battleship.html # 1. Battleship (Mini 6x6)
        ├── uttt.html       # 2. Ultimate Tic-Tac-Toe
        ├── bomb.html       # 3. Bomb Pass (ESP32 millis() countdown)
        ├── memory.html     # 4. Memory Match PvP
        ├── blockblast.html # 5. Block Blast 2P (60s Score Race)
        ├── dots.html       # 6. Dots and Boxes (5x5 dots)
        ├── hockey.html     # 7. Neon Air Hockey (30Hz Canvas physics)
        ├── tron.html       # 8. Tron Lightcycles
        ├── quickdraw.html  # 9. Quick Draw (ESP32 millis() DRAW trigger)
        └── connect4.html   # 10. Connect Four
```

## Hardware & LED Feedback (GPIO 2)

- **Board:** DOIT ESP32 DevKit V1 (built-in blue LED on `GPIO 2`)
- **Slow Blink (0.7s):** Waiting for players (`0` or `1` connected)
- **Solid ON:** Both `P1` and `P2` connected
- **Fast Strobe (60ms):** Match victory, Bomb Pass explosion, or Quick Draw win/foul

## Flashing Firmware & Uploading LittleFS

### Option A: PlatformIO CLI

1. Connect your DOIT ESP32 DevKit V1 via USB.
2. Build and upload the **firmware**:
   ```bash
   pio run -t upload
   ```
3. Build and upload the **LittleFS web filesystem** (`data/`):
   ```bash
   pio run -t uploadfs
   ```
   *(If your board fails to enter bootloader mode automatically, hold the **BOOT** button when `Connecting...` appears in the terminal.)*
4. Optional serial monitor (`115200` baud):
   ```bash
   pio device monitor
   ```

### Option B: VS Code + PlatformIO IDE Extension

1. Open the `iep/` folder in VS Code.
2. Open the **PlatformIO** sidebar (`Project Tasks` -> `esp32doit-devkit-v1`):
   - Click **General -> Upload** to flash `src/main.cpp`.
   - Click **Platform -> Build Filesystem Image**, then **Platform -> Upload Filesystem Image** to flash `data/` to LittleFS.

## How to Play (2 Phones)

1. On Phone 1, connect to Wi-Fi network **`ESP32-ARCADE`** (no password).
2. The Captive Portal should open automatically. If it doesn't pop up—or if your phone warns "No Internet"—keep the Wi-Fi connection and browse to **`http://192.168.4.1/`**.
3. Phone 1 is assigned **`P1`** (Cyan). Connect Phone 2 to **`ESP32-ARCADE`** to be assigned **`P2`** (Magenta). Additional phones join as **`SPEC`** (Spectator).
4. Both players pick the same game in the lobby and tap **Ready** to launch!
