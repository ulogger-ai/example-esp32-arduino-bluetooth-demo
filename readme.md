# uLogger ESP32 Arduino Bluetooth Example

This example demonstrates how to integrate uLogger into a Bluetooth Low Energy (BLE) Arduino sketch running on an Espressif ESP32 device. The sketch logs binary debug data over BLE, and a companion Python script (`bluetooth.py`) receives the log, then publishes it to the uLogger cloud platform. When the sketch crashes, the core dump the ESP32 Arduino core saves to flash is sent the same way after the reboot.

The same example for ESP-IDF projects is in [example-esp32-bluetooth-demo](https://github.com/ulogger-ai/example-esp32-bluetooth-demo). Both use the same Python script and Bluetooth protocol.

## Prerequisites

- [Arduino IDE](https://www.arduino.cc/en/software) 2 or [arduino-cli](https://arduino.github.io/arduino-cli/), with the **esp32** boards package by Espressif Systems, version 4.0 or later (tested with 4.0.0). Earlier versions have a different Bluetooth library and do not compile this sketch.
- Python 3.9 or greater
- An ESP32, ESP32-S3, ESP32-C3 or ESP32-C6 development board with at least 4 MB of flash
- A computer with Bluetooth LE
- A [uLogger](https://www.ulogger.ai) account

---

## 1. Create Your uLogger Account

1. Go to [ulogger.ai](https://www.ulogger.ai) and create an account.
2. Log in and follow the setup instructions to create a test application.
3. After creating the application, copy the **Application ID** displayed in the web application.

---

## 2. Install the uLogger Library

Copy the `libraries/uLogger` folder of this repository into the `libraries` folder of your Arduino sketchbook (`Documents/Arduino/libraries` on macOS and Windows, `~/Arduino/libraries` on Linux), then restart the Arduino IDE.

With arduino-cli you can skip the copy and pass `--libraries libraries` when compiling, as shown in step 6.

---

## 3. Configure the Sketch

Open `uLoggerBluetoothDemo/uLoggerBluetoothDemo.ino`. All locations that require your credentials are marked with the comment pattern `ULOGGER TODO`.

### Set the Application ID

Open the `ulogger_config.h` tab and update the `APPLICATION_ID` define with the Application ID from your uLogger cloud account:

```c
// ULOGGER TODO
#define APPLICATION_ID <your_application_id>
```

### Check the Button and LED Pins

The demo button defaults to the BOOT button of the Espressif DevKit boards (GPIO0 on ESP32 and ESP32-S3, GPIO9 on ESP32-C3 and ESP32-C6). If your board differs, change `BUTTON_PIN` and `LED_PIN` at the top of `uLoggerBluetoothDemo.ino`.

---

## 4. Configure the Python Script

### Download Your MQTT Certificates

1. Log in to the uLogger web application.
2. Click **Settings** in the navigation panel.
3. Click **Download MQTT Certificate**.
4. Extract the downloaded zip file and copy the following two files into the same directory as `bluetooth.py`:
   - `certificate.pem.crt`
   - `private.pem.key`

### Set Your Customer ID

Open `bt_example.json` and update the `customer_id` and `application_id` to match the values from your uLogger cloud account. If your account uses groups, also set `group_id` to the group your device belongs to (use `0` if you are not using groups) — `bluetooth.py` reads this value to build the MQTT topics.

---

## 5. Install Python Dependencies

```bash
pip install -r requirements.txt
```

---

## 6. Build and Upload

### Arduino IDE

1. Select your board under **Tools > Board > esp32**, for example **ESP32 Dev Module**, and its serial port.
2. Leave **Tools > Partition Scheme** at **Default 4MB with spiffs**. The sketch brings its own `partitions.csv`, which replaces the layout but keeps the same space for the application.
3. Set the other **Tools** options your board needs now, before you build:
   - If the board has run other firmware before, set **Erase All Flash Before Sketch Upload** to **Enabled** for the first upload. Otherwise whatever the old firmware left in the log partition is uploaded as if it were log data.
   - Some boards and USB cables do not work at the default upload speed of 921600. If the upload fails with `A fatal error occurred: Unable to verify flash chip connection`, set **Upload Speed** to **115200**.
4. Click **Sketch > Export Compiled Binary**. This builds the sketch and saves the `.elf` file that step 7 needs under `uLoggerBluetoothDemo/build/`.
5. Click **Upload**, then open the serial monitor at 115200 baud.

Upload puts the build you exported on the board only when nothing has changed since the export. After you edit the sketch or change any **Tools** option, including the two above, the IDE builds again on the next upload, and that build no longer matches the exported `.elf` file. Click **Sketch > Export Compiled Binary** again before you upload, and repeat step 7.

### arduino-cli

```bash
arduino-cli compile --fqbn esp32:esp32:esp32 --libraries libraries --export-binaries uLoggerBluetoothDemo
arduino-cli upload --fqbn esp32:esp32:esp32 -p <serial_port> uLoggerBluetoothDemo
arduino-cli monitor -p <serial_port> --config 115200
```

Use `esp32:esp32:esp32s3`, `esp32:esp32:esp32c3` or `esp32:esp32:esp32c6` for the other chips. For the first upload to a board that has run other firmware, add `--board-options EraseFlash=all` to the upload command. If the upload fails with `A fatal error occurred: Unable to verify flash chip connection`, add `--board-options UploadSpeed=115200` to it. To set both, separate them with a comma: `--board-options EraseFlash=all,UploadSpeed=115200`.

The serial monitor shows the same log messages the sketch sends to uLogger.

---

## 7. Publish the ELF File to uLogger Cloud

The `.elf` file contains the debug symbols needed to decompress binary logs and decode core dumps on the cloud. This file must be uploaded after each build that you put on a device.

1. Download the uLogger upload client from [https://ulogger.ai/downloads.html](https://ulogger.ai/downloads.html).
2. Run it from the root of this repository. It reads `bt_example.json`, which points at `uLoggerBluetoothDemo/build/esp32.esp32.esp32/uLoggerBluetoothDemo.ino.elf`:

```bash
./ulogger-upload-<your_platform> --json bt_example.json --project_dir .
```

The folder under `build/` is named after the selected board (`esp32.esp32.esp32s3` for the ESP32S3 Dev Module, and so on). If you build for another board, update `file` in `bt_example.json` to match.

---

## 8. Transfer Logs

Once the device is running, execute the Python script which will connect over BLE, download the binary log, and upload it to the uLogger cloud:

```bash
python bluetooth.py
```

The device advertises as `uLogger ESP32`.

The script then stays connected and keeps running until you stop it with Ctrl-C. Once a minute it publishes a `heartbeat` metric for the device, which tells uLogger Cloud the device is alive, and an `rssi` metric with the signal strength in dBm that the device measures on the connection. When the device disconnects, the script scans for it and connects again.

## 9. Generate Logs

Follow the log instructions that are displayed in the serial monitor. You can generate logs and a crash by pressing the BOOT button. The board reboots after the crash and the core dump is transferred the next time `bluetooth.py` connects, which it does by itself if it is still running.

## Exploring the web platform
Now that you have successfully published logs into uLogger Cloud, lets review how to view those.

1. Click on the Hard Faults on the left navigation panel. You should see at least one crash in the list.
2. Click on the error summary text to expand entry. You should see the full stack trace and the registers.

Let's move on to see more detailed logging.
1. Click on the Debug Logs on the left navigation. You should see at least one error message in the list. Click error text to expand the log message.
2. Click on the device address in the expanded entry. This opens the Device page for your device.
3. Click **Device Logs** on that page to open the log history for that specific device. You should now see several logs captured prior to the error message and the crash.

---

## How the Arduino integration works

- **Library** — `libraries/uLogger` is an Arduino library that holds the uLogger headers and the prebuilt uLogger library for each chip (`src/esp32`, `src/esp32s3`, `src/esp32c3`, `src/esp32c6`). Its `library.properties` declares it precompiled, so the Arduino build links the one that matches the selected board.
- **Configuration** — `ulogger.h` includes `ulogger_config.h` from the sketch folder, so each sketch sets its own Application ID and debug modules.
- **Log storage** — binary logs are stored in the `ulog` partition declared in `uLoggerBluetoothDemo/partitions.csv` (`flash_driver.c`). The ESP32 Arduino core uses a `partitions.csv` in the sketch folder in place of the selected partition scheme. This one is the core's default 4 MB layout with 64 KB taken from the end of `spiffs` for the logs.
- **Pre-trigger buffer** — declared with `__NOINIT_ATTR` (`uLoggerBluetoothDemo.ino`), so it keeps its contents across the reboot that follows a panic. On the next boot uLogger writes the most recent `pretrigger_log_count` lines still in it to the `ulog` partition, whatever their level, as it does for the lines before an error-level log. It does that only after a crash: `ulogger_port_restart_was_fault()` (`ulogger_port.c`) reads the reset reason, and after a plain `ESP.restart()` only lines that meet the stored level are written. The button crash logs an error first, which writes the lines before it straight away, so this demo leaves nothing in the buffer to recover; log a line after the error to see it survive the crash. The lines are not kept through a power loss, and uLogger takes the first 36 bytes of the buffer for its own record. Recovered lines are tied to `GIT_HASH`, which a real project makes unique for every build (`git_config.h`).
- **Core dumps** — the ESP32 Arduino core is built to write a core dump to the `coredump` partition when the sketch panics. On the next boot `core_dump.c` hands it to uLogger, which adds the device and firmware identification the cloud needs.
- **Threading** — every uLogger call is made from `loop()`; the Bluetooth stack and the button interrupt post events to it (`app.h`).
- **Bluetooth** — `ble_gatt.cpp` builds the uLogger service on the BLE library that comes with the ESP32 Arduino core.
- **Metrics** — the `rssi` characteristic (`ble_gatt.cpp`) returns the signal strength of the connection when `bluetooth.py` asks for it. The script publishes it with the heartbeat. On the classic ESP32 the Bluetooth stack reports the signal strength in a later event, so a read returns the last measurement and starts the next one.
- **Module table** — `libraries/uLogger/src/ulogger_sections.ld` keeps the debug module table in the ELF file, where uLogger Cloud reads it. `library.properties` adds it to the link.

## License

The uLogger libraries, headers, and example code in this repository are proprietary and provided under the [uLogger Embedded Software License](LICENSE). They may be used only to build firmware that sends data to the uLogger service. Files that carry another party's copyright notice remain under that party's terms.
