# Environment Profile Switch For `env_config.json` Design

Date: 2026-12-04

Status: Implemented. This document describes why and how the host
configuration was changed from several separate commented two-line switches
into one `environment` selector that switches every real/virtual-controller
value together.

The as-built code changes are listed in
`docs/plans/2026-12-04-afp-abb-cpp-environment-profile-switch-implementation.md`.

---

## 1. Problem

Before this change, switching between the real IRC5 cell and the RobotStudio
virtual controller required commenting and uncommenting several independent
lines across different sections:

- `robot.ip`
- `robot.transport.type`
- `ftp.ip`
- `ftp.local_home_dir`
- `egm_pressure.robot_ip`

The values were correct, but the switch was manual and fragmented. Missing one
line produces partial-switch symptoms that are hard to diagnose, for example:

- `robot.ip` switched to `127.0.0.1` but `transport.type` left at `plc`, so the
  app still waits for a PLC handshake that does not exist in the virtual cell.
- `ftp.ip` switched but `ftp.local_home_dir` left empty, so the MOD upload still
  tries FTP and fails with `12029`.
- EGM `robot_ip` not switched, so the operator sees a controller mismatch while
  the rest of the application already talks to the virtual controller.

## 2. Goals And Non-Goals

Goals:

- One field selects the whole environment.
- Every host-side value that differs between the real cell and the virtual
  controller changes together.
- Existing `//` full-line comment tolerance keeps working.
- A missing, empty, or unknown selector leaves the previous base behavior
  intact and never crashes or silently picks a different environment.
- Existing configurations without the new fields continue to load unchanged.

Non-goals:

- No change to ports, the EGM wire protocol, control law, or safety limits.
- No change to values that are identical in both environments (PLC address,
  camera addresses, DDS topics/domains, archive/Grafana settings).
- No change to RAPID-side switches. `ipController` and `use_plc_forwarding`
  remain controller-side `PERS` values described in
  `docs/design/2026-12-03-afp-abb-cpp-robotstudio-virtual-controller-design.md`.
- No hot reload and no UI switch. The file is read once at startup.

## 3. Approach

Add two top-level members to `env_config.json`:

- `environment`: a string naming the active profile.
- `environments`: an object whose keys are profile names (`real`, `sim`), each
  holding a partial configuration tree.

At load time the selected profile object is deep-merged over the base
configuration object before any section is parsed. Parsing code is unchanged,
so every existing section keeps its current readers and validation.

Precedence for any merged field:

```text
selected environment profile  >  base section value  >  C++ struct default
```

This keeps the file self-documenting: the base sections remain a complete,
valid configuration, and the profiles only list the values that differ.

## 4. Schema

```json
"environment": "sim",
"environments": {
  "real": {
    "robot": {
      "ip": "192.168.0.104",
      "transport": { "type": "plc" },
      "serial_port": { "ip": "192.168.0.104" }
    },
    "ftp": {
      "ip": "192.168.0.104",
      "local_home_dir": ""
    },
    "egm_pressure": { "robot_ip": "192.168.0.104" }
  },
  "sim": {
    "robot": {
      "ip": "127.0.0.1",
      "transport": { "type": "socket" },
      "serial_port": { "ip": "127.0.0.1" }
    },
    "ftp": {
      "ip": "127.0.0.1",
      "local_home_dir": "D:/.../Virtual Controllers/Controller2/HOME"
    },
    "egm_pressure": { "robot_ip": "127.0.0.1" }
  }
}
```

Base sections keep the real-cell values. With `"environment": "sim"` the
profile overrides them; with `"environment": "real"` the profile matches the
base values and the result is the real cell.

## 5. Merge Semantics

The merge is recursive and intentionally small:

| Profile value | Base value | Result |
| --- | --- | --- |
| object | object | merge key by key, recursively |
| scalar | scalar | profile value replaces base value |
| array | any | profile value replaces base value |
| object | missing or non-object | profile object is inserted as-is |

Selector handling:

| `environment` state | Result |
| --- | --- |
| absent | base sections only, no warning |
| empty string | base sections only, no warning |
| matches a key under `environments` | profile merged over base |
| does not match | base sections only, plus a load warning |
| non-string JSON type | ignored; treated as absent |

The warning text is:

```text
environment "<value>" has no matching profile under environments; using base values
```

This keeps old config files fully backward compatible. None of the existing
configurations in the repository or in tests contain `environment`, so they
still parse exactly as before.

## 6. Fields Covered

| Field | Real IRC5 | RobotStudio virtual controller |
| --- | --- | --- |
| `robot.ip` | `192.168.0.104` | `127.0.0.1` |
| `robot.transport.type` | `plc` | `socket` |
| `robot.serial_port.ip` | `192.168.0.104` | `127.0.0.1` |
| `ftp.ip` | `192.168.0.104` | `127.0.0.1` |
| `ftp.local_home_dir` | empty (FTP upload) | local controller HOME (copy upload) |
| `egm_pressure.robot_ip` | `192.168.0.104` | `127.0.0.1` |

Notes:

- Ports stay at the production values in both environments: motion `5010`,
  monitoring `5012`, EGM `6510` host listener, controller local EGM port
  `6511`.
- `robot.serial_port.ip` is not parsed by the current application, but it is
  included so the profile stays a complete description of the environment.
- Functional switches such as `robot.monitor.enabled`,
  `pressure_archive.enabled`, `robot_monitor_archive.enabled`,
  `timeseries_archive.enabled`, and `grafana.enabled` are feature choices, not
  connection addresses. They stay outside the profile on purpose so changing
  the environment does not silently enable or disable data archiving.
- Debug-only tuning such as `egm_pressure.manual_z_corr_mm` stays outside the
  profile and is restored manually after virtual tests.

## 7. Risks And Mitigations

- **Profile typo.** An unknown `environment` value keeps base values and logs a
  warning. Mitigation: check the load warnings after editing.
- **Incomplete profile.** A profile missing a key silently falls back to the
  base section. Mitigation: keep both profiles complete; the file ships with
  the full set.
- **JSON comment placement.** Only full-line `//` comments are stripped; an
  inline comment after a value makes the JSON invalid. This is the pre-existing
  constraint and is unchanged.
- **Restart required.** The configuration is read once at startup. Mitigation:
  restart the application after changing `environment`.
- **Deployment copy.** `config/env_config.json` is listed in `.gitignore`, so
  the change is local. CMake copies `config/` next to the executable after a
  build. Mitigation: rebuild the app target, or copy the file into
  `build/config/` before running the existing executable.
