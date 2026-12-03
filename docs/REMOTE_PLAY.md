# Playing with a friend on another PC (remote play)

There are two ways to play with someone on another PC:

- **Two copies of the recomp over a network** (LAN, or a virtual LAN such as ZeroTier): each PC runs its own copy with
  its own dump, and the game's online play goes through the local route instead of Nintendo's servers. Only for two PCs
  that are both yours. See [ONLINE_TWO_PCS.md](ONLINE_TWO_PCS.md) (`tools\play_online.ps1`, or the portable folder).
- **Streaming (this page)**: for a friend without a copy. The game runs on your PC only, your friend sees a video of it,
  and their controller is passed to your PC as one more pad. For the game this is plain local multiplayer, which works
  (M10 B: two controllers, each player moves their own character, per-player button layouts).

For streaming only one copy of the game is needed: yours. Your friend needs no dump and no build.

Status: written from how these programs work; **not yet tested with a friend** (see "Test checklist" at the end).

## How the friend's controller reaches the game

1. The streaming program on your PC creates a virtual controller (an Xbox pad) for your friend.
2. SDL, which the input layer uses, sees it like any other pad that was plugged in.
3. It gets the next free player slot (`[players]` in `config\controllers.ini`, or the PC menu: F1, then Players).
4. In the game, the friend presses a button on the controller screen, as a second local player would.

Check your `[players]` lines first. If a slot is pinned to a device GUID (for example `player1 = 0300...` and
`player2 = 0300...` for your own two pads), the friend's pad takes the next slot that is `auto`. To give the friend a
particular slot, open F1, then Players, and pick their device for that slot once they are connected.

## Parsec (works with any program)

On your PC (host):
1. Install Parsec and, when it asks, the virtual gamepad driver (Settings, Host, "Virtual Gamepad"/USB driver). Without it the
   friend's controller cannot become a pad on your PC.
2. Start the game in a window or full screen:
   ```powershell
   cd <work>; .\gen\bin\mpj.exe "<dump>"
   ```
3. Invite your friend from Parsec (Friends, or a share link).
4. When they connect, give them **gamepad only**: in the guest's permissions, turn on Gamepad and turn off Keyboard and Mouse.
   With keyboard and mouse allowed, the friend controls your whole desktop, not only the game.

On your friend's PC: install Parsec, accept the invite, plug in their controller. Nothing else.

Notes:
- The friend's keyboard is not a separate player. Keyboard keys from a guest arrive as your keyboard, which is player 1
  (or the player set in `[keyboard] player`). Give the friend a controller.
- Keep the game window focused on your PC: the keyboard counts only while the game window has focus. Pads always count.
- Sound is streamed with the picture, nothing to set.

## Steam Remote Play Together (to be tried)

Remote Play Together is meant for Steam games. A non-Steam shortcut may or may not offer it; this is not promised.

1. In Steam: Games, "Add a Non-Steam Game to My Library", browse to `<work>\gen\bin\mpj.exe`.
2. In the shortcut's Properties:
   - Start in: `<work>`
   - Launch options: `"<dump>"`
3. Start it from Steam. Open the Steam overlay (Shift+Tab), right-click your friend, "Remote Play Together". If the entry is
   missing, Steam does not offer it for this shortcut: use Parsec.
4. Steam Input may put its own virtual pads in front of your real ones (other GUIDs). If players land in the wrong slots,
   turn Steam Input off for this shortcut (Properties, Controller), or set the slots again on the F1 Players page.

## If something goes wrong

- Friend's pad does nothing: F1, Players. Is their device listed? If not, the host's virtual gamepad driver is missing
  (Parsec) or Steam is holding the pad (Steam Input).
- Friend's pad moves player 1: the slots are swapped. Set them on the Players page.
- In the plaza, player 2's stick shows emotes instead of walking: normal, only player 1 walks there (same on other
  emulators). Player 2 moves their own character on the board and in minigames.
- Input lag: streaming adds some. Wired network on your side helps; minigames that need fast presses suffer most.
- To see what a pad sends, start with the pad log on and read `run\hid.log` afterwards:
  ```powershell
  cd <work>; $env:MPJ_PADLOG = "1"; .\gen\bin\mpj.exe "<dump>"
  ```

## Test checklist (owner, with a friend)

- [ ] Parsec: the friend's pad appears on the F1 Players page.
- [ ] It gets a player in the game's controller screen and moves its character in a minigame.
- [ ] Rumble reaches the friend (Parsec passes it on).
- [ ] Steam: Remote Play Together is offered for the shortcut (yes / no).
