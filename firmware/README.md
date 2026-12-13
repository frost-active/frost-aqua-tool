# FROST Aqua firmware (1.0 architecture)

Production firmware architecture for FROST Aqua on the ESP32-C3. The design is
described in the architecture document (FROST Aqua firmware architecture); this
folder is the matching ESP-IDF project.

Status: **architecture skeleton**. It builds with zero warnings on ESP-IDF
v5.3.1 and the domain core passes its host tests, but it has **not run on a
board yet**. Firmware 0.3.1 (`aqua-firmware-idf`) stays the bench firmware
until this one passes the hardware checklist below.

## Layout

```
firmware/
  main/                 application layer: app_main (composition root), app task, ui task
  components/
    aqua_bsp/           pins, LED chain map, board revision (Kconfig "FROST Aqua board")
    aqua_core/          domain core, pure C, no ESP-IDF includes (host-tested)
    drv_ws2812/         RMT driver with frame current limiter
    drv_ir/             IR sensor: edge ISR + debounce timer
    drv_buzzer/         LEDC tone sequencer (ported from 0.3.1 sound.c)
    svc_events/         event bus: static per-task queues, overflow counters
    svc_storage/        versioned CRC blobs in NVS, coalesced writes, event log partition
    svc_time/           monotonic + wall clock, POSIX TZ, sync state
    svc_health/         reset reason, boot-loop guard, fault ring, monitor task
    svc_ota/            A/B update with SHA-256 check and rollback confirm
    comm_protocol/      NDJSON framing, access levels, command dispatch (only JSON user)
    comm_ble/           NimBLE GATT, LE Secure Connections bonding, pairing window, OTA channel
    comm_usb/           USB Serial/JTAG transport
    cjson/              cJSON (MIT), bundled
  test/host/            unit tests for aqua_core (any PC, no ESP-IDF needed)
  partitions.csv        4 MB layout: 2 x 1.75 MB app slots, event log, core dump
  sdkconfig.defaults           development build
  sdkconfig.defaults.release   production additions (secure boot, flash encryption)
```

## Build

```
cd firmware
idf.py set-target esp32c3
idf.py build
idf.py -p COM8 flash monitor
```

The first flash must write the whole image (bootloader, partition table,
otadata), because the partition table differs from 0.3.1. Config saved by
0.3.1 is imported automatically on first boot.

## Host tests

```
cmake -S firmware/test/host -B build/host
cmake --build build/host
ctest --test-dir build/host --output-on-failure
```

## Protocol

Backward compatible with the 0.3.x JSON lines (same BLE UUIDs and commands).
New in v2: `"id"` request ids echoed in replies, stable error `"code"`s,
`get_info`, `get_diag`, `get_history`, `ota_begin` / `ota_data` / `ota_end`.
Changing settings over BLE needs a bonded phone: lift and return the bottle
3 times within 10 s to open a 2-minute pairing window (a unit with no bonds
opens it for 2 minutes after boot). USB always has full access.

## Before this replaces 0.3.1 (hardware checklist)

- [ ] Flash on the Aqua board, check boot log, LED chase, IR edges, sounds
- [ ] Pair from the desktop tool and the phone app; check writes fail unpaired
- [ ] OTA over USB and BLE, then force a crash in the new image and confirm rollback
- [ ] 72 h soak: heap minimum, stack high-water marks, no watchdog resets
- [ ] Confirm the PCB items in the doc: GPIO8 pull-up, WS2812 data level, speaker current
