alacritty_terminal 0.26.0 from crates.io (https://github.com/alacritty/alacritty, Apache-2.0), changed for FluxDesk and
without its tests, whose recordings are large.

The change is how a terminal ends on Windows, in src/tty/windows. Each place is marked "FluxDesk".

- mod.rs: `Pty` drops `conout` before the pseudo console. Before Windows 11 24H2, ClosePseudoConsole waits until all
  output was taken or the pipe is closed. It was the other way around, so closing a terminal that prints a lot could
  hang for good, as nobody reads anymore by then.
- conpty.rs: our copies of the two pipe ends that belong to the pseudo console are closed once the program runs, and the
  handles of its process and thread are closed too. Before, every terminal left four handles, and a thread with a
  buffer of 1 MB that waited for an end nobody could tell it. The pseudo console is also closed when a program does not
  start.
- child.rs: the watcher waits for its callback before the process handle is closed, and frees what it gave to it.

Microsoft describes both rules under "ClosePseudoConsole" and "Creating a Pseudoconsole session".

To update: copy src, Cargo.toml and the license of the new version, take [[test]] and the dev-dependencies out of
Cargo.toml, apply the change again, and run the tests in net. They do not cover this part, as it only runs on Windows.
