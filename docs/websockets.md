<!-- Written by: Claude:claude-sonnet-5.6
     Edited and reviewed by: BitRate27 <bitrate27@gmail.com> -->

# obs-websocket support

What DistroAV offers to an [obs-websocket](https://github.com/obsproject/obs-websocket)
client (protocol v5, included with OBS):

- [Network Monitor](#network-monitor): query and set Network Monitor options.
- [NDI outputs](#ndi-outputs): starting, stopping and renaming the plugin's outputs
  with OBS's standard requests.
- [NDI sources and filters](#ndi-sources-and-filters): the kinds to use with OBS's
  standard requests.

DistroAV sends no vendor events of its own, and has no websocket requests for PTZ.

## Network Monitor

These are made with obs-websocket's `CallVendorRequest`, with the vendor name
`distroav`. They are registered once every OBS module has loaded.

| `requestType` | `requestData` | Response data |
|---|---|---|
| [`GetNetworkMonitorEnabled`](#getnetworkmonitorenabled) | none | `{"enabled": <boolean>}` |
| [`SetNetworkMonitorEnabled`](#setnetworkmonitorenabled) | `{"enabled": <boolean>}` | `{"enabled": <boolean>}` |
| [`DumpNetworkMonitorToLog`](#dumpnetworkmonitortolog) | none | empty |

A complete message, as sent by the client:

```json
{
  "op": 6,
  "d": {
    "requestType": "CallVendorRequest",
    "requestId": "1",
    "requestData": {
      "vendorName": "distroav",
      "requestType": "SetNetworkMonitorEnabled",
      "requestData": { "enabled": true }
    }
  }
}
```

The plugin's answer is the `responseData` inside obs-websocket's own
`responseData`:

```json
{
  "op": 7,
  "d": {
    "requestType": "CallVendorRequest",
    "requestId": "1",
    "requestStatus": { "result": true, "code": 100 },
    "responseData": {
      "vendorName": "distroav",
      "requestType": "SetNetworkMonitorEnabled",
      "responseData": { "enabled": true }
    }
  }
}
```

### GetNetworkMonitorEnabled

Answers whether monitoring is on, and changes nothing.

### SetNetworkMonitorEnabled

Switches monitoring on or off. It does the same as the Network Monitor dialog's
"Monitor" checkbox, and is saved like it, so it survives a restart of OBS.

- `enabled` is required and must be a JSON boolean: `"true"` and `1` are refused.
- Asking for the state it is already in is not an error.
- Switching on starts from clean statistics.
- Switching off gives up the monitor's current pass, and answers once the monitor
  has stopped (a fraction of a second).

### DumpNetworkMonitorToLog

Writes the sender, receiver, adapter and NDI Config reports to the OBS log. It does
the same as the dialog's "Dump to OBS Log", without the confirmation.

- The figures are those of the monitor's last pass (one about every second), so
  they are empty just after switching on.
- The NDI Config Report may be written just after the answer.
- The first line is `NDI Network Monitor Report format: 1`, for programs that read the
  report back from the log. The number goes up when a line is renamed or removed, or its
  value changes meaning, not when one is added.
- Values labelled `%` are percentages with two decimals: `4.32` is 4.32 %.
- `N/A` is a value that was not determined, such as a multicast test that was not run.

### Errors

When DistroAV refuses a request, `requestStatus` still reports success, because
the call itself reached the plugin. Look for `error` in the plugin's response data:

```json
{ "error": "invalid_request", "message": "'enabled' must be given, as true or false" }
```

| `error` | Returned by | Meaning |
|---|---|---|
| `invalid_request` | `SetNetworkMonitorEnabled` | `enabled` is missing or is not a boolean. |
| `monitor_off` | `DumpNetworkMonitorToLog` | Monitoring is off, so there is nothing to dump. |
| `not_available` | all | The Network Monitor is not running (OBS is closing, for example). |

`message` is for people to read; test `error`.

## NDI outputs

The plugin's outputs are ordinary OBS outputs of kind `ndi_output`, so OBS's
standard output requests work on them, with these values of `outputName`:

| `outputName` | Sends | Exists |
|---|---|---|
| `NDI Main Output` | The program | Once OBS has finished loading |
| `NDI Preview Output` | The Studio Mode preview | Once OBS has finished loading |
| `NDI Canvas Output` | The canvas chosen in the output settings | Only while that canvas exists |

An output exists whether or not it is switched on. All of them are created again
when the profile changes, and the canvas output when the scene collection does.

| Request | Use |
|---|---|
| `GetOutputList` | Lists the outputs that exist. |
| `GetOutputStatus` | `outputActive` says whether the output is running. |
| `StartOutput`, `StopOutput`, `ToggleOutput` | Start or stop the output. |
| `GetOutputSettings`, `SetOutputSettings` | Read or change the NDI name and groups. |

For example, the `d` of a request that stops the main output:

```json
{
  "requestType": "StopOutput",
  "requestId": "2",
  "requestData": { "outputName": "NDI Main Output" }
}
```

- Starting or stopping an output this way is saved as its on/off setting, as if
  done in the output settings dialog. It is saved when the output reports the
  change, which can be after the request has been answered.
- To confirm that an output started, check `GetOutputStatus`.
- Start `NDI Preview Output` from the dialog first. The plugin sets up the
  preview's video only when it starts the output itself, so a `StartOutput` on a
  preview output it has not started since creating it sends the program video.
- `SetOutputSettings` changes the output's NDI name (`ndi_name`) and groups
  (`ndi_groups`), and the plugin saves both. If the output is running, its NDI sender
  is restarted with them. Characters the plugin does not allow in a name are
  replaced, so read the name back with `GetOutputSettings`.
- Send one `SetOutputSettings` at a time for an output, and wait for its answer.
  OBS does not protect an output's settings from two changes at once.

`StartOutput` and `SetOutputSettings` report success even when the plugin refuses a
start or finds a problem. The reason is in the OBS log, and in the output's last error
for plugins and scripts (`obs_output_get_last_error()`). These start with a
code (an unsupported color format has its code, `ERR-410`, only in the log):

| Code | Meaning |
|---|---|
| `WARN-413` | There is no video or audio to send. |
| `WARN-415` | OBS refused to begin the capture. |
| `WARN-416` | The NDI sender could not be created. |
| `WARN-433` | Overlapping start: the output is already started or starting. |
| `WARN-434` | The output was stopped, or its new NDI sender could not be created, while it was starting. It is off. |
| `WARN-435` | Two settings changes overlapped. Both were handled, one after the other: read the settings back. |

The last error is cleared by the next start or the next change of NDI sender.

## NDI sources and filters

These are ordinary OBS inputs and filters. Use the standard requests, such as
`CreateInput`, `GetInputSettings`, `SetInputSettings`, `CreateSourceFilter` and
`SetSourceFilterSettings`, with these kinds:

| Kind | Type | Purpose |
|---|---|---|
| `ndi_source` | input | Receives an NDI stream. |
| `ndi_filter` | filter | Dedicated NDI output for a source or scene. |
| `ndi_audiofilter` | filter | Dedicated NDI output for audio only. |
| `premultiplied_alpha_filter` | filter | Corrects premultiplied alpha; sends no NDI. |

The names of the settings are the `PROP_*` definitions at the top of
[`ndi-source.cpp`](../src/ndi-source.cpp) and the `FLT_PROP_*` ones in
[`ndi-filter.cpp`](../src/ndi-filter.cpp). For example, `ndi_source_name` is the NDI
source to receive, and `ndi_filter_ndiname` is the name a filter sends under.

## For developers

- The request handlers and their registration are at the end of
  [`network-monitor.cpp`](../src/network-monitor.cpp). `plugin-main.cpp` registers
  them in `obs_module_post_load()` and stops them in `obs_module_unload()`.
- The part of obs-websocket's vendor API they use is in
  [`obs-websocket-vendor.hpp`](../src/obs-support/obs-websocket-vendor.hpp).
- The handlers run on obs-websocket's threads and must not wait for the UI thread,
  which waits for a request in progress when the plugin unloads. Queue UI work
  without waiting for it, as `DumpNetworkMonitorToLog` does.
- The integration tests are
  [`test_network_monitor_websocket.py`](../tests/integration/test_network_monitor_websocket.py)
  for the vendor requests, and
  [`test_settings_persistence.py`](../tests/integration/test_settings_persistence.py)
  for starting and stopping the main output.
- [`websocket_requests.html`](../tests/integration/websocket_requests.html) sends the
  requests on this page by hand. Open it in a browser and connect it to OBS.
- When you add, change or remove a request, update this file and that page.
