# FluxDesk with Tailscale

[Tailscale](https://tailscale.com/) connects your own computers as if they were on one network, wherever they are. FluxDesk uses that network directly: no relay, no open port and no code. This guide is for computers you want to reach when nobody is there. It needs a FluxDesk newer than 1.0.1 on both computers.

FluxDesk has no part in Tailscale and works without it. Any other VPN that gives your computers private addresses works in the same way, except for the two parts below that ask Tailscale who someone is.

## In five minutes

1. Install Tailscale on both computers and sign in with the same account.
2. On the computer you want to reach, open **Settings → Access → Connect by address → Set up…** in FluxDesk. Turn on **Permanent password**, choose one and save it.
3. On the other computer, open FluxDesk. Your Tailscale computers are on **Home** under **Your computers on Tailscale**. Choose **Connect** and type the password once. From then on it connects without it.
4. To reach that computer after a restart, choose **Settings → Access → Startup and sign-in → Set up access before sign-in** on it. Then go through the next section, as Tailscale has to be connected by then too.

You can also type an address or a name into the field on **Home**: `100.101.102.103`, `office-pc` or `office-pc.tail1234.ts.net`.

## After a restart, before anyone signs in

FluxDesk can answer at the sign-in screen, but only if Tailscale is connected at that moment. That differs between systems.

| System | What to do in Tailscale |
|---|---|
| Windows | Tailscale disconnects when you sign out, and connects after a restart only once you sign in. Open its menu in the taskbar and turn on **Preferences → Run unattended**, or run `tailscale set --unattended=true`. See [Tailscale's page about it](https://tailscale.com/docs/how-to/run-unattended). |
| Mac | The Tailscale apps from the App Store and from its website run only while you are signed in, so they cannot reach the login window. The open-source `tailscaled` does, as a system service: `sudo tailscaled install-system-daemon`. Tailscale [compares the three](https://tailscale.com/docs/concepts/macos-variants). Without it, reach a Mac at its login window from the same local network. With FileVault on, nothing at all runs after a restart until someone unlocks the disk. |
| Linux | `tailscaled` is a system service and connects by itself. Nothing to do. |

**Turn off key expiry.** A computer has to sign in to Tailscale again after 180 days by default. If that happens while nobody is there, it drops out of your network. In the [admin console](https://login.tailscale.com/admin/machines), open the menu of that computer and choose **Disable key expiry**. Computers with a tag don't expire. See [key expiry](https://tailscale.com/docs/features/access-control/key-expiry).

**Try it once while you can still walk over**: restart the computer, don't sign in, and connect from the other one.

## The permanent password

It is off until you turn it on, and FluxDesk asks for at least eight characters that are hard to guess. **Suggest one** makes a good one.

- The password never crosses the network, and neither does anything from which someone could work it out. Both computers prove to each other that they know it ([SPAKE2+, RFC 9383](https://www.rfc-editor.org/rfc/rfc9383)).
- After five wrong tries, an address has to wait: a minute, then five, a quarter of an hour, and an hour each time. All addresses together have 30 wrong tries an hour. Tailscale and the local network are counted apart, so nobody on one can lock you out on the other.
- **Who comes in this way can** decides what the password allows: mouse and keyboard, clipboard, files, resolution, restart, gamepads and privacy mode. It is the same for everyone who uses it.
- A computer that came in with it is in your list of computers that can connect anytime, where you can take away single permissions or remove it. A computer that you allowed yourself before keeps the permissions you gave it.
- **Changing the password signs out every computer that came in with the old one**, also during a visit. Access before sign-in stops taking the old one at once. It takes the new one after **Update access before sign-in**, which asks for an administrator.
- FluxDesk answers on TCP port 43133, and only to private addresses. Someone on the internet gets no answer.

## Without a password, for chosen Tailscale accounts

In the same window, turn on **Tailscale accounts without a password** and enter the accounts, such as `ana@example.com`. When a computer connects, FluxDesk asks the Tailscale program on this computer whose it is. If that account is on your list, it comes in without a question. Every other computer still needs the password.

- Everyone who can use a computer of that account comes in, and so does whoever takes over the account. Protect it with a second factor.
- A computer with a tag has no owner for Tailscale, so it needs the password.
- Programs on this computer itself don't count as you, so other accounts here get nothing from it.
- At the login window of a Mac, only the password works.

## Your computers on Home

FluxDesk asks the Tailscale program on this computer which computers belong to your account and shows those with Windows, macOS or Linux. It looks again about once a minute while **Home** is open. Computers of other people in your network are not shown, but you can type their address. **Settings → Connection → My computers on Tailscale** turns the list off. Nothing about it leaves this computer.

## Other ways in

**Codes and links** use Tailscale by themselves when both computers are on it. FluxDesk then connects directly instead of through a relay.

**A computer without Tailscale**, reached through a [subnet router](https://tailscale.com/docs/features/subnet-routers) or an office VPN, works with its normal address, such as `192.168.20.14`. Type it on **Home**. FluxDesk tries private addresses that are not on your own network too.

**Teams** works over Tailscale as well, also with **Local network only**, as long as the workspace server can be reached from both computers. See [unattended support](teams.md#unattended-support).

**The phone app** takes the same addresses and names under **New connection**. Install the Tailscale app on the phone first.

## If it doesn't connect

| What FluxDesk says | What to check |
|---|---|
| *… is on Tailscale, which is not connected on this computer* | Tailscale is off on the computer in front of you. |
| *… does not answer* | The other computer is off or asleep, Tailscale is not connected there, or FluxDesk is closed and access before sign-in is off. A firewall there can block TCP 43133. |
| *… lets nobody in by its address* | FluxDesk answers, but has no password and no code on its screen. |
| *Too many wrong passwords* | Wait for the time it names. Computers that came in before are not affected. |
| It works while someone is signed in, but not after a restart | On Windows, **Run unattended** is off in Tailscale. On a Mac, see the table above. Or **Settings → Access → Startup and sign-in** still offers to update. |
| It worked for months and then stopped | The key of that computer has expired in Tailscale. |
| The picture is slow | Run `tailscale ping` with the name of the other computer. If it answers *via DERP*, Tailscale itself goes through a relay, and a firewall is in between. |

Keep your access rules in mind: if you changed them in Tailscale, they have to allow TCP and UDP between these computers. FluxDesk uses TCP 43133 to come in and UDP for the session.
