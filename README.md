# ESP32 OTA rollback lab

A classic ESP32 DevKit hosts its own WPA2 network. Upload an application image over Wi-Fi, watch the bootloader switch partitions, then see the board either confirm the new image or return to the last working one. A serial heartbeat reports the version, slot and uptime. Only the first installation uses USB flashing.

## What you need

An ESP32 board with **4 MB flash**, USB data cable, a Wi-Fi capable computer, curl, and ESP-IDF **5.4.2**. This lab layout uses the full 4 MB. Use a development board whose current firmware and data you can replace.

## Build three images

In an ESP-IDF terminal at the repository root:

```sh
idf.py -B build-stable -D LAB_VARIANT=stable build
idf.py -B build-faulty -D LAB_VARIANT=faulty build
idf.py -B build-candidate -D LAB_VARIANT=candidate build
idf.py -B build-stable -p PORT flash monitor
```

Replace PORT with the board's port. New installations start at factory. Flashing the stable project includes the initial OTA data partition. The **Firmware** workflow also produces a separate artifact for each variant: `merged-binary.bin` for USB installation at offset 0 and `ota_lab.bin` for network updates.

## Observe rollback and acceptance

Join **ESP32-OTA-Lab** using the per-device password printed on serial. Keep the serial monitor open. Use the printed IP if it differs from 192.168.4.1. On Windows use `curl.exe` for the following commands.

```sh
curl http://192.168.4.1/status
curl --fail-with-body --data-binary @build-faulty/ota_lab.bin http://192.168.4.1/update
```

The HTTP acknowledgement means the image was written and selected. Follow the serial sequence: `2.0.0-faulty` boots, reports an injected self-test failure, then `1.0.0` resumes its heartbeat. Reconnect to the lab Wi-Fi after the reboot. Query status again and check the running slot. Next try the healthy candidate:

```sh
curl --fail-with-body --data-binary @build-candidate/ota_lab.bin http://192.168.4.1/update
```

Look for `Self-test passed; image confirmed` and a `2.0.0-candidate` heartbeat. Reset the board and verify the candidate persists. Upload the faulty image once more to demonstrate rollback to the **confirmed candidate** in the other OTA slot. The bench expectations here describe the demo procedure.

## Automated tests

Run the handler and boot-policy tests from the repository root:

```sh
gcc -std=c11 -Wall -Wextra -Werror -Itests/fakes -Imain tests/test_update.c main/ota_update.c -o test_update
./test_update
```

The host suite sends fragmented reads into the production upload handler and records HTTP replies, bytes written, handle cleanup, partition selection and restart. It injects failures at receive, write, final verification, descriptor lookup and boot selection. Boot tests distinguish factory, confirmed and trial images and exercise confirmation and rollback errors. The HTTP, flash and reboot calls are test doubles. Use the board procedure above to exercise the physical reset and bootloader.

CI also checks each variant's application digest, version, partition table checksum, flash bounds, slot capacities and byte-for-byte factory payload. To check a local build:

```sh
idf.py -B build-stable merge-bin
python tests/check_image.py build-stable stable
```

## Update design

The flash layout reserves a factory recovery image, two 1344 KiB OTA slots and redundant OTA state sectors. The HTTP handler streams into the inactive slot, validates the image and project name, and only then selects it. A short body, a timeout or an invalid image leaves the current boot target in place. During a trial boot, the device initializes NVS, Wi-Fi and the HTTP service before confirmation. The faulty build exercises the explicit rejection path. Bootloader rollback also covers an unconfirmed image that resets.

This is a local bench updater. Upload access is available to the client joined to the lab AP. The WPA2 key is printed on USB and saved in NVS. Image integrity and project checks do not establish publisher identity. A production deployment needs an authenticated update policy and signed firmware.

[ESP-IDF OTA and rollback](https://docs.espressif.com/projects/esp-idf/en/v5.4.2/esp32/api-reference/system/ota.html)
