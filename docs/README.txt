TIME BANDIT for Windows (native port, v0.9)
===========================================

This runs the original Atari ST Time Bandit code natively on
Windows. It uses a built-in 68000 CPU core plus a small re-implementation
of the ST hardware (video, sound chip, timers, keyboard/joystick, floppy
controller) and TOS, so it needs no emulator, TOS ROM or other setup.

SETUP
  1. Put TimeBandit.exe in a folder.
  2. Put your Time Bandit v2.0 disk image (.stx) in the same folder.
  3. Double-click TimeBandit.exe. A small launcher opens: pick the disk
     image, choose to play on this PC, host, or join a network game, and
     press Play. Your choices are remembered (TimeBandit.ini).
     You can also drag a disk image onto TimeBandit.exe.
  The game copies its program and high-score file from the disk into the
  folder. High scores are saved to TIMELORD.HS there.

CONTROLS
  Title screen:  1 = one-player game, 2 = two-player game,
                 F1 / F2 = change controllers (as on the ST)
  Bandit 1:      Arrow keys, fire = Space or Ctrl   (first gamepad also works)
  Bandit 2:      Numpad 8/4/6/2, fire = Numpad 0    (second gamepad also works)
  Bandit 3:      W/A/S/D, fire = Left Shift         (third gamepad also works)
  Bandit 4:      I/J/K/L, fire = Right Shift        (fourth gamepad also works)
                 (Bandits 3 and 4: 3-4 player games on one PC; those letters
                 still type normally in the high-score table)
  Gamepad:       Start = "1", Back = "2", A/B/X or right trigger = fire
  P = pause (the game's own pause; Space carries on). The original's Q
  (abandon the game at once) is disabled while playing.
  High scores:   type your name, then Return.
  Esc = menu: resume, save/load, view or split layout, fullscreen, volume,
        gamepad assignment, a controls card, quit to launcher, quit. Arrow keys / Enter (or a
        gamepad's d-pad, A and B; Start opens it during play). It pauses a
        game on one PC; network games keep running.
  F5 = save game, F8 = load game (see SAVING below).
  F9 = next view size (see VIEWS below).
  F11 or Alt+Enter = fullscreen, F12 = quit.

VIEWS
  Choose in the launcher, or press F9 during the game to cycle through:
    Original    - the game's own screen (split screen in 2-player games)
    Own view    - network games: a single-player-size screen following
                  your own bandit (3-4 player games always use at least this)
    Full screen - 20 x 12 tiles (vs 11 x 11 in the original 1-player game)
    Large       - 28 x 18 tiles
    Widescreen  - 40 x 20 tiles
  Bigger views show more of the level - handy, but it does make the game
  easier. Your status (cubits, lives, rank, carried item) and the level
  name are shown in a thin bar under the view, so nothing covers the map.
  Levels smaller than the view are centred.
  In network games each player picks their own view. On one PC, the bigger
  views apply to 1-player games (a shared 2-player game stays split screen).
  The views are drawn by the game's own graphics code in a throwaway copy
  of the game, so they can't affect the actual game or put network players
  out of sync. A few special
  screens (e.g. text scenes) are shown normally.

SAVING
  There are five save slots. Esc -> Save game / Load game shows them, with
  the date, number of players and Bandit 1's cubits for each. F5 and F8 are
  quick save/load to the slot you last used (slot 1 to begin with). A save
  stores the whole game exactly as it is - at any moment, even mid-fight.
  Slot 1 is TimeBandit.sav next to the exe, the others TimeBandit-2.sav to
  TimeBandit-5.sav. A save only loads with the same disk image it was made with.

  Network games have their own five slots (TimeBandit-net.sav,
  TimeBandit-net-2.sav ...), picked the same way from the host's menu. When
  the host saves, every PC saves the game at the same moment into that slot.
  When the host loads, the host's
  save is sent to everyone and all the games jump back to it together, so
  joiners don't need the file. A network save only loads in a game with the
  same number of players (all of them connected). Joiners can't save or
  load - it would split their game off from everyone else's.
  (The original game has no save of its own - only the high-score/Time Lords
  table, which still works as before.)

NETWORK GAMES (2, 3 OR 4 PLAYERS)
  Each player needs TimeBandit.exe and the SAME disk image.

  Two ways to connect (the "Connection" choice in the launcher):
    Direct IP:     the host's PC must be reachable - fine on a home
             network; over the internet the host forwards port 26850,
             UDP and TCP, on their router.
    Online relay:  no setup at all. The game goes through a relay on the
             internet (Cloudflare). The host's window shows a 5-letter
             room code (also copied to the clipboard); the others choose
             Join, Online, and type the code. Adds a little lag (usually
             hidden by the game's input delay).

  Both use UDP, like most action games: a lost packet is made up by the
  next one instead of holding the game up. If UDP is blocked (some office
  or school networks), the game falls back to TCP / a WebSocket by itself.
  The title bar shows which one you are on: UDP, "UDP via relay", TCP or
  relay.

  If one player's connection stalls everyone for 5 seconds, the host drops
  them so the others can play on; they can rejoin straight away.

  1. Host: in the launcher choose "Host a network game", pick 2, 3 or 4
     players, and press Host game. The launcher shows your IP address(es) -
     give one to the others. Windows Firewall will ask the first time - allow it.
  2. Everyone else: choose "Join a network game", type the host's IP, Join game.
     The game starts once everyone has joined.
  3. When the title screen shows, press 2 to start a two-player game (anyone
     can press it). In a 3- or 4-player game Bandits 3 and 4 join in too.
  The host is Bandit 1; joiners become Bandit 2, 3, 4 in the order they
  join (the title bar says which). Each of you plays with your own arrow
  keys + Space (or a gamepad).

  If a joiner drops out (connection lost, game closed, PC crashed) the game
  carries on without them: their bandit just stands still. They can rejoin
  by joining the host again the normal way - they get their own bandit back,
  exactly where it is now (everyone pauses for a moment while the host sends
  them the game). If the host leaves, the game ends for everyone.

3 AND 4 PLAYERS
  The original game only has two bandits; Bandits 3 and 4 are added by this
  port by patching the game while it runs. Two ways to play:
    On one PC: in the launcher choose "Play on this PC" and 3 or 4 players.
      The screen is split, each bandit with its own view and status.
      The layouts are chosen in the launcher ("3-4 players on this PC"), and F9
      switches between them during the game:
        Classic split - 11 x 11 views with the status beside them, like the
                        game's own split screen (the default)
        Wide views    - 26 x 11 views with each player's cubits, lives, rank
                        and item in a strip underneath
        Side by side  - 3 players only: three taller 14 x 15 views next to
                        each other, with each player's status underneath.
                        Fills a widescreen monitor, with no empty square
      Keyboard: arrows+Space, numpad, WASD+Left Shift, IJKL+Right Shift for
      Bandits 1-4, or gamepads 1-4. Press 2 on the title screen to start.
      (Many keyboards can't register lots of keys at once, so with four
      people on one keyboard some combinations may drop - gamepads are better.)
    Over the network: see NETWORK GAMES - every player gets their own view.
    Bandit 1 = yellow, Bandit 2 = cyan, Bandit 3 = red, Bandit 4 = green/white.
  Every bandit has its own score, lives, rank and high-score entry, sees the
  others, and can shoot and be shot. Some 2-player-only details of the
  original are approximations: the extra bandits can't carry the bonus items
  shown under the status block ("?"), and in-game messages that name a
  player only know "player one" and "player two".

  How it works: both PCs run the game and swap only controller input. When
  the other player's input hasn't arrived yet, your game guesses (they're
  still doing what they were doing) and carries on; if the guess was wrong it
  instantly rewinds and replays the last few frames with the right input
  ("rollback"). Your own bandit always responds immediately; the other
  bandit may occasionally jump a few pixels when a guess is corrected.
  With 3-4 players the joiners' input travels via the host, so between two
  joiners the lag is roughly doubled; on the internet raise Rollback to
  10-12 if the game keeps pausing with "waiting for the other players".
  Settings in the launcher (the host's settings are used by everyone):
    Input delay 2  frames of input delay; 1 is snappier but corrects more often
    Rollback 8     how far ahead it may guess at most (8 frames = 160 ms);
                   beyond that it waits. Normal corrections are much smaller
                   (about lag minus input delay). Raise it for a bad connection. 0 turns rollback off (lockstep: then raise
                   the input delay to 4-6 for internet play).

  Over the internet the host must forward port 26850 (UDP and TCP) on their router
  (or use a VPN such as Tailscale/ZeroTier and join with that IP).
  The joiner plays on a copy of the host's high-score table (TIMELORD.NET);
  their own TIMELORD.HS is left alone.
  If the title bar ever says OUT OF SYNC, restart all the games and tell me.

COMMAND LINE (optional - the launcher does all of this)
  TimeBandit.exe [image] [--host [port]] [--players 2|3|4] [--join ip[:port]]
                 [--host --online] [--room CODE] [--relay wss://...]
                 [--view split|own|full|large|wide] [--split classic|wide|side]
                 [--delay n] [--rollback n]
  Any of these options skips the launcher.

CHANGES IN v0.9
  - 3 and 4 players: the screen now flashes when Bandit 3 (red) or Bandit 4
    (green) is hit, like it always did for Bandits 1 (yellow) and 2 (blue).
  - 3 players on one PC: new side-by-side layout, three taller views (14 x 15
    tiles) with the status underneath. Choose it in the launcher or the Esc
    menu, or press F9.
  - Network games check that everyone has the same version of the game.
    If not, the joining player gets a message saying so (with both version
    codes) instead of the game going out of sync later. Your version code is
    shown in the launcher's title bar.
  - 3 and 4 players: enemies near Bandits 3 and 4 no longer fade away after a
    few seconds and can multiply again. The game only counted what Bandits 1
    and 2 could see, so 3 and 4's part of the map was quieter than it should be.
  - Bigger views: the status and level name now sit in a thin bar under the
    view instead of a see-through box over the bottom-left corner.
  - Network games go over UDP (direct and online), with TCP / WebSocket
    as an automatic fallback. Smoother on Wi-Fi and busy connections.
  - A player who holds everyone up for 5 seconds is dropped (and can rejoin)
    instead of the game ending after 15 seconds.
  - Online games with a room code through a relay - no port forwarding.
  - Assign gamepads (Esc menu): each bandit in turn, press fire on the pad
    that should drive it (Enter = no gamepad). Lasts while the pads stay
    plugged in.
  - Network games: a player who drops out can rejoin; the game no longer
    ends for everyone.
  - F1/F2 controller settings are followed: Bandit 1's keys (arrows/pad 1) and
    Bandit 2's (numpad/pad 2) go to whichever joystick that bandit is set to,
    and the arrows work for the game's keyboard setting.
  - In-game menu on Esc (also Start on a gamepad during play).
  - Five save slots, for one-PC and network games.
  - 3-4 players on one PC with a four-way split screen (keyboard or gamepads).
  - Each player's own bandit is now drawn on top when bandits overlap.
  - Space now also reaches the game, so a P pause can be ended (it couldn't
    before), and the bigger views/split screen stay up while paused.
  - Other bandits were drawn half-faded in the 3-4 player views; fixed.
  - Q no longer ends a game by accident.
  - Save is now F5 (was F7), so it's further from Load (F8).
  - Saving and loading in network games (host only).
  - 4-way split screen: optional wide layout (26 x 11 views with the status
    in a strip underneath), chosen in the launcher or with F9.
  - Bandits 3 and 4 now get a real rank ("Cautious", "Daring"...) that
    changes as they play, like Bandits 1 and 2 (before, it was stuck on
    "Psychotic").

CHANGES IN v0.8
  - 3- and 4-player network games.
  - Own view / bigger views: fixed the view sometimes falling back to the
    normal screen on some levels (e.g. Darkside Dare).

NOTES
  Report anything that looks or sounds wrong, with where in the game it
  happened.

SOURCE
  The src folder has the C source (Musashi 68000 core, ST hardware layer,
  SDL2 front-end). It contains no code or data from the original game; the
  game is loaded from your own disk image at runtime.
