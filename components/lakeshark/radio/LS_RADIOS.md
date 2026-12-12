# LS_RADIOS: a LoRa radio is a handle, not a global

Design note for `ls_radios.h` / `ls_radios.c` (this folder) and the lease and
mesh code in `components/meshcore/ls_mesh.cpp` that moves onto it.

## What changes and what does not

Before: one LoRa socket. `ls_lora_*` drives it, the lease in `ls_mesh.cpp`
(`hold`, `hold_bg`, `hold_svc`, `radio_front`, `radio_block`) guards it, and
`ls_mesh_primary()` says which mesh (MeshCore 0, MESHTASTIC 1) owns it. A
second LR2021 (radio B on the dual-LR Nano, `radio/lrb`) has its own driver
and its own mutex and no lease, no owner and no row on RADIOS.

After: every LoRa radio on the board, and a LakeShark Node over BLE, is an
entry in one registry. Callers get an `ls_radio_t *` and ask it for its
name, chip, packet path, lease and mesh job. The lease state moves out of
MeshCore into one lease per radio. `ls_mesh_primary()` becomes a per-radio
assignment.

Unchanged on purpose:

- Every `ls_lora_*` call. They still drive the socket radio (index 0). The
  handle's packet path for radio 0 points at the same functions.
- Every `ls_mesh_radio_*` call and its meaning. Each is now a one-line
  wrapper on the socket radio's lease.
- The MeshCore TX safety model: TX off at every boot, never persisted, the
  arm visible, no app gets `LS_CAP_TX`. Nothing here touches the arm.
- Boot: always HOME with MeshCore on the socket radio. No assignment is
  saved.

## The handle

```c
typedef struct ls_radio ls_radio_t;          /* opaque */

int         ls_radio_count(void);            /* local LoRa radios, then remotes */
ls_radio_t *ls_radio_at(int i);              /* NULL past the end               */
ls_radio_t *ls_radio_main(void);             /* the socket radio, or NULL       */
int         ls_radio_index(const ls_radio_t *r);
const char *ls_radio_name(const ls_radio_t *r);   /* "LORA", "LORA A", "NODE"  */
bool        ls_radio_remote(const ls_radio_t *r);
uint8_t     ls_radio_via(const ls_radio_t *r);    /* node table `via` code     */
const ls_radio_lora_t *ls_radio_lora(const ls_radio_t *r);  /* packet path, or NULL */
void        ls_radio_info(ls_radio_t *r, ls_radio_info_t *out);
```

`ls_radio_lora_t` is a table of function pointers for the LoRa packet path:
configure, cfg, receive, is_receiving, is_transmitting, send, send_done,
poll, rssi_inst, airtime_ms, park, present, chip_name and a "busy with
something else" check (FSK, OOK, Mode S or a sweep session). For radio 0 the
table is the existing `ls_lora_*` functions, so no driver code moves. Radio B
on `CONFIG_LS_LRB` builds has `lrb_mesh_ops` (`radio/lrb/lrb_mesh.c`, Phase 3
tier A, see `components/meshcore/LS_DUALMESH.md`). A radio without a packet
path (the NODE) returns NULL, and a mesh cannot be assigned to it.

`ls_radio_info_t` is a snapshot for screens and the console: name, chip,
bus, present, remote, the mesh job, the lease owner's task name, held,
blocked, receiving, transmitting.

`via` matches the node table (`LS_NODES.md`): local radio n is n, remote n
is `0x40 + n`.

## How a board declares its radios

From what the board already declares, in `ls_caps.h`:

| Board | `LS_LORA_RADIOS` | Radio 0 | Radio 1 |
|---|---|---|---|
| T-Display P4 (SX1262 or LR2021 in the socket) | 1 | socket, `ls_lora`, SPI2 | none |
| P4-NANO with `pin set lora.*` | 1 | socket, `ls_lora`, SPI2 | none |
| P4-NANO dual LR (`CONFIG_LS_LRB=y`) | 2 | LR A, `ls_lora`, SPI2 | LR B, `radio/lrb`, SPI3 |
| Board without LoRa pins | 0 | none | none |

Radio 0 exists when `LS_HAS_LORA`. Radio 1 exists when `CONFIG_LS_LRB`
(its pins are the Kconfig `CONFIG_LS_LRB_*`). No new board field is needed:
the pins that already make the radios make the count.

Remote radios come after the local ones. One slot today: the LakeShark Node
(T-Beam 1W2) driven by the NODE app (`tbeam_node`). It is present while that
app's background service runs. The registry learns that through a weak hook
the TUI provides from `ls_lap_services()`, so the radio code does not depend
on the app layer.

## Leases per radio

One `ls_radio_lease_t` per radio holds what `ls_mesh.cpp` kept in globals:

- foreground holders (`hold`), background holders and their claims
  (`hold_bg`, the newest claimant wins, silent holders dropped after 5 s),
  service holders (`hold_svc`, lowest),
- STOP (`block`), the mesh screen's want (`front`), the window a mesh send
  keeps (`want_for`), and `bg_allow`,
- the radio's occupant: the mesh stack assigned to it, whether it runs,
  whether it has acknowledged a pause, and how to wake it.

The rules are the ones the release test already proves
(`bench/tests/test_radio_release.c`), now per radio:

```c
bool ls_radio_hold(ls_radio_t *r, bool on);       /* foreground */
bool ls_radio_held(ls_radio_t *r);
bool ls_radio_hold_bg(ls_radio_t *r, bool on);
bool ls_radio_wanted(ls_radio_t *r);
bool ls_radio_hold_svc(ls_radio_t *r, bool on);
bool ls_radio_held_svc(ls_radio_t *r);
bool ls_radio_svc_yield(ls_radio_t *r);
void ls_radio_front(ls_radio_t *r, bool on);
void ls_radio_bg_allow(ls_radio_t *r, bool on);
void ls_radio_block(ls_radio_t *r, bool on);
bool ls_radio_blocked(ls_radio_t *r);
bool ls_radio_bg(ls_radio_t *r);
```

A holder of radio 0 never waits on radio 1 and the reverse: two leases, one
lock for the bookkeeping only (a few microseconds, never held across a radio
command).

The occupant side, used by the mesh stack on its radio. The occupant is
bound per job, once: MeshCore binds its "running" test and its wake at
start-up, and whichever radio holds the MESHCORE job sees it as its occupant.

```c
void ls_radio_job_bind(ls_radio_job_t job, bool (*running)(void), void (*wake)(void));
bool ls_radio_claimed(ls_radio_t *r);              /* someone else holds it: pause */
void ls_radio_paused(ls_radio_t *r, bool paused);  /* the stack's acknowledgement  */
bool ls_radio_occupant_paused(ls_radio_t *r);
void ls_radio_want_for(ls_radio_t *r, int64_t us); /* a send wants it back         */
void ls_radio_reap(ls_radio_t *r);                 /* drop silent background holders */
```

## Mesh assignment per radio

```c
typedef enum { LS_RADIO_JOB_NONE, LS_RADIO_JOB_MESHCORE, LS_RADIO_JOB_MESHTASTIC } ls_radio_job_t;
ls_radio_job_t ls_radio_job(const ls_radio_t *r);
esp_err_t      ls_radio_assign(ls_radio_t *r, ls_radio_job_t job);
ls_radio_t    *ls_radio_for_job(ls_radio_job_t job);
```

Rules, pure and host tested:

- A mesh runs on at most one radio. Assigning it to a radio takes it off any
  other.
- A radio runs at most one mesh. Assigning a mesh replaces the one there.
- A radio without a packet path refuses a mesh (`ESP_ERR_NOT_SUPPORTED`).
  Today that is the NODE (radio B got one in Phase 3 tier A).
- MESHTASTIC runs as an app on the LoRa socket through the app SDK, so for
  now it is accepted on radio 0 only.
- RAM only. Every boot: radio 0 MeshCore, others none.

The old calls keep their meaning:

```c
int ls_mesh_primary(void)        /* job(radio 0) == MESHTASTIC ? 1 : 0 */
esp_err_t ls_mesh_set_primary(p) /* assign(radio 0, p ? MESHTASTIC : MESHCORE),
                                    then stop or start MeshCore as before */
```

MeshCore's own radio adaptor (`LsRadio` in `ls_mesh.cpp`) calls the packet
path of the radio MeshCore is assigned to, and pauses on that radio's lease.
On every board today that is radio 0, so the calls land on the same
`ls_lora_*` functions as before.

## The RADIOS screen

One row per local radio in the registry, and the remote one where it
already shows:

- single LoRa radio: one row named LORA, exactly as before (state, owner and
  mode, STOP / ALLOW, TURN ON / OFF),
- dual LR: LORA A, exactly as LORA before, and LORA B with its chip, mode
  and owner: its lease holder, else "UAT for AIR" while that receiver runs.
  LORA B has no STOP until its users take its lease (step 4 below); its key
  reads USED BY AIR,
- NODE: the NODE app runs as a background service, so it already has the
  APP SERVICE row (name, open or behind, STOP). While it is the running
  service, that row's detail line says "LoRa radio over BLE, via 0x40". A
  row of its own that comes and goes was tried and dropped: RADIOS
  addresses rows by their place in a fixed table (keys, touch, pages and
  its tests), and a row that appears mid-screen moves every row under it.

The console's `mesh` status prints one line per registry radio: index, name,
bus, via code, chip, mesh job, owner, mode, held and blocked.

## Migration order

1. Registry, per-radio leases, assignment, host tests. `ls_mesh_radio_*`
   and `ls_mesh_primary` become wrappers on radio 0. (this phase)
2. MeshCore's `LsRadio` and its pause run on its assigned radio's handle.
   (this phase)
3. RADIOS rows and the `mesh` console's radio lines come from the
   registry. (this phase)
4. Radio B users (AIR's UAT receiver, `lrb` tools, ADS-B and P25 on B) take
   radio 1's lease instead of only `lrb_lock`, so RADIOS can STOP them.
5. Radio B gets a LoRa packet path (`ls_radio_lora_t` over `lrb`), so a mesh
   can be assigned to it (Phase 3 tier A: done on the host, unproven on a board).
6. The NODE app gets a mesh job over BLE (Phase 3 tier B).
7. `ls_radio_select` (the shared RADIO picker) lists LoRa radios from the
   registry instead of its own socket row.
8. Apps that call `ls_lora_*` move to `ls_radio_lora(r)` one at a time,
   only when they gain a reason to run on a radio other than 0.

## Caveat for dual LR

The dual-LR test Nano drives radio B from jumper wires, and fast I/Q reads
at 26.67 MHz came back as INVALID_RESPONSE there (`ls_lora.c`, capture
clock held at 16 MHz under `CONFIG_LS_LRB`). That is a property of the
wiring, not a measured property of a DUAL LR carrier. No dual-radio result
in this note is trusted until it is repeated on a real carrier board.

## What is actually proven

Filled in from measurements only.
"Phase 1" is the image with the node table (ELF sha 0088bd1e), on the
SX1262 T-Display-P4.

| What | Result | How it was measured |
|------|--------|---------------------|
| Registry, per-radio leases, assignment, two local radios | proven on host | `test_radios_lease` 10/10, plain and sanitizer builds |
| Same with one local radio | proven on host | `test_radios_lease1` 7/7, plain and sanitizer |
| Old `ls_mesh_radio_*` and `ls_mesh_primary` callers unchanged | proven on host | `test_mesh_backend` 25/25 (incl. `old_mesh_calls_act_on_the_socket_radio_handle`), `test_radio_release` 3/3 (0 of 63 pairs fail), `test_labs_limits` 6/6, `test_radios_status` 11/11, plain and sanitizer |
| RADIOS on a single-radio board looks as before | proven | lssim portrait and landscape; SX1262 board screenshot matches Phase 1 apart from the clock |
| T-Display P4 app size | 4,712,768 B, +2,032 B over Phase 1 (4,710,736) | `bench/size_gate.ps1 t-display-p4` PASS, 5,824 B free in the 0x480000 slot |
| Internal RAM statics | 67,792 B, same as Phase 1 | `bench/ramgate.py` PASS, +336 B on baseline 2cabc7cee, 21.8 KB free |
| Memory on the board, Phase 1 vs this change | PASS, 0 breaches | `perf_probe.py` on the SX1262 board: internal free -244 B, DMA min +16 B, largest blocks equal |
| MeshCore on the board | as Phase 1 | SX1262 board: receives (rx=1, -27 dBm), 1,500 loops per 30 s vs 1,513; transmit stayed disarmed; `mesh` prints one line per registry radio |
| MESHTASTIC takes and returns the radio | as Phase 1 | SX1262 board: foreground hold by `lap_io`, MeshCore paused, back on HOME |
| MAP | as Phase 1 | SX1262 board: opens, draws mesh nodes |
| RADIOS LORA TURN OFF / TURN ON | works | SX1262 board: MeshCore stops and the chip parks, then both come back |
| LoRa Labs POCSAG start | not settled; same fault on both images | heap assert in `sdio_process_rx` (tlsf) at Labs start: Phase 1 5 of 7 starts, this change 6 of 8 |
| MeshCore TX safety model | unchanged in code | transmit gates read the same lease state as before; no transmit done on the board |
| Dual LR firmware (`LS_LORA_RADIOS` 2) | not built | host tests only |
| LORA B row, NODE detail on a board | unproven | no dual LR board and no NODE tested |
| 2-hour dual-radio soak | unproven | not run; needs a real carrier |
| 26.67 MHz I/Q on jumper wires | unproven | a wiring property, see above; never claimed |
