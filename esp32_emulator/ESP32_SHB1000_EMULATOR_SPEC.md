# ESP32 SHB1000 BLE emulator specification

## Purpose and scope

Build an Arduino-compatible ESP32 firmware that behaves like an SHB1000 bezel **toward this repository's Windows bridge**. It should let a developer test discovery, assignment, connection, input routing, brightness and reconnection without a second physical bezel. A serial console is sufficient; a screen and physical buttons are optional. The companion [Arduino sketch](esp32_emulator.ino) implements the serial-controlled emulator described here.

The bridge is the BLE **central/GATT client**; the ESP32 is a connectable BLE **peripheral/GATT server**. The emulator sends button and encoder events, and receives brightness writes. The bridge translates input to simulator commands; the emulator does not connect to MSFS, SimConnect or FSUIPC.

The requirements below describe what this bridge expects, not a complete or independently verified Simionic protocol. Source of truth: [bridge application](../apps/SHB1000_MSFS2024_BLE_Bridge_main.cpp), [bridge settings](../SHB1000.config), [known-device configuration](../SHB1000_known_devices.config), and [standard command map](../SHB1000_commands.map). Review the files in the actual deployment, since settings and maps can differ.

## Using the sketch

Install **esp32 by Espressif Systems 3.3.7** in Arduino IDE, choose a BLE-capable ESP32 board and upload [esp32_emulator.ino](esp32_emulator.ino). The sketch uses the ESP32 core's bundled BLE library; no separate BLE library is needed. ESP32-S2 does not support BLE. Open Serial Monitor at **115200 baud** with a newline ending. Type `help` for the command list. Examples: `send 9C`, `press 9C 9D 100`, `press 4E 4F 1200`, `burst 44 5 100`, `combo`, `status`, and `disconnect`. Hex bytes must have exactly two digits; counts and milliseconds are decimal.

The name includes the last four bytes of the board's Bluetooth address. The sketch reports its address and uses the stack's default non-privacy identity; verify the address seen by Windows remains stable across reboot. It offers notifications, not indications. The bridge discovers the service after connection; the sketch does not advertise its UUID. Notification submission does not prove that the bridge received or acted on an event. Brightness writes are logged to serial.

On an ESP32-S3 the sketch also drives an onboard addressable RGB LED in white: `00`, `10`, `20` and `30` select decreasing brightness, and `40` turns it off. Other values, including the bridge's raw `04` default, leave the LED unchanged. The sketch defaults to GPIO48; ESP32-S3-DevKitC-1 v1.1 uses GPIO38 instead. Change `RGB_LED_GPIO` in the sketch to match the board, and disconnect other hardware from the selected GPIO. Other ESP32 variants keep serial-only brightness feedback.

The sketch was compiled with Espressif core 3.3.7 for the generic ESP32 and ESP32-C3 targets. It has not yet been tested over the air with a board and the Windows bridge; use the acceptance tests below to check actual behavior.

## Deployment and identity

- Use an ESP32 variant and Arduino BLE library that support BLE peripheral mode, GATT write requests, subscriptions, notifications and/or indications. Record the board, Arduino core and library versions used.
- Advertise a connectable device with a stable, distinctive name beginning **exactly** with `SHB1000`, for example `SHB1000-EMU-1`. The current bridge does a case-sensitive *prefix* match against device types from its known-device file; it does not generally match a substring. `SHB1000` works with the supplied known-device types. Advertise the name in the advertising packet or scan response so Windows/SimpleBLE can see it.
- Use a unique, stable BLE address per emulated bezel, including across reboot and disconnect. Do not copy the real bezel's address. The bridge uses the address to distinguish devices and persist their roles. Confirm the address Windows actually sees is stable; avoid rotating privacy addresses.
- To test **two simultaneous bezels**, use two ESP32 boards with distinct names and addresses, or one real bezel plus one ESP32. A single typical peripheral/address represents one device to this bridge; two GATT services or two names on it do not create two independently assignable bezels. A one-board/two-identity solution is optional research, not a baseline requirement, and must prove it exposes two simultaneous distinct addresses/connections to Windows.
- The bridge chooses PFD/MFD/RADIO at the interactive prompt and associates that role with the address. The BLE input bytes themselves do **not** contain the role. Do not hard-code PFD or MFD behavior into the emulator.
- Advertise again after disconnect so the bridge can reconnect. No manual restart should be necessary.

## GATT contract

Use the following defaults, matching the supplied bridge settings:

| Item | UUID / requirement |
|---|---|
| Primary service | `c8ad063d-cc77-4d98-997f-dc796450b209` |
| Input and brightness characteristic | `f62a9f56-f29e-48a8-a317-47ee37a58999` |
| Characteristic properties | Write **with response** and notify; support indicate as an optional alternative |
| Subscription | Provide a working Client Characteristic Configuration Descriptor (CCCD), normally created by the BLE library |
| Generic Access device name | Readable standard service `0x1800`, characteristic `0x2A00`, reporting the device name |

The bridge enumerates services looking for the configured input characteristic UUID, rather than relying on `serviceUUID` in the configuration. It then uses the service that contains that characteristic. Matching the supplied service UUID is still the desired fidelity. Brightness writes use the separately configured brightness characteristic UUID on that same discovered service; in the supplied config both characteristic UUIDs are identical.

The bridge prefers **indications** if advertised, otherwise it calls the notification subscription API. Therefore notify-only is the simplest baseline; if both properties are offered, indications must actually work. Respect the CCCD and send events only when a client is connected and subscribed. Clear subscription/connection state on disconnect.

The bridge periodically reads the standard device name as a health check, approximately every two seconds after setup. An unreadable or inaccessible name can be treated as a lost connection even if input notifications work. Ensure it remains readable during an idle connection. Standard services may be supplied by the BLE stack; do not create conflicting duplicates.

The code does not establish a definite pairing, bonding, encryption, MTU, manufacturer-data or service-advertisement requirement. Start with an unencrypted characteristic and no pairing requirement; report actual Windows/stack behavior rather than claiming exact hardware fidelity. Advertising the service UUID is useful but is not a substitute for the name and readable GATT database.

## Data sent from emulator to bridge

Each input event is a **non-empty one-byte binary notification/indication**. The bridge reads only byte zero of each received value; it does not parse ASCII hex, framing, checksums, timestamps, role identifiers or additional bytes. Never send an empty value: the bridge accesses the first byte without checking length. For reliable testing, send **one event per GATT update**, in order, not a batch of bytes.

The active map forms keys like `PFD_4A` or `MFD_4A` from the address's current role and the byte. The `_L` suffix is generated by the bridge for a long press; it is **not** transmitted. Map contents vary by aircraft and must be consulted for expected simulator effects.

Useful inputs from the supplied standard map:

| Control | Press / increase | Release / decrease | Notes |
|---|---:|---:|---|
| NAV flip-flop | `4A` | `4B` | `4A` maps in both roles; `4B` is marked `unassigned` |
| NAV volume push | `4E` | `4F` | `4E_L` is configured; short command is deferred until release |
| HDG encoder | `44` | `45` | Increment / decrement, respectively; each is a separate event, not press/release |
| ALT inner encoder | `46` | `47` | Increment / decrement |
| ALT outer encoder | `48` | `49` | Increment / decrement |
| Softkey 1 | `9C` | `9D` | Subsequent softkey press codes increase by two through softkey 12 `B2` / `B3` |
| VS button | `5E` | `5F` | Part of the bridge role-swap combination |
| FLC button | `5A` | `5B` | Part of the bridge role-swap combination |
| MFD range zoom | `C0` | `C1` | Increment / decrement; examples are mapped for MFD in the standard map |
| MFD Direct-To | `D2` | `D3` | Both press and release have meaningful mapped commands |

Bytes are hex above. For buttons with a known release code, send the actual press and release as separate updates. For rotary detents send the appropriate direction byte once per detent; repeated same-direction bytes at controlled intervals exercise the bridge's acceleration. Do not generalize `release = press + 1` to encoders or all unknown inputs, even though the bridge uses that rule to detect release for mapped long presses.

In the supplied settings, long press is `1000 ms`. A short `4E` then `4F` below the threshold should run the short action; holding `4E` past the threshold should run the long action. The bridge's long-press state is global rather than per device, so test these sequentially and document cross-device overlap separately. For the VS/FLC role swap, send `5E` and `5A` within the bridge's `250 ms` window, then `5F` and `5B`. The bridge implements this; the emulator merely sends events.

The bridge's acceleration uses per-role/per-byte history (up to five timestamps), with configured thresholds and reset pause. With the supplied config, intervals at or below `130 ms` can lead to five command repetitions, at or below `250 ms` to two, and a gap over `500 ms` clears history. It applies this logic to mapped input generally, not just encoders. Exact observed outcomes depend on timing and previous events.

**Map caveat:** the current loader stores the literal nonempty value `unassigned` as a command rather than filtering it. A release marked `unassigned` may therefore appear in command logging and may be passed to the simulator interface. Empty map values are not stored. Do not mistake such logging for proof of a real simulator action.

## Data received by emulator: brightness

The bridge writes **one binary byte with response** to the characteristic. Log the exact received length and raw value, even if the value is not one of the known levels. If an LED is available, reflect the intended brightness; otherwise serial logging is an adequate observable substitute.

| Bridge action | Byte | Intended interpretation |
|---|---:|---|
| Identification blink on | `00` | Full brightness |
| Identification blink off | `40` | Off |
| Console `1` | `30` | Low |
| Console `2` | `20` | Medium-low |
| Console `3` | `10` | Medium-high |
| Console `4` | `00` | Full brightness |
| Console `0` (or configured keyboard equivalent) | `40` | Off |

At normal identification the bridge asynchronously writes `00`, `40`, three times, with approximately 500 ms between writes. It can start the blink **before subscription and before role assignment**, so accept writes immediately after connection. Its background blink can overlap subsequent setup/default writes; do not require a fixed final brightness without accounting for this race.

**Important current-code quirk:** `defaultBrightness` is sent as the configured raw byte, without converting the user-facing level to the table above. The supplied JSON value `4` therefore produces **`04`**, not `00`, after setup and fast reconnect. Log `04` as received; its meaning on real hardware is not established by the code. Do not silently normalize it or report it as a verified brightness level. Preserve/log other unknown one-byte values as well.

For invalid write lengths, explicitly log the error and do not treat them as normal brightness commands; avoid crashing. The bridge's regular writes are one byte.

## Emulator interface and observability

Implement a simple, documented USB serial command interface. At minimum:

- Show boot identity, BLE address, advertised name and service/characteristic UUIDs; clearly log advertising, connect, disconnect and subscription changes, each brightness write and each sent event. Include timestamps or elapsed milliseconds for timing tests.
- `send XX`: send one specified hexadecimal byte as binary. Validate syntax and range; reject invalid input with an error. When disconnected or unsubscribed, report that the event was **not sent**; do not queue it for later.
- Provide either explicit press/release commands or documented raw-byte sequences for a short press, long hold, encoder steps and VS/FLC combination. Include a way to control inter-event timing so both threshold and reconnect cases are reproducible.
- Offer a serial command to disconnect the current client and restart advertising, or document a repeatable physical power-cycle procedure. The latter must preserve the address.
- Keep BLE callbacks responsive: schedule timed sequences outside callbacks and avoid blocking advertising, the standard device-name read, or incoming writes. Report BLE initialization and send failures; never print success for an event that was not submitted.

Physical switches, encoders, LED PWM, a web UI, simulator integration and full emulation of every physical control are optional. Raw-byte injection is enough to test every entry in the selected command map.

## Test setup

1. Make a separate copy of the bridge executable and its config/map files for testing. The bridge saves known devices and role changes, and can update the master config; back up the normal configuration. Do not alter the real bezel's identity.
2. Flash the firmware, open serial output and verify the advertised name and stable address. With two emulators, use two devices and distinguish their logs.
3. Power on all desired devices **before** starting the bridge. The startup scanner uses all nonempty known addresses as targets, but stops scanning based on the **number of candidates**, including unknown matching-name devices, rather than proving each target was found. Consequently it can finish without finding every expected address. Its initial scan is in 10-second attempts (up to two); fast reconnect uses 1-second attempts (up to ten). The configured `scan_timeout_sec` is not used by this path. If discovery is incomplete, inspect logs and retry with devices already advertising.
4. Start the bridge and explicitly assign one address to PFD and the other to MFD at the identification prompts. A new device defaults to skip if no role is entered. Use the address and emulator blink log to identify each. Check the bridge reports button monitoring active for both.
5. Press `C` in the bridge console to enable input/map logging. Select the intended command map; the standard map is used in examples below. For BLE-only tests MSFS need not be connected: the bridge can log the looked-up key, but it silently skips simulator command execution while WASM is unavailable. Actual cockpit behavior requires MSFS, the proper aircraft/map and a working FSUIPC WASM connection.

## Acceptance tests

Record device addresses, logs, exact bytes and outcomes. Separate a transport success from an actual simulator action.

1. **Discovery and identification:** each intended address appears as a separate candidate, can be assigned a role and connects. The emulator logs the identification writes (`00`/`40`); confirm the three-cycle pattern when setup timing allows it.
2. **Subscription and idle health:** bridge reports notification or indication active. Leave the connection idle for at least 30 seconds; device-name reads succeed and the bridge does not repeatedly reconnect.
3. **Input and role routing:** with `C` enabled, send `9C`, then `9D`, from each device. Bridge debug logs show `PFD_9C` for the PFD and `MFD_9C` for the MFD, followed by the corresponding release keys. Check separately that `9C` maps to the expected standard-map command. If MSFS/WASM is connected, verify the appropriate display responds. Logs alone do not prove simulator execution.
4. **Both directions:** send `44` and `45` separately, at intervals above `500 ms`, and check the matching role-specific keys. Then send a timed burst of `44` at e.g. `100 ms` intervals and check the bridge's logged repetitions; allow for scheduling and existing history.
5. **Long and short press:** after clearing prior input history, send `4E` then `4F` within `1000 ms`; verify the bridge logs the short action. Send `4E`, hold longer than `1000 ms`, then `4F`; verify the long action and no deferred short action. Avoid overlapping events from the second device during this test.
6. **Role swap:** with two assigned roles, send `5E` and `5A` within `250 ms`, followed by their releases. Confirm bridge role-switch output. Repeat `9C` from both devices and verify the role prefixes swap while their BLE addresses remain unchanged. The console `S` key is an alternative way to test role reassignment.
7. **Brightness:** during a stable connected state, press bridge console `0`, `1`, `2`, `3`, `4` in turn, long enough for each to be registered. Each connected emulator must log the corresponding raw byte from the table; repeated identical writes are possible while a key is held. Confirm the separately logged startup/reconnect raw default, including `04` when using the supplied config.
8. **Reconnect:** disconnect or power-cycle one emulator, then verify it advertises with the same address. The bridge's health check or console `R` should initiate fast reconnect; it disconnects and reconnects the session's devices, not just necessarily the failed one. Confirm each expected device re-subscribes, receives the raw default brightness and again routes `9C` under its current role. If only a subset returns, report this rather than counting a single successful reconnect as success for both.
9. **Restart persistence:** restart the bridge with the emulators advertising. Check it recognizes the saved addresses and offers their saved roles; complete any prompts and repeat a routing check. Confirm an ESP32 reboot retains its address as seen by Windows.
10. **Failure reporting:** exercise malformed `send` input and sending while disconnected/unsubscribed; verify explicit errors and no deferred phantom event after reconnection.

Avoid interpreting `unassigned` releases as successful simulator actions. Also, the bridge snapshots devices by role for fast reconnect; assigning the same role to both can overwrite a snapshot entry. Use one PFD and one MFD for the two-device baseline.

## Deliverables and open questions

Deliver the firmware source, exact board/core/library versions, build and flashing instructions, serial command examples, and a test report with the actual Windows/bridge results. Do not claim compatibility with physical Simionic clients or precise real-hardware behavior based only on this bridge.

Unverified from the bridge alone: real bezel advertisement payload and address type, exact characteristic properties/security, full event catalog and timing, brightness meaning for values other than the explicit writes, and behavior under simultaneous clients or overlapping button presses. If faithful hardware emulation beyond this bridge is needed, capture the real bezel's advertisements, GATT properties, writes and representative input events with appropriate BLE tools, without changing its address or disrupting existing pairings.
