# Environment Profile Switch Implementation Plan (As-Built)

Date: 2026-12-04

Status: Implementation record. This plan lists the code and configuration that
were actually changed so one field in `env_config.json` switches every
real/virtual-controller value. The rationale is in
`docs/design/2026-12-04-afp-abb-cpp-environment-profile-switch-design.md`.

**Goal:** Replace the fragmented per-line real/virtual comment switch with one
`environment` selector.

**Architecture:** A top-level selector plus an `environments` object of partial
profiles. `AppConfig::load` deep-merges the selected profile over the base JSON
object before any section is parsed. No new threads, sockets, or dependencies.

**Tech Stack:** C++17, Qt 6.8 Core/Test, MinGW 13.1, CMake.

---

## File Structure

Modified:

- `config/env_config.json` (not tracked by Git; see `.gitignore`)
- `build/config/env_config.json` (deployment copy used by the existing build)
- `src/app/AppConfig.h`
- `src/app/AppConfig.cpp`
- `tests/test_app_config.cpp`
- `README.md`

Created:

- `docs/design/2026-12-04-afp-abb-cpp-environment-profile-switch-design.md`
- `docs/plans/2026-12-04-afp-abb-cpp-environment-profile-switch-implementation.md`

---

## Task 1: Selector And Profiles In `env_config.json`

File: `config/env_config.json`

- [x] Add `environment` as the first member. Current value is `"sim"` because
  the file was already configured for the virtual controller.
- [x] Add `environments.real` and `environments.sim` (`env_config.json:4`).
- [x] Move the real/virtual values into the profiles:

```json
"environment": "sim",
"environments": {
  "real": {
    "robot": {
      "ip": "192.168.0.104",
      "transport": { "type": "plc" },
      "serial_port": { "ip": "192.168.0.104" }
    },
    "ftp": { "ip": "192.168.0.104", "local_home_dir": "" },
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
      "local_home_dir": "D:/ABB_egm/Winding_4600.2(1)/Winding_4600.2/Virtual Controllers/Controller2/HOME"
    },
    "egm_pressure": { "robot_ip": "127.0.0.1" }
  }
}
```

- [x] Remove the paired `// "ip": ...` lines in the base sections. The base
  sections now hold the real-cell values and act as fallbacks.
- [x] Replace the old `_connection_note` text with one that points at the
  `environments` profiles.
- [x] Remove the commented `// "enabled": true` monitor pair. Monitor,
  archive, and Grafana flags are functional choices and stay outside the
  profile.
- [x] Copy the file to `build/config/env_config.json` so the existing
  executable reads the new schema without waiting for a full app rebuild.

Notes:

- Ports are unchanged in both profiles: motion `5010`, monitoring `5012`, EGM
  host listener `6510`, controller local port `6511`.
- The file still uses full-line `//` comments only. `stripLineComments` in
  `AppConfig.cpp` continues to remove them before `QJsonDocument::fromJson`.

---

## Task 2: Profile Merge In `AppConfig`

Files: `src/app/AppConfig.h`, `src/app/AppConfig.cpp`

- [x] Add the active profile name to the config object
  (`AppConfig.h:257`):

```cpp
// Active environment profile from env_config.json ("real" or "sim"). The
// selected profile object under "environments" is merged over the base
// sections at load time, so one field switches every host-side value.
QString environment = "real";
```

- [x] Add `mergeJsonObject` in the anonymous namespace
  (`AppConfig.cpp:135`). Objects merge recursively; scalars and arrays replace
  the base value:

```cpp
void mergeJsonObject(QJsonObject& target, const QJsonObject& overlay) {
    for (auto it = overlay.constBegin(); it != overlay.constEnd(); ++it) {
        const QJsonValue overrideValue = it.value();
        const QJsonValue targetValue = target.value(it.key());
        if (overrideValue.isObject() && targetValue.isObject()) {
            QJsonObject merged = targetValue.toObject();
            mergeJsonObject(merged, overrideValue.toObject());
            target.insert(it.key(), merged);
        } else {
            target.insert(it.key(), overrideValue);
        }
    }
}
```

- [x] Read the selector and merge before any section is parsed
  (`AppConfig.cpp:173`). `root` changed from `const QJsonObject` to
  `QJsonObject`:

```cpp
const QJsonValue environmentValue = root.value("environment");
if (environmentValue.isString()) {
    config.environment = environmentValue.toString().trimmed();
    if (!config.environment.isEmpty()) {
        const QJsonObject environments = root.value("environments").toObject();
        const QJsonValue profile = environments.value(config.environment);
        if (profile.isObject()) {
            mergeJsonObject(root, profile.toObject());
        } else {
            config.addWarning(
                QString("environment \"%1\" has no matching profile under environments; using base values")
                    .arg(config.environment));
        }
    }
}
```

Behavior matrix:

| `environment` | Result |
| --- | --- |
| absent | base sections, no warning (backward compatible) |
| empty string | base sections, no warning |
| `real` / `sim` | that profile merged over base |
| unknown value | base sections, one load warning |
| non-string type | treated as absent |

---

## Task 3: Unit Tests

File: `tests/test_app_config.cpp`

- [x] Declare both cases next to the existing config tests
  (`test_app_config.cpp:14`).
- [x] `environmentProfileOverridesBaseConfig` (`test_app_config.cpp:100`)
  asserts that:
  - `config.environment == "sim"`
  - `robot.ip == "127.0.0.1"`, `robot.transportType == "socket"`
  - `ftp.ip == "127.0.0.1"`, `ftp.localHomeDir == "D:/virtual/HOME"`
  - `egm_pressure.robotIp == "127.0.0.1"`
  - non-overridden values such as `robot.portMotion` and `ftp.port` keep the
    base values
  - no warnings are produced for a valid profile
- [x] `unknownEnvironmentKeepsBaseConfig` (`test_app_config.cpp:143`)
  asserts that an unknown profile keeps `robot.ip` at the base value and
  produces the expected warning.

---

## Task 4: Documentation And Deployment Copy

- [x] Add a `Real / Virtual Environment Switch` subsection to
  `README.md` under `Runtime Configuration`. It shows the selector and both
  profiles, lists the overridden fields, and states that a restart is required.
- [x] Copy `config/env_config.json` to `build/config/env_config.json` for the
  existing build output.

---

## Verification Record

Build and tests (MinGW Makefiles, Release):

```powershell
cmake --build build --target test_app_config
ctest --test-dir build -R test_app_config --output-on-failure
```

Result:

```text
1/1 Test #2: test_app_config ..................   Passed    0.10 sec

100% tests passed, 0 tests failed out of 1
```

The new cases are registered:

```text
environmentProfileOverridesBaseConfig()
unknownEnvironmentKeepsBaseConfig()
```

JSON sanity check for the edited config after applying the same full-line
comment rule as the loader:

```text
OK sim
D:/ABB_egm/Winding_4600.2(1)/Winding_4600.2/Virtual Controllers/Controller2/HOME
```

---

## Remaining Work

- Rebuild `AFP_ABB_CPP` so the CMake post-build copy refreshes
  `build/config/env_config.json` in a clean build tree.
- Keep RAPID-side switches (`ipController`, `use_plc_forwarding`) in sync
  manually; they are controller-side values and are not part of
  `env_config.json`.
- If a new environment-specific value is added later, put its real and virtual
  values under both `environments.real` and `environments.sim` instead of
  reintroducing a commented per-line switch.
