# Aunex Sense Attendance Device

Aunex Sense is ESP32-S3 firmware for a standalone fingerprint attendance terminal. It reads employee assignments from the Aunex device API, matches fingers with an AS608-compatible fingerprint sensor, records Masuk/Pulang attendance events locally, and sends queued events when the network is available.

The device uses a 320 × 240 color LCD with an LVGL interface, two physical buttons, an onboard RGB LED, a fingerprint reader, Wi-Fi, and an I²C real-time clock. The display and button prompts are in Indonesian. The UI concept is also available as [docs/design/aunex-sense-design.html](docs/design/aunex-sense-design.html); the running interface is implemented in `components/ui`.

## Capabilities

- Match fingerprints against templates stored in the sensor.
- Display the employee identity and let the employee confirm or change the suggested attendance direction.
- Save attendance events to LittleFS before attempting network delivery, so Wi-Fi outages do not discard punches.
- Synchronize the employee roster and enrollment/deletion results with the Aunex API over HTTPS.
- Enroll fingerprints from a server-assigned roster slot using the device buttons.
- Keep local time with an I²C RTC and update it from SNTP after Wi-Fi connects.
- Show network, queued-event, and rejected-token state on the display.
- Configure Wi-Fi and the device token through the serial console.
- Open a device information screen by holding **Pulang** for three seconds.

## Repository structure

```text
.
├── CMakeLists.txt                 ESP-IDF project entry point
├── sdkconfig.defaults             Default ESP32-S3, display, network, and memory settings
├── version.txt                    Firmware semantic version source
├── partitions.csv                 OTA slots, NVS, LittleFS, and coredump layout
├── dependencies.lock              Resolved ESP-IDF Component Manager dependencies
├── main/
│   └── attendance-device.c        Boot orchestration and main attendance/enrollment loop
├── components/
│   ├── board/                     LCD, SPI display setup, GPIO map, RGB LED
│   ├── fingerprint/               UART protocol and AS608 fingerprint operations
│   ├── net/                       Wi-Fi provisioning, API sync, roster and report cache
│   ├── storage/                   Durable attendance event queue on LittleFS
│   ├── timekeeper/                I²C RTC, UTC clock, and WIB display timezone
│   └── ui/                        LVGL screens, status, prompts, and fingerprint artwork
├── docs/design/
│   └── aunex-sense-design.html    Browser-viewable UI design reference
└── managed_components/            Downloaded dependencies (generated; not tracked)
```

### Component responsibilities

| Component | Responsibility |
| --- | --- |
| `main` | Initializes subsystems, checks sensor/roster consistency, routes button input, and runs attendance and enrollment flows. |
| `board` | Initializes the ILI9341 SPI display through the ESP-IDF LVGL port and drives the single-pixel addressable LED. Pin assignments live in `components/board/include/board.h`. |
| `fingerprint` | Communicates with the sensor over UART1 at 57,600 baud; searches, enrolls, checks, and deletes templates in slots 0–127. |
| `storage` | Appends attendance records to `/data/events-v2.bin`, fsyncs writes, tracks upload state, and compacts old synced records. |
| `net` | Stores configuration in NVS, manages station-mode Wi-Fi and serial commands, caches the roster and enrollment reports, and runs HTTPS synchronization. |
| `timekeeper` | Reads and writes the I²C RTC at address `0x68`, keeps the system clock in UTC, and configures display/local date handling for WIB (UTC+7). |
| `ui` | Draws the idle clock, scanning, identity confirmation, result, enrollment, and status screens with LVGL. |

## Runtime design and flow

### Startup

1. Initialize the LCD, RGB LED, UI, and two pull-up buttons.
2. Mount LittleFS at `/data` and load the cached roster and pending enrollment/deletion reports.
3. Read the RTC. If its clock-stopped flag is set or it cannot be read, attendance is blocked until SNTP provides valid time.
4. Initialize the fingerprint sensor. If it does not respond, show a sensor error and stop the application loop.
5. Reconcile enrollment/deletion reports left in an in-progress state by checking the assigned sensor slot.
6. Start Wi-Fi, serial provisioning, and the sync task. If credentials are stored, Wi-Fi reconnects with backoff; otherwise the device waits for provisioning.

### Attendance punch

1. The idle screen displays the current WIB time and date, plus network/token/queue status.
2. The sensor searches for a finger. If a sensor slot matches an active roster entry, the employee name and ID are shown.
3. The direction is suggested from the employee’s most recent local event: first punch of a day suggests **Masuk**, then direction alternates. A second punch within two minutes is blocked with a duplicate warning. Press **Masuk** to force Masuk or **Pulang** to force Pulang; if neither is pressed during the three-second confirmation window, the suggestion is recorded.
4. A valid punch is appended and fsynced to LittleFS before the success screen appears. Events have a generated ID, employee ID, sensor slot, type, UTC timestamp, and pending/synced/rejected state.
5. The sync task uploads queued events when Wi-Fi, a device token, and valid time are all available. Each event result is tracked independently; rejected events retain the server reason locally. Network errors retry with backoff.

Punching can continue while Wi-Fi is offline as long as the device has a valid clock. Queued events are sent after connectivity and credentials return. The displayed connection state is separate from the stored event queue.

### Fingerprint enrollment

Enrollment work is driven by the server roster, not by entering a new employee on the device:

1. An administrator creates or assigns a pending enrollment in Aunex so the device receives the employee ID, display name, admin flag, and sensor slot.
2. From idle, hold **Masuk** for three seconds to open the enrollment menu. When an active admin template exists, the device asks for an admin fingerprint first. The first-admin bootstrap path is available when there is no active admin template and a pending admin enrollment exists.
3. Tap **Masuk** to move to the next pending person. Hold **Masuk** for one second to select the displayed person. Press **Pulang** to leave the menu.
4. Follow the screen to place, lift, and place the same finger again. The sensor creates and stores a template in the assigned slot.
5. The result is durably queued for the API. If power is lost during enrollment, the device checks the slot at startup and finishes the pending report. Failed or successful reports are retried when synchronization is available.

For a roster entry marked pending deletion, the device deletes its local sensor template and reports the result. If an active roster entry’s template is missing, the device warns that it should be revoked and reassigned in Aunex.

### Screen and visual design

The interface is a compact 320 × 240 LVGL display with a black background, white primary text, muted gray secondary text, and thin charcoal separators. Blue marks scanning and Pulang, green marks successful Masuk, amber indicates warnings, and red indicates errors. The idle view prioritizes a large clock and date; transaction views prioritize employee identity, direction, and a short-lived result. Fingerprint ridge artwork is compiled into the firmware from `components/ui/fonts/fingerprint_assets.*`.

The HTML design file is a standalone visual reference. It is not a web application and is not part of the device runtime.

## Hardware and pin map

The current pin map is defined in `components/board/include/board.h`:

| Signal | ESP32-S3 GPIO | Notes |
| --- | ---: | --- |
| Display SPI SCK / MOSI / MISO | 12 / 11 / 13 | SPI2, ILI9341 display |
| Display CS / DC / reset / backlight | 10 / 9 / 14 / 21 | 320 × 240 display |
| Masuk button | 7 | Active low, internal pull-up |
| Pulang button | 8 | Active low, internal pull-up |
| Fingerprint UART TX / RX | 17 / 18 | UART1, connect to sensor RX / TX respectively |
| RTC I²C SDA / SCL | 4 / 5 | 100 kHz, device address `0x68` |
| Onboard RGB LED | 48 | Single addressable LED |

The firmware expects an ESP32-S3 dev board with octal PSRAM, an ILI9341 SPI LCD, an AS608-compatible UART fingerprint sensor, two buttons, and a compatible I²C RTC. Confirm your specific board’s pin availability and electrical levels before wiring peripherals.

## Build and flash

This is an ESP-IDF CMake project. Install ESP-IDF and its Python/toolchain dependencies using Espressif’s setup instructions, then use an ESP-IDF terminal with `IDF_PATH` configured. The component manifests and `dependencies.lock` supply the external components.

From the repository root:

```bash
idf.py set-target esp32s3
idf.py build
idf.py -p <PORT> flash monitor
```

Replace `<PORT>` with the serial port for the board, such as `COM5` on Windows or `/dev/ttyUSB0` on Linux. The custom partition table includes two 4 MiB OTA application slots, a LittleFS `storage` partition, and a 1 MiB flash `coredump` partition. The configured flash size is 16 MiB. `sdkconfig` is a local generated configuration and is ignored; tracked defaults are in `sdkconfig.defaults`.

Current partition table:

| Name | Type | Subtype | Offset | Size |
| --- | --- | --- | ---: | ---: |
| `nvs` | data | nvs | `0x009000` | `0x006000` |
| `otadata` | data | ota | `0x00F000` | `0x002000` |
| `phy_init` | data | phy | `0x011000` | `0x001000` |
| `ota_0` | app | ota_0 | `0x020000` | `0x400000` |
| `ota_1` | app | ota_1 | `0x420000` | `0x400000` |
| `storage` | data | littlefs | `0x820000` | `0x6E0000` |
| `coredump` | data | coredump | `0xF00000` | `0x100000` |

Changing from the previous table reduces LittleFS from 8 MiB to 7 MiB and allocates its former top 1 MiB to coredumps. Treat deployment of this table as erasing all locally queued attendance events, cached roster entries, and pending enrollment/deletion reports: the LittleFS partition geometry changes, and the firmware formats it if mounting fails. Sync queues before flashing the new partition table.

## Provisioning and serial console

The device starts an ESP-IDF UART console at **115200 baud** with the prompt `device>`. Wi-Fi SSID/password and the API device token are stored in NVS namespace `devicecfg`; credentials are not printed by the firmware.

```text
wifi_set <ssid> [password]    Save Wi-Fi and connect
wifi_clear                    Remove saved Wi-Fi credentials
token_set <token>             Save device API token and resume sync
token_clear                   Remove the token
net_status                    Print Wi-Fi, time, token, queue, and IP state
sync_now                      Request a full roster and queue sync
help                          List console commands
```

`storage_clear confirm` removes the local event, roster, and report files. `fp_clear confirm` erases all templates in the fingerprint sensor. These commands are destructive factory/service operations; they are not part of normal attendance flow.

## API integration

The firmware uses the fixed HTTPS base URL `https://aunex-api.aun.co.id`. Requests carry the configured device token in the `Authorization` header. Sync is gated on Wi-Fi connectivity, a non-empty token, and valid time.

### Roster fetch

`GET /api/device/v1/sync` returns a JSON object with a `roster` array. Each entry must contain:

```json
{
  "slot": 12,
  "employeeId": "EMP-0012",
  "displayName": "Example Employee",
  "isAdmin": false,
  "status": "active"
}
```

`status` must be `pending_enroll`, `active`, or `pending_delete`; slots are unique integers from 0 through 127. The response may include `serverTime` (logged by the firmware). Invalid roster data is rejected and the prior cache is retained. The roster cache and enrollment reports are stored at `/data/roster.bin` and `/data/reports.bin`.

### Attendance upload

`POST /api/device/v1/events` sends a batch (up to 50 events initially) with `firmwareVersion` and `events`. `firmwareVersion` comes from `version.txt` through the ESP app descriptor. Each event contains `eventId`, `employeeId`, `slot`, `type` (`IN` or `OUT`), and `occurredAt` in UTC ISO-8601 form. A successful response must include `results`; result statuses `accepted` and `duplicate` mark an event synced, while `rejected` stores its reason and retains it locally.

### Enrollment result

`POST /api/device/v1/enrollments/{slot}/result` reports `employeeId`, `action` (`enrolled` or `deleted`), and a boolean `success`. These reports are saved before network delivery so a reboot or temporary outage does not silently lose the result.

The base URL and endpoint paths are compiled into `components/net/sync.c`. API changes may require firmware changes.

## Configuration and implementation notes

- `version.txt` is the single firmware version source. CMake embeds it in the ESP app descriptor; the info screen and event upload read that descriptor.
- `sdkconfig.defaults` enables ESP32-S3, 16 MiB flash, octal PSRAM, LVGL fonts, HTTPS certificate bundle, SNTP, and the custom partition table.
- `partitions.csv` allocates NVS, OTA metadata, PHY data, two OTA app slots, LittleFS storage, and the coredump partition.
- Wi-Fi credentials and the device token are saved in NVS; attendance events, roster cache, and enrollment reports are on LittleFS.
- Event timestamps are stored as UTC epoch seconds. Local display and day-boundary attendance logic use WIB (`TZ=WIB-7`).
- A 401 response marks the token rejected and pauses sending until `token_set` or a later successful token probe. The screen shows `Token Ditolak` while this state is active.
- The `build/` and `managed_components/` directories are generated and ignored by Git.

## Troubleshooting

| Symptom | Check |
| --- | --- |
| `Sensor Error` on boot | Check sensor power, common ground, and crossed UART wiring (GPIO17 to sensor RX, GPIO18 to sensor TX). |
| `Waktu Belum Sinkron` | Check RTC wiring and battery/clock state, then connect Wi-Fi so SNTP can set the RTC. Punching remains blocked until time is valid. |
| Display says offline | Run `net_status`; provision or check Wi-Fi with `wifi_set`, then confirm router access. |
| Display says token rejected | Set a valid device token with `token_set <token>`. |
| Attendance remains queued | Confirm Wi-Fi, valid time, and token; inspect the serial log for HTTP/TLS or API response errors. |
| `Template Hilang` | Revoke and reassign that employee in Aunex, then enroll the new pending assignment on the device. |
| No enrollment is offered | Run `sync_now`, confirm the server has a pending assignment, and verify admin bootstrap/admin fingerprint conditions. |
