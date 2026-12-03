# RobotStudio Virtual Controller Commissioning Design

Date: 2026-12-03

Status: Implemented. This document describes why and how the AFP_ABB_CPP host
application and the RAPID modules were adapted so the EGM pressure
path-correction feature (Slice M) can be exercised against a RobotStudio
virtual controller (VC), and how to switch the same code base between the real
IRC5 cell and the virtual environment.

The as-built code changes are listed in
`docs/plans/2026-12-03-afp-abb-cpp-robotstudio-virtual-controller-implementation.md`.

---

## 1. Goals And Non-Goals

Goals:

- Run the existing EGM loop and the existing robot print workflow against a
  RobotStudio virtual controller without maintaining a separate code branch.
- Keep one configuration file and one RAPID source tree, with a clearly marked
  two-line switch for every environment-specific value.
- Provide a deterministic way to inject a fixed `z_corr` on the host side when
  no pressure DDS source exists in the virtual cell.
- Provide a standalone RAPID test path module that verifies the sign and
  magnitude of the EGM path correction.
- Provide a synthetic DDS pressure feeder so the full closed-loop PI path can
  be exercised on the virtual controller without a real sensor.
- Resolve `RAPID 41830` (UDP send failure) during EGM path execution via
  drain-before-close and watchdog auto-restart.

Non-goals:

- No change to the EGM wire protocol, ports, control law, or safety limits.
- No new threads, sockets, or dependencies.
- No change to the production PC-to-robot command protocol (`LOAD_MOD`,
  `PAUSE`, `CONTINUE`, `STOP`).
- The virtual cell is a development aid only; acceptance still happens on the
  real IRC5.

---

## 2. Environment Differences That Drive The Design

| Item | Real IRC5 cell | RobotStudio virtual controller | Switch mechanism |
| --- | --- | --- | --- |
| Siemens PLC (Snap7, 192.168.0.201) | Required for start/pause/stop handshake | Not present (error 10065) | `robot.transport.type` = `plc` / `socket` |
| FTP server on port 21 | Available | Not available (error 12029) | `ftp.local_home_dir` empty / local HOME path |
| Controller `HOME:` folder | Reached over FTP | Local folder on disk | Same field as above |
| Robot socket server | `192.168.0.104:5010` | `127.0.0.1:5010` | `robot.ip` + `Motion.mod` `ipController` |
| EGM peer | PC LAN address, port 6510 | `127.0.0.1:6510`, local port 6511 | Controller `UdpUc` / `External Motion Interface Data` |
| Pressure and pose DDS | Published by the cell | Not published | `egm_pressure.manual_z_corr_mm` debug override |
| TASK2 monitoring | Optional | Usually not needed | `robot.monitor.enabled=false` |
| Controller configuration store | `Controller Data\Controller2\SYSPAR` is authoritative | Running copy under `Virtual Controllers\Controller2` | Copy the path file into the running HOME |

Key observation that caused the most confusion: a Pack&Go style folder may
contain `Controller Data\Controller2\HOME`, but the **running** virtual
controller reads `Virtual Controllers\Controller2\HOME`. Writing to the wrong
one produces RAPID error `40529` (file access error) at `FileSize`.

---

## 3. Switching Strategy

Every environment-specific value is expressed as **two adjacent lines**, one
commented:

- JSON files: the host application strips full-line `//` comments before
  `QJsonDocument::fromJson`, so real and virtual values can coexist in one
  file. Only lines whose first non-space characters are `//` are dropped;
  strings containing `http://` are unaffected.
- RAPID files: `PERS` declarations keep one active line and one commented line.
  Important: `PERS` values persist in the controller across module recompiles.
  A changed initializer does **not** overwrite the value stored in the running
  system. After recompiling `Motion.mod`, verify `ipController` and
  `use_plc_forwarding` in the RAPID variable view and set them explicitly.

Switching to the virtual environment means: enable the second line, comment
the first. Switching back to the real cell means the opposite.

---

## 4. Host-Side Design

### 4.1 Transport selection replaces an unused field

`robot.transport.type` was parsed but never used. It now means:

- `plc`: the production behavior. `startPrint`, `pausePrint`, `continuePrint`,
  and `stopPrint` send the socket message and then run the PLC handshake.
- Any other value (for example `socket`): socket-only. The same methods send
  the side message and return success without touching the PLC.

The flag is resolved once in the `RobotPrintService` constructor
(`plcEnabled_ = transportType == "plc"`). The interface-based constructor used
by tests keeps `plcEnabled_ = true`, so existing test behavior is unchanged.

### 4.2 Upload path selection

`ftp.local_home_dir`:

- Empty: the existing FTP upload path is used.
- Non-empty: `FtpService` validates the selected `.mod`, then copies it into
  the configured controller HOME folder instead of opening FTP. The upload
  state is set exactly as for a successful FTP upload, so `LOAD_MOD` proceeds
  unchanged.

The file dialog now prefers `<exe>/../rapid/HOME` (repository layout when
running from `build/`), then `<exe>/rapid/HOME`, then `<exe>/mod_files`.

### 4.3 Manual `z_corr` override

In a virtual cell there is no pressure DDS, so the PID output is always zero
and the correction path cannot be exercised. A debug-only field was added:

- `egm_pressure.manual_z_corr_mm` (default `0.0`).
- When non-zero **and** the operator has enabled correction, the controller
  bypasses the PID, ramps `manualOutputMm_` toward the value at
  `dz_max_per_cycle_mm` per cycle, clamps it to `±z_max_mm`, and returns it.
- When the field is zero, the normal PID path is used and the debug state is
  reset to zero.
- The field is parsed with a signed reader; the rest of the EGM block keeps its
  non-negative validation.

This keeps the debug injection inside the existing 48 ms beat and inside the
existing safety limits; no new output path is introduced.

### 4.4 Synthetic DDS pressure feeder

A host-side tool was added to publish synthetic `AfpPressureSample` DDS
messages so the full closed-loop PI path can be exercised on the virtual
controller **without a real pressure sensor**. The feeder is a standalone
executable (`build/egm_pressure_feeder.exe`) that links against the same
repository-generated Fast DDS types that `PressureSampleSubscriber` expects;
no external Python DDS binding is required.

Protocol match with the production pipeline:

| Item | Feeder value | Production value |
| --- | --- | --- |
| DDS type | `AfpPressureSample` | same |
| Topic | `afp.pressure.sample` | same |
| Domain | `0` | same |
| QoS | `RELIABLE`, `data_sharing().off()` | RELIABLE |

Supported command-line patterns drive specific PI controller behaviours:

| Pattern | CLI | PI behaviour exercised |
| --- | --- | --- |
| Constant | `--pattern constant --mean 1.5 --duration 30` | Steady-state setpoint tracking |
| Step-up | `--pattern step --mean 1.5 --step 2.5 --step-at 3` | `mean > setpoint` → `z_corr` ramps **up** (compress) |
| Step-down | `--pattern step --mean 2.5 --step 1.5 --step-at 3` | `mean < setpoint` → `z_corr` goes **negative** (press down) |
| Sine | `--pattern sine --mean 1.8 --amplitude 0.3 --period 5` | Dynamic response, phase lag, oscillation margin |
| Stale-drop | `--drop-at 5` (any pattern) | Sample goes stale → PI ramps to zero within `stale_timeout_ms` |

Each sample fills all nine `AfpPressureSample` fields so the
`pressureSubscriber_.snapshot()` path is identical to production:
`timestamp_ms`, monotonic `sample_sequence`, `raw_value`, `mean_value`,
`variance_value`, `standard_deviation_value`, `peak_value`,
`window_ready=true`, `sensor_running=true`. Sine patterns also populate
`variance`/`std_dev` so the subscriber receives realistic statistical data.

The feeder is not a build prerequisite of `AFP_ABB_CPP.exe`; it is a separate
target in `CMakeLists.txt` (`egm_pressure_feeder`) that shares the same Fast
DDS package and generated type headers.

### 4.5 UDP watchdog auto-restart and socket drain for 41830 fixes

Two runtime robustness features were added to address `RAPID 41830` (UDP send
failure) seen during mid-path EGM execution and after host restarts:

**Watchdog auto-restart** (`EgmPressureController::refreshStatus`): the 100 ms
status timer checks whether `serverThread_` is still alive while
`listening_=true && stopping_=false`. If the thread has finished (e.g. socket
bind failed, uncaught exception inside the UDP loop), it is joined, deleted,
and `launchServerThread()` creates a new one. Restart attempts are rate-limited
to **once per second** via `lastRestartAttempt_`. This means a transient UDP
failure does not require the operator to click **Start Listening** again; the
next RAPID `EGMMoveL` finds a fresh listener.

**Drain-before-close** (`EgmPressureController::tryFinishStop`): the previous
`stopListening()` called `requestStop()` on the socket immediately, which
closed the bound port while the robot was still inside an `EGMMoveL` segment.
The robot's next `sendto` received `ICMP port unreachable` and the FlexPendant
logged `41830`. The new sequence:

1. `stopListening()` sets `correctionEnabled_=false`, clears `listening_`
2. PI ramps `z_corr` to zero over `rampRateMmPerS` (max 2 s)
3. Then fires `tryFinishStop` which **does not close the socket** until either:
   - the EGM stream has been **silent ≥1500 ms** (robot finished or paused), or
   - the hard deadline of **30 s** has elapsed (safety fallback)
4. Only then `stopWorkerNow()` closes the socket and tears down DDS

With this sequence, the robot never sees a closed port mid-send, and `z_corr`
is already zero when the path ends so no residual correction lingers into the
next motion segment.

### 4.6 Monitoring

`robot.monitor.enabled=false` in the virtual environment. The PC does not open
the TASK2 monitoring socket and the TASK2 RAPID task does not need to run.
This removes the `41581` socket-timeout noise from the empty polling loop.

---

## 5. RAPID-Side Design

### 5.1 `Motion.mod` environment switches

```rapid
!PERS bool use_plc_forwarding:=TRUE;  !real cell (Siemens PLC connected)
PERS bool use_plc_forwarding:=FALSE;  !RobotStudio virtual controller (no PLC I/O)
```

```rapid
!PERS string ipController:="192.168.0.104"; !real IRC5
PERS string ipController:="127.0.0.1";      !RobotStudio virtual controller
```

`serverPort` stays `5010` in both environments. `useEgmPathCorr` stays `FALSE`
in the module and is enabled explicitly for a path-correction run.

Consequences:

- With `use_plc_forwarding=TRUE` in a virtual cell, `plc_step` writes I/O
  signals that do not exist and the task stops with an unrecoverable error.
- `Motion.main` is a socket server that polls with `SocketReceive ... \Time:=0.05`.
  The `ERR_SOCK_TIMEOUT` handler recovers and loops; the event log therefore
  shows regular `41581` entries while no command arrives. This is normal.

### 5.2 Standalone test path module

`rapid/HOME/EgmPathCorrTest.mod`:

- `file_attributes` is intentionally empty. Production metadata instructions
  wait for a PC handshake (`cmdVerified`) and would hang a standalone run.
- `main_task` computes a short path relative to the current TCP pose, enables
  EGM path correction, moves, resets EGM, and prints coordinates with
  `TPWrite` for verification.
- Configuration names: `pathCorr` (External Motion Interface Data) and
  `UCdevice` (UdpUc), sample rate 48 ms, mechanical unit `ROB_1`.

Motion constraints learned during commissioning:

| Symptom | Cause | Rule |
| --- | --- | --- |
| `50501` short distance motion (unrecoverable) | `MoveL` to the current pose | Do not approach the first point with a zero-length move; start `EGMMoveL` from the current pose |
| `50058` tool coordinate system error | Path almost parallel to tool Z | Keep the test path horizontal |
| `50050` / `50436` / `50026` | Axis 3 at its limit, or wrist near a singularity | Move toward the robot base; jog to a mid-range pose first |
| `40223` execution error | Wrapper for an unrecoverable error | Read the companion event; if none, check the program pointer |

For EGM path correction the External Motion Interface Data record must have
**Level = Path** (ABB manual). Without it EGM can activate but the first
`EGMMoveL` fails.

### 5.3 Start sequence

1. PC: `EGM` tab, **Start Listening** (UDP 6510 bound).
2. Controller: ensure `useEgmPathCorr=TRUE` for a production run, or start the
   test module directly.
3. Start the task with the program pointer at the routine start
   (**PP to Routine**). `PP to cursor` in the middle of `main_task` skips the
   initialization of `pStart/pMid/pEnd` and produces an immediate `50050`.
4. Stop with **Stop Listening** on the PC so the internal ramp brings `z_corr`
   to zero before the socket closes.

---

## 6. Verification Concept

### 6.1 Open-loop tests (manual_z_corr_mm debug override)

These verify the EGM link health, sign convention, and path-correction
direction without requiring DDS pressure data.

| Case | Setup | Pass criterion |
| --- | --- | --- |
| Baseline | `manual_z_corr_mm=0`, correction enabled | TCP follows the nominal 40 mm path (`X` decreases by about 40 mm); correction output 0.000 mm |
| Sign and magnitude | `manual_z_corr_mm=1.0`, correction enabled | Correction output ramps to 1.000 mm; endpoint is offset about 1 mm along tool Z versus the baseline |
| Link health | Any run | `framesReceived` equals `framesSent`; no `ERR_UDPUC_COMM` |

Observed during commissioning: a 40 mm `-X` path ran from `X≈1029` to
`X≈989` and stopped by itself at `ENDPROC`; 772 `EgmRobot` frames were
received and 772 `EgmSensor` replies were sent.

### 6.2 Closed-loop PI tests (synthetic pressure feeder)

These require `egm_pressure_feeder.exe` running alongside
`AFP_ABB_CPP.exe`. Set `manual_z_corr_mm=0.0` first so the PID path is active.
Recommended PI tunings for initial tests: `target_pressure=1.5`, `kp=0.05`,
`ki=0.5`, `kd=0`.

| Case | Feeder command | Setup | Pass criterion |
| --- | --- | --- | --- |
| Steady-state | `--pattern constant --mean 1.5 --duration 30` | `target_pressure=1.5`, correction enabled | `z_corr` converges to a small stable offset (PI nulls the error); "Pressure DDS" status shows OK |
| Step-up → compress | `--pattern step --mean 1.5 --step 2.5 --step-at 3 --duration 20` | `target_pressure=1.5`, correction enabled | After t=3 s, `z_corr` ramps **positive** at ≤0.1 mm/cycle (`dz_max`), peaks ≤3 mm (`z_max`); pressure mean tracks 2.5 bar |
| Step-down → press down | `--pattern step --mean 2.5 --step 1.5 --step-at 3 --duration 20` | `target_pressure=1.5`, correction enabled | After t=3 s, `z_corr` goes **negative** (press down); robot TCP Z shows downward offset |
| Sine response | `--pattern sine --mean 1.8 --amplitude 0.3 --period 5 --duration 20` | `target_pressure=1.8`, correction enabled | `z_corr` follows the pressure oscillation with phase lag; no unstable growth |
| Stale sample timeout | `--pattern constant --mean 2.5 --drop-at 5 --duration 15` | `target_pressure=2.5`, correction enabled | After t=5 s, pressure goes stale; within 300 ms (`stale_timeout_ms`) `z_corr` ramps to 0; "Pressure DDS" shows Degraded |

### 6.3 41830 error verification

| Case | Setup | Pass criterion |
| --- | --- | --- |
| No 41830 on continuous path | Single 80 mm `EGMMoveL` with no mid `fine` stop | Robot completes at `ENDPROC`; EGM frame count ≈330 (16 s × ~6.9 fps); no FlexPendant `41830` |
| Drain-before-close | Click **Stop Listening** mid-path | Robot does not see port close during the active segment; `z_corr` returns to zero before the next `EGMMoveL` |
| Watchdog recovery | Force UDP thread exit (e.g. close host app briefly then re-open) | Next `EGMMoveL` finds a fresh listener within 1 s; no manual "Start Listening" required |

---

## 7. Risks And Mitigations

- **Persisted `PERS` values**: a recompiled module may still run with the old
  `ipController` or `use_plc_forwarding`. Mitigation: verify both in the RAPID
  variable view after every switch.
- **Wrong controller HOME**: a stale Pack&Go folder looks plausible.
  Mitigation: the configured `local_home_dir` must point at
  `Virtual Controllers\Controller2\HOME`.
- **Debug override left enabled**: `manual_z_corr_mm` bypasses the pressure
  loop. Mitigation: restore `0.0` after virtual tests.
- **Program pointer placement**: `PP to cursor` bypasses initialization.
  Mitigation: always use `PP to Routine`.
- **Virtual station not attached**: the 3D robot may not move even though the
  controller executes the path. Mitigation: judge by `TPWrite` coordinates and
  EGM frame counters.
- **41830 UDP send mid-path**: host app closed/restarted during an active
  `EGMMoveL` → robot sees `ICMP port unreachable`. Mitigation: keep
  `AFP_ABB_CPP.exe` running while RAPID executes; drain-before-close waits for
  1500 ms of silence before the socket closes. **Unfixable in code if the host
  is terminated abruptly** — the robot cannot distinguish "host is gone" from
  "host is not listening yet".
- **UDP thread death**: socket bind failure or uncaught exception inside the
  UDP loop. Mitigation: watchdog auto-restart fires within 1 s, rate-limited
  by `lastRestartAttempt_` to prevent crash loops.

---

## 8. Out Of Scope

- On-site IRC5 commissioning steps (UdpUc creation, `pathCorr` configuration,
  real PLC handshake, fault injection).
- Replacing the PC-side FTP upload for production; the FTP path remains the
  default when `local_home_dir` is empty.
- Removing the debug `manual_z_corr_mm` field; it is documented as debug-only.
