# Co-op 2.0 (C++ rebuild)

Ground-up C++20 rebuild of the larp GTA VI co-op mod, following `COOP-REBUILD-BLUEPRINT.md`
(on `main`). It starts from the v4.1.4 Rust mod (`tools/coop-src`), which keeps working while
this is built. The two are wire-compatible (protocol v3), so either can play with the other,
and they share `mods\coop.ini`, the host-side saves and the launcher's status/command files.

Output: `core\build\RelWithDebInfo\gta6coop.dll`. It loads from larp's `mods\` folder and stays
dormant unless larp runs with a mod profile (`LARP_MOD_PROFILE`), so Singleplayer never runs
co-op code. **Don't put it next to `coop_mod.dll`**: both hook the same native.

## State

"In game" means checked on the test install against `coop2_netprobe` playing the other side.
Nothing here has been played by two people over the internet yet.

| Part | What | State |
|---|---|---|
| 0 | CMake project, `/MT` DLL, build script, unit tests | done |
| 1 | Native table + SEH calls, PE build check, PLAYER_PED_ID hook, thread election | done, in game |
| 1 | Dedicated script thread (blueprint) | not started: needs reverse engineering |
| 2 | v3 transport, net thread (1 ms timer, wakes on frames), reliable channel (cash, saves, renames) | done; tested against itself and the Rust tools |
| 2 | Host-side saves of the joiner (`data-<slot>\peers\*.ini`, same format as v4.x) and the joiner's local backup | done, in game |
| 3 | Local capture and Player 2 clone (adaptive playout buffer, walk/jog/sprint, heading) | done, in game |
| 3 | Restoring the joiner's saved character, cash, health and clothes; cash transfers with retry | done, in game (see known issues) |
| 3 | Character switch (Jason / Lucia / NPC), character lock, wardrobe and clothes sync both ways | done, in game |
| 3 | Host clock, date and weather applied on the joiner | done, in game; season not verified |
| - | F5 menu, HUD badge, F9 debug panel, hotkeys, launcher status/commands | done, in game |
| - | UPnP port forward for the host | done; tested against a fake gateway and a real router (map, check, remove) |
| 4-5 | Shared traffic and pedestrians: the host sends its nearest ambient cars (with drivers) and people around both players 5 times a second; the joiner turns its own off and shows the host's | in testing (see below) |
| 6-7 | Combat, police | later |

## Playing

1. Build (below) and copy `gta6coop.dll` into larp's `mods\` (with `coop_mod.dll` moved out).
2. Start larp with the co-op mod profile as usual (the launcher does this).
3. **Host:** set `role = host`. With `upnp = on` the router port is opened for you and the menu's
   *Copy My Invite* gives `EXTERNAL-IP:27960 | token`. Without UPnP (or if the router refuses)
   forward UDP 27960 by hand, or play over LAN / Tailscale; the invite then shows the LAN address.
   Windows may ask to let larp through the firewall the first time you host.
4. **Joiner:** copy the host's invite, then F5 > *Connection & Player Name* > *Paste Host Invite
   from Clipboard*. That sets `host`, `token` and `role = join`, and reconnects.

### `mods\coop.ini`

| Key | Default | |
|---|---|---|
| `role` | `host` | `host` or `join` |
| `host` | `127.0.0.1:27960` | the host's `IP:PORT` (joiner) |
| `listen_port` | `27960` | UDP port the host listens on |
| `token` | `coop-dev-1234` | shared secret; both sides must match (change it) |
| `upnp` | `on` | host only: open `listen_port` on the router (applies on the next connect) |
| `auto_connect` | `on` | connect as soon as the game is up |
| `player_name` | `Host` | shown to the other player (24 chars max) |
| `show_hud_badge` | `on` | live name badge, top left |
| `debug_overlay` | `off` | network debug panel (F9) |
| `sync_host_save` | `on` | as in v4.x |
| `world_sync` | `on` | share traffic and pedestrians (both players need the C++ build; the host's setting decides what is sent, the joiner's whether it is shown) |
| `log_level` | `info` | `error`, `warn`, `info` or `debug` |

The file is re-read when it changes (the launcher writes it); network settings reconnect.

### Keys

F5 menu (arrows / Enter / Backspace) · F6 send $1,000 · F7 save the current car as personal, or
summon it · F8 status to `logs\coop-mod.log` · F9 network debug panel.

The F5 menu has: connection and name, character and clothes (Jason / Lucia / NPC, wardrobe),
personal vehicle and weapon storage, money and the host's save of Player 2, network numbers
with fail-safes (resync Player 2, emergency disconnect), and teleport to the other player.

### Files

* `mods\coop.ini`: settings (above).
* `logs\coop-mod.log`: everything the mod does; a `STATUS` line every 5 s.
* `logs\coop-status.json`: live state for the launcher, written twice a second.
* `logs\coop-cmd.txt`: commands from the launcher (`connect`, `disconnect`, `send_cash 500`,
  `switch_lucia`, `menu_key x`, ...), one per line; the mod deletes the file when it has read it.
* `data-<slot>\peers\<name>.ini`: the host's save of each joiner.
* `data-<slot>\host-backups\`: the joiner's own copy of what the host saved.

## Known issues

* When the joiner is put on a character that has no wallet or bank in the host's story save
  (Lucia early in the story), the saved cash can't be set and is lost at the next host save.
  The log says so (`WARNING: saved wallet cash ... could not be set on Lucia`). Incoming cash
  transfers are kept and retried, and land once the joiner plays a character with a wallet.
* The game moves Lucia to her story spot while the story holds her; the mod tries three times
  and then leaves her there (with a toast).
* Weather only takes the game's own weather hashes; names like `RAIN` from the native docs are
  ignored. Season is only set for a known season, and that path hasn't been seen to work yet.
* UPnP needs UPnP enabled on the router. CGNAT and double NAT are detected and logged; neither
  can be fixed from the PC. Some routers map the port but refuse to tell their internet address
  (`UPnP error 501` on GetExternalIPAddress), usually because they sit behind another NAT; the mod
  then removes the mapping again and hosts locally, as the Rust mod did. `coop2_netprobe --upnp-test 27960`
  shows what a router does (maps for 10 minutes at most, removes it and checks).

* Shared traffic is one way: the host's game owns every ambient car and person. The joiner
  sees copies (moved along the host's positions, cars with a driver in the seat), but what the
  joiner does to them (hitting, shooting) doesn't reach the host, and the copies can't be hurt.
  A copy the joiner gets into becomes the joiner's own and stops following the host.
  Passengers other than the driver, dead bodies and story/mission entities aren't sent.
  The host can rarely tell who drives an ambient car, so a moving car usually gets a stand-in
  driver (another person model from the host's street). Moving copies run a few metres off
  the host's position (measured 2-6 m on average, parked ones under 0.5 m).

## Build

Needs the Visual Studio 2022 Build Tools with the C++ workload (CMake and Ninja come with it).

```powershell
.\core\build.ps1               # RelWithDebInfo build + unit tests (-Debug, -NoTests, -Jobs N)
.\tools\check-native-ids.ps1   # every native id must match the verified Rust list
```

## Test tools (no game needed)

`coop2_netprobe.exe` runs the real network thread with a fake player walking a circle:

```powershell
$probe = '.\core\build\RelWithDebInfo\coop2_netprobe.exe'
& $probe --host --port 27991 --seconds 15                       # C++ host
& $probe --join 127.0.0.1:27991 --seconds 10 --cash 500         # C++ joiner
coop-bot --host-sim --port 27992 ; & $probe --join 127.0.0.1:27992   # against the Rust host
& $probe --host --outfit 0x1234,0x5678 --switch-char-after 60   # clothes, character change
& $probe --host --weather 0xFA4D667F,0x2F55E2BE,0.5 --date 20,6,2026   # host world
& $probe --upnp-discover                                        # is there a UPnP router? (read-only)
& $probe --join 127.0.0.1:27960 --record-world world.rec          # record a host's traffic packets
& $probe --host --replay-world world.rec                         # send them to a joiner again (loops)
```

It binds loopback only unless `--any` is given. Hello/Welcome carry an optional tagged
capability tail (`C2CP` + u32); v4.x Rust peers ignore it and the session falls back to the
old unreliable packets.

`coop2_overlay_preview.exe` draws every F5 menu page, the HUD badge and the debug panel to BMP
files with sample data, to check the overlay without starting the game.

## Rules carried over

* Only native ids verified on GTA VI 1.0.2.1 (PE timestamp `0x6AF783D4`); the DLL refuses to
  hook any other build.
* Protocol changes only as optional tails or new packet kinds old peers ignore.
* `tests/golden/*.bin` are written by the Rust protocol (`coop-proto/tests/golden.rs`); the C++
  side must decode and re-encode them byte for byte.
