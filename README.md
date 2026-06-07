# ESPSECCAM

**Low-cost, battery-powered ESP32-CAM security camera with Telegram control, PIR motion wakeup, role-based permissions, runtime WiFi setup, deep-sleep scheduling, and sunrise/sunset based auto-flash logic.**

ESPSECCAM is a functional embedded security camera prototype designed for a real deployment scenario. The project combines firmware, electronics, power management, wireless provisioning, access control, sensor integration, and a custom 3D-printed enclosure.

## Current Status

Functional prototype, Mark III enclosure.

- ESP32-CAM image capture with OV2640
- Telegram photo sending and remote commands
- PIR motion detection on GPIO14
- Deep-sleep wake strategy with fixed online windows at 09:00 and 21:00
- Short PIR wake behavior for motion-triggered photos
- WiFi setup portal via temporary access point `ESPSECCAM-Setup`
- Role-based Telegram access: Command, Notify, Audit
- Runtime user and location configuration
- Sunrise/sunset based auto-flash using configurable latitude and longitude
- Persistent settings via ESP32 Preferences/NVS
- Mark III screwless PCB retention in a 3D-printed enclosure

## Why this project exists

The goal is not only to make an ESP32-CAM take pictures. The project is treated as a small real embedded system: configurable, power-aware, maintainable, and suitable for a real user. This makes design decisions such as setup flow, lockout prevention, power behavior, mechanical assembly, and access control part of the engineering scope.

## System Architecture

```mermaid
flowchart LR
    B[2x18650 Battery Shield] -->|5 V| E[ESP32-CAM]
    P[PIR Sensor] -->|GPIO14 wake/trigger| E
    E -->|WiFi| R[Router]
    R --> T[Telegram Bot]
    T --> U[Command / Notify / Audit Users]
    E -->|Temporary AP| W[Setup Portal: ESPSECCAM-Setup]
```

## Documentation

The detailed engineering documentation is available in [`docs/engineering-documentation.md`](docs/engineering-documentation.md).

## Repository safety

The Telegram Bot Token should not be committed. The intended final structure is:

```text
firmware/include/secrets.h          # local only, ignored by Git
firmware/include/secrets.example.h  # public placeholder file
```

## Planned improvements

- Clean runtime battery test with stable always-on router
- Further PIR sensitivity tuning and field-of-view limiting
- More robust WiFi failure handling with `AUTO_PORTAL_ON_WIFI_FAIL = false`
- Improved firmware modularization
- Optional KiCad PCB revision
- Add assembly instructions for the Mark III enclosure, covering screwless PCB mounting, battery retention, and wall installation.
