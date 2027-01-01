# switchemu.d
Tycon management-plane emulator in C.

Build:
    make

Run the simulator on an isolated host.

```sh
./switchemu.d --bind-address 127.0.0.1 --disable-notify \
    --http-port 18088 --snmp-port 1161 --tftp-port 1069
```

## DEV-03 cold start

The simulated ten-port switch starts with the following saved site
settings. Each power value is a synthetic test input.

| Ports | Role | Admin | PoE at startup | Connected load |
| --- | --- | --- | --- | --- |
| 1 | cNode | Up | On | 6 W |
| 2 | Spare | Up | Off | None |
| 3 | Tower | Up | Off | 12 W when enabled |
| 4 | Amplifier | Up | Off | 8 W when enabled |
| 5–7 | External | Up | Off | None |
| 8 | Backhaul | Up | Off | Data only |
| 9–10 | SFP | Down | Unsupported | None |

Port 1 and port 8 start with link up. Both radio links follow power
delivery and the interface admin state. An enabled empty jack draws
zero and reports no delivery. The model sums the port loads and adds
25 W for the switch. It computes input current at the simulated 54 V
input. System power rises from 31 W to 51 W when both radios are on.
The model does not establish real Tycon power scales or electrical modes.

Use the SNMPv2c community `public` on loopback. The emulator implements
IF-MIB admin up/down (1/2), PoE admin enable/disable (1/0), typed IF-MIB
counters, speed and `sysUpTime.0`. Each attempted SNMP SET is logged on
stderr with the OID, value and result.

Restarting only `switch.d` leaves the simulator's runtime settings intact.
Start a separate emulator process to reset it or select `switch_reboot`.
Use `SWITCHEMU_SERIAL` to vary the default serial `EMU-TYCON-0001` and
`SWITCHEMU_UPTIME_SEC` to preset whole seconds before the first SNMP read.
TimeTicks advance on a monotonic clock at 100 ticks per second. A simulated
reboot resets them to zero. The state file does not save port settings.

Select a scenario at launch with `SWITCHEMU_SCENARIO` or change it while
running. For example, to emulate an empty tower jack, run

```sh
curl -fsS -H 'Content-Type: application/json' \
    -d '{"name":"empty_port3"}' http://127.0.0.1:18088/debug/scenario
```

| Scenario | Effect |
| --- | --- |
| `switch_down` | Drop SNMP requests until another scenario is selected. |
| `read_only` | Reject SNMP SET requests. |
| `set_ignored` | Echo a successful port SET and keep the old state. |
| `readback_fail` | Apply a port SET and fail reads of the last object written. |
| `empty_port3` | Accept tower PoE control with no load or link. |
| `wrong_profile` | Report no PoE capability on port 3. |
| `switch_reboot` | Restore the ten startup ports and reset uptime. |
| `normal` | Clear faults and keep runtime port settings. |

## Existing debug controls

Debug endpoints:
- GET /debug/state
- GET /debug/ports
- GET /debug/firmware
- POST /debug/scenario {"name":"normal"}
- POST /debug/ports/<id>/link {"value":"up|down"}
- POST /debug/ports/<id>/poe {"value":"on|off"}
- POST /debug/switch/reachable {"value":true|false}

SNMP:
- Minimal v2c GET/SET agent for key Tycon enterprise OIDs
TFTP:
- Simple UDP write receiver for staging firmware files

Scenarios:
- scenarios/normal.json
- scenarios/high_temp.json
- scenarios/poe_fault_port4.json
- scenarios/firmware_fail.json
