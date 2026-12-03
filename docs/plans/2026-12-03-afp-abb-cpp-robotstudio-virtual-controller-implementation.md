# RobotStudio Virtual Controller Commissioning Implementation Plan (As-Built)

Date: 2026-12-03

Status: Implementation record. This plan lists the code and configuration that
were actually changed so Slice M (EGM pressure path correction) can be
commissioned against a RobotStudio virtual controller, and how the same tree is
switched between the real IRC5 cell and the virtual environment. The rationale
is in
`docs/design/2026-12-03-afp-abb-cpp-robotstudio-virtual-controller-design.md`.

**Goal:** Debug the EGM path-correction loop and the print workflow on a virtual
controller without forking the code base.

**Architecture:** No new threads, sockets, or dependencies. One JSON comment
convention, two RAPID `PERS` switch lines, one FTP-bypass field, one transport
flag, and one debug-only `z_corr` override.

**Tech Stack:** C++17, Qt 6.8 Core/Network/Widgets, MinGW 13.1, CMake,
Fast DDS, ABB RAPID (RobotWare 6.x), RobotStudio 2025.

---

## File Structure

Modified:

- `config/env_config.json`
- `CMakeLists.txt` (added `egm_pressure_feeder` executable target)
- `src/app/AppConfig.h`
- `src/app/AppConfig.cpp`
- `src/services/ftp/FtpService.cpp`
- `src/services/robot/RobotPrintService.h`
- `src/services/robot/RobotPrintService.cpp`
- `src/egm/EgmPressureController.h` (added watchdog fields)
- `src/egm/EgmPressureController.cpp` (added watchdog + drain-before-close)
- `rapid/RAPID/TASK1/PROGMOD/Motion.mod`

Created:

- `src/tools/egm_pressure_feeder.cpp` (synthetic `AfpPressureSample` DDS publisher)
- `rapid/HOME/EgmPathCorrTest.mod`
- `docs/design/2026-12-03-afp-abb-cpp-robotstudio-virtual-controller-design.md`
- `docs/plans/2026-12-03-afp-abb-cpp-robotstudio-virtual-controller-implementation.md`

---

## Task 1: Two-Line Environment Switch In `env_config.json`

- [x] Add paired real/virtual lines and keep everything else untouched.

```json
// robot
// "ip": "192.168.0.104",
"ip": "127.0.0.1",

// robot.transport
// "type":"plc",
"type":"socket",

// robot.monitor
// "enabled": true,
"enabled": false,

// ftp
// "ip": "192.168.0.104",
"ip": "127.0.0.1",
// "local_home_dir": "",
"local_home_dir": "D:/ABB_egm/Winding_4600.2(1)/Winding_4600.2/Virtual Controllers/Controller2/HOME",

// egm_pressure
// "robot_ip": "192.168.0.104",
"robot_ip": "127.0.0.1",
"manual_z_corr_mm": 0.0
```

Notes:

- Ports stay at the production values: motion `5010`, monitoring `5012`,
  EGM `6510` (host listens), controller local port `6511`.
- `robot.serial_port.ip` is not used by this workflow and was not changed.
- `manual_z_corr_mm` is a debug field set to `0.0` by default (PI path active).
  It was temporarily `1.0` during the open-loop sign/magnitude check and was
  restored to `0.0` so the closed-loop PI path can be tested with the
  synthetic pressure feeder.

---

## Task 2: Comment-Tolerant Config Parsing

Files: `src/app/AppConfig.h`, `src/app/AppConfig.cpp`

- [x] `stripLineComments` (`AppConfig.cpp:120`) drops only lines whose first
  non-space characters are `//`, then the loader parses
  `stripLineComments(file.readAll())` (`AppConfig.cpp:146`). Full-line comment
  removal keeps JSON valid while allowing paired values.
- [x] `readSignedDouble` (`AppConfig.cpp:20`) reads possibly negative values.
- [x] `FtpConfig::localHomeDir` (`AppConfig.h:66`), parsed at
  `AppConfig.cpp:214`.
- [x] `EgmPressureConfig::manualZCorrMm` (`AppConfig.h:249`), parsed at
  `AppConfig.cpp:478`.

Caveat: a commented member line must keep its trailing comma so that
re-enabling it yields valid JSON.

---

## Task 3: Upload Without FTP

File: `src/services/ftp/FtpService.cpp`

- [x] `defaultModDirectory()` (`FtpService.cpp:36`) prefers
  `<exe>/../rapid/HOME`, then `<exe>/rapid/HOME`, then `<exe>/mod_files`.
  Running from `build/` therefore opens the repository `rapid/HOME`.
- [x] `uploadSelectedFile()` (`FtpService.cpp:71`) branches before creating any
  FTP request:

```cpp
if (!config_.localHomeDir.trimmed().isEmpty()) {
    return copyToLocalHome(localFilePath);
}
```

- [x] `copyToLocalHome()` (`FtpService.cpp:118`) checks the HOME folder exists,
  replaces an existing file, copies the module, and sets the same upload state
  as a successful FTP upload, so `LOAD_MOD` is unchanged.

Result: `Windows error 12029` (no FTP on the virtual controller) no longer
blocks the workflow.

---

## Task 4: Skip The PLC Handshake

Files: `src/services/robot/RobotPrintService.h`,
`src/services/robot/RobotPrintService.cpp`

- [x] Add `bool plcEnabled_ = true;` (`RobotPrintService.h:65`).
- [x] Resolve it in the constructor (`RobotPrintService.cpp:14`):

```cpp
plcEnabled_ = robotConfig.transportType.compare(QStringLiteral("plc"), Qt::CaseInsensitive) == 0;
```

- [x] In `startPrint`, after a successful `LOAD_MOD`, return early when
  `!plcEnabled_` (`RobotPrintService.cpp:69`).
- [x] Same early return in `pausePrint` (`:88`), `continuePrint` (`:111`), and
  `stopPrint` (`:134`); each still sends the socket side message when
  connected.

Result: `Snap7 error 10065` is no longer raised in the virtual cell. The
interface-based constructor keeps `plcEnabled_ = true`, so unit tests keep
their previous behavior.

---

## Task 5: Debug `z_corr` Override

Files: `src/egm/EgmPressureController.h`,
`src/egm/EgmPressureController.cpp`

- [x] Add `double manualOutputMm_ = 0.0;` (`EgmPressureController.h:91`),
  only accessed from the EGM worker thread.
- [x] In `computeCorrection`, before the PID path
  (`EgmPressureController.cpp:225`):

```cpp
if (enabled && config_.manualZCorrMm != 0.0) {
    const double target = std::clamp(config_.manualZCorrMm, -config_.zMaxMm, config_.zMaxMm);
    const double step = std::max(0.001, config_.dzMaxPerCycleMm);
    manualOutputMm_ = (manualOutputMm_ < target)
                          ? std::min(target, manualOutputMm_ + step)
                          : std::max(target, manualOutputMm_ - step);
    return manualOutputMm_;
}
manualOutputMm_ = 0.0;
```

Behavior: requires the operator to press **Enable Correction**; ramps at
`dz_max_per_cycle_mm` per 48 ms cycle; clamped by `z_max_mm`. With `0.0` the
PID path is unchanged.

---

## Task 5a: UDP Watchdog Auto-Restart

Files: `src/egm/EgmPressureController.h`,
`src/egm/EgmPressureController.cpp`

- [x] Add `std::chrono::steady_clock::time_point lastRestartAttempt_{};`
  (`EgmPressureController.h:96`) to rate-limit watchdog retries to once per
  second.
- [x] Inside `refreshStatus()` (`EgmPressureController.cpp:197-219`), after
  emitting the status timer signal, detect a dead `serverThread_`:

```cpp
if (listening_ && !stopping_) {
    const bool threadDead =
        serverThread_ == nullptr ||
        (!serverThread_->isRunning() && serverThread_->isFinished());
    if (threadDead) {
        const auto now = std::chrono::steady_clock::now();
        const bool canRetry =
            lastRestartAttempt_.time_since_epoch().count() == 0 ||
            std::chrono::duration<double>(now - lastRestartAttempt_).count() >= 1.0;
        if (canRetry) {
            lastRestartAttempt_ = now;
            if (serverThread_ != nullptr) {
                serverThread_->wait(1000);
                delete serverThread_;
                serverThread_ = nullptr;
            }
            launchServerThread();
        }
    }
}
```

Rationale: the previous code closed over `launchServerThread()` in
`startListening()` only; a crashed UDP worker stayed dead forever. With the
watchdog, the next `EGMMoveL` finds a fresh listener without the operator
re-clicking **Start Listening**.

---

## Task 5b: Drain-Before-Close For `41830` Fix

Files: `src/egm/EgmPressureController.h`,
`src/egm/EgmPressureController.cpp`

- [x] Add `std::chrono::steady_clock::time_point stopDeadline_{};`
  (`EgmPressureController.h:98`), the hard deadline after which the socket
  **must** close even if the robot is still sending frames.
- [x] `stopListening()` (`EgmPressureController.cpp:102-117`) now:
  1. Sets `correctionEnabled_=false` and `stopping_=true`
  2. Keeps the socket bound and lets the PI ramp `z_corr` to zero over
     `rampRateMmPerS` (capped at 2 s)
  3. Schedules `tryFinishStop()` after the ramp period
- [x] `tryFinishStop()` (`:119-133`) checks two conditions before calling
  `stopWorkerNow()`:
  - Robot silent ≥ 1500 ms (`server.lastReceiveAgeMs >= 1500.0`)
  - Or hard deadline ≥ 30 s elapsed

```cpp
void EgmPressureController::tryFinishStop() {
    if (!stopping_) return;
    const EgmUdpServerStatus server = server_.status();
    const bool robotIdle = !server.robotSeen || server.lastReceiveAgeMs >= 1500.0;
    if (robotIdle || std::chrono::steady_clock::now() >= stopDeadline_) {
        stopWorkerNow();
        return;
    }
    QTimer::singleShot(200, this, &EgmPressureController::tryFinishStop);
}
```

Rationale: the old `stopListening()` closed the socket immediately. If
`AFP_ABB_CPP.exe` closed while the robot was mid-`EGMMoveL`, the robot's next
`sendto` returned `-1` and the FlexPendant logged `41830`
(`"457 中的 -1 已发送"`). The drain sequence ensures the port stays open
until the robot has paused or finished, so the last frame is answered before
the close.

---

## Task 5c: Synthetic Pressure DDS Feeder

Files: `src/tools/egm_pressure_feeder.cpp`, `CMakeLists.txt`

- [x] New executable target `egm_pressure_feeder` in `CMakeLists.txt:678-690`:

```cmake
add_executable(egm_pressure_feeder
    src/tools/egm_pressure_feeder.cpp
)
target_include_directories(egm_pressure_feeder PRIVATE src src/pressure/generated)
target_link_libraries(egm_pressure_feeder PRIVATE fastdds)
add_custom_command(TARGET egm_pressure_feeder POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:egm_pressure_feeder>
            $<TARGET_FILE_DIR:egm_pressure_feeder>
    COMMAND_EXPRESSION "EXISTS;$<TARGET_RUNTIME_DLLS:egm_pressure_feeder>"
    COMMENT "Deploying runtime DLLs next to egm_pressure_feeder.exe"
)
```

- [x] Feeder publishes `AfpPressureSample` on topic `afp.pressure.sample`,
  domain `0`, `RELIABLE` QoS (matches production exactly).
- [x] Four patterns: `constant`, `step`, `sine`, `ramp`, plus `--drop-at` for
  stale-timeout testing.
- [x] Disables `data_sharing().off()` so it works in sandboxed terminals with
  restricted shared memory.
- [x] Build command: `cmake --build build --target egm_pressure_feeder -j 8`.

Usage examples for closed-loop PI tests (run alongside `AFP_ABB_CPP.exe`, set
`target_pressure` and enable correction in the EGM tab):

```powershell
# Steady-state tracking: mean 1.5, 10 Hz, 30 s
build\egm_pressure_feeder.exe --pattern constant --mean 1.5 --duration 30

# Step-up to 2.5 after 3 s → z_corr must rise positive
build\egm_pressure_feeder.exe --pattern step --mean 1.5 --step 2.5 --step-at 3 --duration 20

# Step-down to 1.5 after 3 s → z_corr must go negative
build\egm_pressure_feeder.exe --pattern step --mean 2.5 --step 1.5 --step-at 3 --duration 20

# Stop publishing after 5 s → PI ramps to zero
build\egm_pressure_feeder.exe --pattern constant --mean 2.5 --drop-at 5 --duration 15

# Sine around 1.8 bar, 5 s period
build\egm_pressure_feeder.exe --pattern sine --mean 1.8 --amplitude 0.3 --period 5 --duration 20
```

---

## Task 6: RAPID Environment Switches

File: `rapid/RAPID/TASK1/PROGMOD/Motion.mod`

- [x] Lines 49-50:

```rapid
!PERS bool use_plc_forwarding:=TRUE;  !real cell (Siemens PLC connected)
PERS bool use_plc_forwarding:=FALSE;  !RobotStudio virtual controller (no PLC I/O)
```

- [x] Lines 71-72:

```rapid
!PERS string ipController:="192.168.0.104"; !real IRC5
PERS string ipController:="127.0.0.1";      !RobotStudio virtual controller
```

- [x] `serverPort` unchanged (`5010`).
- [x] `useEgmPathCorr` left at `FALSE`.

Important: `PERS` values persist across module reloads. After recompiling,
verify both values in the RAPID variable view and set them explicitly.

---

## Task 7: Standalone Test Path `EgmPathCorrTest.mod`

File: `rapid/HOME/EgmPathCorrTest.mod`

- [x] `MODULE EgmPathCorrTest` with `egmTestCfgName="pathCorr"`,
  `egmTestDevice="UCdevice"`, `egmTestRate=48`.
- [x] `file_attributes` intentionally empty: production metadata instructions
  block on the PC handshake and would hang a standalone run.
- [x] `main_task`:

```rapid
pStart:=CRobT(\Tool:=currentTool\WObj:=wobj0);
pMid:=Offs(pStart,-20,0,0);
pEnd:=Offs(pStart,-40,0,0);
TPWrite "EGM TEST start X/Y/Z = ...";
TPWrite "EGM TEST mid   X/Y/Z = ...";
TPWrite "EGM TEST end   X/Y/Z = ...";

EGMGetId egmTestId;
EGMSetupUC ROB_1,egmTestId,egmTestCfgName,egmTestDevice\PathCorr\APTR;
EGMActMove egmTestId,currentTool.tframe\SampleRate:=egmTestRate;
WaitTime 0.2;

EGMMoveL egmTestId,pMid,v20,z1,currentTool\WObj:=wobj0;
EGMMoveL egmTestId,pEnd,v20,fine,currentTool\WObj:=wobj0;

EGMReset egmTestId;
WaitTime 0.2;

pEnd:=CRobT(\Tool:=currentTool\WObj:=wobj0);
TPWrite "EGM TEST actual X/Y/Z = ...";
```

Rationale for the path shape:

- `-X` is horizontal, so the path is not parallel to tool Z (`50058`).
- `-X` moves toward the base, so axis 3 is not pushed into its limit
  (`50050`, `50436`, `50026`).
- No `MoveL` to `pStart` (would be zero distance, `50501`, unrecoverable).
- 20 mm + 20 mm keeps the test short; the robot must still be jogged to a
  normal mid-range pose first.

A copy of the module must exist in the **running** controller HOME:
`.../Virtual Controllers/Controller2/HOME/EgmPathCorrTest.mod`.

---

## Task 8: Controller Configuration And Build

- [x] Reconfigure CMake for the new source path
  (`D:/ABB_egm/AFP_ABB_CPP/AFP_ABB_CPP-pathcorr`) with MinGW 13.1, Qt 6.8.3,
  vcpkg `x64-mingw-dynamic`.
- [x] `cmake --build build --target AFP_ABB_CPP -j 8` succeeds; the POST_BUILD
  step copies `config/` into `build/config/`.
- [ ] Virtual controller configuration (must be verified in RobotStudio):
  - `UdpUc`: `UCdevice`, remote `127.0.0.1`, remote port `6510`,
    local port `6511`.
  - `External Motion Interface Data`: `pathCorr` with **Level = Path**.
  - Restart the controller after changing either.
- [x] Copy `EgmPathCorrTest.mod` into the running HOME.

---

## Environment Switch Checklist

| Step | Real IRC5 | RobotStudio VC |
| --- | --- | --- |
| `robot.ip` | `192.168.0.104` | `127.0.0.1` |
| `robot.transport.type` | `plc` | `socket` |
| `robot.monitor.enabled` | `true` | `false` |
| `ftp.ip` | `192.168.0.104` | `127.0.0.1` |
| `ftp.local_home_dir` | `""` (FTP) | `.../Virtual Controllers/Controller2/HOME` |
| `egm_pressure.robot_ip` | `192.168.0.104` | `127.0.0.1` |
| `egm_pressure.manual_z_corr_mm` | `0.0` | `0.0` (PI path active) |
| `Motion.mod` `ipController` | `192.168.0.104` | `127.0.0.1` |
| `Motion.mod` `use_plc_forwarding` | `TRUE` | `FALSE` |
| Program pointer | normal production entry | `PP to Routine` -> `main_task` |

After editing `config/env_config.json`, rebuild (or copy the file to
`build/config/`) and restart `AFP_ABB_CPP.exe`; the configuration is read once
at startup.

---

## Verification Record

- Config with `//` lines parses correctly after `stripLineComments`: reads
  `ip=127.0.0.1`, `transport=socket`, `monitor=false`, `ftp=127.0.0.1`,
  `egm=127.0.0.1`, `manual=0.0`.
- Release build `build/AFP_ABB_CPP.exe` produced successfully; `build/config/`
  refreshed.
- File upload without FTP: the dialog opens at `rapid/HOME`; the module is
  copied to the configured HOME and the upload state is set.
- EGM link: one run logged 772 received / 772 sent; no `ERR_UDPUC_COMM`.
- Baseline path: `X` moved from about `1029 mm` to `989 mm` (40 mm `-X`) and
  the task ended at `ENDPROC` without errors.
- Observed error chain while tuning the test path: `50501` (zero-distance
  `MoveL`), `50050` (axis 3 out of range), `50436` (configuration), `50026`
  (near singularity), `50058` (path parallel to tool Z). Final module avoids
  all of them.
- `egm_pressure_feeder.exe` builds successfully with
  `cmake --build build --target egm_pressure_feeder -j 8`. Quick smoke run:
  `--pattern step --mean 1.5 --step 2.5 --step-at 3 --duration 60` publishes
  on domain 0, topic `afp.pressure.sample`, prints per-second lines like
  `t=3.0s seq=29 mean=2.500` and exits cleanly after 40 frames.
- Open-loop `manual_z_corr_mm=1.0` check: EGM output ramps up to `1.000 mm`;
  robot endpoint offset confirms sign convention is correct (`+z_corr`
  presses along tool Z).
- `41830` root causes identified and addressed: (1) old test path had a mid
  `fine` stop that paused the EGM stream while the socket closed; (2)
  `stopListening()` closed the port before the robot finished sending;
  (3) transient socket thread death was permanent in the old code. All three
  are mitigated by the current code (no mid `fine`, 1500 ms drain, 1 s
  watchdog retry).

---

## Troubleshooting

| Symptom | Cause | Fix |
| --- | --- | --- |
| `12029` FTP connect failed | Virtual controller has no FTP on port 21 | Set `ftp.local_home_dir` |
| `40529` file access error at `FileSize` | Wrong HOME folder (Pack&Go template vs running copy) | Point `local_home_dir` at `Virtual Controllers\Controller2\HOME` |
| `10065` Snap7 PLC error | No PLC in the virtual cell | Set `transport.type=socket` |
| `41581` socket timeout in TASK1 | `Motion.main` polling loop has no PC command | Expected; or run the test module directly |
| `SocketBind` "must be created" in TASK2 | `VAR` socket handle invalid after restart/PP move | Set PP to Main and restart the task |
| `50501` short distance motion | `MoveL` to the current pose | Start `EGMMoveL` from the current pose |
| `50050` / `50436` / `50026` | Axis 3 limit or wrist singularity | Jog to a mid-range pose; move toward the base |
| `50058` tool coordinate system | Path parallel to tool Z | Use a horizontal path |
| `40223` execution error | Wrapper for an unrecoverable error | Read the companion event / program pointer |
| Immediate `50050` after start | `PP to cursor` in the middle of `main_task` | Use `PP to Routine` |
| `TPWrite` text not visible | Operator messages are not in the event log | Open **View -> Output**, or the FlexPendant message bar |
| **`41830` UDP send failed** | Robot's `sendto` returns `-1` because PC UDP port is closed | Three root causes: (1) old path had mid `fine` stops → fixed with single continuous `EGMMoveL`; (2) socket closed before robot paused → fixed with 1500 ms drain; (3) transient thread death was permanent → fixed with watchdog auto-restart. **If the host app is closed mid-path, 41830 is unavoidable** — always keep `AFP_ABB_CPP.exe` running during RAPID execution |
| EGM frames stuck / zero advance | `serverThread_` died silently | Check `status.lastError` in the EGM tab; watchdog auto-restarts within 1 s if `listening_=true`; verify only one AFP instance is bound to UDP 6510 (`netstat -ano -p UDP \| findstr :6510`) |
| "Pressure DDS" shows Degraded | No pressure DDS publisher running or sample stale | Run `build\egm_pressure_feeder.exe --pattern constant --mean 1.5 --duration 30`; check `stale_timeout_ms` (default 300 ms) |
| Multiple `AFP_ABB_CPP.exe` instances | Two copies bound to UDP 6510 → second fails silently | Close all instances, restart one; check with `tasklist \| findstr AFP_ABB_CPP` |

---

## Remaining Work

1. Run closed-loop PI pressure tests with `egm_pressure_feeder.exe`:
   - Set `target_pressure` and PI gains in the EGM tab, enable correction
   - Run feeder step-up → confirm `z_corr` ramps positive (compress)
   - Run feeder step-down → confirm `z_corr` goes negative (press down)
   - Run `--drop-at 5` → confirm PI ramps to zero after 300 ms stale timeout
2. Confirm `Level = Path` on `pathCorr` and local port `6511` on `UCdevice` in
   the virtual controller, then restart it.
3. On-site IRC5 commissioning: UdpUc and `pathCorr` creation, `Motion.mod`
   recompile, zero-correction dry run, open-loop `+/-1 mm` sign check,
   closed-loop tuning with real pressure sensor, fault injection.
4. Remove leftover locked executables `build/AFP_ABB_CPP.exe.old` and
   `.old2` after closing the stale processes.
5. Verify watchdog auto-restart by killing the UDP worker thread (requires a
   temporary test hook) and confirming a fresh listener is available within 1 s.
