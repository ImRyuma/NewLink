# NLXR: separate server and plugin API (design note)

Status: paper design, nothing built. Branch `feature/nlxr`. It extends the runtime described in
`stream/runtime/README.md` (a VDXR fork without LibOVR, served today by `newlink_desktop.exe --runtime 1` through
`stream/src/nl_runtime.h`) and the Library (`docs/openxr-library.md`). It replaces the "Later" section of
`stream/DESIGN.md` on `docs/openxr-runtime-roadmap` where they disagree: activation is by HKLM `ActiveRuntime` while
NewLink runs, not by `XR_RUNTIME_JSON` only.

Ideas are taken from Monado (BSL-1.0, ideas only, no code copied) and compared with SteamVR. Sources are listed at the
end; Monado was read at commit `3bb5acd1` (2026-12-19). Anything marked **unverified** was not checked on a PC or in
documentation.

Words used below:

- **server**: `nlxr-server.exe`, the one NewLink process that talks to the headset (today `newlink_desktop --runtime`).
- **runtime**: `newlink-openxr.dll`, loaded by the OpenXR loader into a game.
- **client**: any process connected to the server: a runtime instance (one per game) or a plugin.
- **plugin**: a separate process that uses the plugin SDK (`nlxr.h` + `nlxr_client.lib`, MIT).
- **server clock**: `QueryPerformanceCounter` (QPC) ticks; see "Time".

## Frozen parts

Until the VIVE and Quest headsets are validated in SteamVR mode, this design changes nothing in `nl_protocol.h`, the
headset app, the encoders or pairing, does not make NLXR the default runtime and does not reach the tester packages.
What it would need from them later is listed in "Needs from frozen parts" near the end.

## 1. Process model

```
NewLink PC app (Electron)
  ├─ sets HKLM ActiveRuntime = NLXR while it runs (restores the previous value on exit / next start after a crash)
  └─ starts and supervises nlxr-server.exe  (--parent <app pid>, restarted if it dies)
        ├─ headset link: discovery, control channel, video encode, audio, tracking   (today's code, unchanged)
        ├─ compositor: game pictures + overlays + dashboard pages → encoder
        ├─ device registry, alignment, settings store, permission store
        ├─ pipe \\.\pipe\nlxr  (control channel, one instance per client)
        └─ starts plugins (Job object, kill-on-close), restarts them with a back-off
              ├─ plugin A (tracker driver)   ── nlxr_client.lib ──┐
              └─ plugin B (overlay app)      ── nlxr_client.lib ──┤
game.exe ── OpenXR loader ── newlink-openxr.dll ──────────────────┴── pipe + shared memory ── nlxr-server.exe
headset app (unchanged) ── network ── nlxr-server.exe
```

### Who starts whom

| Process | Started by | Ends when |
|---|---|---|
| PC app | the user | the user quits it |
| server | the PC app, at start (Library, SteamVR-less use) | the PC app ends (`--parent`, already in `desktop.cpp`), or the PC app stops it |
| plugin | the server, from the enabled manifests (`autostart`), or by the user from the plugin manager | the server ends (Job object), the plugin quits, or the user disables it |
| external plugin | the user (a tool that links the SDK, e.g. an overlay app) | itself; the server only sees its pipe close |
| game | the Library, Steam or the user | itself or `kQuitGame` |

The runtime never starts the server: the PC app owns its lifetime, and while NewLink is closed `ActiveRuntime` points
back to the previous runtime anyway. If a game still loads NLXR with no server (a crash between the two), the runtime
behaves as today: `xrGetSystem` returns `XR_ERROR_FORM_FACTOR_UNAVAILABLE`.

SteamVR mode stays as it is: the SteamVR driver keeps its own server for now. Merging the SteamVR driver's server into
`nlxr-server.exe` (one server for SteamVR, NLXR and desktop mode) is a later refactor, after headset validation.

### Crashes and restarts

| What dies | What the others see | Recovery |
|---|---|---|
| game | pipe broken (`ERROR_BROKEN_PIPE`), process handle signalled | server frees the session, its swapchains and regions; the primary role passes on (below) |
| plugin | same | its devices go "disconnected" (tracked bits cleared, `XrEventDataInteractionProfileChanged` to sessions that bound them), its overlays disappear; server restarts it after 1 s, 5 s, 30 s; 3 crashes in 5 minutes: disabled, the user is notified |
| server | clients see the pipe break and `server_heartbeat` stop | runtime: `XR_SESSION_LOSS_PENDING`, then `xrGetSystem` fails until a server is back; the game may recreate its session. Plugins: the SDK reconnects with a back-off and replays its registrations (devices, overlays, spaces), so a plugin needs no code for it. The PC app restarts the server (as it already restarts `newlink_desktop`) |
| PC app | server sees its parent end | server ends; `ActiveRuntime` restore is done at the PC app's next start (marker file) |

Heartbeat: the server writes `server_heartbeat_qpc` in its region at least every 100 ms (today's `server_alive`). The
pipe break is the primary signal; the heartbeat catches a hung server (2 s, as `kServerTimeoutMs` today).

### Several games and sessions at once

Same rules as Monado's `ipc_server_process.c`, with one difference about focus:

- **Primary session**: one non-overlay session is shown. The most recently started one becomes primary (the user just
  launched it); the dashboard can switch. The previous primary stays running in `XR_SESSION_STATE_SYNCHRONIZED` (not
  visible, `xrWaitFrame` still paced, its frames discarded). When the primary ends, the most recent remaining running
  session takes over; with none, the server shows the idle state (the headset's Library panel).
- **Overlay sessions** (`XR_EXTX_overlay`) and **plugin overlays** are drawn on top of the primary, ordered by their
  placement (section 5). They are `VISIBLE` whenever the headset shows anything.
- **Focus** (`FOCUSED`, i.e. receives input) belongs to exactly one session at a time: the primary, unless an overlay
  holds input focus (dashboard open, laser on an interactive overlay). Monado makes every overlay session focused at
  all times; NLXR does not, because two focused sessions would both act on the same trigger pull. Monado's per-client
  `io_blocks` (block poses, inputs, outputs) is the mechanism reused to mute inputs of a non-focused session.
- Limit: 16 clients with a session (Monado: `IPC_MAX_CLIENTS` 32); plugins without a session do not count.

### No headset

The server runs and serves plugins without a headset: devices, overlays, settings and events work, the compositor
runs on a timer at the last refresh rate (90 Hz by default) so overlay producers and `xr_tester`-style checks keep a
frame clock. Sessions: `xrGetSystem` keeps returning `XR_ERROR_FORM_FACTOR_UNAVAILABLE` until a headset has connected
once (games keep asking, as today). A headset that leaves during a session moves the session to `SYNCHRONIZED`
(frames paced by the timer, discarded) and back to `FOCUSED` on reconnect, instead of ending the session.

## 2. IPC

Two channels per client, as in Monado (a socket or pipe for calls, shared memory for data):

1. **Control channel** (cold): handshake, version and capability negotiation, object creation, handle passing,
   events, settings, notifications. Never used per frame.
2. **Shared memory regions** (hot): poses, inputs, haptics, frame timing, overlay state. Lock-free, no syscalls on
   the write path except an optional `SetEvent`.

### Control channel: a message-mode named pipe

Choice: one named pipe `\\.\pipe\nlxr-<user SID>`, `PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE |
PIPE_REJECT_REMOTE_CLIENTS`, one instance per client, overlapped I/O on the server's control thread. Main reason: the
pipe gives message framing and the client's PID (`GetNamedPipeClientProcessId`), which is what the server needs to
duplicate handles into the client; Monado's Windows path uses the same pair (named pipe + `DuplicateHandle`,
`ipc_server_mainloop_windows.cpp`, `ipc_message_channel_windows.cpp`).

Messages are small binary structs, little-endian, fixed-size fields, 8-byte aligned 64-bit fields (Monado's rule for
32-bit clients on a 64-bit service):

```c
typedef struct nlxr_msg_header {
    uint32_t size;        // whole message, header included, <= 64 KiB
    uint16_t type;        // NLXR_MSG_*
    uint16_t flags;       // bit 0: reply, bit 1: event (unsolicited, server -> client)
    uint32_t request_id;  // echoed in the reply; 0 for events
    int32_t  result;      // replies: nlxr_result
} nlxr_msg_header;        // followed by the type's payload struct, then variable data
```

Strings are UTF-8 with a `uint16_t` length prefix. The message list lives in one table (type, name, request struct,
reply struct, needed capability), from which the client stubs and the server's dispatch switch are generated by a
small Python script, as Monado generates `ipc_protocol_generated.h` from `src/xrt/ipc/shared/proto/*.json`. The
server checks the capability column before dispatching, so a call cannot skip the permission check.

Handshake:

```
client → HELLO      { abi_major, abi_minor, client_kind (runtime|plugin|tool), pid, plugin_id or exe name,
                      wanted capabilities[] }
server → HELLO_REPLY{ abi_major, abi_minor (min of both), granted capabilities[], denied[], server_version,
                      handles: server region (read-only view), client region (read-write view),
                      frame event, server process SYNCHRONIZE handle }
```

Version rules: same `abi_major` required (0.x: same minor too, the API is unstable until three internal sources use
it); otherwise the server answers `NLXR_ERROR_ABI` with its version, and the SDK reports it. Capabilities are strings
(`"devices.provide"`, see section 4); the reply lists what was granted, so a plugin can run degraded.

**Handle passing.** The server opens the client with `OpenProcess(PROCESS_DUP_HANDLE | SYNCHRONIZE)` from the pipe's
client PID and `DuplicateHandle`s its own objects into it; the handle values travel in the reply. Clients never send
handles: every shared object (sections, textures, fences, events) is created by the server, so a client cannot hand
the server a crafted resource. Exception: a game running elevated (higher integrity than the server) cannot be opened
by the server; the runtime then pulls the handles itself (`DuplicateHandle` from the server process, which it is allowed
to open). **Unverified**: how common elevated games are among OpenXR titles.

### Shared memory regions

Every section is unnamed (`CreateFileMapping` with no name) and reaches clients only by duplicated handle, so no
other process can open it by name (the current `Local\NewLinkRuntime` can be opened by any process of the session).

| Region | Created by | Written by | Mapped read-only by |
|---|---|---|---|
| server region (one) | server | server | every client |
| client region (one per client) | server | that client | server; for plugin device blocks also runtimes (read-only duplicate) |

The writer of each block is fixed: the server never writes into a client's blocks except the blocks that are
explicitly server → client (haptics and pointer queues), and readers treat every client-written byte as untrusted
(section 10).

Every region starts with a header and a table of contents, so blocks can be added or grown without a flag day: a
reader looks blocks up by type and ignores types it does not know; a block that grows keeps its old fields first and
says its `stride`.

```c
#define NLXR_MAGIC 0x52584C4Eu                 // "NLXR", as nl_runtime.h's kMagic

typedef struct nlxr_block_entry {
    uint32_t type;        // NLXR_BLOCK_*
    uint32_t version;     // of that block's layout
    uint32_t offset;      // from the region start, 64-byte aligned
    uint32_t count;       // number of elements (devices, slots, ...)
    uint32_t stride;      // bytes per element
    uint32_t reserved;
} nlxr_block_entry;

typedef struct nlxr_region_header {
    uint32_t magic;
    uint16_t abi_major, abi_minor;
    uint32_t header_size;                  // sizeof(nlxr_region_header) + block_count * sizeof(nlxr_block_entry)
    uint32_t region_size;
    uint32_t region_kind;                  // NLXR_REGION_SERVER, NLXR_REGION_CLIENT
    uint32_t block_count;
    _Atomic int64_t server_heartbeat_qpc;  // server region only
    int64_t qpc_frequency;                 // server region only: QueryPerformanceFrequency
    uint64_t generation;                   // changes when the server restarts
    nlxr_block_entry blocks[];             // block_count entries
} nlxr_region_header;
```

Only two concurrency primitives are used, both lock-free with one writer:

1. **Broadcast ring**: one writer, any number of readers, the writer never waits and overwrites the oldest entry;
   each entry carries its own sequence number (a per-entry seqlock, the same idea as `Seq<T>` in `nl_runtime.h`).
   Used for poses, frame timing and input snapshots.
2. **SPSC queue**: one producer, one consumer, lossless up to its capacity, the producer drops (and counts) when full.
   Used for haptics and pointer events, where every element matters and there is exactly one consumer.

#### Broadcast ring (poses)

Choice: a ring of 16 seqlocked samples per device rather than a single `Seq<T>` value. Main reason: readers need the
two samples around a time for interpolation (the compositor and `xrLocateSpace` at a past display time, the alignment
code pairing two devices' samples at the same instant); a single value only gives the newest.

```c
typedef struct nlxr_pose {
    int64_t  time_qpc;              // server clock, the instant the pose is valid at (not when it was written)
    float    orientation[4];        // x y z w, in the device's tracking space
    float    position[3];           // metres
    float    linear_velocity[3];    // m/s, tracking space
    float    angular_velocity[3];   // rad/s, axis * angle rate, tracking space (as XrSpaceVelocity)
    uint32_t flags;                 // NLXR_POSE_ORIENTATION_VALID/_TRACKED, POSITION_VALID/_TRACKED,
                                    // LINEAR_VELOCITY_VALID, ANGULAR_VELOCITY_VALID
    uint32_t reserved;
} nlxr_pose;                        // 72 bytes

typedef struct nlxr_pose_slot {
    _Atomic uint64_t seq;           // 2*n+1 while sample n is written, 2*n+2 once complete
    nlxr_pose pose;
} nlxr_pose_slot;                   // 80 bytes

#define NLXR_POSE_RING 16
typedef struct nlxr_pose_ring {
    _Atomic uint64_t head;          // number of samples written; newest is head-1
    uint32_t device_index;          // index in the server's device table
    uint32_t space_id;              // tracking space of these poses (section 6)
    uint8_t  pad[48];               // head alone on its cache line
    nlxr_pose_slot slot[NLXR_POSE_RING];
} nlxr_pose_ring;
```

Writer (sample number `n = head`): `slot[n % 16].seq = 2n+1` (relaxed), release fence, copy the pose, `seq = 2n+2`
(release), `head = n+1` (release). Reader of sample `n`: read `seq` (acquire), expect `2n+2`, copy, acquire fence,
read `seq` again, accept if unchanged. A mismatch means the writer lapped the reader: take a newer sample. Bounded
retries (as `Seq<T>::Read`), so a writer that died mid-write cannot hang a reader.

#### Input state

Inputs are a snapshot per device (seqlock, as `Seq<T>`), plus counters so a press and release between two
`xrSyncActions` calls is not lost:

```c
typedef struct nlxr_input_value {
    float    value[2];          // bool: 0/1 in [0]; float: [0]; vec2: [0],[1]
    uint32_t change_count;      // incremented at every change (a reader that sees +2 with the same value saw a click)
    uint32_t reserved;
    int64_t  changed_qpc;       // server clock of the last change (XrActionState*.lastChangeTime)
} nlxr_input_value;             // 24 bytes

#define NLXR_MAX_COMPONENTS 64
typedef struct nlxr_input_block {
    _Atomic uint32_t seq;
    uint32_t component_count;   // fixed at device registration
    int64_t  sample_qpc;
    nlxr_input_value v[NLXR_MAX_COMPONENTS];   // index = component index returned at registration
} nlxr_input_block;
```

Component paths (`/input/trigger/value`, `/input/thumbstick`) and types are sent once over the pipe at device
registration and become indices; no string is touched in the hot path.

Hand skeletons (26 joints of `XR_EXT_hand_tracking`, pose + radius + velocities), eye gaze and face weights use the
broadcast ring too (one entry per sample, `NLXR_RING_SKELETON` etc.), with 4 entries since only the newest is used.

#### Haptics: SPSC queue

```c
typedef struct nlxr_haptic {
    int64_t  start_qpc;         // 0: now
    float    duration_s;        // XR_MIN_HAPTIC_DURATION: shortest the device supports
    float    frequency_hz;      // 0: device default
    float    amplitude;         // 0: stop
    uint32_t component;         // output component index (/output/haptic)
    uint32_t source_client;     // for the plugin's own arbitration
    uint32_t reserved;
} nlxr_haptic;                  // 32 bytes

typedef struct nlxr_spsc {
    _Atomic uint32_t write;     // producer's cache line
    uint8_t  pad0[60];
    _Atomic uint32_t read;      // consumer's cache line
    uint8_t  pad1[60];
    uint32_t capacity;          // power of two
    uint32_t element_size;
    _Atomic uint32_t dropped;   // producer-side count of elements dropped because the queue was full
    uint32_t reserved;
    // capacity * element_size bytes follow
} nlxr_spsc;
```

Path: game `xrApplyHapticFeedback` → runtime's queue (runtime region, consumer: server) → server routes by device →
the owning plugin's queue (in the plugin's region, producer: server, consumer: plugin) → `SetEvent` on the plugin's
haptics event. The server hop is kept because routing and arbitration (several sessions, the dashboard) belong in one
place and haptics tolerate ~50 µs. Headset controllers stay on today's path (`nlp::Haptics` to the headset).

#### Frame timing ring

A broadcast ring of 64 entries in the server region, one per composed frame:

```c
typedef struct nlxr_frame_timing {
    uint64_t frame_index;           // server compositor frame
    int64_t  predicted_display_qpc; // when the headset should show it (server clock)
    int64_t  latch_qpc;             // compositor took the newest layers and poses
    int64_t  compose_gpu_end_qpc;   // GPU timestamp of composition end, converted
    int64_t  encode_end_qpc;        // both eyes encoded
    int64_t  sent_qpc;              // last packet handed to the network
    int64_t  headset_shown_qpc;     // 0 until the headset reports it (needs headset data, see "Needs")
    uint64_t primary_app_frame;     // the game frame used, 0: none (reprojected or idle)
    float    app_pose_age_ms;       // latch_qpc - time of the head pose the game rendered with
    float    compose_gpu_ms, encode_ms;
    uint32_t flags;                 // NLXR_FRAME_DROPPED_APP, NLXR_FRAME_REPEATED, NLXR_FRAME_NO_HEADSET
} nlxr_frame_timing;
```

It feeds `GetFrameTiming`-style queries, the latency measurement (section 8) and `runtime-live.json`.

#### Overlay descriptor and texture handoff

Choice: the server allocates every overlay swapchain image (on its own D3D11 device, on the adapter it encodes on, as
shared NT-handle textures) and one shared **fence** per swapchain; producers import them. Fences rather than keyed
mutexes, because a fence never blocks either side on the CPU, carries a monotonic value that says which frame is
done, and is the one primitive that D3D11 (`ID3D11Fence`, Windows 10 1703+), D3D12, Vulkan (timeline semaphore
imported from a D3D12 fence handle) and OpenGL (`GL_EXT_semaphore_win32`) all import. Keyed mutexes stay where they are
today (the runtime's picture slots) until that path moves to fences.

```c
#define NLXR_MAX_SWAPCHAIN_IMAGES 4
typedef struct nlxr_swapchain_shared {              // in the server region, server writes
    _Atomic uint64_t release_value[NLXR_MAX_SWAPCHAIN_IMAGES];  // producer may reuse image i once the swapchain
                                                                 // fence reaches release_value[i] (GPU wait)
} nlxr_swapchain_shared;

typedef struct nlxr_overlay_state {                 // in the client region, producer writes (seqlock)
    _Atomic uint32_t seq;
    uint32_t image_index;           // image to show
    uint64_t ready_value;           // swapchain fence value the producer signals when the image is drawn
    int64_t  display_qpc;           // time the content is for (0: whenever)
    uint32_t placement;             // NLXR_PLACE_WORLD, _HEAD, _DEVICE, _DASHBOARD
    uint32_t device_index;          // for _DEVICE
    float    pose[7];               // quad centre in the placement's space: position, then x y z w
    float    size_m[2];             // width, height in metres
    float    uv_rect[4];            // sub-rectangle of the image, for atlases and side-by-side stereo
    float    alpha;
    int32_t  sort_order;            // higher draws later (on top) within the same placement
    uint32_t flags;                 // VISIBLE, PREMULTIPLIED, STEREO_SBS, WANTS_POINTER, WANTS_KEYBOARD, NO_BACKSIDE
    uint32_t reserved;
} nlxr_overlay_state;
```

The cycle, with no CPU wait on either side:

1. Producer picks the next image `i` (round robin over 3) and queues a GPU wait on the swapchain fence for
   `release_value[i]` (D3D11: `ID3D11DeviceContext4::Wait`; D3D12: `ID3D12CommandQueue::Wait`; Vulkan: wait
   semaphore; OpenGL: `glWaitSemaphoreEXT`).
2. Producer draws, then signals the fence with `ready_value = ++counter` on its queue.
3. Producer publishes `image_index = i, ready_value` (seqlock write) and may `SetEvent` the server's overlay event
   (not needed: the compositor reads the newest state at its latch).
4. Compositor at latch: reads the state, queues a GPU wait for `ready_value`, samples the image, signals its own
   value `v` after the draw and stores `release_value[i] = v`.

A producer that falls behind is not waited for: the compositor keeps drawing the last image whose `ready_value` it has
already waited on. The fence value is checked with `GetCompletedValue()` before queuing the wait, so a producer whose
GPU work is late shows its previous image instead of stalling composition. (Monado's multi compositor has the same
rule with its per-client `delivered`/`scheduled` slots, `comp_multi_compositor.c`.)

Producers by API:

| Producer | Images | Fence |
|---|---|---|
| D3D11 | `ID3D11Device1::OpenSharedResource1` | `ID3D11Device5::OpenSharedFence` |
| D3D12 | `ID3D12Device::OpenSharedHandle` (resource) | `OpenSharedHandle` (fence) |
| Vulkan | `VK_KHR_external_memory_win32`, handle type `D3D11_TEXTURE` | `VK_KHR_external_semaphore_win32`, `D3D12_FENCE`, timeline |
| OpenGL | `GL_EXT_memory_object_win32` (`D3D11_IMAGE`) | `GL_EXT_semaphore_win32` (`D3D12_FENCE`) |

The producer must render on the server's adapter (LUID in the server region), as games must today. **Unverified**:
that a fence created by `ID3D11Device5::CreateFence(D3D11_FENCE_FLAG_SHARED)` imports as a Vulkan
`D3D12_FENCE` semaphore on all three GPU vendors, and that `GL_EXT_semaphore_win32` is present on AMD and Intel; the
runtime's `*_interop.cpp` already imports D3D11 textures into Vulkan and OpenGL, so the textures part is known to work.
The SDK's interop code is written fresh under MIT: the runtime's interop files carry the core's licence.

### Wake-up strategy

Choice: kernel events, no spinning, and most readers do not wait at all. Main reason: the consumers that matter (the
compositor, `xrWaitFrame`, `xrSyncActions`) run on their own clock and read the newest data when they need it, so a
pose write needs no wake-up; only queues with a consumer that has nothing else to do (haptics, pointer events, the
frame clock for producers) need one.

| Signal | Who waits | Object |
|---|---|---|
| frame tick (start of each compositor frame) | runtime `xrWaitFrame`, overlay producers, plugins that want to write just in time | one auto-reset event per client, set by the server (today's `kTrackingEvent`, generalised) |
| haptics queued | plugin's haptics thread | one auto-reset event per plugin |
| pointer or keyboard event | overlay owner | one per overlay owner |
| new pose | nobody | none |

Cost: `SetEvent` → thread running on another core takes a few microseconds to tens of microseconds on an idle system,
and up to a scheduler quantum when cores are busy (**unverified on this PC**: measured in the first prototype, M4 in
section 8). Event waits are not rounded to the timer resolution. A short spin (≤ 100 µs) before the compositor latch is
only added if M4 shows wake-up jitter above 0.5 ms at p99. `WaitOnAddress` cannot be used: it works within one
process only.

### From `nl_runtime.h` to this, without a flag day

The runtime and the server ship together inside NewLink, so the only mismatch to handle is a newer runtime meeting an
older server for a moment (an update while a game runs) and old dev builds.

1. **Add, do not replace.** The server keeps creating `Local\NewLinkRuntime` (version 2) and also opens the pipe. The
   runtime keeps reading headset, tracking and picture slots from the old region; it uses the pipe only for the new
   things (plugin devices, overlays, events). No pipe: old behaviour.
2. **Server composites overlays** onto the game's picture slot in the copy it already makes before encoding. This is
   the cheapest place for plugin overlays and adds no wait to the game.
3. **Headset as a device**: the server also writes the headset's head and controller poses into the server region as
   devices 0 to 2 (broadcast rings, server clock). The runtime switches its reads; the old `tracking` value stays
   written for older runtimes.
4. **Sessions on the server**: swapchains allocated by the server with fences, layers sent per frame through the
   session's client region, composition moved from `compositor.cpp` into the server. Needed for several sessions and
   `XR_EXTX_overlay`. Picture slots and keyed mutexes go away.
5. **Old region removed**, `nl_runtime.h` deleted, after one release with both.

The new layouts go in a new header (`sdk/include/nlxr_abi.h`, MIT), which must not include `nl_protocol.h`: the SDK
cannot depend on core headers. The server converts `nlp::` types to `nlxr_` types at its edge.

## 3. Time

**One clock**: QPC on the PC. It is system-wide (the same value in every process), monotonic, and already what the
runtime uses: `nowXrTime()` in `instance.cpp` converts QPC ticks to nanoseconds, so `XrTime = qpc * 1e9 / frequency`
and `XR_KHR_win32_convert_performance_counter_time` is exact. Shared structs store raw QPC ticks (`*_qpc`); the
frequency is in the server region header. Plugins on the PC stamp with `nlxr_now()` (QPC) and need no mapping.

**Device clocks.** Sources with their own clock (the headset, SlimeVR trackers, a Lighthouse receiver, a network
glove) send device timestamps; the plugin maps them to the server clock before writing. The SDK provides a helper:

- collect pairs `(device_time, qpc_at_receive)`;
- offset = the minimum of `qpc_at_receive - device_time` over a 2 s window (the smallest transport delay is the least
  delayed sample; min filter, not mean, rejects jitter);
- drift: a least-squares slope over 30 s of those minima, applied when |drift| > 20 ppm;
- the result is "upper bound of the true time"; a plugin that knows its fixed transport latency subtracts it.

**The headset** is mapped by the server the same way, from the existing ping exchange: `Pong {pc_time_ns,
headset_time}` already carries the headset's clock, so `offset ≈ headset_time - (pc_send + pc_receive) / 2` with a
min-RTT filter, and `Tracking::time` (a headset predicted display time) becomes a server time. This needs no
protocol change, but the server must send pings regularly while streaming (**unverified**: how often today's server
pings, and which clock `headset_time` uses on PICO and Quest; it is a headset monotonic clock per `nl_protocol.h`).

**Prediction rules** (in the reader: runtime, compositor, plugins reading poses; one shared implementation in the core):

- target time `t`, samples from the ring: if `t` is between two samples, interpolate (lerp position, slerp
  orientation, lerp velocities);
- if `t` is after the newest sample: extrapolate with its velocities, `dt = min(t - t_newest, max_predict)`;
  `max_predict` = 50 ms for trackers, 80 ms for controllers and the head (the game's own display prediction already
  spans ~2 frames plus the stream); orientation: `q * exp(ω dt / 2)`;
- if `t` is before the oldest sample: the oldest sample, no velocity;
- staleness: newest sample older than 100 ms → `*_TRACKED` bits cleared (pose still valid); older than 1 s → not
  valid; velocities without their `*_VALID` flag → no extrapolation;
- readers validate samples (finite numbers, |q| within 1 ± 1e-3, `time_qpc` not in the future by more than 1 s)
  and skip bad ones.

## 4. Plugin API

The SDK is a C header (`nlxr.h`) and a small static or DLL client library (`nlxr_client`), MIT (or Apache 2.0),
self-contained: Windows headers and the C runtime only, no GPL code, no core header. It wraps the pipe, maps the
regions, implements the rings, clock mapping and graphics imports. Plugins in any language bind the C ABI.

ABI rules: C calling convention, opaque handles, every struct passed in or out starts with `uint32_t struct_size`
(the library reads at most what both sides know, newer fields default to zero), enums are `uint32_t`, no struct
returned by value, strings UTF-8 and copied by the library, no callbacks from library threads (events are polled; a
`HANDLE` is given to wait on).

```c
// nlxr.h  (sketch, API 0.1)
#define NLXR_API_MAJOR 0
#define NLXR_API_MINOR 1

typedef struct nlxr_context_t* nlxr_context;
typedef struct nlxr_device_t*  nlxr_device;
typedef struct nlxr_overlay_t* nlxr_overlay;
typedef uint32_t nlxr_space;                 // 0: the headset's stage
typedef int32_t  nlxr_result;                // NLXR_SUCCESS 0, NLXR_ERROR_* < 0

/* ---- Connection and capabilities ---- */
typedef struct nlxr_connect_info {
    uint32_t struct_size;
    const char* plugin_id;                   // from the manifest; NULL for external tools (fewer capabilities)
    uint32_t api_major, api_minor;           // NLXR_API_MAJOR, NLXR_API_MINOR
    const char* const* capabilities;         // wanted, e.g. "devices.provide"
    uint32_t capability_count;
} nlxr_connect_info;
nlxr_result nlxr_connect(const nlxr_connect_info* info, nlxr_context* out);  // retries in the background after a
void        nlxr_disconnect(nlxr_context ctx);                               // server restart
int         nlxr_has_capability(nlxr_context ctx, const char* capability);
nlxr_result nlxr_server_info(nlxr_context ctx, nlxr_server_info_t* out);    // versions, adapter LUID, refresh rate

/* ---- Time ---- */
int64_t     nlxr_now(void);                                  // server clock (QPC ticks)
int64_t     nlxr_qpc_frequency(nlxr_context ctx);
typedef struct nlxr_clock_map_t* nlxr_clock_map;
nlxr_result nlxr_clock_map_create(nlxr_clock_map* out);
void        nlxr_clock_map_add(nlxr_clock_map m, int64_t device_time_ns, int64_t qpc_at_receive);
int64_t     nlxr_clock_map_to_qpc(nlxr_clock_map m, int64_t device_time_ns);

/* ---- Devices (capability devices.provide; controllers: devices.provide_controllers) ---- */
typedef struct nlxr_component_desc { const char* path; uint32_t type; } nlxr_component_desc;  // BOOL, FLOAT, VEC2,
                                                                                            // POSE, HAPTIC
typedef struct nlxr_device_desc {
    uint32_t struct_size;
    const char* serial;                      // stable across restarts: the server keys roles and calibration on it
    const char* name;
    uint32_t kind;                           // NLXR_DEVICE_TRACKER, _CONTROLLER, _HAND, _EYES, _FACE, _BODY
    const char* interaction_profile;         // "/interaction_profiles/htc/vive_tracker_htcx"
    const char* role;                        // "/user/vive_tracker_htcx/role/waist"; NULL: the user assigns it
    nlxr_space space;                        // tracking space of the poses (declared first)
    const nlxr_component_desc* components; uint32_t component_count;
    const char* render_model;                // optional glTF path inside the plugin folder
} nlxr_device_desc;
nlxr_result nlxr_device_add(nlxr_context ctx, const nlxr_device_desc* desc, nlxr_device* out);
void        nlxr_device_remove(nlxr_device dev);
void        nlxr_device_set_connected(nlxr_device dev, int connected);
int32_t     nlxr_device_component(nlxr_device dev, const char* path);   // index, < 0: unknown
// Hot path: lock-free writes into shared memory, no syscall.
void        nlxr_device_write_pose(nlxr_device dev, const nlxr_pose* pose);
void        nlxr_device_write_input(nlxr_device dev, int32_t component, float x, float y, int64_t time_qpc);
void        nlxr_device_write_skeleton(nlxr_device dev, const nlxr_hand_joints* joints);  // 26 XR_EXT_hand_tracking
void        nlxr_device_write_eye_gaze(nlxr_device dev, const nlxr_eye_gaze* gaze);
void        nlxr_device_write_face(nlxr_device dev, const nlxr_face* face);  // weight set id + weights + time
int         nlxr_device_pop_haptic(nlxr_device dev, nlxr_haptic* out);       // 1: got one
HANDLE      nlxr_device_haptic_event(nlxr_device dev);

/* ---- Reading devices (devices.read_poses; eyes and face: devices.read_eyes, devices.read_face) ---- */
nlxr_result nlxr_device_list(nlxr_context ctx, nlxr_device_info* out, uint32_t capacity, uint32_t* count);
nlxr_result nlxr_device_locate(nlxr_context ctx, uint32_t device_index, nlxr_space space, int64_t time_qpc,
                               nlxr_pose* out);                              // prediction rules of section 3
nlxr_result nlxr_device_read_input(nlxr_context ctx, uint32_t device_index, int32_t component,
                                   nlxr_input_value* out);

/* ---- Tracking spaces (section 6) ---- */
typedef struct nlxr_space_desc {
    uint32_t struct_size;
    const char* key;                         // stable identity, e.g. "lighthouse:universe:1234", "slimevr:world"
    uint32_t flags;                          // NLXR_SPACE_GRAVITY_ALIGNED (y up is real up), _FLOOR_AT_ZERO
} nlxr_space_desc;
nlxr_result nlxr_space_declare(nlxr_context ctx, const nlxr_space_desc* desc, nlxr_space* out);
nlxr_result nlxr_space_alignment(nlxr_context ctx, nlxr_space space, nlxr_alignment* out);  // to the stage

/* ---- Overlays and dashboard pages (overlays.world, overlays.dashboard; input: overlays.input) ---- */
typedef struct nlxr_overlay_desc {
    uint32_t struct_size;
    const char* key;                         // unique within the plugin
    const char* name;                        // shown in the dashboard
    uint32_t width, height, format;          // DXGI_FORMAT; 8-bit sRGB RGBA recommended
    uint32_t image_count;                    // 2..4, default 3
    uint32_t kind;                           // NLXR_OVERLAY_WORLD, _DASHBOARD_PAGE
    const char* icon;                        // dashboard pages: PNG in the plugin folder
} nlxr_overlay_desc;
nlxr_result nlxr_overlay_create(nlxr_context ctx, const nlxr_overlay_desc* desc, nlxr_overlay* out);
void        nlxr_overlay_destroy(nlxr_overlay ov);
nlxr_result nlxr_overlay_import_d3d11(nlxr_overlay ov, ID3D11Device5* dev, ID3D11Texture2D** images,
                                      ID3D11Fence** fence);
nlxr_result nlxr_overlay_import_d3d12(nlxr_overlay ov, ID3D12Device* dev, ID3D12Resource** images,
                                      ID3D12Fence** fence);
nlxr_result nlxr_overlay_import_vulkan(nlxr_overlay ov, const nlxr_vulkan_binding* b, VkImage* images,
                                       VkSemaphore* timeline);
nlxr_result nlxr_overlay_import_opengl(nlxr_overlay ov, uint32_t* textures, uint32_t* semaphore);
void        nlxr_overlay_acquire(nlxr_overlay ov, uint32_t* image_index, uint64_t* wait_value);  // GPU-wait it
void        nlxr_overlay_submit(nlxr_overlay ov, uint32_t image_index, uint64_t ready_value,
                                const nlxr_overlay_state* state);           // after signalling ready_value
void        nlxr_overlay_set_state(nlxr_overlay ov, const nlxr_overlay_state* state);  // move without new pixels
int         nlxr_overlay_pop_pointer(nlxr_overlay ov, nlxr_pointer_event* out);  // move, down, up, scroll, key
HANDLE      nlxr_overlay_pointer_event(nlxr_overlay ov);
nlxr_result nlxr_overlay_request_focus(nlxr_overlay ov, uint32_t what);     // keyboard, modal

/* ---- Frame timing ---- */
nlxr_result nlxr_frame_timing(nlxr_context ctx, uint32_t frames_ago, nlxr_frame_timing* out);
HANDLE      nlxr_frame_event(nlxr_context ctx);                              // set at every compositor frame

/* ---- Events (cold, from the pipe) ---- */
nlxr_result nlxr_poll_event(nlxr_context ctx, nlxr_event* out);  // SESSION_STATE, GAME_STARTED/ENDED (id, exe),
HANDLE      nlxr_event_handle(nlxr_context ctx);                 // HEADSET_CONNECTED/LEFT, DASHBOARD_OPENED/CLOSED,
                                                                 // SETTING_CHANGED, DEVICE_ADDED/REMOVED,
                                                                 // ALIGNMENT_CHANGED, FOCUS_CHANGED, SERVER_RESTARTED

/* ---- Settings (own: always; NewLink's: newlink.settings_read / newlink.settings_write) ---- */
nlxr_result nlxr_setting_get(nlxr_context ctx, const char* key, nlxr_value* out);  // "self.rate", "newlink.bitrate"
nlxr_result nlxr_setting_set(nlxr_context ctx, const char* key, const nlxr_value* value);

/* ---- Notifications (notifications) ---- */
nlxr_result nlxr_notify(nlxr_context ctx, uint32_t level, const char* title, const char* text, uint32_t timeout_ms);

/* ---- NewLink control ---- */
nlxr_result nlxr_library_list(nlxr_context ctx, nlxr_game* out, uint32_t capacity, uint32_t* count);  // library.read
nlxr_result nlxr_game_launch(nlxr_context ctx, const char* game_id);                                  // games.launch
nlxr_result nlxr_game_quit(nlxr_context ctx);                                                         // games.launch
```

### Manifest

`nlxr-plugin.json` in the plugin's folder (cold path, read by the server and the PC app; JSON like the rest of the
app's files):

```json
{
  "id": "com.example.slimevr-bridge",
  "name": "SlimeVR bridge",
  "version": "0.3.0",
  "api": "0.1",
  "exe": "bin/slimevr-bridge.exe",
  "args": [],
  "autostart": true,
  "capabilities": ["devices.provide", "devices.read_poses", "network.local"],
  "spaces": [{ "key": "slimevr:world", "flags": ["gravity_aligned"] }],
  "settings": {
    "port":  { "type": "integer", "default": 21110, "min": 1024, "max": 65535,
               "label": { "en": "Server port", "fr": "Port du serveur" } },
    "mode":  { "type": "enum", "values": ["auto", "manual"], "default": "auto",
               "label": { "en": "Mode", "fr": "Mode" } }
  },
  "pages": [{ "key": "main", "name": { "en": "SlimeVR", "fr": "SlimeVR" }, "icon": "icon.png" }]
}
```

Settings types: `bool`, `integer`, `number`, `string`, `enum`, `action` (a button that sends an event), each with
`default`, optional `min`/`max`/`step`, `label` in `en` and `fr` (other languages fall back to English, as the app's
own texts). The dashboard and the PC app generate the UI from this; values live in the server's store
(`%LOCALAPPDATA%\NewLink\plugins\<id>\settings.json`), so a plugin that is not running can still be configured.

### Permissions

Each capability is declared in the manifest and, if sensitive, granted by the user once (PC app or headset prompt
at first start, revocable in the plugin manager). Undeclared capabilities are never granted. A plugin is a native
process of the user: the permission model is consent and accountability for what NLXR itself hands out, not a sandbox.

| Capability | Sensitive | Why |
|---|---|---|
| `devices.provide` (trackers, gloves without controller role) | no | adds data, takes nothing |
| `devices.provide_controllers` (left/right controller roles, `/user/hand/*`) | **yes** | input injection: it can press buttons in the user's games |
| `devices.read_poses` | no, listed | needed by SlimeVR and alignment tools; reveals movement only |
| `devices.read_eyes`, `devices.read_face` | **yes** | biometric data |
| `overlays.world`, `overlays.dashboard` | no | visible, the user can hide them |
| `overlays.input` (pointer, keyboard focus, modal) | **yes** | can take input away from the game, phishing-style prompts |
| `overlays.head_locked` | **yes** | can cover the view |
| `desktop.capture` (NLXR's desktop capture service) | **yes** | screen contents |
| `library.read` | no, listed | the user's game list |
| `games.launch` | **yes** | starts programs |
| `newlink.settings_read` | no | |
| `newlink.settings_write` | **yes** | can change the stream, pairing-related settings excluded entirely |
| `notifications` | no | rate-limited |
| `network.local`, `network.internet` | declared only | not enforceable for a native process; shown to the user; enforced only in a later sandboxed mode |
| `microphone` | **yes** | NLXR's headset microphone stream |

Trust levels, shown in the plugin manager:

1. **Built-in**: shipped in NewLink's installer, signed with NewLink's release signature; sensitive capabilities
   still prompt once, but with a neutral wording.
2. **Catalogue**: listed in the public catalogue; the catalogue index (signed, ed25519) pins each version's SHA-256;
   the PC app verifies the downloaded archive against it. Review is manual for sensitive capabilities.
3. **Side-loaded**: a folder the user added; a warning, every sensitive capability prompted explicitly, the hash
   recorded at grant time: a changed `exe` re-prompts.

External tools (an app that links the SDK without a manifest) get only the non-sensitive capabilities, and the
sensitive ones after a prompt naming the executable path.

## 5. Overlays and dashboard pages

### Composition order

For each eye, back to front:

1. the primary session's layers (projection, quads, in its submission order); none: the idle background;
2. overlay sessions (`XR_EXTX_overlay`), sorted by `sessionLayersPlacement` (higher on top), then creation time;
3. plugin world overlays, sorted by `sort_order`; head-locked overlays after world ones;
4. the dashboard (when open): plugin pages and NewLink's panels;
5. notifications (toasts), the laser and its hit point.

Steps 2 and 3 are the same server object (an "overlay client" with layers); `XR_EXTX_overlay` layers simply get their
placement from the extension, plugin overlays from `sort_order`. Depth is ignored (as today); a later
`XR_KHR_composition_layer_depth` pass could occlude world overlays by the game's depth.

The VR menu is drawn by the headset app. Phase 1 composites plugin pages into the streamed picture like any overlay,
so nothing changes on the headset. Later, the dashboard shell (tabs, launcher, page list) moves into the headset app
with pages streamed as separate layers (see "Needs").

### Input focus and laser routing

- The server computes, each frame, the aim ray of each controller (server-side poses, after alignment) against every
  visible overlay with `WANTS_POINTER`, front to back; the nearest hit wins. The hit (overlay, uv, controller, button
  states) goes to that overlay owner's pointer queue (SPSC + event), and the trigger is consumed: not seen by the game
  in that frame.
- While the dashboard is open, or an overlay holds keyboard or modal focus: the primary session goes `FOCUSED →
  VISIBLE` (OpenXR: no input), overlay session(s) holding focus go `FOCUSED`; plugins get `FOCUS_CHANGED`. Closing
  returns focus to the primary.
- Without the dashboard, a laser hit on an interactive world overlay takes focus only while the trigger is held on it
  (the game keeps the other controller). **Open**: whether per-controller focus is worth it; SteamVR gives the whole
  input to the dashboard.
- Keyboard: a NewLink virtual keyboard overlay, text sent as key events to the focused overlay; a later
  `XR_META_virtual_keyboard`-like path for games is out of scope.

### `XR_EXTX_overlay` sessions

An `xrCreateSession` with `XrSessionCreateInfoOverlayEXTX` makes the runtime ask the server for an overlay client.
The session states follow section 1 (overlay sessions are `VISIBLE` while something is shown, `FOCUSED` only with input
focus); `XrEventDataMainSessionVisibilityChangedEXTX` is sent when the primary appears or disappears (Monado sends the
same from `set_main_app_visibility`). Frame pacing comes from the same frame event as the primary. An overlay session
is never made primary.

### Later: IVROverlay and `GetFrameTiming` compatibility

An `openvr_api.dll` replacement loaded by overlay-only OpenVR apps (OVR Toolkit, XSOverlay, fpsVR-like tools), or a
contribution to OpenComposite, translating:

| OpenVR | NLXR |
|---|---|
| `IVROverlay::CreateOverlay`, `CreateDashboardOverlay` | overlay client: world overlay, dashboard page (+ thumbnail) |
| `SetOverlayTexture` (D3D11 texture pointer) | one GPU copy into the acquired swapchain image (the app owns its texture, it cannot be shared without a copy) |
| `SetOverlayTexture` with `TextureType_DXGISharedHandle` | open the handle on the server, no copy (OpenVR only supports it for overlays) |
| `SetOverlayTransformAbsolute` / `TrackedDeviceRelative`, `SetOverlayWidthInMeters`, `SetOverlayAlpha`, `SetOverlaySortOrder`, flags (`SideBySide_*`, `IsPremultiplied`, `NoBackside`) | `nlxr_overlay_state` fields |
| `PollNextOverlayEvent` (mouse move, buttons, scroll) | pointer queue |
| `IVRSystem::GetDeviceToAbsoluteTrackingPose`, `GetTrackedDeviceClass`, properties | `nlxr_device_locate`, device list |
| `IVRCompositor::GetFrameTiming` (`Compositor_FrameTiming`: present counts, GPU ms, `m_flSystemTimeInSeconds`, `m_HmdPose`, ...) | frame timing ring (fields map one to one for counts and times; GPU split is coarser) |
| `IVRSettings`, `IVRApplications` (launch) | settings, `games.launch` |

It needs nothing new in the server beyond phase 3 objects; it is a translation layer. VRChat-style games are a
different matter (full OpenVR apps): OpenComposite, tested separately (EAC question).

## 6. Tracking spaces and alignment

- Each plugin declares the spaces its poses are in (`nlxr_space_declare`): a stable key and flags. The headset's stage
  is space 0. A device may also be relative to another device (`space = device-relative`, e.g. a glove relative to a
  tracker on the wrist): the server chains it.
- **Server-side alignment**: one rigid transform per declared space, `stage_from_space` (rotation + translation; yaw +
  translation only when the space is gravity-aligned). Readers apply it (runtime, compositor, `nlxr_device_locate`);
  plugins write raw poses and never see the user's calibration unless they ask.
- **Storage**: `%LOCALAPPDATA%\NewLink\nlxr\spaces.json`, keyed by `(space key, headset serial, stage identity)`, with
  the residual error and date of each calibration. The "stage identity" is what makes a stored calibration still
  valid: on headsets that keep their boundary, the same stage; after a recenter or a new boundary, the server needs to
  know (see "Needs"), otherwise it detects a jump from the continuous check below.
- **Data the alignment code needs**:
  1. time-matched pairs: headset-space pose of a reference (a controller held against a tracker, or a tracker the
     headset itself sees) and the plugin-space pose of the tracker at the same server time, interpolated from both
     rings (this is why poses are rings, not single values);
  2. at least 3 non-collinear positions with rotation changes (a 10 s "wave the controller and tracker together"
     routine); solved by a least-squares rigid fit (Horn/Kabsch), rejected above a residual threshold (2 cm RMS);
  3. continuous: while a tracker is seen by both (headset-seen trackers), a slow correction (seconds) of yaw and
     translation, with an alarm if the residual jumps (recenter, Lighthouse base station moved);
  4. per-device offsets (tracker → body point) belong to the consumer (SlimeVR, the game), not to the space alignment.
- SlimeVR is a special case: it needs the head and controller poses as input to its own solver, as Monado's
  `solarxr` driver does by feeding them into SlimeVR's `SlimeVRInput` socket while reading results from `SlimeVRRpc`
  (SolarXR, FlatBuffers). An NLXR SlimeVR plugin does the same with `devices.read_poses`; its output space is then
  already close to the stage, and alignment only refines it. Lighthouse through openhouse: one space per universe
  (**unverified**: what identity openhouse exposes for a universe).

## 7. Compared with what SteamVR offers

| SteamVR | NLXR equivalent | Phase |
|---|---|---|
| `vrserver` + `vrcompositor` + `vrmonitor` | `nlxr-server` (server + compositor), PC app | 1 (server exists), 3 (compositor in server) |
| `IServerTrackedDeviceProvider`, `ITrackedDeviceServerDriver` (drivers in `vrserver`) | out-of-process plugins, `nlxr_device_add` | 1 |
| `IVRServerDriverHost::TrackedDevicePoseUpdated` (`DriverPose_t`: `poseTimeOffset`, velocities, accelerations, world-from-driver transform) | `nlxr_device_write_pose` (server-clock time, velocities; world transform = space alignment, done centrally) | 1 |
| `IVRDriverInput` boolean/scalar components | input components by OpenXR path | 1 |
| `IVRDriverInput::CreateHapticComponent` | haptics queue | 2 |
| `CreateSkeletonComponent` | `nlxr_device_write_skeleton` (`XR_EXT_hand_tracking` joints) | 4 |
| eye tracking (via drivers / `XR_EXT_eye_gaze_interaction` in SteamVR's OpenXR) | eye device, `devices.read_eyes` | 4 |
| face (no SteamVR API; VRCFT modules) | face device, weight sets, `devices.read_face` | 4 |
| tracker roles (SteamVR "Manage trackers") | OpenXR roles (`XR_HTCX_vive_tracker_interaction` paths), assigned in the PC app / dashboard | 2 |
| Space calibrator (third-party) | built-in alignment | 3 |
| `IVROverlay`, dashboard overlays, thumbnails | plugin overlays, dashboard pages; IVROverlay shim | 2, 5 (shim) |
| `TextureType_DXGISharedHandle` overlays | shared NT handles + fences, server-allocated | 2 |
| `IVRCompositor::GetFrameTiming` | frame timing ring; `GetFrameTiming` in the shim | 2, 5 |
| `IVRSettings` | settings store + manifest schema (generated UI) | 2 |
| `IVRNotifications` | `nlxr_notify` | 3 |
| `IVRApplications` (launch, app manifests) | Library, `games.launch` | 3 |
| VR events (`VREvent_*`: process, device, dashboard) | `nlxr_poll_event` | 2 |
| `IVRChaperone` / universes / play area | stage + spaces; play area from the headset (needs) | 4 |
| `IVRDriverSpatialAnchors`, `IVRVirtualDisplay`, `IVRWatchdogHost` | no equivalent planned | — |
| OpenVR games themselves | SteamVR mode (unchanged), or OpenComposite | — |

## 8. Latency measurement in the first prototype

Prototype pieces: a **fake tracker plugin** (writes a pose at 1 kHz whose x position encodes its sample number, and
answers haptics), and a **test overlay plugin** (D3D11, draws its frame number as a binary bar code in a corner, 3
images, fence). Timestamps are QPC everywhere, so every delta below is one subtraction, no clock mapping.

| Id | Metric | Start timestamp (where) | End timestamp (where) | Budget (p50 / p99) |
|---|---|---|---|---|
| M1 | pose write → visible to a reader | plugin, just before the release store of `head` | runtime/`nl_runtime_test` reader thread spinning on `head` (test only) | 2 µs / 20 µs |
| M2 | pose age at compositor latch | sample `time_qpc` | server, compositor latch | ≤ sample period + 0.5 ms / + 1 ms |
| M3 | pose age at the game's `xrLocateSpace` | sample `time_qpc` | runtime, inside `xrLocateSpace` | same as M2 |
| M4 | wake-up latency | server, before `SetEvent(frame)` | plugin, after `WaitForSingleObject` returns | 30 µs / 500 µs |
| M5 | haptics | runtime, in `xrApplyHapticFeedback` | plugin, after `nlxr_device_pop_haptic` | 0.1 ms / 1 ms |
| M6 | overlay ready → composed | test overlay, after `Signal(ready_value)` (CPU) and GPU completion (fence event on a probe thread) | server, GPU timestamp at end of composition of the frame that used it (bar code read back in a debug path) | < 1 frame / < 2 frames |
| M7 | composition cost of overlays | GPU timestamp queries around the overlay pass | | ≤ 0.3 ms GPU for 4 overlays at 1440p eyes |
| M8 | end to end to the network | sample `time_qpc` of the pose used | `sent_qpc` of the frame | report only (depends on the encoder) |
| M9 | end to end to photons | | headset display time mapped to server clock | needs headset data; later |

Method:

- Each run: 60 s, at 90 Hz, idle PC then with a GPU load (a game or `hello_xr`), CPU load from a busy-loop tool
  on all cores to see scheduling effects. Histogram per metric (p50, p90, p99, max), written as CSV in
  `%LOCALAPPDATA%\NewLink\nlxr-latency\` by a debug option of the server and SDK (`NLXR_LATENCY_LOG=1`), not into
  `runtime-live.json`: changing that file's format means changing VRPL at the same time (repo rule), done once the
  metrics are settled.
- Wrong-order and torn-read counters from the rings are logged too (expected 0 torn reads accepted).
- Compare M2 with the same fake tracker exposed through a minimal SteamVR driver, to put a number on "better than a
  SteamVR driver" (SteamVR's own `poseTimeOffset` path).

Existing tools that help:

- `nl_runtime_test` already plays the server and the headset without hardware: extend it with the pipe and the server
  region to serve plugins, and add a `--fake-tracker` and `--test-overlay` client mode in the same exe for M1 to M6
  without a headset.
- `xr_tester`: add drawing of generic trackers (a box per `XR_HTCX` role) so the tracker path is checked inside a real
  OpenXR session, and side by side with `--active` on SteamVR.
- VR Performance Logger: reads `runtime-live.json` once a second; after the prototype, add the p99 of M2, M4, M6 there
  (both repositories together).
- GPUView / PIX timing captures for M6 and M7 when the numbers look wrong.

## 9. Phases

**Phase 0 (now, no frozen part touched, not shipped to testers)**

- This document; review.
- `nlxr_abi.h` (MIT): region header, broadcast ring, SPSC queue; unit tests under contention (two threads, then two
  processes) in `stream/tools/`.

**Phase 1: smallest prototype**

- Pipe + server region + client regions in `newlink_desktop --runtime` (no rename yet); handshake, capabilities
  hard-coded as granted.
- SDK: connect, devices (poses, inputs), overlays (D3D11 only), frame event, frame timing.
- Server: composites plugin overlays onto the game's picture slot (step 2 of the migration), world and head-locked.
- Runtime: exposes plugin trackers via `XR_HTCX_vive_tracker_interaction` (new extension in the dispatch table).
- Fake tracker, test overlay, latency CSV, M1 to M8.
- Exit: M1 to M7 within budget on this PC, `nl_runtime_test` self-check extended, `xr_tester` showing a fake tracker
  in a session.

**Phase 2**

- Haptics, pointer and laser routing, dashboard pages composited in the stream, settings schema and store, events,
  manifest loading, plugin supervision (Job object, restarts), permission prompts in the PC app.
- D3D12, Vulkan, OpenGL producers.
- First internal source: trackers seen by the headset (where the headset reports them).

**Phase 3**

- Sessions on the server (migration step 4): server-side compositor, several sessions, `XR_EXTX_overlay`,
  primary/overlay focus rules.
- Alignment (calibration routine, storage, continuous correction).
- Library control and notifications from plugins.
- Second and third internal sources: SlimeVR, OpenGloves. The API can leave 0.x after them.

**Phase 4**

- Hand skeletons, eye and face devices from plugins; catalogue trust levels and signed index.

**Phase 5**

- IVROverlay and `GetFrameTiming` shim; openhouse plugin for Lighthouse.

**Waits for headset validation (VIVE, Quest in SteamVR mode)**

- NLXR as default runtime (`ActiveRuntime` while NewLink runs) and the exception to write in `CLAUDE.md`.
- Anything in tester packages (`test/alpha*`).
- Renaming and merging into one `nlxr-server.exe` with the SteamVR driver's server.
- Every item in "Needs from frozen parts", and the UI redesign (Hub, catalogue, plugin manager, tracker roles,
  alignment, overlays), mocked up after validation.

## 10. Open questions and risks

- **Anti-cheat.** NLXR's DLL is loaded into the game by the OpenXR loader. Kernel anti-cheats (EAC in VRChat, others)
  may refuse unsigned or unknown modules, or block the shared-memory and handle duplication into a protected
  process (the server opening the game with `PROCESS_DUP_HANDLE` may be denied for a protected game: the pull fallback
  of section 2 then matters). **Unverified**; to be tested with VRChat + OpenComposite and with real OpenXR
  games (MSFS, DCS). Mitigation: Authenticode-signed DLL (SignPath at release), and asking anti-cheat vendors for
  allow-listing, as other runtimes did.
- **Handle and object security.** Pipe DACL: the user's SID and SYSTEM only (Monado allows every authenticated user
  and AppContainers; NLXR is single-user, so tighter); `FILE_FLAG_FIRST_PIPE_INSTANCE` so another process cannot
  create the pipe first; clients check the server end (`GetNamedPipeServerProcessId` → image path in NewLink's install
  folder). Sections unnamed, read-only duplicates where the client only reads. A process of the same user can still
  read the server's memory: same-user isolation is not a goal. **Unverified**: games running in an AppContainer (Xbox
  / MS Store builds) reaching a pipe with this DACL; Monado adds the `AC` SID for that.
- **A hostile or broken plugin.** It can write garbage into its own region: readers validate everything, bounded
  seqlock retries, the server never follows offsets from a client region without range checks, ring indices taken
  modulo the server's own capacity. It can flood: haptics and pointer queues are bounded, notifications rate-limited,
  overlays limited in count and size per plugin. It can hang its GPU work: the compositor never waits on a fence that
  is not already complete. It can do anything a user process can (keyloggers, `SendInput`): permissions only cover
  what NLXR provides; an AppContainer mode for catalogue plugins is a later option (**unverified** that D3D shared
  NT handles and QPC work there).
- **GPL boundary of the SDK.** The SDK (header, client library, interop helpers, clock mapping, example plugins) must
  be written from scratch under MIT: no code from the runtime (GPL-3.0 headers in `server_link.*`), from
  `nl_runtime.h`, or from Monado (BSL-1.0 is permissive, but copying is excluded by decision). The ABI header is MIT
  and is included by the GPL server, which is fine in that direction. The licence choice (GPLv3 + commercial, or FSL)
  is still open and changes what plugin authors may link; the SDK must stay usable by closed-source plugins in both
  cases.
- **Clock quality.** Device clock mapping from receive times is only as good as the transport jitter; Bluetooth and
  Wi-Fi trackers may need an explicit sync exchange. The headset mapping depends on regular pings.
- **Cross-adapter.** Hybrid laptops: producers on the integrated GPU cannot open the server's textures; the SDK
  reports `NLXR_ERROR_ADAPTER` and a CPU-copy fallback is left for later.
- **Fence interop** across vendors (section 2) is assumed, not tested.
- **One focus at a time** may frustrate tools that expect SteamVR's behaviour (input to both the dashboard and the
  game); revisit after phase 2.

## Needs from frozen parts (later, after headset validation)

Not part of any phase above; listed so the protocol work can be planned once.

- **Headset display timing**: the headset's actual display time of each frame (or the decode-to-display margin per
  frame, already partly in telemetry) for M9 and `headset_shown_qpc`.
- **Stage identity and recenter events**: an id that changes when the user recenters or redraws the boundary, so
  stored alignments are known stale; and the play area polygon.
- **Separate layer streams**: dashboard pages and overlays sent as their own small video or image layers, drawn by the
  headset app at its own rate (sharper text, no re-encode of the game picture when only the overlay changes).
- **Dashboard shell on the headset**: page list, tabs and notifications described from the server (cold messages),
  drawn by the headset app's menu.
- **Headset-seen trackers**: when the headset reports trackers it sees (vendor tracker APIs), a message for them.
- **Pairing**: none needed; plugins never touch the headset link.

## Sources

Monado (BSL-1.0), read at commit `3bb5acd1`:

- IPC design: <https://monado.pages.freedesktop.org/monado/ipc-design.html>
- Shared memory layout (`ipc_shared_memory`, `ipc_layer_slot`, `ipc_app_state` with `primary_application`,
  `session_overlay`, `z_order`, `io_blocks`):
  <https://gitlab.freedesktop.org/monado/monado/-/blob/main/src/xrt/ipc/shared/ipc_protocol.h>
- Generated protocol (JSON call list, `in_handles`/`out_handles`, generator `proto.py`):
  <https://gitlab.freedesktop.org/monado/monado/-/tree/main/src/xrt/ipc/shared/proto>
- Windows named pipe, DACL, `DuplicateHandle`:
  <https://gitlab.freedesktop.org/monado/monado/-/blob/main/src/xrt/ipc/server/ipc_server_mainloop_windows.cpp>,
  <https://gitlab.freedesktop.org/monado/monado/-/blob/main/src/xrt/ipc/shared/ipc_message_channel_windows.cpp>
- Primary/overlay sessions, visibility and focus: `update_server_state_locked`, `handle_focused_client_events`,
  <https://gitlab.freedesktop.org/monado/monado/-/blob/main/src/xrt/ipc/server/ipc_server_process.c>
- Multi-client compositor (z-order sort, per-client frame slots):
  <https://gitlab.freedesktop.org/monado/monado/-/tree/main/src/xrt/compositor/multi>
- `steamvr_lh`: loads SteamVR's `driver_lighthouse` through `HmdDriverFactory` inside `monado-service`, with its own
  implementations of `IVRSettings`, `IVRResources`, `IVRDriverManager`, `IVRIOBuffer` and the server host; drivers in
  Monado run in the service process, not out of process; Windows is not supported by that driver yet:
  <https://gitlab.freedesktop.org/monado/monado/-/tree/main/src/xrt/drivers/steamvr_lh>
- `solarxr` driver (how WiVRn, built on Monado, gets SlimeVR): reads SolarXR from SlimeVR's `SlimeVRRpc` socket and
  feeds head and controllers to `SlimeVRInput`:
  <https://gitlab.freedesktop.org/monado/monado/-/tree/main/src/xrt/drivers/solarxr>;
  setup notes <https://lvra.gitlab.io/docs/slimevr>; protocol <https://github.com/SlimeVR/SolarXR-Protocol>

SteamVR / OpenVR (headers, BSD-3-Clause):

- `openvr.h` (`IVROverlay`, overlay flags, `TextureType_DXGISharedHandle`, `Compositor_FrameTiming`,
  `GetFrameTiming`): <https://github.com/ValveSoftware/openvr/blob/master/headers/openvr.h>
- `openvr_driver.h` (`DriverPose_t`, `IVRServerDriverHost`, `IVRDriverInput`):
  <https://github.com/ValveSoftware/openvr/blob/master/headers/openvr_driver.h>

OpenXR: `XR_EXTX_overlay`, `XR_HTCX_vive_tracker_interaction`, `XR_KHR_win32_convert_performance_counter_time` in the
specification, <https://registry.khronos.org/OpenXR/specs/1.1/html/xrspec.html>.
