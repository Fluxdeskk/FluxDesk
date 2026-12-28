noq-proto 1.7.0 from crates.io (https://github.com/n0-computer/noq, MIT or Apache-2.0), changed for FluxDesk and without
its tests and benchmarks.

There is one change, marked "FluxDesk" in src/connection/mod.rs. It is the one of
https://github.com/n0-computer/noq/pull/770, which was still open on 2026-12-28. When a path is given up, what was on its
way there is sent again over another one after two probe timeouts, about a third of a second. Before, it stayed with the
dead path until the other side had confirmed the end of the path, which could take 10 to 25 seconds after a network was
gone for a few. All that time the streams stood still, although there was a new path, and FluxDesk gives a session up
after 12.

`a_dead_direct_path_gives_way_to_the_relay` in net/src/routes.rs covers it.

To update: look whether the new version has the change. If it does, delete this folder and its line in net/Cargo.toml.
Otherwise copy src and Cargo.toml of the new version, apply the change again, and run the tests in net.
