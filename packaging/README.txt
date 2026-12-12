CalcFront - an OpenFront-style territory conquest game for the TI-84 Plus CE
https://github.com/ArthusPVP/CalcFront

WHAT IS IN THIS ZIP
  CALCFRNT.8xp   the game
  CFTUTOR.8xv    the tutorial (title screen: Help, then Tutorial)
  maps/*.8xv     the 24 maps (send all of them, or only the ones you want)

1. INSTALL THE CE C LIBRARIES FIRST (required, free)
   CalcFront needs the standard "CE C libraries" (graphx, keypadc, fileioc, ...).
   Download clibs.8xg from:
       https://github.com/CE-Programming/libraries/releases/latest
   and send it to your calculator. If you skip this, the game shows
   "Need LibLoad".

2. SEND THE GAME AND THE MAPS
   Use TI Connect CE (Windows/macOS) or TiLP (Linux) to send CALCFRNT.8xp,
   CFTUTOR.8xv and the CF*.8xv files from the maps folder. Sending them to the Archive is fine
   and recommended: it keeps your RAM free.

3. RUN IT
   - OS 5.3 and 5.4: press [prgm], choose CALCFRNT, press [enter] twice.
   - OS 5.0 to 5.2: run Asm(prgmCALCFRNT) from the home screen.
   - OS 5.5 and newer: TI disabled assembly/C programs. The community tool
     arTIfiCE (https://yvantt.github.io/arTIfiCE/) brings them back; check its
     page for the OS versions it supports.

   The game needs about 130 KB of free RAM while it runs (108 KB for the
   program, 21 KB of work memory).

NOT ENOUGH FREE RAM / ERR:MEMORY
  1. Archive your other programs and variables (this keeps them):
     [2nd] [+] (mem), [2] Mem Management, [1] All, then [enter] on each item.
     A * in front of a name means it is archived.
  2. Still not enough: reset the RAM: [2nd] [+] (mem), [7] Reset, [1] All RAM,
     [2] Reset.
     !!! WARNING: RESETTING THE RAM DELETES EVERYTHING THAT IS NOT ARCHIVED
     !!! (programs, lists, pictures...). Do step 1 first.

TUTORIAL
  On the title screen press [zoom] (Help), then [zoom] (Tutorial). Each step
  shows what to do above the bottom bar. [clear] then Quit leaves it.

CONTROLS
  arrows          move the cursor        8 4 6 2   scroll the map
  + / -           zoom in / out          clear     back / pause
  y= window zoom trace graph   the 5 action keys shown on the bottom bar
  enter           attack the land under the cursor
  More > Info     your stats (troops out, alliances, attacks) and the ranks

SAVING
  Pause with [clear], then [zoom] (Save). The game goes into the AppVars
  CFSAVE0, CFSAVE1... in the archive. On the title screen, [window]
  (Continue) picks it up again.

PRO MODE
  On the New game screen: up up down down left right left right, then [apps]
  and [math] (B and A). Every number shows on screen; the same code turns it
  off.

LICENCES
  CalcFront code: GNU AGPL-3.0 (see LICENSE.txt). Source code:
  https://github.com/ArthusPVP/CalcFront
  Maps: derived from OpenFront's maps, CC BY-SA 4.0 (see maps/LICENSE.md).
  Built with the CE C toolchain (LGPL-3.0); the program contains the ZX0
  decompressor by Einar Saukas (BSD-3-Clause).
  CalcFront is an unofficial fan project, not affiliated with OpenFront.
