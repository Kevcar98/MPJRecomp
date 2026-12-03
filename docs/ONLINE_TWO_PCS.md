# Online play between two PCs (local route)

Two PCs play together the way two Switch consoles do in local wireless play, but over a normal network: your home LAN,
or a virtual LAN such as ZeroTier or Radmin VPN. No Nintendo server is involved. Each PC runs one copy of the recomp.
Personal use only: both PCs are yours, and each uses your own legal dump. Never share the build or the dump.

## The easy way: one folder

On this PC: `powershell -ExecutionPolicy Bypass -File tools\make_portable.ps1` builds `MPJ_portable` beside your work folder
(about 425 MB; `-Cache` adds the shader cache, which makes the first start faster but the folder much larger).
Copy that folder to the other PC, put your own dump into its `dump` folder, run `Firewall (run as admin).bat` once,
then `Play.bat`. Its save already has its own player id and the nickname Player2 (`work\mpj.ini`). README.txt in the
folder says the same.

## What the second PC needs

- Windows 10 / 11 x64 with a current GPU driver.
- Microsoft Visual C++ Redistributable 2015-2022 (x64), for the shader compiler (glslang.dll needs MSVCP140 /
  VCRUNTIME140). Often already installed; if the game does not start, install it from Microsoft.
- Windows "N" editions only: the Media Feature Pack (the game's movies use Media Foundation).
- Your own dump of the game (the `exefs` and `romfs` folders) (any folder; give it to `play_online.ps1 -Dump`).
- From the first PC's work folder, copied to a folder of your choice (`play_online.ps1 -Work`):
  - `gen\bin` (the built recomp, about 450 MB), `gen\overrides.txt`, `gen\hle_keys.txt`
  - `layout.txt`, `layout.json`, `config`, `mpj.ini`
  - `save` (or start a new save on the second PC)
  - optional: `cache` (the shader cache, saves a slow first start)
- This repository's `tools\play_online.ps1` (any folder).

Other paths work too: give `-Dump` and `-Work` to the script.

## Once on each PC

1. **Firewall** (administrator PowerShell, in the repository folder):
   `powershell -ExecutionPolicy Bypass -File tools\play_online.ps1 -Firewall`
   This lets `mpj.exe` receive UDP (the link on 47100..47107, the game on 12345). Without it, Windows asks on the
   first start; allow it for the networks you use.
2. **Two different players.** If the second PC's save is a copy of the first's, both PCs are the same player and the
   host refuses the guest. On the second PC, run once:
   `powershell -ExecutionPolicy Bypass -File tools\play_online.ps1 -NewPlayerId`
   (gives the save its own player id and keeps a backup next to it). Also change `nickname = ...` in its `mpj.ini`.

## Playing

On both PCs:

    powershell -ExecutionPolicy Bypass -File tools\play_online.ps1

- **Home LAN:** nothing else is needed; the copies find each other with a LAN broadcast.
- **ZeroTier / Radmin VPN:** the broadcast may not cross the virtual network. Give the other PC's address there,
  at least on the guest: `-Peer 10.x.x.x` (ZeroTier) or `-Peer 26.x.x.x` (Radmin). Several addresses: comma
  separated.
- **Controller:** `-Pad 360` / `-Pad one` (or a pad GUID from `run\console.txt`) makes this copy use only that pad.

In the game:

1. Host: Online Match -> Create Room.
2. Guest: pick a character the host does not use, then Online Match -> Join a Room -> the room.
3. When both are in the room ("Preparing for the party! 2/4"), the host walks to the balloon and presses A.

## When it does not work

Logs are in `<work>\run` on each PC.

- `ldn.log`: the host shows `link: JOIN from instance 0 (<guest address>:47100) ...`, the guest
  `link: WELCOME: node 1 ...`. Nothing on either: the PCs do not reach each other on UDP 47100 (firewall, wrong
  `-Peer`, or the virtual network is not connected).
- The guest's room list stays empty: same as above, or the host has not created its room yet (search again).
- The guest joins and leaves at once: both PCs are the same player (run `-NewPlayerId` on one) or chose the same
  character.
- `mpj.log` lines starting with `pia local` follow the room, the join and the party start.
