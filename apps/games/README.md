# Games

CYKIS is maintained in `apps/cykis.rs` and uses the CykOS 640x480 indexed VGA graphics API; its blocks are indexed bitmap sprites. The desktop version is `cykiswin` (`desktop/cykis`). Both play by the same rules:
- pieces from a shuffled bag of all seven, turned with the Super Rotation System's wall kicks;
- a ghost piece, hold, and a queue of the next pieces (three on the console, five on the desktop);
- levels every 10 lines, with the usual speed curve, and scoring of 100/300/500/800 times the level for one to four rows, 1 a row for a soft drop and 2 a row for a hard drop;
- PC-speaker sound effects that play while the game runs (`SYS_SOUND_SPEAKER`);
- high scores in `$HOME/.cykis_scores`, shared by both versions (one `score lines level` line each, best first).

Console controls: A/D or Left/Right move (held keys repeat at the keyboard's rate), W or Up turns, Z turns the other way, S or Down drops a row, Space drops at once, C holds, P pauses, M turns the sound off and on, Q exits to CykShell; after a game, Enter plays again.

The rules of the desktop version are in `desktop/cykis/game.c`, tested on the host by `python3 tests/test_cykis_game.py`.
