# ESPSECCAM

Battery-powered ESP32-CAM security camera prototype with Telegram control, PIR motion wakeup, deep sleep, runtime Wi-Fi setup, role-based access control, sunrise/sunset-based flash control, multilingual Telegram messages, and a custom 3D-printed enclosure.

ESPSECCAM started as a simple ESP32-CAM Telegram camera and developed into a more complete embedded prototype. The project combines firmware, electronics, power management, wireless setup, access control, sensor integration, and mechanical design.

## Current Status

Functional Mark III prototype.

* ESP32-CAM image capture with HDF3M camera module
* Telegram photo sending and remote commands
* Telegram interface with English, German, and Spanish user messages
* English main commands with German and Spanish command aliases
* PIR motion detection on GPIO14
* PIR output verified at approximately 3.3 V
* Deep-sleep wake strategy with fixed online windows at 09:00 and 21:00
* Short PIR wake behavior for motion-triggered photos
* Wi-Fi setup portal through temporary access point `ESPSECCAM-Setup`
* Role-based Telegram access: Command, Notify, Audit
* Runtime user and location configuration
* Sunrise/sunset-based auto-flash using configurable latitude and longitude
* Persistent settings using ESP32 Preferences/NVS
* Mark III 3D-printed enclosure with screwless PCB positioning and screw-supported battery/wall mounting

## Why this project exists

The goal was not just to make an ESP32-CAM take a picture. I wanted to build a small embedded system that could realistically be installed, configured, maintained, and used by non-technical users.

That led to design decisions that go beyond the basic camera example:

* the device should normally sleep instead of staying online all day;
* Wi-Fi and user settings should be configurable without reflashing;
* Telegram should provide a simple user interface;
* user-facing messages should be understandable for the actual users;
* unauthorized access attempts should be rejected and auditable;
* the enclosure should support real installation, battery retention, and repeatable assembly.

## System Architecture

```mermaid
flowchart LR
    B[2x18650 Battery Shield] -->|5 V| E[ESP32-CAM]
    P[PIR Sensor] -->|GPIO14 wake/trigger| E
    E -->|Wi-Fi| R[Router]
    R --> T[Telegram Bot]
    T --> U[Command / Notify / Audit Users]
    E -->|Temporary AP| W[Setup Portal: ESPSECCAM-Setup]
```

## Repository Structure

```text
.
├── docs/
│   ├── ESP32_Security_Camera.pdf
│   └── images/
├── firmware/
│   └── ESPSECCAM/
│       └── ESPSECCAM.ino
├── hardware/
│   └── enclosure/
│       └── CAD/
├── LICENSE
└── README.md
```

## Documentation

The full engineering documentation is available here:

[`docs/ESP32_Security_Camera.pdf`](docs/ESP32_Security_Camera.pdf)

It covers the requirements, system architecture, hardware design, power considerations, enclosure iterations, firmware architecture, Telegram interface, Wi-Fi setup portal, validation observations, and future improvements.

## Firmware

Main firmware file:

```text
firmware/ESPSECCAM/ESPSECCAM.ino
```

The public firmware contains a placeholder Telegram bot token:

```cpp
const char* TELEGRAM_BOT_TOKEN = "PASTE_YOUR_TELEGRAM_BOT_TOKEN_HERE";
```

Before flashing the device, replace this placeholder locally with your own bot token. Do not commit real bot tokens, Wi-Fi passwords, private chat IDs, or private screenshots.

The setup portal password is also intentionally stored as a placeholder in the public version:

```cpp
const char* WIFI_SETUP_AP_PASSWORD = "CHANGE_ME_SETUP_AP_PASSWORD";
```

## Telegram Language Support

The Telegram user interface supports three languages:

```text
/language en
/language de
/language es
```

English is the default language. German and Spanish can be selected at runtime. The selected language is stored in ESP32 Preferences/NVS, so it is kept across resets and deep-sleep cycles.

The firmware uses English as the main public command set, while German and Spanish aliases are supported for practical use.

## Telegram Commands

| Main Command                | German / Spanish Aliases            | Purpose                                                                                       |
| --------------------------- | ----------------------------------- | --------------------------------------------------------------------------------------------- |
| `/help`                     | `/hilfe`, `/ayuda`                  | Show available commands                                                                       |
| `/whoami`                   | -                                   | Show the sender's Telegram chat ID                                                            |
| `/photo`                    | `/foto`                             | Capture and send a manual photo                                                               |
| `/status`                   | `/estado`                           | Show wake cause, Wi-Fi state, camera state, flash mode, users, location, and next wake window |
| `/flash auto`               | `/blitz auto`, `/luz auto`          | Enable automatic flash control based on sunrise/sunset calculation                            |
| `/flash on`                 | `/blitz ein`, `/luz encendida`      | Force flash on                                                                                |
| `/flash off`                | `/blitz aus`, `/luz apagada`        | Force flash off                                                                               |
| `/sleep on`                 | `/schlaf ein`, `/dormir activar`    | Enable deep-sleep behavior                                                                    |
| `/sleep off`                | `/schlaf aus`, `/dormir desactivar` | Keep the device online for testing or maintenance                                             |
| `/language en`              | -                                   | Set the Telegram interface language to English                                                |
| `/language de`              | `/sprache de`                       | Set the Telegram interface language to German                                                 |
| `/language es`              | `/idioma es`                        | Set the Telegram interface language to Spanish                                                |
| `/wifi setup`               | -                                   | Request Wi-Fi setup on the next suitable wake                                                 |
| `/wifi portal`              | -                                   | Restart and open the setup portal immediately                                                 |
| `/wifi cancel`              | -                                   | Cancel a pending Wi-Fi setup request                                                          |
| `/wifi forget`              | -                                   | Start Wi-Fi credential deletion flow                                                          |
| `/confirm_wifi_forget`      | -                                   | Confirm Wi-Fi deletion and restart into setup mode                                            |
| `/users list`               | -                                   | List configured command, notify, and audit users                                              |
| `/users add <role> <id>`    | -                                   | Add a command, notify, or audit user                                                          |
| `/users remove <role> <id>` | -                                   | Remove a user from a role                                                                     |
| `/location show`            | -                                   | Show the configured latitude and longitude                                                    |
| `/location set <lat> <lon>` | -                                   | Update the location used for sunrise/sunset calculation                                       |

## Hardware

Main components:

* ESP32-CAM AI Thinker
* HDF3M camera module
* PIR motion sensor connected to GPIO14
* On-board flash LED on GPIO4
* 2x18650 battery shield with regulated 5 V output
* Buffer capacitance on the 5 V rail
* Compact stripboard prototype
* Custom Mark III 3D-printed enclosure

The CAD files for the enclosure are stored in:

```text
hardware/enclosure/CAD/
```

The current Mark III design keeps the lightweight PCB positioning simple, while screws are still used where they make mechanical sense: battery retention and wall mounting.

## Notes on Power Management

The device is designed around active-time reduction. Wi-Fi connection, HTTPS communication, image capture, Telegram upload, and setup portal operation dominate the energy consumption.

For this reason, the firmware normally returns to deep sleep and only wakes for planned online windows or PIR-triggered photo events. The setup portal is kept time-limited and should not open automatically after every motion event.

## Measured Behaviour and Known Limitations

Battery life depends strongly on the operating mode, Wi-Fi connection time, and the number of captured images. In practical testing, the camera typically operated for approximately **two and a half days under light usage**. With frequent image requests or repeated motion-triggered wake-ups, battery life can drop to **less than two days**.

The scheduled wake-up windows, for example at 09:00 and 21:00, currently rely on the ESP32 internal sleep timer. Since the internal timer is not intended as a precise long-term clock, the wake-up time is only approximate. During testing, the largest observed timing drift was approximately **49 minutes**.

This limitation does not affect manual Telegram control or PIR-triggered operation, but scheduled wake windows should currently be understood as approximate availability periods rather than exact times.

Possible future improvements include periodic NTP resynchronization after wake-up, reduced Wi-Fi connection time, more systematic current measurements, and the use of an external RTC module for more accurate long-term scheduling.


## Prototype Notes

This is a practical prototype, not a certified commercial security product. The current design focuses on embedded system integration, low-power behavior, runtime configurability, access control, and mechanical prototyping.

The current firmware uses placeholder credentials in the public repository. Real deployment values such as bot tokens, Wi-Fi credentials, private chat IDs, and setup passwords must be inserted locally and must not be committed.

## Planned Improvements

* Controlled battery runtime test with a stable always-on router
* Further PIR sensitivity and field-of-view tuning
* Additional current measurements during active, upload, and deep-sleep states
* More detailed Mark III assembly instructions
* Optional KiCad PCB revision if the design is reproduced multiple times
* Refine Telegram message wording or command aliases if real-use feedback suggests it

## License

This project is released under the MIT License.
