# RE5 Access 0.18

## 0.18: shut doors, ladders, key doors, the door loop
- **The door loop.**
  - At a door with no key to fetch, the door check reset the target. The same door was then picked again, arrived at and checked again, about 30 times a second (a 1.6 MB log).
  - It now resets the target only when it leads somewhere new.
- **Shut ways.** In s102 a door near (−3740, −2070) clangs and never opens. The route ran through it again and again.
  - Two "Blocked" at the same spot within 90 s, or the same Push, Ram or Kick prompt 4 times there with no progress along the route, marks the route's cells just ahead as shut for 10 minutes. Doors offering Open never count.
  - Routing (`Mesh::blocked`) then goes round. Offline, s102 has a full route round that door: east, north via (−2901, −1572), then west to the exit.
  - If there's no way round, the cells are freed and the other prompts seen there are said (for example "Jump in").
- **Stage objects.** `analysis\objects.ps1` reads every stage's object layouts (`*_Ins`) into `analysis\objects.txt` and `src\stage_objects.inc`: 277 objects.
  - 172 ladders (`cSetInfoOmLadderV`: foot, facing, height).
  - 14 dives (`cSetInfoOmDive`).
  - 19 boost spots (`cSetInfoOmCoopJumpBroad`; s102's two are (3405, −4264) and (1895, −1783)).
  - 35 co-op doors (`cSetInfoOmCoopDoorArea`, with the next stage).
  - 37 key doors (`cSetInfoOmUseItem`, with `mItemId`: s102 blue door item 9 = 509h, s105 item 26 = 51Ah, s113 item 6 = 506h).
- **Bridges.** Ladders join their foot to the walkable cell at their top, both ways. Dives join their spot to the first floor ahead, one way. A* and the funnel use them. 26 stages get bridges.
- **Spoken at a bridge.** "Ladder here, 4 meters up. Face it and press the action button, A or F, to climb." or "Jump in here".
- **Key doors.** Doors now come from the UseItem objects, each with its own key ("Locked door, for the Old building key"). At a door, its own key is led to first. Marker 1 is kept where no such object is.
- **Audit.** `analysis\audit.txt` has every stage's goals, bridges and routes, plus all objects. 52 stages have a nav mesh, with 47 goal-to-goal routes tested.
  - 34 routes join fully on foot.
  - 13 stop short. Most of these are gaps no ladder or dive explains (s204, s300, s308, s314, s501, s505, s703…): scripted moves such as rides or elevators, or areas reached later. They still need checking in play.

## 0.17: done stays done
- **The bug.** In 0.16 the s102 boost step came back right after Sheva said "I found a key". 0.16 decided "still to fetch" from the key's world object, and that object stays in memory, unchanged except for its spin, after the key is taken. This was checked live with before and after dumps of uIt0509.
- **What the pickup really is.** The stage script `stage\s102\soft\fsm\fix\KEY_GET_TEXT` (rAIFSM 66B45610):
  - It runs a KeyItem action with key ID 9 (item 509h), waits 0.5 s, then shows stage message 243, "I found a key".
  - So that line is proof the key was given.
  - The key isn't kept in the 30h-byte item slots, and no memory holds 509h with count 1. Key items are kept by key number elsewhere; not found yet.
- **Inventories.** Characters (sPlayer +24h Chris, +28h Sheva) keep items in 30h-byte slots from +21A0h: class marker at +4, ID at +8, count at +0Ch. `HeldItems` reads them every second.
- **Evidence, never guesses.** A step or key is done on:
  - its own text;
  - a pickup text naming the key;
  - the item in an inventory;
  - getting past the step.
  
  Nothing reopens it except the game: "We need a key" at a door.
  - The first time a door says that while a key was taken, the guide says the partner has it: have her use it with Partner Action, or request it in the item menu.
  - If the door refuses again 20 s or more later, the key counts as still to fetch and the beacons go back for it.
- **Crash fixed.** A hardware breakpoint switched off (DR3, when the last menu closes) could still fire on a thread armed with it. The exception was passed on and the game closed (80000004 at 007DBFB0). Now that thread disarms it and carries on.
- **Pinned module.** The DLL is pinned, so the game can't unload and reload it mid-session (the logs showed two starts in one process).

## 0.16: door first, then its key, read from the game
- **What went wrong in 0.15.** Sheva found the Old Building Key. A checkpoint restart then put it back on the roof, so at the blue door the guide said she was carrying it.
  - Driving the game showed neither inventory had it: item menu E, partner's items X.
  - A memory scan found the key object lying at its layout spot (2191, 459, −4263).
- **Keys from memory.**
  - At startup the guide does one pass over the game image's type records (vtable +10h → getDTI → DTI +4 → name) and keeps the vtables of every `uIt05xx` class (the key items).
  - A key still lying in the level is a live object with that vtable, positioned at its layout spot.
  - Committed private read-write memory is scanned when a stage starts, at a locked door, after a pause or restart, and every minute while a door waits.
  - Each key object found is rechecked every second. Picked up, it's gone. Restarted, it's back.
  - In the DLC, only the puzzle layout that was actually spawned shows up.
- **Doors.** Goal marker 1 is where a key is used (the s102 blue door, the s103 furnace door, the s200 slate gate, the s302 emblem door, the keycard doors). Marker 4 is where a slate lies. Both come from `rGoalPos`.
- **Order.**
  1. Written steps.
  2. The stage's locked doors, nearest first.
  3. At a door, if keys still lie in the area: "Locked. It needs the Furnace key. It lies 35 meters ahead left. Follow the beacons; they come back here after." The beacons then lead to the key.
  4. If the key can't be walked to, the beacons lead to the written step that gets it (`fetchKey`, s102's boost).
  5. When the key is picked up: "Got the … Leading back to the locked door", or "Next, the …" when the door needs several (slates, emblems).
  6. If no key lies anywhere, the guide explains requesting it from the partner (item menu Y/E, partner's items RB/X, request A/Enter).
- **s102.** The boost is a fetch step for 509h, needed exactly while the key lies on the roof. The gate (which opens only after it) follows, then the blue door marker.

## 0.15: every key in the game
- **Where keys lie.** Each stage has an item layout: rLayout 15302EF4, `stage\sNNN\soft\sNNN_Item`, with `Item1` and `Item2` for the DLC's other puzzle layouts.
  - It is a list of cSetInfoItem entries with position and item ID. The ID is the class number (`uIt0509` = 509h).
  - Key items are 500h + k, named by mes_item_e #(386 + k). So 509h is "Old building key" and 503h is "Furnace key".
  - `analysis\keys.ps1` (with `analysis\layouts\`) writes `analysis\keys.txt` and `src\stage_keys.inc`: 103 placements across 20 stages.
  - The table covers every story key, keycard, emblem, slate, crest, crank, shard and password.
  - Slots (where keys are put: the slate gate, the emblem door, the shard pedestal) are flagged and never led to.
  - Keys an enemy carries (at 0 0 0) are left out.
  - `analysis\navtest.exe` checks every key spot: 70 are on the walkable mesh and 6 are off it.
- **Runtime steps.** Each stage gets one list: its written steps, every key spot, and the locked doors met on the way.
  - Order: the key a locked door is waiting for, then written steps, then keys you can walk to (nearest first), then doors whose key is in hand, then the stage's markers.
  - "Can walk to" means a route with no wall cells.
  - A key is done when its name appears in a text ("Picked up Furnace key"), or the nearest one when the partner says "I found a key".
  - With several possible places (DLC puzzle layouts), walking away from one without the key tries the next.
- **"We need a key".** The guide notes the door, then does one of three things:
  - leads to the key if you can walk there ("You need the Furnace key, 35 meters ahead left");
  - says where it is if you can't walk there (up high or on the partner's side);
  - says an enemy probably carries it.
  - If a key was already picked up, it explains asking the partner for it: Y for the item menu, RB for the partner's items, A to request.
  - When a key is picked up, the guide leads back to the door. "Used the …" finishes the door.
- **Reloads.** Standing at a written step past a gate-type step marks the earlier written steps done. Reloading at the s102 blue door no longer sends you back to the boost.

## 0.14: gates
- **What the 0.13 log showed.** In Urban District the boost step worked: "I found a key" finished it. Then the player went back and forth for six minutes between the Push prompt at (850-880, -1900) and a dead end at (1403, -1704).
- **The gate step.**
  - It finished on arrival, before the gate was pushed.
  - Steps can now have a "beyond" point that's only reachable once they're done. For the s102 gate that's the alley behind it at (685, -1700).
  - A step with no text also finishes when a later step is reached.
  - The instruction says to tap the button: gates and doors like this have `mActGachaMass` 20, which means repeated presses.
- **Beacons through gates.**
  - A beacon 2 m away on the far side of a closed gate counted as reached, so the guide jumped ahead into the alley behind it.
  - Each beacon now knows its place along the route's cells. It counts only once the player's cell is that far along.
- **Blocked by a prompt.** When a prompt (Push, Open, Climb, Assist jump…) showed in the last 10 s, "Blocked" names it and says to tap the action button. For Push it adds that the partner has to push too.

## 0.13: steps, keys and walls
- **Walls.** The nav mesh is the enemies' mesh, and RE5's enemies climb walls. The mesh joins floors to rooftops through cells that stand almost upright.
  - The 0.12 logs had the guide walking the player into a 2.9 m wall in Urban District, over and over.
  - Cells steeper than about 53° now cost 60 m extra, so routes go round when they can. `analysis\navtest.exe` still gives 47 routes OK and 13 partial.
  - Where a route has to climb (a ladder, a ledge), the guide says "Climb here, N meters up" or "Drop here".
- **Interaction areas.** `analysis\actions.ps1` reads every stage's type 65B275E5 files (`_door`, `_fsm`, `_chp`, `_mes`, `_sce`, `_flag`, `_npc`, `_noitem`; XFS, dumped by `analysis\xfsdump.ps1`) into `analysis\actions.txt`: 2,630 areas.
  - Each area has its prompt (`mActBtnMesId`, the action list at mes_system_e 0-200), the scenario number it needs or sets, and its box.
  - Examples from s102: the boost spot `coop_jump`, Sheva's key spot `key_chk`, the co-op gate by `sungeki_end`, and the exit door to area 117.
- **Steps.** `src\stage_steps.inc` lists, per stage and in order, the things the goal markers don't show: boosts, gates, keys and their doors.
  - The guide leads to each step before the stage's goals and says its instruction there, again every 30 s.
  - A step finishes when its text appears in the game (for example "I found a key" or "Used the …"), or on arrival if it has no text.
  - F6, or holding L3 for 2 s at the step, skips it. L3 or F8 repeats the instruction.
  - So far there are steps for s102 (boost Sheva, co-op gate, blue door) and s103 (Furnace Key).
- **Keys, everywhere.** Texts in play are passed to the guide.
  - "We need a key" (and the keycard and "key is missing" texts) sets aside the goals at that door until a key, card, emblem, slate or crest is picked up. The guide then leads back to the door.
  - "Used the …" finishes the goals there.

## 0.12: the item management screen (buy, sell, upgrade, organize)
- **Why it was silent.**
  - The 0.11 logs showed that the old text hook on 007DA250 fires only on tags inside a text, not on plain words. That's why item names, prices and money were never heard.
  - The screen before each chapter is uIdItemBox00. Its top menu (Organize, Buy, Sell, Upgrade, Ready) was already spoken by the menu focus.
- **New hook.** DR3 sits on 007DBFB0, which draws a whole text: arguments are (text, 0, font, params, 0, 0); params +0 and +4 are x and y, +10h is the colour.
  - It's armed only while a menu is open, for 50 ms out of every 200 ms, so gameplay costs nothing.
  - The handler copies the text, because numbers are built on the stack.
- **Speaking it.** On uIdItemBox00 (and any uIdShop screen):
  - Opening it says "Item management".
  - Texts are spoken as they appear: the header, money, the selected item's name, description, price and stats, quantity questions, and "Purchase this item?".
  - Numbers count on this screen.
  - Moving back to an item lets its details be heard again.
- **Lists.** Texts are grouped by column. In a column where one row has a colour of its own, that row is under the cursor. It's spoken with the rest of its row (the price or number held), and the other rows aren't read out.
- **Read screen.** R3 (or F9) reads everything on any menu screen, top to bottom.
- **Fix: beacons and prompts were silent in 0.11.**
  - uIdPause00 is created when a stage loads and stays alive, hidden, through play. 0.11 counted it as an open menu, so the guide stayed quiet and prompts were taken for menu legends.
  - It now counts only while +14h is 1, which is while the pause menu shows. Changes are logged as `PAUSE +14=…`.
- **Fix: text thread.** Item management draws text on a different thread from the title menus. Every thread that hits DR0 or DR3 is now re-armed every 200 ms, not just the first one.
- **Logging.** Every new text on a menu is logged once as `SCREEN (x,y) colour ... from ...: text`, with "SHOP focus" and "READ screen" lines. Use these to tune the shop.

## 0.11: quiet states, staying on the path, aim snap
- **Quiet.** The guide stops pinging, speaking and turning while any of these is up:
  - a menu (pause, item box, game over);
  - a loading screen.
  
  Coming back from a game over, the checkpoint has undone what you'd done since, so the targets start over and the route is planned again. The log says `GUIDE quiet` and `GUIDE back`.
- **Off the path.** If you're more than 4 m from the line between the last beacon and the next two for 1.5 s:
  - a low tone plays and you hear "Off the path. New beacons lead back." (at most every 8 s);
  - the route is planned again from where you are, with a beacon every 2 m for the first 15 m.
- **Blocked.** Pushing the stick or movement keys for 2.5 s without moving 40 cm gives "Blocked. Beacon <direction>, N meters. Press L3 to face it." It's said at most every 6 s, and the route is replanned.
- **Wrong way.** Walking more than 110 degrees away from the beacon for 3 s gives "Wrong way. Beacon <direction>." (at most every 10 s).
- **Standing still.** After 20 s without moving, you hear the beacon's number, distance and direction, then every 20 s after that.
- **Aim snap.** When you aim (LT, or the right mouse button), you're turned to the nearest enemy and kept on it while you aim. A short high chime marks a new target.
  - Enemies ahead count as nearer than ones behind.
  - Range is 25 m (`AimRange` in metres); `AimSnap=0` turns it off.
  - Enemies are uEm* objects found through the sEnemy singleton (directly, or one array deep). Story characters (Josh, Kirk, the butcher...), dummies and model parts are left out.
  - The log lists the enemies seen (`AIM enemies:`) and each target (`AIM on`).
  - It turns you, but doesn't aim up or down yet.
- **Main menu names** are now on uIdTopMenu00, the class the log shows for the main menu.

## 0.10: items first, prompts and QTEs, L3 snap
- **The guide leads to what needs doing in the area before its exit.** That means the stage's other markers, nearest first (within 60 m), until you've stood at each:
  - Marker 2: item cases, such as the weapons case in Back Alley, the MP5 case in the Storage Facility and the Dragunov locker.
  - Markers 1 and 4: key items, such as the Old Building Key and the Marshlands slates.
  
  After those comes the destination (marker 0). It says "Item" or "Key item" instead of "Objective", and "Item here" when you're at one. F6 steps through items, then destinations.
- **Prompts and QTEs are spoken.**
  - In play (no menu open), button icons drawn by the game are spoken: icons alone as "Press A" or "Press L T and R T", icons with words as "down and A, Quick turn".
  - They're said at once, cutting off other speech, and repeat whenever they come back. They're logged as `PROMPT`.
  - The icon numbers come from the game's own help texts:
    - 419:0 A, 1 B, 2 X, 3 Y
    - 4 and 5: the sticks
    - 6 Back, 7 Start
    - 8 and 9: LT and RT ("Brake" and "Accelerate")
    - 10 and 11: LB and RB
    - 38 and 39: stick up and stick down ("Run", "Quick turn")
    - 41A:0 and 41A:1: A and B
  - `[ButtonNames]` overrides any of them, for example `419.8=L B`.
  - Prompts without icons ("Pick up", "Open", "Push") were already spoken.
- **L3 (or F5) snaps you to face the next beacon** and says "Beacon N of M, X meters". It writes the player's rotation (mQuat, +40h) as a turn about the up axis. If the game puts the rotation back within 200 ms, the stick turns you instead for up to 3 s (`SNAP held` or `SNAP undone` in the log).
- **Fixes:**
  - Texts containing "dummy" aren't read.
  - A beacon counts as reached within 2 m (it was 1.5 m, which caused repeated "Beacon 1, 2 meters").

## Beacons (0.9, first version)
A Last of Us style guide to the objective. It changes no game code.

**Controls**
- **L3 (click the left stick) or F5, tap:** says where the next beacon is: "Beacon 3 of 12, 8 meters, ahead left".
- **L3 or F5, hold:** turns you toward the beacon.
- **F6:** the next objective of this area, for when the guide has the wrong one.
- **F7:** beacon sound on or off.
- **F8:** says the objective's distance and direction.

**What you hear**
- A ping from the next beacon's direction. It's higher-pitched when the beacon is ahead, lower when it's behind, and quieter far away.
- A short chime at each beacon.
- A rising three-note sound and "Objective reached" at the objective.
- "The path ends here…" where the nav mesh doesn't join the objective. That's usually a door, ladder or drop. You also hear whether the objective is above or below you.

**How it works**
- **Stage:** the stage archive the game opens (`Image\Archive\sNNN.arc`). It's seen by a hot-patch on KernelBase's CreateFileW and CreateFileA, which is Windows' code.
- **Objectives:** every stage's rGoalPos, decoded by `analysis\goals.ps1` into `src\stage_goals.inc` (151 goals; `analysis\goals.txt` lists them).
  - RE5's XFS is version 6: a class count and definition size at 08h/0Ch, then class offsets.
  - Goal fields: mPos (cm), mMarkType (0 means where to go), mRSFNo (a story flag), and mSceNoFrom and mSceNoTo (the story progress range).
  - In memory the goal has +10h position, +20h marker, +24h flag, and +28h/+2Ch the progress range (property registrations at 008032xx).
- **Which objective:** story progress isn't found yet, so destination goals are taken in progress order, skipping ones you've stood at. `PROGRESS candidate` log lines collect dwords of sScenario and sBioMain that fall in the stage's goal ranges, to find the real progress field.
- **Player:** the sPlayer singleton is found by scanning the game's writable sections for a pointer to an object of that class; in it, the first `uPl0*` object. uCoord has mPos at +30h and mQuat at +40h (00489A57, 00489B2B). Facing is the quaternion's forward axis.
- **Nav mesh (version 2):**
  - Header: `NAV\0`, u32 2, u32 0, u32 vertices, u32 cells, u32 1.
  - Vertices: f32 x y z, in cm.
  - Per cell: u32 index, u32, u32, u32 corners, u32 vertex[corners], u32 links; per link u32 cell, u32 0, u32 edge, f32 metres.
- **Routing:** A* over the cells, then string pulling through the shared edges, with corners kept 40 cm off walls. Beacons go at every corner and every 5 m.
  - If the goal's part of the mesh can't be reached, the route goes to the nearest reachable point and the last leg is a straight line.
  - The route is planned again every 8 s, when you're 15 m off it, or after 6 s without getting closer.
  - `analysis\navtest.exe` checks this offline: 52 stages have a mesh; of 48 goal-to-goal routes, 34 are full, 13 partial and 1 has no cell.
- **Sound:** DirectSound, with the tones generated by the mod.
- **Turning:** the right stick's X axis is fed through a hook on xinput1_3.dll's XInputGetState, chained behind Steam's overlay hook. It checks itself after 600 ms: if the angle grew, TurnSign flips; if nothing moved, it tries the left stick. Both are saved under `[Beacons]`.

**Settings, under `[Beacons]` in re5access.ini**
- `Enabled=0` turns the guide off.
- `Ping=0` turns the sound off.
- `FlipLeftRight=1` swaps left and right, if they come out reversed.
- `TurnSign` and `TurnStick` are learned automatically.

**Log lines:** `STAGE`, `GUIDE`, `TARGET`, `ROUTE`, `POS` (every 5 s), `PROGRESS candidate`, `TURN`.

**Not done yet**
- The real story progress field, so the right objective is picked the moment it changes.
- Key items and puzzles (marker types 1, 2 and 4 aren't used yet).
- Stages with no goal data: part of chapter 4 and some others.
- Left and right still need checking in game.

A screen reader mod for Resident Evil 5 (Steam, `re5dx9.exe` 1.0.0.129). It speaks through NVDA, or the Windows voice when NVDA is not running. It's built the same way as RE6 Access.

## Goals
1. Menus, read as you move through them with a controller.
2. Then gameplay: prompts, quick time events, objectives and guidance.

## How it works
- `dinput8.dll` in the game folder is a proxy that the game loads on its own. It passes DirectInput through unchanged.
- `re5dx9.exe` is packed on disk (Steam DRM and compressed sections), so its code can't be read from the file. 0.1 saved an unpacked copy of the game's code from memory; `analysis\re5.asm` is its listing (`analysis\asm.ps1` has helpers). `DumpCode=1` in `re5access.ini` saves it again.
- The mod sends nothing over the network.

## Text (0.2)
- **Format.** RE5's text is in `nativePC_MT\Image\Archive\MsgResource_e.arc` and `Msg2Resource_e.arc` (MSG2 files, type 10C460E6h). `analysis\msgdump.ps1` decodes them all into `analysis\messages-e.txt`.
  - Text is a list of 4-byte pairs: a font code and an advance width.
  - Font codes: digits 00h-12h, A-Z 38h-6Ah, a-z 6Ch-9Eh, each step 2. Punctuation is in `analysis\fontmap.txt`.
  - A pair whose width is 400h or more is a tag. Some take an argument in the next pair:
    - 403h is a line break.
    - 419h and 41Ah are button icons.
    - 41Fh is colour.
    - 42Bh and 42Dh are inserted names and numbers.
  - (0, 401h) ends a message.
- **Where it's drawn.** rMessage (DTI 011E9328) keeps the file at +64h and a pointer per message at +60h. All tag handling is in the message system at 007D6800-007DC600. 007DA250 draws one pair or tag, and all five drawing loops call it with a pointer to it.
- **The hook.** 0.2 hooks 007DA250, after checking its first 8 bytes. A pointer that doesn't follow on from the previous one starts a new text, which is decoded up to its end.
  - A text speaks when it appears, meaning it wasn't drawn in the last 700 ms.
  - Texts that start with a button icon (legends) and texts without letters are only logged.
  - A text that reappears without a controller navigation press waits 10 seconds.
- **Log.** Every appearance is logged as `TEXT slot=N from=<caller> <text>`, with tags as `<419:4>` and unknown codes as `{XX}`.
- **Known gap.** The title screen's main menu is a 3D model with the words in a texture, so it has no text to hook. It will need cursor tracking like RE6's picture menus.

## The integrity check (0.3)
- 0.2 patched 8 bytes at 007DA250. The game's protection noticed, showed "Virus warning: Program integrity check failed" and closed.
- Since 0.3 the hooks are hardware breakpoints (debug registers) caught by a vectored exception handler, so no game byte changes.
- 0.4 confirmed breakpoints fire and nothing clears them. The game ran 150 s with them on and no warning (`analysis\watch-game.ps1`, `analysis\watch-B.log`).
- `HookMode=off` in `re5access.ini` loads the mod with no hooks, for testing.
- `HookMode=patch` brings back the 0.2 code patch.
- `Launcher.exe` prints `res = 1, err = 0x0000007e` on every launch. `res = 1` means it started the game; the error is a stale value and harmless.

## Menus (0.5, 0.6)
- **Screens.** DR1 sits on 009E3390, the uIdBase constructor. Every screen unit passes through it with the object in ECX.
  - The class name comes from the game's own type record: vtable +10h is getDTI (`mov eax, DTI; ret`); the DTI has the name at +4 and the size in the low 24 bits of +1Ch.
  - The log shows `MENU open <class>` and `MENU closed <class>`.
- **Entries are pictures.** The title menu's PRESS ANY KEY, START, BENCHMARKS and QUIT are text, but the options entries aren't, so the text hook can't read them.
- **The cursor is at +48h** (a byte) in uIdTitle00 and uIdOption06, like RE6's start-up menus. It was found by 0.5's press learning (`PRESS down uIdOption06 +48:0->1`).
- **0.6 speaks the entry** when +48h changes within a second of a direction press, in any uId menu (HUD units excluded).
  - Names come from `[MenuNames]` in re5access.ini (for example `uIdTitle00.0=Start`), then from the table in the source.
  - Without a name, an entry is "item N".
  - uIdOption06 is taken to be System settings, in the order of its messages: Screen resolution, Display mode, Vertical sync, Refresh rate, Framerate, Anti-aliasing, Motion blur, Shadow detail, Texture detail, Overall quality. This still needs checking against the screen.
- **Repeats.** A text gone for less than 1.5 s counts as still on screen; the System settings description fades every 1.2 s. The same text isn't spoken twice within 10 s.

## Real entry names (0.8)
- **Where names come from.** Menus draw each entry by message number through 009E5DE0 (130 callers, often through 009E5E90). The colour is chosen by whether the row is under the cursor; see 00A272F6, where the System settings loop compares each row with +48h, adds the scroll at +50h and reads labels from the word table at 0112C03Ch.
- **The hook.** DR2 is on 009E5DE0. It records the screen (ECX), the caller, the message number (5th argument) and the colour (behind the 4th).
- **Finding the highlighted entry.** Draws are grouped by screen and caller, since one entry loop draws a whole list. In a group, the entry whose colour differs from the rest is the highlighted one. Its text is spoken from `src\system_messages.inc`, which is mes_system_e generated from `analysis\messages-e.txt`. A value column is its own group, so the highlighted row's value follows its name.
- **Checked live.** The title menu says START, SYSTEM SETTINGS, BENCHMARKS and QUIT, in step with the cursor (`FOCUS ... message 2381 ... START` in the log).
- **No double reading.** Texts that are menu entries are left to the focus. The text announcer holds new texts 120 ms and drops those a menu drew as entries in the last 2 s.
- **Fallback.** The cursor's "item N" (or a name from `[MenuNames]`) is spoken only if the focus said nothing within 300 ms.
- **The 3D main menu.** It is a model and draws no messages. Its words are in `menu_text_pc_360_BM` (decoded by `analysis\tex2png.ps1`): Play game, Records, Leaderboards, Library, Options, Credits. They are given to uIdTitle01, matched by name to top01 / title_01; not yet confirmed in game.

## Logging
The log is `%LOCALAPPDATA%\RE5 Access\re5access.log`. The last two sessions are kept as `re5access-previous.log` and `re5access-previous2.log`.

## Build and install
- `build.cmd` builds `build\dinput8.dll` with the Visual Studio 2022 Build Tools (32-bit).
- `install.ps1` copies it and the NVDA client into the game folder, backing up anything it replaces. `install.ps1 -Uninstall` puts everything back.

## Note
Fluffy Mod Manager also uses `dinput8.dll` in RE5, so the two can't be installed together as they are.
