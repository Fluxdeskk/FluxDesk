russh 0.66.2 from crates.io (https://github.com/Eugeny/russh, Apache-2.0), changed for FluxDesk and without its tests and examples.

The change is the receive window of client channels: `take_window` in src/client/mod.rs, its two callers in
src/client/encrypted.rs and `count_window` in src/session.rs. Each place is marked "FluxDesk". A channel gets a new window
only once its reader has caught up, as in OpenSSH. Before, a reader that paused, such as a browser download through a
tunnel, stopped every terminal on the same connection. net/src/ssh/tests.rs covers it.

To update: copy src and Cargo.toml of the new version, apply the change again, and run the tests in net.
