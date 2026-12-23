# FMOD Symbols and Version Differences

## Coverage

Host builds export `FMOD_*` C symbols, `FMOD5_*` aliases on 2.x, `FMOD::*` and
`FMOD::Studio::*` C++ methods, and `FMOD_SDL_Register`.
Guest modules export only `faux_wire_*`, `malloc`, and `free` so `--gc-sections`
drops unused vendor code.

Studio bank loading, playback, events, buses, VCAs, and Core system and channel
control forward to the guest, while `FMOD_Studio_ParseID` runs on the host
without booting WAMR.
Core DSP graphs, Geometry, Reverb3D, and Recording are not exported.

Unforwarded entry points in `src/abi/` follow two policies:

- Calls requiring native callbacks, custom sound or file-system hooks, command
  replay, or unimplemented queries log an error and return `FMOD_ERR_UNSUPPORTED`.
- Startup hints and optional telemetry getters return `FMOD_OK` with zero or
  null outputs, so initialization and debug overlays keep running.

## FMOD 1.10 and 2.x mapping

FMOD 2.0 reworked several Studio APIs relative to 1.10; the wire layer bridges
both directions:

- Parameters: 1.10 exposes `FMOD_STUDIO_PARAMETERINSTANCE*` handles, whereas 2.x
  addresses parameters by name or `FMOD_STUDIO_PARAMETER_ID`. Wire operations
  always use parameter IDs; a 1.10 host issues synthetic `ParameterInstance`
  handles from a host table, and a 1.10 guest maps `{index, 0}` IDs to
  index-based calls.
- Sustain points: 1.10 `HasCue` / `TriggerCue` and 2.x `HasSustainPoint` /
  `KeyOff` share the same wire operations.
- 3D distance: 1.10 `GetMinimumDistance` / `GetMaximumDistance`, 2.00-2.03
  2-argument `GetMinMaxDistance`, and 2.04 3-argument `GetMinMaxDistance` share
  `Studio_EventDescription_GetMinMaxDistance`.
- Core system accessor: 1.10 `Studio_System_GetLowLevelSystem` and 2.x
  `Studio_System_GetCoreSystem` both map to `Studio_System_GetCoreSystem`.

## Behavior after `EventInstance_Release`

Native FMOD keeps a released `EventInstance` alive until playback stops, so its
`userdata` and 1.10 `ParameterInstance` handles remain valid during fadeout.
`fauxmod` reclaims the host `userdata` slot and synthetic `ParameterInstance`
handles immediately upon `Release` or `ReleaseAllInstances`, while direct calls
on the instance itself continue working until playback ends.

## Auditing a consumer

`tools/symbol_inventory.py` checks the FMOD P/Invoke imports of .NET
assemblies against `src/abi/` and built `guest/build/*.faux.exports` lists:

```sh
python3 tools/symbol_inventory.py \
  --consumer /path/to/App.dll \
  --require FMOD_Studio_System_GetBankCount
```
