# The shells

`src/user/` holds the two shells and a few Rust programs:
- CykShell (`shell.rs` and `terminal.rs`) is the console shell. It is linked
  with the kernel at a fixed address (`shell.ld`) and is the terminal for the
  programs it runs.
- `/bin/sh` (`sh.rs`) is a standalone program linked with libc.
- Both run the same command language, from `script.rs`.
- `edit.rs` is EDIT, the vi-style text editor, and `syscall.rs` is the
  syscall stub layer that the Rust apps link.

## CykShell and /bin/sh

CykShell's Tab completion resolves command names in the first token and file or directory names in later tokens. It uses the mounted VFS directory listing, compares names case-insensitively, appends `/` for a directory, and adds a space after a completed file. Ctrl+L clears the terminal and redraws the prompt and any command line currently being edited.

CykShell reads the optional `/ETC/AUTOEXEC.SHE` script after its startup banner and before showing the first prompt. The image builder installs the repository's `AUTOEXEC.SHE` template at that path; edit the template to select startup commands.

CykShell is a scripting shell. Its command language is the POSIX shell language, from `src/user/script.rs`, the engine it shares with `/bin/sh`:

- Lists, pipelines and grouping: `;`, `&`, `&&`, `||`, `!`, `|` (any number of stages), `( ... )` and `{ ...; }`.
- Control structures: `if`/`elif`/`else`, `while`, `until`, `for`, `case` (with glob patterns), functions (`name() { ...; }`) with `local` and `return`, `break`/`continue N`.
- Expansions: `$VAR`, `${VAR}` and its operators (`:-`, `:=`, `:?`, `:+`, `#`, `##`, `%`, `%%`, `${#VAR}`, and bash's `${VAR/pat/rep}`, `${VAR:off:len}`, `${VAR^^}`, `${VAR,,}`), `$(...)` and backquotes, `$((...))` arithmetic (C operators, `x++`, `?:`, assignments, `0x`/octal/`BASE#digits`), `~`, field splitting on `$IFS`, and globbing with `*`, `?` and `[...]` (case-insensitive on the CykOS filesystem). Special parameters: `$?`, `$#`, `$@`, `$*`, `$0`-`$9`, `$$`, `$!`, `$-`.
- Redirections: `<`, `>`, `>>`, `<>`, `>&N`, `<&N`, `N>&-`, here-documents (`<<EOF`, `<<-EOF`, quoted delimiters), on any command, loop or group.
- Builtins of the language: `:`, `.`/`source`, `eval`, `exec`, `exit`, `export`, `readonly`, `unset`, `set` (`-e`, `-u`, `-x`, `-f`, `-v`, `--`), `shift`, `trap` (on `EXIT`), `read`, `echo`, `printf`, `test`/`[`, `cd`, `pwd`, `type`, `command`, `wait`, `getopts`, `true`, `false`.

Every command sets `$?`: CykShell's own commands (`ls`, `cat`, `grep`, `rm`, ...) report failure with status 1, programs with their exit code, and a command that is not found with 127. A line whose `if`, loop, quote or here-document is not finished is continued after a `> ` prompt; Ctrl+C abandons it, and also stops a running loop. Pipelines between CykShell's commands and programs run their stages one after the other through in-memory pipes, and a command followed by `&` runs in the foreground (`wait` reports the last program's PID and status). `run FILE [ARGS]` runs a script file (`.SHE` files run when named as commands), with `$0` and the positional parameters set; scripts may call scripts eight deep. CykShell's text tools read the named files or the pipeline's input (`-`): `grep [-ivcnlqhH] [-e TEXT] TEXT [FILE...]` matches literal text (not regular expressions), `head`/`tail [-n N] [FILE...]` show ten lines by default, and `wc [-lwc] [FILE...]` counts; `ls` lists the current directory or the one given. `/USR/BIN` has programs of the same names for `/bin/sh`, and `yes`. In a CykShell pipeline each stage's output is held in a 64 KiB buffer; once it is full, further writes fail with `EPIPE`, so `yes | head` ends.

`/bin/sh` (`/USR/BIN/SH.BIN`, from `src/user/sh.rs`) is the same language as a standalone program, used by `system()`, `popen()`, make and the desktop terminal. Pipeline stages and `&` run as concurrent processes (`fork`/`execve`/`pipe`). It runs `sh -c COMMAND [NAME ARGS...]`, `sh FILE [ARGS...]`, or reads commands from standard input (interactively, with `$PS1`/`$PS2` prompts, when that is a terminal); `-e`, `-u`, `-x`, `-f`, `-v` and `-i` are accepted. On a pseudo-terminal it leads (the desktop terminal's shell), Ctrl+C stops the running program as before and also the rest of the command line, loops included: the kernel spares the session leader, which polls the CykOS ioctl `TIOCCYKINTR` for the keys typed. Called by the name of one of its builtins (`echo`, `printf`, `test`, `[`, `true`, `false`, `pwd`), it runs that builtin; the image installs those names in `/USR/BIN` for programs such as make that run them without a shell.
