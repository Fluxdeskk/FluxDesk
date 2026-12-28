netwatch 0.20.3 from crates.io (https://github.com/n0-computer/net-tools, MIT or Apache-2.0), changed for FluxDesk and
without its tests. iroh opens its sockets with it, and opens them again when the network of the computer changes.

The change is src/reopen.rs, and the places marked "FluxDesk" in src/udp.rs, src/interfaces.rs, src/netmon/actor.rs and
src/lib.rs that use it:

- A socket that was made for any port takes a new one when the address is gone that the old one was used with. With the
  same port, a router that knows it from the old address can hand out one port towards the relays and another one towards
  the host of a session. The host then never hears where to answer, and the session stays on a relay until it ends.
- `leave` does the same when FluxDesk asks for it, because a session has had no direct path for a while. That counts as a
  major change of the network, so that iroh looks at everything again.
- `uses` keeps the port of a path that works.
- A socket that cannot be opened again with its port gets another one. Before, it stayed closed, and nothing opened it
  until the network changed once more. One that was made for a certain port returns to it with the next change.
- `tell` reports each of these for the log.

net/src/routes.rs uses and tests it.

To update: copy src, build.rs and Cargo.toml of the new version, apply the changes again, and run the tests in net.
