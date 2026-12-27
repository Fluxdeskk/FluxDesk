russh 0.66.2 from crates.io (https://github.com/Eugeny/russh, Apache-2.0), changed for FluxDesk and without its tests and examples.

There are five changes. Each place is marked "FluxDesk".

The first is the receive window of channels, on both sides. For the client: `take_window` in src/client/mod.rs, its two
callers in src/client/encrypted.rs and `count_window` in src/session.rs. For the server: `take_window` and its place in
the loop in src/server/session.rs, and its caller in src/server/encrypted.rs. A channel gets a new window only once
its reader has caught up, as in OpenSSH. Before, a reader that paused, such as a browser download through a tunnel or a
program that does not read what is sent to it, stopped every terminal on the same connection.

The second is the send window. Whoever waits for one gets an error once the channel or the connection is gone: `closed`
in `WindowSizeRef` in src/channels/mod.rs, which is set when a `ChannelRef` goes, and is looked at in
`reserve_writable_chunk` there and in `poll_writable` in src/channels/io/tx.rs. Before, a copy or a tunnel that was cut
off waited for good, with its file or socket open.

The third is `close` in src/client/session.rs and src/server/session.rs. It forgets the channel at once, as the answer
of the other side finds none anymore. Before, every channel that was closed on this side first stayed in memory for as
long as the connection.

The fourth is a receive window for one channel, on the client: `channel_open_session_with_window` in src/client/mod.rs,
which keeps it in `own_window` in src/channels/channel_ref.rs. `channel_open_generic` in src/client/session.rs tells it
to the server and `take_window` keeps to it. What a server sends ahead is shown before Ctrl+C counts, so terminals get
less than copies do.

The fifth is `adjust_window_size` in src/session.rs, for both sides. It gives a new window once an eighth of it is used.
Before it was half, so over a long distance the other side could only have half as much on its way at times.

net/src/ssh/tests.rs covers the client and net/src/ssh/host_tests.rs the server. net/src/ssh/far_tests.rs has both over
lines with a delay.

To update: copy src and Cargo.toml of the new version, apply the changes again, and run the tests in net.
