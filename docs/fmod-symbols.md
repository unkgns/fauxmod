# FMOD Symbols and Version Differences

## Coverage

Host builds export `FMOD_*` C symbols (plus `FMOD5_*` aliases on 2.x), C++
methods for `FMOD::*` and `FMOD::Studio::*`, and `FMOD_SDL_Register`. Guest
modules export only the 201 `faux_wire_*` functions plus `malloc` and `free`,
so `--gc-sections` drops unused vendor code.

Most Studio playback, bank loading, event, bus, VCA, and Core system/channel
APIs are implemented. `FMOD_Studio_ParseID` is handled directly on the host
without booting WAMR.

APIs that are not forwarded to the guest follow two explicit rules:

1. **Rejected with `FMOD_ERR_UNSUPPORTED` (and an error log)** when faking
   success would hide missing behavior or require host pointers/callbacks:
   - Event, system, DSP, custom file-system, and async I/O callbacks
   - `FMOD_System_CreateSound` / `CreateStream`, `GetSoundInfo`, and `LoadBankCustom`
   - `GetAdvancedSettings` / `SetAdvancedSettings` and DSP plugin registration
   - `FMOD_Studio_CommandReplay_*` and `StartCommandCapture` / `StopCommandCapture`
   - `GetMemoryUsage`, `GetUserProperty*`, parameter label queries/setters, global
     parameter list queries, and 2.04 audio-table helpers
   - `Bus_SetPortIndex` (the HTML5 backend has no output ports)
2. **Neutral `FMOD_OK` stubs** for startup hints and optional telemetry where
   returning an error would needlessly break game initialization or debug HUDs:
   - `FMOD_Memory_Initialize` (logs a warning), `FMOD_Thread_SetAttributes`
   - `FMOD_System_GetOutputHandle` (`NULL`)
   - `EventInstance_GetCPUUsage` / `Bus_GetCPUUsage` (`0`, `0`)
   - `Bus_GetPortIndex` (`0`), `EventDescription_IsDopplerEnabled` (`0`)

Core DSP, Geometry, Reverb3D, and Recording APIs are not exported.

## 1.10 and 2.x differences

FMOD 2.0 changed several Studio APIs relative to 1.10; the wire layer maps both
directions:

- Parameters: 1.10 returns `FMOD_STUDIO_PARAMETERINSTANCE *` handles from
  `EventInstance_GetParameter` and uses `GetParameterValue` / `SetParameterValue`.
  2.x addresses parameters on `EventInstance` and `System` by name or
  `FMOD_STUDIO_PARAMETER_ID`. The wire layer only uses by-ID ops, so a 1.10
  host always allocates synthetic `ParameterInstance` handles (bit 31 set) in a
  host table, whichever guest it runs on. A 1.10 guest maps `{index, 0}` IDs
  onto 1.10's index-based calls.
- Sustain points and cues: `HasCue` / `TriggerCue` (1.10) and
  `HasSustainPoint` / `KeyOff` (2.x) share the same wire ops.
- 3D min/max distance: `GetMinimumDistance` + `GetMaximumDistance` (1.10),
  2-arg `GetMinMaxDistance` (2.00-2.03), and 3-arg `GetMinMaxDistance` (2.04)
  all go through `Studio_EventDescription_GetMinMaxDistance`.
- Core system getter: `Studio_System_GetLowLevelSystem` (1.10) and
  `Studio_System_GetCoreSystem` (2.x) both map to `Studio_System_GetCoreSystem`.

## Known differences from FMOD

- **Handles and userdata after `EventInstance_Release`**: FMOD keeps a released
  instance alive until it stops, so its userdata and (1.10) `ParameterInstance`
  handles keep working while it plays. fauxmod drops both as soon as
  `Release` (or `EventDescription_ReleaseAllInstances`) is called: afterwards
  `GetUserData` returns `NULL` and `ParameterInstance_*` return
  `FMOD_ERR_INVALID_HANDLE`. Calls on the instance itself (by-name parameters,
  `Stop`, `GetPlaybackState`, ...) still work until it really ends.
  - Userdata: every host/guest combination.
  - `ParameterInstance`: 1.10 hosts only (2.x has no such API).
  - Released instances are normally one-shots, so this rarely matters.

## Checking a consumer

`tools/symbol_inventory.py` compares the FMOD P/Invoke imports of one or more
.NET assemblies against `src/abi/` and the built `guest/build/*.exports`:

```sh
python3 tools/symbol_inventory.py \
  --consumer /path/to/App.dll \
  --require FMOD_Studio_System_GetBankCount
```
