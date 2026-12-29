# On-screen tests

These tests need a person at the screen. Hidden tests already cover the generated-only pixel check, scene cuts, resizing, closing the window, the hotkey logic and the meter's numbers, all with our own test window. Nobody has yet seen the viewer over a real game.

**Setup.** Offline single-player game, borderless or windowed, HDR off, frame rate capped at 60. Build with DLSS as in [Build and run](README.md#build-and-run). Open PowerShell in the repository root.

**Escape at any time.** `Ctrl+Alt+F9` shows the game's own picture. `Ctrl+Alt+F10` quits. If neither works, press `Alt+Tab` to reach the PowerShell window, then `Ctrl+C`.

## Quick set, 5 minutes

Start the game, then run this. Type the number of the game's window and switch back to the game.

```powershell
build-dlss/Release/FrameDegen.exe --mode window --trace trace.csv
```

| # | Do | Expected | Failure |
| --- | --- | --- | --- |
| 1 | Look at the game for 10 seconds | The picture covers the game exactly, with the meter in the top left corner | Black, frozen, shifted, or no meter |
| 2 | Move, click and type in the game | The game reacts as usual | Clicks or keys are lost, or the game loses focus |
| 3 | Press `Ctrl+Alt+F9` twice | The game's own picture, then the generated one again | No change, or a black screen |
| 4 | Press `Ctrl+Alt+F8` twice | The meter disappears and returns | No change |
| 5 | `Alt+Tab` away and back | The viewer hides, then returns | It stays above other windows |
| 6 | Press `Ctrl+Alt+F10` | The viewer closes, the game continues | The viewer stays |

## Full list, in order of importance

| # | Do | Expected | Failure |
| --- | --- | --- | --- |
| 7 | Resize or move the game window, or change its resolution | Moving follows. A new size hides the viewer briefly, then it returns at that size | Wrong size or place, or the program ends |
| 8 | Minimize and restore the game | Hides, then returns | Frozen picture |
| 9 | Close the game while the viewer runs | The console says that the window closed and the program ends | It hangs |
| 10 | Turn the camera slowly, then fast | Some smearing at edges and on the interface | Whole picture tears or flashes. Note where |
| 11 | Open menus, load a level, stand still | Short holds at cuts. No picture for a second shows the game instead | Stays frozen |
| 12 | Compare the feel with `Ctrl+Alt+F9`, On and Off | More delay with it on. Rate it from 1 (fine) to 5 (unplayable) | None, this is a rating |
| 13 | Repeat 1 and 10 with the game capped at 30, 60 and 120 | Real and AI in the meter are close to each other and to the cap, unless the GPU is full | AI far below Real |
| 14 | Repeat the quick set in two or three games with different engines | Same results | Note the game and its engine |
| 15 | Turn HDR on, or use exclusive fullscreen | The console explains the problem | No message |

3× to 6× and Injector mode do not exist yet, so there is nothing to test.

**Send back** for each failure: the test number, the game, its resolution and frame cap, the console text and `trace.csv`. The trace holds numbers, the GPU name and the driver version, no pictures or window titles. A phone video helps for 10 and 12.

| Test | Game | Resolution, cap | Pass or fail | Notes |
| --- | --- | --- | --- | --- |
| 1 | | | | |
| 2 | | | | |
| 3 | | | | |
| 4 | | | | |
| 5 | | | | |
| 6 | | | | |
| 7 to 15 | | | | |
