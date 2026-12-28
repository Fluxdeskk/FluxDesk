//! Networking related utilities

pub mod interfaces;
pub mod ip;
mod ip_family;
pub mod netmon;
// FluxDesk: a changed computer address needs a new port.
#[cfg(not(wasm_browser))]
pub mod reopen;
#[cfg(not(wasm_browser))]
mod udp;

pub use self::ip_family::IpFamily;
#[cfg(not(wasm_browser))]
pub use self::udp::{BindOptions, SocketRef, UdpSender, UdpSocket};
