# FluxDesk desktop guide

[Build from source](#build-from-source) · [Start a session](#start-a-session) · [Session tools](#session-tools) · [Teams](teams.md)

FluxDesk is made by TLK Industries.

FluxDesk lets you use one computer from another and share selected displays. Two computers connect with a short code. **Personal** means FluxDesk without a team. It works across networks or on a local network, without an account. Full and Lite can also join a [self-hosted Teams workspace](teams.md).

**Preparing 1.0.1**  Use the same version on both computers. See [platforms and packages](distribution.md) for tested configurations, drivers, Flatpak and signing requirements.

## Connection choices in 1.0.1

| Goal | Choose on the host | What the app contacts |
|---|---|---|
| Connect from home, work or another network | **Share → How they connect → Any network (recommended)** | FluxDesk checks for a direct path and can use a connection service. No server address is needed. |
| Keep a visit local | **Share → How they connect → Same network only** | Both computers need a matching private IPv4 network. This works without internet access. **Only through** and the name of an adapter limits it to that adapter. |
| Leave local addresses out of a link | **Share → How they connect → Only over the internet** | The host checks the internet connection before it creates the link. |
| Use a private service | Your administrator can supply a list for your organization | See [connection service settings](#internet-performance). |

**Settings → Connection → Connect over the internet** starts on. Turn it off to keep Personal connections on the same network, including saved devices. FluxDesk remembers the choice. **Reset defaults** turns it on again where permitted. A connection service can see IP addresses, timing and data use even if your session ends up using a direct path.

A Windows administrator can disable all media relays using [DirectOnly](teams.md#deployment-controls). This takes priority over environment variables. Matching private networks and explicit local adapters remain available.

### Check your connection

Choose **Settings → Connection → Check now**, or **Help → Check my connection**. FluxDesk finds out whether other computers can reach this one, and what is in the way if not. Do this on both computers if they do not find each other.

| Result | What it means |
|---|---|
| **Everything is ready** | Other computers can reach this one from any network. |
| **Ready, over a relay** | Other computers can reach this one from any network. This network blocks direct connections, so a relay carries the encrypted picture. It may be a little slower. |
| **Ready on this network only** | The internet did not answer. Check your internet connection or a firewall. Computers on the same network can still connect. |
| **Ready on this network** | **Connect over the internet** is off, so only computers on the same network can connect. |
| **This network wants you to sign in** | Open a web page in your browser and sign in to the network, as in a hotel. Then choose **Check again**. |
| **This computer is offline** | Connect to Wi-Fi or plug in a network cable. |

## Connect two computers

Use the same 1.0.1 release on both computers. It still connects to 1.0.0, without what is new.

1. On the computer you want to use, open **Home**. Under **Share this computer**, choose what **The other person can** do, then choose **Show code**. A code with 12 digits appears.
2. On the other computer, open **Home**, type the code under **Connect to a computer** and choose **Connect**.
3. Both screens now show the same six digits. On the computer you want to use, compare them and choose **Allow**. If they differ, choose **Decline**.

**Use this computer** lets the other person see the screen, use the mouse and keyboard, hear sound and copy files both ways. **Only watch** lets them see the screen and change nothing. The first time, **Use this computer** is selected. FluxDesk remembers your last choice. **Options** opens the **Share** page, where you choose screens, sound, files and more. [Start a session](#start-a-session) describes each step in detail.

**Someone in another place**  Read the code to them, or choose **Copy link** below the code and send the link privately. They paste it into the same field and choose **Connect**.

**By address**  If both computers are on the same network, on Tailscale or on another VPN, type the address or name of the other one instead of a code, such as `192.168.1.20` or `office-pc`. It asks for its permanent password, or for the code on its screen. Nobody can come in this way until you set a password or choose accounts under **Settings → Access → Connect by address** there. The [Tailscale guide](tailscale.md) describes both in detail, and most of it applies to every private network.

**Any network (recommended)** gives the connection service’s approved relay address and any matching private addresses to a single connection attempt. This avoids waiting two seconds when the computers are on different networks with similar local addresses. If the internet did not answer, the page says that the code works on the same network only. Check the internet connection and show a new code for a viewer on another network. A Teams policy may require a specific local adapter.

For a quick test without sharing a desktop, run `./FluxPath.exe --host` on one Windows PC and `./FluxPath.exe --viewer` on the other. Paste just the host’s private link into the viewer console and press Enter. Compare the printed codes. The test automatically accepts only a generated pattern session, exchanges test data, revokes tools and ends. Add `--relay` on both sides to test with direct UDP disabled. Run `./FluxPath.exe --pair` for a self-test with two processes on one PC. FluxPath ignores saved desktop preferences. Use the same private relay environment on both PCs or explicitly add `--public-relays` on each side to allow n0. `--relay` forces a relay route and grants no consent by itself.

### How a code works

- Each **Show code** makes a new code. It works while it is on the screen, for 10 minutes unless you change **Invitation lifetime** under **Share → Session options**. **Cancel** ends it at once.
- The last digit checks the others, so FluxDesk notices a typo before it looks for the computer.
- No server keeps a list of codes. Both computers derive the same secret from the code and the day, and meet through it. On the same network they find each other directly, also without the internet. Otherwise a connection service helps. It sees a public key that is gone a few minutes later, and that key does not reveal the code. Each guess at a code takes 128 MB of memory and about a third of a second.
- The code only leads the other computer to this one. The first person still needs your **Allow**.
- After that, the same code or link lets up to three more people join without a question while the visit lasts. See [work with several computers](#work-with-several-computers).

### Allow FluxDesk on a Mac

The first time you share a Mac, **One step before you share** opens, because macOS asks you to allow this once. **Show this screen** needs the permission that System Settings calls Screen Recording. **Use the mouse and keyboard** needs Accessibility. Choose **Open settings** beside each one and turn FluxDesk on in the window that opens. The page notices by itself. Then choose **Continue**.

If macOS offers to quit and reopen FluxDesk, choose that. FluxDesk then says that this Mac can be shared and offers **Show code** again. With Screen Recording alone, you can choose **Only let them watch**.

## Personal and Teams

- **Computers** shows a card for each saved computer, see [connect again without asking](#connect-again-without-asking). Below them, **Computers without FluxDesk** keeps a list of other computers with a name, an address, a group and a MAC address. Choose **Add computer** to save one with a host name or IPv4 address and an optional port. Select it and choose **Open with**. **VNC** uses the [built-in VNC viewer](#built-in-vnc-viewer). **Windows Remote Desktop app** opens the system app on Windows and macOS, which handles authentication and session policy. **VNC in another app** opens the operating system’s client on macOS and Linux. Builds with the optional [built-in RDP client](#built-in-rdp-client) also offer **Windows Remote Desktop**. **Wake up** sends a Wake-on-LAN packet to the saved MAC address. It cannot confirm that the computer started. The page is hidden while you are signed in to a workspace.
- **Teams** in the sidebar opens sign-in for a team server. Once you join, it is called **Team inbox** and opens your invitations. The [Teams guide](teams.md) describes the optional service, member keys, authenticator codes, policy, support queue, browser console and API. A team administrator must run the service before other devices can join. There is no hosted account service in this package.
- **Teams → Members → Share with selected** delivers an invitation to one person. **Teams → Sessions** opens the recipient inbox. Refresh to check for new invitations. The host still approves before capture. Disconnect all sessions to switch back via **Use Personal**.
- **Teams → Unattended** lets people you choose connect to this computer without asking, if your workspace allows it, and lists the computers that allow you. See [Unattended support in Teams](#unattended-support-in-teams).
- **Teams → Sessions → Share with browser guest** appears for owners and administrators when the workspace allows browser guests. It lets someone without an account view one display in a web browser after you compare a six-digit code. **Control**, **Sound** and **Files** stay off until you check them, each on its own, and only where the workspace policy allows them. Clear a checkbox to stop it at once. Control releases every key the guest held. Text that either of you copies goes along with control, where the policy also allows the clipboard. Sound needs the guest to select **Play sound** and does not work on Linux hosts. Each file from the guest needs your approval and goes to a folder you choose. See [External browser viewing](teams.md#external-browser-viewing) for the limits.
- **Managed settings.** A workspace can assign a settings profile to an enrolled device. Values it locks show as disabled with the tip **Set by your workspace.** Unlocked values are only defaults. **Teams → Devices** shows the profile name, version and locked settings. Removing this device’s own listing there while it checks in ends the profile on this computer. See [Managed settings](teams.md#managed-settings).
- **Background jobs.** When the workspace turns them on, **Teams → Devices** lets you allow **Diagnostics only** or **Maintenance** on this enrolled device, and stop at any time. Diagnostics only collect information with code that ships with FluxDesk. Maintenance also runs scripts, installs software packages and runs multi-step workflows from your workspace's library. FluxDesk keeps your choice on this device. The workspace and its rollout profile can lower it, but never raise it. The device first checks the library signature with the key pinned when you first allowed jobs, and the digest of every file. Packages run without a shell through winget or msiexec on Windows, installer or Homebrew on macOS, and apt, dnf or flatpak on Linux. FluxDesk does not raise its own rights. A package that needs an administrator fails unless FluxDesk already runs as one or, on macOS and Linux, sudoers allows that exact command without a password. The device checks for jobs every minute while FluxDesk runs and lists recent runs in that view. See [Background jobs](teams.md#background-jobs).
- **Device key.** The key that lets this device fetch jobs is kept in the login keychain on macOS and sealed with Windows DPAPI for your account on Windows. On Linux and other systems it is a file in the app data folder that only your account can read (mode 0600). That stops other accounts, not other programs that run as you. A key that an earlier version kept in the app settings moves on first use. While the keychain is locked it stays where it was and keeps working. A build without a stable code signature, such as your own, may ask again for keychain access after each rebuild. **Stop allowing** removes the key. If the key cannot be stored, allowing jobs fails and the workspace forgets the device again. Key storage on Windows and Linux has not been tested yet.
- **Teams → Vault** lists the credentials shared with you. **Check out** asks for a reason and shows the secret once. **Copy** clears the clipboard after 30 seconds. **Type into session…** types a single-line secret where the cursor is in an open session that has control and whose host allows text input, which Windows, macOS and Linux X11 hosts do. It never uses the clipboard. The workspace records each checkout and each typed use, never the secret. See [Credential vault](teams.md#credential-vault).
- **History** in the sidebar opens **Local history**. It stores up to 500 events in the current OS profile, including workspace names, session metadata and notes. Uncheck **Save the last 500 events** to stop saving new ones. Clear and export affect this local copy only. Avoid secrets in notes. Team administrators have separate service logs.

### Verify a saved computer

1. On a Windows host, open **Computers** and check **Sign Personal invitations**. The app creates an Ed25519 key protected with Windows DPAPI for the current user profile and edition. Compare the 32-character host ID over a separate trusted channel.
2. On the viewer, choose **Computers → Add computer** or **Edit** and save the verified ID as **Trusted host ID**. On the host, choose **Show code** and then **Copy link** for a fresh signed link. On the viewer, select the entry, choose **Open with → Signed FluxDesk link…** and paste the link. This path checks the signature over the entire invitation and refuses unsigned links or a different ID. **Connect** on **Home** still accepts codes and unsigned links.
3. Compare the six digits or the LAN address and approve the first connection. A signature associates the link with the saved key. It grants no unattended access. Keep the entire link private.

Turn signing off to keep the key for later. **Forget ID** removes the local key. After creating a new ID, verify it again before updating a saved entry. These settings apply to Personal invitations. Teams uses its own identity checks.

## The interface

The sidebar has **Home**, **Computers** and **Share** at the top. **History**, **Recordings**, **SSH** and **Teams** follow under **More**, and **Settings** and **Help** are at the bottom. Press **Ctrl+1**, **Ctrl+2** or **Ctrl+3** to switch between Home, Share and Settings. On macOS, use Command in place of Ctrl.

**Home** shows a card for each of **Your computers**, **Connect to a computer** with a field for the code, and **Share this computer** with **Show code**. If more computers are saved than fit, **See all** opens **Computers**. While you use another computer, **You are connected** lists its windows and sharing is hidden.

Press **Ctrl+K** or click **Search** at the top to find a tool, setting, saved computer, history entry or indexed recording. Type a few words, use the arrow keys to choose a result and press Enter. Esc closes the list. **Ctrl+F** focuses the current list’s filter or opens **Quick find**. Searches run on this computer.

FluxDesk starts with the light theme. Choose **System**, **Light** or **Dark** under **Settings → General → Appearance**, or select the sun or the moon at the top of the window. FluxDesk remembers your choice for this profile and edition.

**Settings → General → Language** starts with **Same as the system**. Choose another language and FluxDesk opens again in it. During a session, or while an SSH window is open, the language changes the next time you open FluxDesk. These guides are in English, so search them in English.

**Make it easier to read**  **Settings → Accessibility → Text size** makes text and buttons larger everywhere in FluxDesk. Choose **Normal**, **Large**, **Larger** or **Largest**. **Stronger contrast** gives darker text and clear edges around everything. Every action works without a mouse: Tab moves, Space chooses and Escape closes. **Keyboard → Show shortcuts** lists the shortcuts. Screen readers such as VoiceOver, Narrator, NVDA and Orca read every button, field and message.

**Help** or **F1** opens short instructions, the viewer shortcuts and **Check my connection**. Type a question to search the bundled desktop and Teams guides locally. Clear the field to return to the shortcuts. The results show the original guide passages. Signed in to a workspace whose assistant has a language model, **Ask the workspace assistant** sends the question in the field to that workspace, only when you click it, and shows the generated answer with links to the cited guide sections. Check a generated answer against those sections. The button does not appear without such a workspace. The alpine artwork and icons ship inside the app. Display thumbnails are illustrations, so you can select a screen without capturing its contents.

**Settings** has the topics **General**, **Picture**, **Connection**, **Access** and **Accessibility**. Changes save by themselves. Under **Picture**, choose [what matters most](#choose-a-mode-on-the-host), the **Picture size**, the **Pictures per second** and the **Speed limit for each screen**. They apply to the next session. The Lite edition shows which modes require Full. **Reset defaults** selects **Balanced**, **Native**, 120 fps and 80 Mbps. It also turns **Connect over the internet** on again where permitted, and sets **Open windows on** and the keyboard to automatic.

On a slow connection, FluxDesk always sends the newest state of the screen and puts text ahead of pictures, so typing stays quick while a video plays. Content you have seen recently, such as another window or a page you scroll back to, returns almost at once. Both computers need this version.

**Letters appear as you type.** When the other computer takes longer than about 35 ms to answer, the viewer shows each letter immediately and the host confirms it a moment later. This starts after a few letters in the same place, stops at any click or shortcut, and never shows what you type into a password field. Turn it off with **Show letters as you type** in the session menu.

If delays rise, FluxDesk reduces the rate of screen updates and increases it again when the path clears. If the connection goes quiet for about three seconds, FluxDesk pauses input and releases held keys and buttons. A notice says that the picture is not live and offers **Disconnect** and **Connect again**. Your own keyboard shortcuts and mouse work as usual meanwhile, and Escape leaves full screen. Wait for **Connection restored** before typing again. If the connection closes, reconnect normally. Lowering the resolution and turning off unused audio can help on very narrow links.

## Connect again without asking

1. On the computer you want to reach, choose **Show code** and type the code on the other computer. When **Someone wants to connect** appears, compare the six digits. Check **Always let this computer in** only for a device you trust, and choose **Allow**. Leave the box clear for one visit.
2. Keep FluxDesk running in Personal mode on the host, or set up [access before sign-in](#access-before-sign-in) on Windows. FluxDesk [opens at sign-in](#startup-and-sign-in) by default, also after a restart. With an allowed device, closing the idle window leaves FluxDesk in the system tray or minimized on desktops without a tray. An approved connection brings the sharing window back. To stop background access, choose **Quit FluxDesk** in the tray. On the viewer, choose **Connect** on the card of the computer under **Home** or **Computers**. If the card offers **Enter new code**, the computer needs a fresh code.
3. On the host, **Settings → Access → Computers that can connect anytime** lists the allowed devices and what each one can do. Choose **Change → Remove access** to require approval again. During a visit, **Ask before it connects again** removes the saved access and the visit goes on. **Switch to only watching** ends mouse and keyboard for the visit and removes the saved access too. **Stop sharing** ends the visit.

An allowed device sees the same displays as when it was approved. If one of them is gone, moved or changed size, the host turns the device away with **Displays changed** and it needs a new code. A display that only came back under a new number, such as the placeholder of a Mac without a monitor, still counts as the same one if it is in the same place at the same size.

**See who is there first**  Each card on **Home** and **Computers** has a mark and a word below the name. The mark is filled when the computer is there and hollow when it is not.

| Mark | Meaning |
|---|---|
| Filled · **Online** | FluxDesk is open there, or access before sign-in is on, and will accept this device. |
| Filled · **Connected** | You already have a session open with it. **Show** brings its window to the front. |
| Hollow · **Offline** | No answer. FluxDesk is closed or already in a session there, or the computer is off, asleep or on a network you can’t reach. |
| Hollow · **No access** | The other computer no longer allows this device. Choose **Enter new code** and use a new code from it. |
| Hollow · **New code needed** | It lets you in once for each code. |

You can still choose **Connect** on an offline computer, for example right after switching it on. FluxDesk checks when you open **Home** or **Computers**, then about every 20 seconds, or every minute while another app is in front. It stops when the window is closed or minimized, and during a connection attempt. A check proves this device’s saved identity to the other computer and then leaves. It shows nothing there and doesn’t start a session. It uses the same addresses and connection service as a real connection, so **Connect over the internet** and DirectOnly apply to it too.

**More** on a card has **Rename…**, **Put on the desktop** and **Remove from this list…**. For a computer that offers [SSH](#ssh-to-a-saved-computer), it also opens a terminal or its files.

**Keep it awake**  A computer cannot be reached while it sleeps. **Settings → Access → Keep this computer awake for them** is on by default. It works while at least one device is allowed, FluxDesk runs in Personal mode and the computer is plugged in. The screen may still turn off. On Linux it needs a desktop that offers this to apps, such as GNOME or KDE.

**Use this computer** includes file sharing, so a device you allow with it can also copy files on future visits. To leave files out, turn off **Copy files both ways** on the **Share** page before you show the code. If you choose **Only watch** when the device asks, FluxDesk remembers it for watching only. Incoming files are saved without asking, in the folder they are dropped on or in **Downloads → FluxDesk**. A device allowed without file sharing keeps it off. To add it, show a new code with **Copy files both ways** turned on and check **Always let this computer in** again.

To keep the device but stop future file sharing, uncheck **File sharing** under **Settings → Access → Change** beside the device. During a visit, **Revoke session tools** also removes saved file sharing for that device.

The computers check their saved keys on each connection. No code, invitation or account password is saved. During a Personal invitation, compatible devices exchange public IDs and the viewer’s computer name. Each host gets a separate viewer ID. A saved connection uses the same displays and control permission. Gamepads and privacy mode come along if you allowed them. Duration, inactivity limits and watermarks still apply. The clipboard is shared, unless you turn it off for that device under **Settings → Access → Change → Clipboard**. Sound, microphones and all other session tools stay off. The host must be idle in Personal mode. If a display changes or a local address stops working, use a new code. Teams uses its own [unattended support](#unattended-support-in-teams) instead, and the Wayland screen picker asks someone at the host each time.

**When a saved computer goes away**, the viewer keeps trying for 15 minutes and opens the session again by itself, with its windows where they were. This covers a restart, someone signing in or out, a new screen resolution and a lost connection. Choose **Stop trying** to give up earlier. A session that someone ends at the host stays closed.

**Links and shortcuts**  Opening a `flux://` invitation link, or starting FluxDesk with `--connect` and the link or a code, fills in the field on **Home** without connecting. A FluxDesk that is already running receives it. The macOS app, the Windows MSIX package and the installed Linux desktop entry open these links. An installed or portable copy on Windows does so after you turn on **Settings → General → Open invitation links here**. **Put on the desktop** under **More** on a card makes a shortcut to that computer. The shortcut opens FluxDesk and asks before connecting. While you are signed in to a workspace, links are refused, because invitations arrive in the team inbox. The Windows link and shortcut code has not run on Windows yet.

## Unattended support in Teams

If your workspace allows it, chosen people from your workspace can connect to this computer without asking each time.

1. Sign in to the workspace and open **Teams → Unattended**.
2. Choose **Allow unattended support from my workspace**. Name the computer, check the groups whose members may connect and, to narrow it further, the people from those groups. Check **Allow keyboard and mouse control** only if they need it, then choose **Save**. On a Mac, allow Screen Recording and, for control, Accessibility when asked.
3. If the people on your list may copy and paste or copy files, check **Share the clipboard with them** and **Copy files both ways**. Both need control and are off until you check them.
4. Leave **Let me connect from my other computers with this account** checked to reach this computer yourself. You need no code and no pairing: sign in to the same workspace on the other computer, open **Teams → Unattended** and choose **Connect**.
5. To be reachable after a restart, set up [access before sign-in](#access-before-sign-in) as well. **Startup and sign-in…** on the same page opens it.

This computer is enrolled once. From then on it has its own key and answers the workspace whenever FluxDesk runs, also when nobody is signed in to the workspace. A visit starts without a prompt. A notice in front of other windows names the person. **End** ends the visit. **Turn off unattended support** on the notice, or clearing **Allow unattended support from my workspace**, ends a visit in progress at once and stops new ones. Your list stays on this computer and decides who may connect, even if the workspace would allow more. A visit shows the displays your team allows, with view or control as you chose, plus chat and the board. Recording, sound and microphones stay off, and team hours, length, idle and watermark rules apply.

If the computer restarts or someone signs in or out during a visit, the visitor's FluxDesk waits and opens the session again by itself, as for a saved computer. That does not work where the workspace asks for an authenticator code each time. After you change the list, access before sign-in keeps out of the workspace until you choose **Update access before sign-in**, because only an administrator can give it a new list. The [Teams guide](teams.md#unattended-support) describes the workspace side.

**Stay signed in on this computer** is checked when you sign in to a workspace. FluxDesk then signs in again by itself, for as long as the workspace allows, and starts where you left it: in Teams or in Personal. **Sign out** ends that. **Use Personal** keeps it for next time.

## Startup and sign-in

FluxDesk opens by itself when you sign in, unless you turn that off. Each start adds its startup entry, or points it at this copy if you moved the app. A start at sign-in stays in the background: with an [allowed device](#connect-again-without-asking), FluxDesk waits in the system tray and accepts that device at once. Otherwise its window opens minimized. After a restart or a power cut, an allowed device can therefore connect again as soon as someone signs in. On a computer that signs in automatically, nobody needs to be there. The device keeps trying for 15 minutes, as described above.

To turn it off, turn off **Settings → General → Open when I sign in**. The window **Startup and sign-in** has the same choice. FluxDesk then removes its entry and doesn’t add it again. If you remove the entry in your system’s settings instead, FluxDesk leaves it removed too. Turning it on again adds it back. Keep the application in its installed location.

- **Windows** adds an entry for your account under `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`, listed in **Task Manager → Startup apps** and **Settings → Apps → Startup**. If you turned it off there, FluxDesk opens that page so you can turn it on again. It replaces the Startup folder shortcut of earlier versions. The MSIX package keeps its registry entries to itself, so it doesn’t add one by itself.
- **macOS** adds a LaunchAgent to `~/Library/LaunchAgents`, which macOS lists in **System Settings → General → Login Items**, where you can also turn it off. If you turned it off there, FluxDesk opens that page. The agent also starts FluxDesk again if it crashes, but not after you quit it. It replaces the login item of earlier versions and takes effect at your next sign-in. Nothing is added while FluxDesk runs from a disk image.
- **Linux** adds an entry to the `autostart` folder in `$XDG_CONFIG_HOME`, usually `~/.config/autostart`. In a Flatpak, use your desktop’s startup settings.

FluxDesk only opens after a restart if the computer turns on and someone signs in. A computer that shuts down stays off until it is switched on, or until power returns if its firmware or **System Settings → Energy → Start up automatically after a power failure** says so. FileVault, BitLocker with a PIN, and a sign-in password all wait for a person, unless the computer signs in automatically. [Access before sign-in](#access-before-sign-in) on Windows and [Linux](#access-before-sign-in-on-linux) and [access at the login window](#access-at-the-login-window-on-a-mac) on a Mac don’t need anyone to sign in.

FluxDesk never replaces a startup entry that it did not create. Turning the option off removes only its own entry.

### After a restart, with the lid closed or the monitor off

Sessions that were open when FluxDesk or the computer went off open again when FluxDesk starts, with their windows, full screen and virtual screens. This works for saved computers. FluxDesk waits quietly until each of them answers, and this computer can be used and reached meanwhile. A computer that keeps turning this one away is asked less and less often, and after a while FluxDesk says so and stops. Choose **Do not open** in the notice to skip it once, or turn off **Settings → Open the last sessions again**. A window whose monitor is missing opens on another one and moves over once the monitor is back.

If FluxDesk itself ever crashes, it starts again within seconds, in the background, answers saved devices and opens its sessions again. It does so only after it ran for a minute, and at most five times in a row. The reason is in the log (**Settings → Show log files**). The Flatpak package cannot restart itself.

A computer with a saved device that may control it can also be reached with the lid closed or its monitor off. The device then sees the displays that are on, or a virtual screen if there are none. A device that may only watch never sees a display you did not allow. The computer itself must stay awake: many laptops sleep when the lid closes, which is a setting of the system (on Windows under **Power Options → Choose what closing the lid does**). A MacBook sleeps with a closed lid unless it has power and an external display.

### Access before sign-in

On Windows, whoever may connect without asking can also connect after a restart, at the sign-in screen and while the computer is locked: your allowed devices, those who know the [permanent password](tailscale.md#the-permanent-password) and the people you chose in [Teams](#unattended-support-in-teams).

1. Allow at least one device, as described [above](#connect-again-without-asking), or set a password or turn on unattended support in Teams.
2. Under **Settings → Access → Startup and sign-in**, choose **Set up…**. In the window that opens, choose **Set up access before sign-in** and approve the Windows prompt as an administrator.
3. Connect from that device as usual. At the sign-in screen, sign in with your Windows password or PIN. **Sessions → Keyboard → Send Ctrl+Alt+Del** opens the Windows security screen.

| What changes | Details |
|---|---|
| What is added | A Windows service named **FluxDesk unattended access**, a copy of FluxDesk in **Program Files\FluxDesk Service** that only administrators can change, and a firewall rule for private and work networks. |
| Who can connect | Only the devices under **Settings → Access → Computers that can connect anytime**, whoever may connect by address, and the people on your list in Teams, each with the permissions you gave them. They see every display. Anyone you add later needs **Update access before sign-in**, which asks for an administrator again. Taking access away works at once. |
| What people there see | While someone is signed in, a small window names the connected device. It can stop the visit, switch it to view only or remove saved access. Files are saved with the rights of the person who is signed in. With nobody signed in, file sharing waits. |
| Elevated programs | These visits can also use programs that run as administrator and answer User Account Control prompts. Ordinary sessions can ask for [administrator access](#administrator-access-on-a-windows-host) instead, which leaves the prompts out of reach. |
| Switching users | When another Windows user signs in or takes over the screen, the service moves to that user, and an allowed device connects again by itself. Only access before sign-in follows such a switch. An ordinary session ends when its user locks the computer, signs out or switches. |
| Turning it off | Choose **Turn off** in the same place. This removes the service, the copy, the keys and the firewall rule. |

The computer has to be on and awake. One account on a computer can use this at a time. After [updating](#updates) FluxDesk, choose **Update access before sign-in**. It doesn’t start on computers whose administrator [requires a team workspace](teams.md#deployment-controls).

### Access at the login window on a Mac

On a Mac, whoever may connect without asking can also connect while the login window shows, for example after you log out, or after a restart when FileVault is off. Signing in ends the visit, and the device connects again to the FluxDesk in your account by itself if it is open there.

1. Allow at least one device, as described [above](#connect-again-without-asking). Use FluxDesk from its app bundle, as made by `packaging/mac.sh`.
2. Under **Settings → Access → Startup and sign-in**, choose **Set up…**. In the window that opens, choose **Set up access before sign-in** and enter an administrator's name and password.
3. Log out. At the login window, connect from that device as usual and sign in with the Mac's password.

| What changes | Details |
|---|---|
| What is added | A copy of FluxDesk in `/Library/Application Support/io.github.fluxdeskk.FluxDesk/LoginWindow` that only administrators can change, a LaunchAgent in `/Library/LaunchAgents` that macOS starts as root only while the login window shows, and a log in `/Library/Logs`. The Lite edition uses names ending in `Lite`. |
| Who can connect | Only allowed devices that are in both lists: the one the administrator approved and the one under **Settings → Access → Computers that can connect anytime**, each with the permissions both give. Removing a device or a permission works at once, also during a visit, without an administrator. Those who know the permanent password and the people on your list in Teams can connect too. Anyone you add later needs **Update access before sign-in**. |
| What a visit can do | See every display and, with control, use the keyboard and mouse, change the display mode and restart or shut down if the device may. Files, clipboard, sound, microphones, gamepads and privacy mode stay off, because nobody is signed in. |
| Permissions | The copy needs the same Screen Recording and Accessibility permissions as FluxDesk. The log says whether Screen Recording is allowed. |
| Turning it off | Choose **Turn off** in the same place. This removes the LaunchAgent, the copy and the keys. |

The FileVault unlock screen after a restart is out of reach: macOS shows it before any program starts. Fast user switching shows a login window while someone stays signed in. Then the login window answers, and their FluxDesk again once they are back. This was tested with generated displays and visits on one Mac. It has not yet run at a real login window. Screen Sharing in System Settings, with **Computers → Open with → VNC** on the other computer over a trusted network or VPN, is another way to a Mac's login window.

### Access before sign-in on Linux

On Linux with systemd, whoever may connect without asking can also connect after a restart and at the sign-in screen. Set it up in the same place as on Windows. It asks for an administrator through polkit.

| What changes | Details |
|---|---|
| What is added | A service of the system named `fluxdesk-login` (Lite: `fluxdesk-lite-login`) and its settings in `/var/lib`, which only root can read. If you use FluxDesk from a folder of your own, a copy in `/opt` that only root can change. |
| How it works | It reads the picture that the graphics card shows and has a keyboard and a mouse of its own, so it needs no desktop. It shows every monitor and takes the keyboard and mouse. There is no clipboard, no files, no sound, no gamepads and no privacy mode. |
| After signing in | With X11, FluxDesk in your account takes over once it is open, and the visitor's session opens again by itself a moment later. With Wayland, the service goes on, because there FluxDesk itself would have to ask someone to pick a screen each time. |
| Other people | Nobody gets in while someone else is signed in at the screen. |
| Turning it off | Choose **Turn off** in the same place. This removes the service, its settings and the copy. |

The AppImage and the Flatpak can't have it, as root can't use them. `journalctl -u fluxdesk-login` shows what it does. This was tested in a virtual machine with Ubuntu 26.04: with GNOME on Wayland and with LightDM and Openbox on X11, including a restart during a visit. It has not run on a computer with a real graphics card and several monitors yet.

### Other ways to sign in

Where your edition of Windows supports it, you can enable [Windows Remote Desktop](https://learn.microsoft.com/en-us/windows-server/remote/remote-desktop-services/remotepc/remote-desktop-allow-access) on a supported PC. From Windows or a Mac with a compatible client, save the PC under **Computers** and choose **Open with → Windows Remote Desktop app** over a trusted network or VPN. Windows handles authentication. Builds with the [built-in RDP client](#built-in-rdp-client) can use **Computers → Open with → Windows Remote Desktop** on any platform. In Windows Remote Desktop, **Ctrl+Alt+End** opens Windows security. If controlling a Windows computer that is itself running Remote Desktop, focus that client before choosing **Sessions → Keyboard → Ctrl+Alt+Del in Remote Desktop**. This command sends Ctrl+Alt+End to the focused client.

Windows installations authorized by [Microsoft’s secure attention requirements](https://learn.microsoft.com/en-us/windows/win32/api/sas/nf-sas-sendsas) can offer **Allow Ctrl+Alt+Del with keyboard control** in the window **Startup and sign-in**. When the owner enables this option, the controlling Personal viewer can choose **Sessions → Keyboard → Send Ctrl+Alt+Del**. The command is unavailable during input mirroring. The Windows security screen can interrupt capture. FluxDesk leaves system policy unchanged. Access before sign-in always offers the command to a device with control. If nobody set the Windows policy for it, the service allows it for that one request and puts the setting back.

## SSH: terminals, files and tunnels

Choose **SSH** in the sidebar to work on any computer with an SSH server. You can also type an address or a command into the field on **SSH** or the one for the code on **Home**, such as `me@server.example.org` or `ssh -p 2222 -L 8080:intranet:80 me@server.example.org`.

The page lists three kinds of computers:

- **Saved here**: connections you added with **New connection**.
- **Through FluxDesk**: saved FluxDesk computers. They need no address, open port or VPN. See [SSH to a saved computer](#ssh-to-a-saved-computer).
- **OpenSSH configuration**: the hosts in `~/.ssh/config`, including `Include`, `ProxyJump`, keys and tunnels. FluxDesk never changes that file and never runs commands from it. It does not connect to a host that needs `ProxyCommand`, because going there directly would be another way than the one you asked for. Other settings it does not use are named when you connect.

**Signing in.** FluxDesk uses your key agent (ssh-agent, 1Password, Pageant and others), your usual keys in `~/.ssh`, the key files you choose, OpenSSH certificates, passwords and codes from an authenticator. It asks for a passphrase only once the server has accepted that key. Tick **Remember it on this computer** to keep a password or passphrase in the system's credential store. To stop typing a password, choose **More → Sign in with a key from now on**. This adds the public half of your key to your account there.

**Which computer answers.** The first time, FluxDesk shows the computer's key. It also reads your `~/.ssh/known_hosts`, so computers you already use with `ssh` need no question. If a key changed, FluxDesk stops before it sends anything and tells you which file has the old one. Keys you trust here go to a file of FluxDesk's own.

**Terminals.** One connection can hold several terminals. They support colors, the mouse, wide letters, links and 10,000 lines of history. Shift keeps the mouse in FluxDesk while a program there uses it. Pasting several lines asks first unless the shell there handles pasted text. **More** has find, saving the output, font and text size. If the connection is lost, FluxDesk connects again by itself, and terminals open as new shells below the old output. A command that was running is not started a second time. Use `tmux` or `screen` there to keep programs running. Ctrl+S goes to the program there and does not stop the output. If the server does not answer, a notice says so and **Connect again** does not wait for it. If a terminal looks stuck or shows odd characters, use **More → Reset terminal**.

| Action | Mac | Windows and Linux |
|---|---|---|
| Copy, paste | Cmd+C, Cmd+V | Ctrl+Shift+C, Ctrl+Shift+V |
| New terminal, close it | Cmd+T, Cmd+W | Ctrl+Shift+T, Ctrl+Shift+W |
| Next, previous terminal | Cmd+Shift+], Cmd+Shift+[ | Ctrl+Shift+], Ctrl+Shift+[ |
| Find | Cmd+F | Ctrl+Shift+F |
| Open a link | Cmd+click | Ctrl+click |

**Files.** Choose **Files** to look through folders there, upload (or drop files on the list), download, rename, delete and change permissions. Copies arrive under a temporary name and take the right one once they are complete. If a file is already there, FluxDesk asks whether to keep both, replace or skip it.

**Tunnels.** Choose **Tunnels → Add** to reach a service on the other network from this computer, to let the server reach a service here, or to open a SOCKS proxy. A tunnel listens only on this computer unless you allow others. Tunnels open again after a lost connection.

**More settings** of a connection cover computers on the way (**Through**), a command instead of a shell, variables, compression, X11 windows and lending your key agent. Lend the agent and show X11 windows only for servers you trust. Their administrators can use your agent, and see and control everything on your X server, while you are connected. `-X` and `-Y` mean the same here.

Not supported: hardware security keys used directly from a file (use them through an agent), Kerberos, and methods that are no longer considered safe, such as 3DES and DSA.

### SSH to a saved computer

A computer you saved with keyboard and mouse access also offers SSH, over the same encrypted connection as its desktop. It works beside a desktop session or without one, while FluxDesk is open there, also in the background.

1. Turn on the SSH server there. On a Mac: **System Settings → General → Sharing → Remote Login**. On Windows: **Optional features → OpenSSH Server**, then start the service. On Linux, install `openssh-server`.
2. Connect to its desktop once with a version of FluxDesk that supports this. That tells this computer the way.
3. Choose **SSH**, select the computer and choose **Open terminal** or **Open files**. **More** on its card on **Home** has both too. You sign in with an account of that computer.

Other SSH programs can use the same way. Select the computer, choose **More → Copy for other SSH programs** and paste the block into `~/.ssh/config`. After that `ssh`, `scp`, `rsync`, `git` and editors reach it by that name.

On the computer that is reached, only devices under **Settings → Access → Computers that can connect anytime** with keyboard and mouse access get this far, and its SSH server still asks for an account. **Change → Remove access** beside a device ends its open SSH connections at once. The SSH server sees these visitors as coming from its own computer (127.0.0.1), so rules in its configuration for that address apply to them. It does not work before someone signs in to that computer, nor in Teams workspaces.

## Built-in VNC viewer

In **Computers**, select an entry under **Computers without FluxDesk** and choose **Open with → VNC** to view and control a computer that offers VNC, such as a Linux desktop or a Mac with Screen Sharing. The default port is 5900, and a saved port below 100 counts as a display number. FluxDesk asks for the VNC password, or for an account name and password where the computer wants one, as a Mac does, and saves neither. It supports the Raw, CopyRect, RRE, Hextile and ZRLE encodings, pointer shapes and size changes, for remote screens up to 8K or four 4K screens side by side. ZRLE needs zlib in the build. FluxDesk ends the session when the server sends an update that draws far more than its screen, or keeps sending while FluxDesk waits for your answer to a question.

FluxDesk encrypts the session when the computer offers VeNCrypt with TLS, as TigerVNC and many Linux servers do, or TigerVNC's RSA-AES. It prefers a certificate (the X509 types), then an RSA-AES key, then anonymous TLS. A certificate counts as verified when your operating system trusts it and it names the address you entered. For any other certificate or key, FluxDesk shows its SHA-256 fingerprint. Compare it with the one on that computer, for example from `openssl x509 -noout -fingerprint -sha256 -in cert.pem`, before you choose **Trust and connect**. FluxDesk then remembers it for that address and port, and it refuses a different one before signing in. If the certificate or key was replaced on purpose, choose **Forget saved identity** in the window and connect again.

Anonymous TLS (the TLSNone, TLSVnc and TLSPlain types) stops eavesdropping but cannot prove which computer answers, and the window says so. FluxDesk accepts it only over TLS 1.2 with forward secrecy and Diffie-Hellman groups of at least 2048 bits, and there it prefers the VNC password to an account password. Account passwords for VeNCrypt Plain are only sent inside TLS. RSA-AES has no forward secrecy: whoever later obtains the server's private key can read a recorded session.

Once a computer used encryption, FluxDesk refuses it without encryption, and once it proved its identity, FluxDesk refuses anonymous TLS from it. Once you trusted a computer's certificate or RSA-AES key, FluxDesk accepts only connections that show it again, even where the key protected only the sign-in, and refuses anonymous TLS and sign-ins without one before it asks for a password. A computer that offers no encryption, such as a Mac with Screen Sharing or an RFB 3.3 server, gets a warning before the sign-in and a **Not encrypted** banner, unless the address is 127.0.0.1, as with an SSH tunnel. Use such connections only inside a VPN or a private network you trust.

**View only**, **Actual size**, **Send Ctrl+Alt+Del** and **Share clipboard** are in the window. New text you copy on one computer is on the other one too. FluxDesk remembers when you turn **Share clipboard** off for a computer. Text in every script works with servers that have the extended clipboard, such as TigerVNC and UltraVNC. Others get plain Latin-1 text. The viewer has been tested against scripted servers and against TigerVNC's own server library on loopback, including its VeNCrypt and RSA-AES types. It has not been tested against other servers, such as macOS Screen Sharing, x11vnc, wayvnc or RealVNC. SASL, Ident and RealVNC's own encryption are not supported.

## Built-in RDP client

Builds configured with `-DFLUX_FREERDP=ON` include a Remote Desktop client based on [FreeRDP](https://www.freerdp.com/) 3. The release packages leave it out, as described in [distribution](distribution.md#optional-built-in-rdp-client). In **Computers**, select an entry under **Computers without FluxDesk** and choose **Open with → Windows Remote Desktop**. The default port is 3389. On Windows and macOS, **Windows Remote Desktop app** still opens the system's Remote Desktop app instead.

The client uses TLS or Network Level Authentication and refuses the older RDP encryption, which cannot tell the real computer from an impostor. On the first connection to a host and port, FluxDesk shows the certificate's SHA-256 fingerprint and the SHA-1 thumbprint that Windows displays. Compare them with the computer before you choose **Trust and connect**. On Windows, `certlm.msc` lists the thumbprint under **Remote Desktop → Certificates**. FluxDesk saves the fingerprint and later refuses a different certificate without asking. The window then shows both fingerprints and **Forget certificate**. Windows can renew its own Remote Desktop certificate. After you confirm the new fingerprint at the computer, choose **Forget certificate** and connect again.

FluxDesk asks for the account, domain and password when the computer requests them, and saves none of them. With Network Level Authentication, Windows checks the account before it shows the desktop. Over plain TLS you can leave the password empty and sign in on the remote screen. **View only**, **Actual size** and **Ctrl+Alt+Del** are in the window. In **Fit to window**, the remote desktop follows the window size when the computer supports display control. Keys travel as physical positions, so the remote keyboard layout decides the characters. Drives, printers, sound, microphones, smart cards and other redirection are off. RD Gateway and RemoteApp are not supported. FluxDesk also ends a session that the computer tries to pass on to another computer, as RD Connection Broker farms do, because it cannot check that computer's certificate against your pin and would send it your password. Connect to the session host directly instead.

Copied text goes both ways by itself, as plain text of up to 4 MiB. Copy on one computer and paste on the other with the shortcuts of the remote computer, so **Ctrl+C** and **Ctrl+V** for Windows, also on a Mac keyboard. What you copy on the remote computer is on your clipboard at once. What you copy here is only announced, and the text follows when the remote computer asks for it. That happens when you paste, or right away if a program there keeps a clipboard history. This also applies to text you copied before you connected. Files and images are not exchanged, and FluxDesk does not send FluxDesk invitations or what a password manager marks as secret. Clear **Share clipboard** in the window to stop. A workspace can turn it off for its computers, and the remote computer can refuse it too.

The client has been tested on macOS against FreeRDP's sample server, which covers TLS, certificate pins, pictures, keys and the mouse, against a FreeRDP server that redirects every session, which covers the refused redirection, and against a scripted FreeRDP server for copied text. Network Level Authentication, display control, the graphics pipeline, pointer shapes and the clipboard of Windows still need a real host. It has not been tested against Windows or other real Remote Desktop hosts, or in Windows or Linux builds.

## Start a session

1. Open FluxDesk on both machines. On Windows, extract the whole ZIP and keep the DLLs and subfolders beside **FluxDesk.exe**. On macOS, open **FluxDesk.app**. On Linux, launch the installed Flatpak or run **./FluxDesk** in the extracted directory.
2. On the computer you want to use, open **Share**. Choose the displays under **Screens**. Under **The other person can**, **Use this computer** turns on **Mouse and keyboard**, **Sound from this computer** and **Copy files both ways**, and **Only watch** turns them off. You can also set each switch yourself. The first time, **Use this computer** is selected, and later your last choice. Microphones and everything under **More** start off for each share. Linux hosts share no sound. Under **How they connect**, leave **Any network (recommended)** selected, or use **Same network only** for a local session. The line at the bottom says what the other person will be able to do.
3. Choose **Show code**. The code is new each time and expires after 1–10 minutes (10 by default). You approve the first person. Up to three more can [join with the same code](#work-with-several-computers) while that visit lasts. **Copy** copies the code. **Copy link** copies an invitation link for someone who is not in the same place. Both lead to this computer, so keep them out of public chats and tickets. The host shows the remaining time and switches to an elapsed timer while sharing.
4. On the other computer, type or paste the code, or paste the link, under **Home → Connect to a computer** and choose **Connect**. **Settings → General → Open windows on** lists your local monitors. Choose a monitor to open this computer’s displays together there. FluxDesk remembers the choice and uses it again when that monitor is connected. **Automatic** opens each new session on the monitors with the fewest FluxDesk windows and spreads several displays over them in that order. Windows that are already open stay where they are. When a monitor is disconnected, its windows move to the monitors with the most room.
5. The host shows **Someone wants to connect**, or the name of the other computer. Compare the six digits on both screens over a trusted channel. If they differ, choose **Decline**. Under **They can**, you can still choose **Only watch** for this visit. **Always let this computer in** lets the device [connect again without asking](#connect-again-without-asking). Then choose **Allow**. If the host selected a specific local adapter, check the viewer’s address instead. Approval expires after one minute.
6. Hover over the FluxDesk button or press **Ctrl+Alt+M** (**Command+Option+M** on Mac) for session controls. **F11** toggles full screen. **Esc** goes to the remote computer and keeps full screen.
7. While someone is connected, the host's window has **Switch to only watching**, **Add virtual screen**, **Send file**, **Chat and tools**, **Viewers** and **Stop sharing**. Which of them appear depends on what you allowed.

**Important**  Keyboard and mouse permission controls the whole desktop, even when sharing only one screen. Do not approve an untrusted viewer. Personal requires approval for a new device. An administrator can allow time-limited, preapproved viewing in Teams, and unattended support for computers whose people turn it on. Shortcuts and characters are matched between the two keyboards, see [keyboard settings](#work-with-several-computers). Without [access before sign-in](#access-before-sign-in), the lock screen and administrator prompts are out of reach, and programs that run as administrator need [administrator access](#administrator-access-on-a-windows-host) for the session. Some OS shortcuts are outside this build. To work with your own files there, [share a folder as a drive](#share-a-folder-as-a-drive). On a Mac, [allow Screen Recording and, for control, Accessibility](#allow-fluxdesk-on-a-mac). Protected content may appear black.

## Session tools

### Send or receive files

1. On the host, turn on **Share → Copy files both ways** before you show the code. **Use this computer** includes it. You can also search for **send files** with **Ctrl+K**.
2. On the viewer, open the small FluxDesk button and choose **Send file** or press **Ctrl+Alt+F** (**Command+Option+F** on Mac). On the host, choose **Send file** in the sharing window. Select a local file. To send a folder, open **Session tools → Files → Folder**.
3. A file sent this way is saved in **Downloads → FluxDesk** on the receiving computer. To choose the place, drag and drop it instead. Nobody needs to accept it there, so this also works with an unattended host. FluxDesk never replaces an existing file. A second copy is named **report (1).txt**. Received files are never opened or run. Use the same shortcut to see progress or pause it.

To choose a location each time, turn on **Session tools → Files → Ask where to save each file** on the receiving computer. A **Save** window then opens for every incoming file. Someone has to answer it within two minutes.

**Drag and drop** saves files where you drop them on the other computer: on its desktop, in an open folder window, or on a folder icon in either. On Windows this works in Explorer, on a Mac in the Finder, and on Linux X11 on the desktop and in Files (Nautilus). FluxDesk looks at the moment you drop, so a large file still arrives in the right folder if the window closes meanwhile. Choosing the place needs keyboard and mouse control. For a view-only session, for places that are not a folder, such as a browser or **This PC**, and for folders you cannot write to, files go to **Downloads → FluxDesk**. The session shows where they went.

**Out of a session.** Drag files or folders in the remote picture out of its window, and drop them on the desktop or in a folder of your own computer, or in the window of another session. A hint beside the pointer names the files and where they go. The originals stay where they are. Windows of the same session, also those of its virtual screens, are one desktop: a drag from one to the other works as on that computer. In full screen on a single monitor, hold the files against its edge for a moment and release them there; they go to your desktop. This needs keyboard and mouse control, **Copy files both ways** and this version on both computers. On a Mac, choosing a Finder window as the place needs **Accessibility** for FluxDesk, and without it files go to the desktop or to **Downloads → FluxDesk**.

Drops work on any display window in a file-enabled session. Drop up to 96 files and folders onto the intended window. With this version on both computers they go in one piece, however many files a folder has, and a single file can have up to 1 TiB. Hidden files, links and what cannot be read stay behind. A drop during a transfer waits its turn. An older version receives the files one at a time, up to 1 GiB each, and folders up to 128 MiB. On the host, drop onto the sharing window for the primary viewer or onto an additional viewer's row in **Viewers**. Files go only to that session. Cancelling one stops the remaining selection.

**Between sessions**, drag files from one session window to the other as described above. Without control there, open **Session tools → Files → Browse**. Have the source computer choose **Share file list**. Drag a row under **Shared by your peer** onto another session window. The sender approves the request, you confirm the destination, and the recipient saves it as above. Leave space for a temporary copy on this computer. FluxDesk verifies it before sending and removes it when the transfer ends. Dropping the row onto its own session requests a local save.

With this version on both computers, files fill a fast or distant connection, and typing and the picture still go first. Blocks are compressed when that saves space. No extra setting is needed. If a brief interruption clears while the session stays connected, the transfer continues. For recovery after a full disconnect, see **Resume after a disconnect** below.

A viewer with keyboard and mouse control can also use the host’s file windows, including **Send file**. Only combine control with file sharing for someone you would let use the computer in person. Remote input still pauses while the **Viewers** panel is open, for a pending viewer invitation and for a virtual screen request from a view-only viewer, because these grant new access. The Viewers panel closes after 30 seconds without activity on the host. Anyone viewing a shared screen can see dialogs on it.

### Share a folder as a drive

On the viewer, open **Session tools → Files → Share a folder as a drive…**, choose a folder and decide whether the other computer may change its files. The host is asked first. Once accepted, the folder opens there as a network drive: in Finder on a Mac, in File Explorer on Windows through the WebClient service, or in the file manager on Linux. Programs on the host open and save files directly in your folder while the session lasts.

The drive is served only on the host's own computer, under a random address. On macOS and Linux every request must also sign in with a user name and password made for that drive. FluxDesk hands them to AppleScript on macOS and to `gio` on Linux through a pipe, never on a command line, and the connection hint shows them for typing by hand. The mount table of a Mac, which every user can read, shows the address but not the password. On Windows the drive asks for no password, because the WebClient service sends passwords only over HTTPS by default. There the address stays the only key, and other people signed in to the host at the same time could find it while the drive is open. It disappears when either side stops it, the session ends or session tools are revoked. Links are not followed and hidden files stay hidden, also under a short Windows name such as `SSH~1`. FIFOs, sockets and devices in the folder are neither listed nor opened, and a host that sends more requests than the viewer can answer ends the drive. Windows copies files of up to 50 MB by default. Transfers run at about 9 MiB/s. Both computers need this version. On macOS 26 the system WebDAV client that Finder uses mounted a shared folder with its sign-in and passed reading, writing, moving and removing files and folders. Opening the drive from FluxDesk with the sign-in, File Explorer and GVfs mounts still need testing.

### Print on the viewer's printers

The host can print on the viewer's printers while a session with file sharing is live. On the viewer, open **Session tools → Files → Offer my printers…** and confirm. The person at the host is asked to add a printer called **FluxDesk – <viewer>**. It then appears in the print dialogs there. Each document printed to it reaches the viewer as a PDF and opens in a print preview, where the viewer chooses a local printer. One preview opens at a time and the next follows when it is closed. Up to two documents wait their turn, and further ones are skipped with a notice. The viewer takes at most 10 documents a minute and turns down the rest, and the host is told. Turn on **Print without asking on my default printer** to skip the preview. Only do this for people you trust. Even then a document that needs more than 12 sheets, copies included, opens in the preview.

If the person at the host says no, or the viewer withdraws the offer while they are asked, further offers in that session are turned down without asking for 20 seconds. The pause doubles with each further refusal up to 5 minutes, and a yes or a new session ends it.

Either side can stop at any time with **Stop sharing printers** or **Remove the printer**. The printer also goes away when the session ends or session tools are revoked, together with documents that were not sent. FluxDesk records every printer it adds, so the next start removes one that a crash left behind.

- **macOS and Linux:** FluxDesk serves a small IPP printer on the host's own computer, under a random address that acts as its key, and adds a CUPS queue for it with `lpadmin`. This needs the CUPS command-line tools and an account that may add printers: an administrator on macOS, or a member of the `lpadmin` group on most Linux systems. Only the account that agreed may print to the queue, and it is never shared on the network. Other accounts on the host can see the printer's address, for example with `lpstat -v`, but every request must also carry a random user name and password that only the print service keeps. Without them the printer only describes itself, as `lpadmin -m everywhere` asks it to. The password is in the command line of `lpadmin` for the moment it runs, so another account watching the process list then could still learn it. A real queue on macOS 26 delivered a printed PDF with the password, refused a job without it, and `lpstat -v` did not show it. Linux has not been tested yet.
- **Windows:** FluxDesk adds a printer with the built-in **Microsoft Print To PDF** driver. It writes each document to a file in the FluxDesk folder of the account, and FluxDesk sends and deletes that file. Adding a printer needs administrator rights. FluxDesk finds printers and ports by their exact name, and only deletes its own files in that folder, also when it cleans up after a crash. Documents printed within moments of each other may replace one another. This part has not been tested on real hardware yet.

The limits of the preview apply: unencrypted PDFs of up to 12 pages and 20 MiB. Copies, two-sided printing and black and white carry over as settings in the print dialog. Earlier versions of FluxDesk never see a printer offer, and the offer stays hidden with them.

### USB devices

The viewer can lend a USB device to the host, such as a security key, a smart card reader, a scanner or a license dongle. Programs on the host then use it as if it were plugged in there, and the viewer cannot use it meanwhile.

1. On the host, turn on **Share → More → USB devices** before you show the code. It is off by default and only available in Personal sessions.
2. On the viewer, open **Session tools → USB devices** and choose **Share** next to a device.
3. The person at the host chooses **Use it** or **Decline**. FluxDesk then shows an attach command. Run it on the host, or choose **Attach now** where FluxDesk finds the tool.

Either side takes a device back with **Stop sharing** or **Remove**. Devices also go back when the session ends, the connection is lost or session tools are revoked. Programs on the host get an error for every request that is still open, then see the device unplugged.

FluxDesk installs no drivers. It carries the standard USB/IP protocol through the session and uses the USB/IP software of each system:

- **Host on Linux:** `usbip` from the linux-tools packages and the `vhci-hcd` kernel module. Attaching needs root, so **Attach now** asks with `pkexec`.
- **Host on Windows:** the usbip-win2 client, on Windows 10 version 1903 or later.
- **Host on macOS:** not possible. macOS has no USB/IP client.
- **Viewer on Linux:** devices that usbipd exports after `sudo usbip bind -b <bus ID>`. They stay bound to usbip-host afterwards. `sudo usbip unbind -b <bus ID>` gives them back to Linux. A build with libusb also lends devices FluxDesk may open, usually through a udev rule, and gives them back to their Linux driver afterwards.
- **Viewer on Windows:** devices that usbipd-win shares after `usbipd bind --busid <bus ID>`. A build with libusb also lends devices that use the WinUSB driver.
- **Viewer on macOS:** only with a build that has libusb, and only devices without a macOS driver, such as many vendor dongles. Keyboards, mice, drives, security keys and smart card readers stay with macOS.

Keyboards, mice, other input devices and Bluetooth radios are blocked, because they could type or click on the host. Administrators can allow them by setting `FLUXDESK_USB_INPUT=1` on both computers. Hubs are never lent. A security key that also types, such as a YubiKey with OTP turned on, counts as a keyboard. Turn OTP off with the vendor's tool to lend it. Drives and network adapters need an extra confirmation on both sides. While the host's system sets a device up, FluxDesk reads the descriptors the device returns and removes it if it turns out to be something other than what was offered. Failed replies count too, and their data never reaches the host's system. A HID report descriptor is passed on only when it fills the whole request, because Linux also parses what an earlier attempt left in its buffer.

The attach port listens on the host's own computer only. Other programs there could reach it while a device waits, but only the random bus ID in the command lets one in. Other users of a Linux host can read that ID in the process list, for example while `pkexec` asks for the password, so FluxDesk also checks who connects there: only root and the user running FluxDesk get the device. In the Flatpak the sandbox hides who connects, and on Windows FluxDesk does not check it, so there the bus ID is the only key. **Attach now** runs `usbip` and `pkexec` only from system folders such as `/usr/sbin` and `/usr/bin`, never from a folder in `PATH`.

Data waits for acknowledgements, about 256 KiB at a time, so a drive copies slowly over the internet. The viewer keeps at most 32 MiB of answers for each device and takes the device back from a host that does not acknowledge them. Both computers need this version. This was tested on a Mac with simulated devices, a simulated usbipd and a simulated USB/IP client, over TLS and QUIC. Attaching on real Linux and Windows hosts, usbip-win2, usbipd-win and real devices have not been tested yet.

### Other tools and limits

Install 1.0.1 at both ends. Before inviting a viewer, open **Share → Session options**. The host can allow tools individually, add a visible watermark and set duration and inactivity limits. Viewing and listening alone count as idle. Activity includes remote input and tool messages. The watermark is applied before encoding and can increase CPU and network use. Options reset after a share.

The host opens **Session tools** with **Chat and tools** in the sharing window. The viewer opens **Sessions → Session tools** on the remote window. Each connection has separate tools. Use **Revoke session tools** on the host to disable them for the remaining session. This cannot erase anything already saved or prevent a viewer from using other capture software.

| Tool | How it works |
|---|---|
| Chat and clipboard | The clipboard is shared by itself, as described under **Clipboard sync** below. To send something by hand, use the buttons here, with text up to 16 KiB. **Keep formatting** can preserve bold, italic, underline and strikethrough on clipboard text. Links, embedded objects and other markup are omitted. Choose **Copy latest text** to place received text on your clipboard. **Send image** shares a copy scaled to fit 1920 × 1080 in RGB. Choose **Receive** to preview it, then **Copy image** to update the clipboard. |
| Files | Drop files or choose **Send file**. The receiver can cancel, pause for up to 10 minutes and resume during the same session. Limit of 1 GiB per file. SHA-256 verification precedes atomic save. |
| Browse | On 0.7 and newer peers choose **Files → Browse → Share file list** to share the names and sizes of up to 96 selected files. The peer can request one file at a time. Choose **Offer requested file** to approve it. **Withdraw list** removes the listing and leaves existing transfers running. Closing the browser window keeps the list available for the session. |
| Folders | Choose **Folder** or drop a directory. The snapshot stays in memory while sending, with up to 128 MiB and 2,048 visible entries. Hidden entries are skipped. Links, nonportable names and some nested paths are refused. |
| Remote printing | To let the host print on the viewer's printers, see [Print on the viewer's printers](#print-on-the-viewers-printers). To print a single PDF instead, the sender exports it and sends it through Files. The recipient turns on **Ask where to save each file**, chooses **More options → Print preview** in the Save window, reviews the pages and chooses a printer. Only accept trusted PDFs. Encrypted files, over 12 pages or over 20 MiB are unsupported. Rendering uses the local OS, up to 1,800 pixels per page edge. FluxDesk keeps the preview in memory. Printer queues and any saved output are under local control. |
| Whiteboard | Draw on the shared board, or open **Sessions → Mark this display** for live marks. Choose laser or pen and drag on the shared screen. Marks are visible on the host and may be seen by other viewers. The laser fades after 0.7 seconds and the pen after 4 seconds. Escape leaves marking mode. |
| Camera | Enable **Camera assistance** in Session options. In the Camera tab each person can start their own camera. Click the other camera view to point. Leaving the tab stops local video. Camera video uses up to 480 × 270 at 8 fps. Microphone access is separate. Between two computers with this version, [marks stay on the object](#camera-marks). |
| Video with sound | With capture and system audio allowed, select **Record video with sound**. AVI records one display at up to 1280 × 720, 10 fps, with 48 kHz stereo. Missing and muted intervals use silence. Recording ends at 10 minutes or roughly 512 MiB. The viewer clock sets timing, so network jitter can affect synchronization. |
| Capture | The viewer selects a display and saves a PNG snapshot or a silent animated PNG clip. Keep that display visible. Clips sample the latest frame at 5 fps up to 1280 × 720, 10 minutes or approximately 512 MiB. Slow encoding can affect timing. With shared system sound and capture permission, the viewer can also record up to 10 minutes of stereo WAV independently. Muted intervals, lost audio packets and microphone channels are omitted. The WAV and APNG options produce separate files. |

**Resume after a disconnect** is optional. In the Save dialog, choose **More options**, check **Keep a .fluxpart file on disconnect** and save to a new destination. If the connection ends or times out, the receiver keeps completed 32 KiB chunks beside that destination. A cancelled transfer discards its current staging file. Treat partials as private, unverified data.

In a newly approved session, have the sender offer the same file again. Choose **More options → Resume from partial…**, select the saved partial and pick a new destination. The sender proves the prefix matches using SHA-256 before sending the remaining bytes. Both ends still verify the completed file. A mismatch stops the transfer. The original partial stays intact, so delete it yourself when you no longer need it. Allow space for both the partial and the finished copy.

**Clipboard sync** is on in every session, with nothing to set up. Copy text or an image on one computer and paste it on the other, also when another program is in front or the host's window is hidden. Text can have up to 4 MiB and images up to 40 megapixels. On a Mac, paste with **Command+V**.

- **Paste always gets the newest copy.** A paste shortcut in a remote window waits until the text or image has arrived, at most 1.5 seconds. What you copied before the session began goes along with your first paste, and not earlier.
- **Several sessions.** With one session, a copy goes there at once. With several, the computer in use gets it, and each other one when you switch to its window. So you can copy on one remote computer and paste on another, and what you copy for one does not reach all of them.
- **Files.** Copy files on your computer and press the paste shortcut over a remote window that allows files. They arrive as if you had dropped them there. Files copied on the host stay there. Use **Browse shared files** or its **Send file**.
- **Passwords.** What a password manager marks as private is not sent when you copy it, only when you paste it in the remote window, and it keeps its mark there. FluxDesk invitation links and keys are never sent. The filter cannot identify every secret, so turn sync off before you copy other sensitive information.

Invitations, saved devices and access before sign-in share the clipboard unless you clear **Clipboard text and images** under **Session options** for a share, or a settings profile turns it off. Extra viewers share it when they have control, except in team sessions. Either person can clear **Sync new text both ways** in session tools at any time. Clearing it, revoking tools or ending the link stops sharing. A peer may retain earlier copies. With an older version on the other computer, only new text up to 16 KiB is shared, and it may have to be turned on there. If macOS asks whether FluxDesk may read what other apps copied, allow it.

Open **Recordings** in the sidebar in Personal or Teams. Enable indexing to track the last 500 new completed AVI, APNG and WAV recordings. The local index includes full paths, times and sizes. Search, open the containing folder, protect an entry or forget it. Forgetting an entry leaves the file intact. Set an age in days and select **Review cleanup** to inspect eligible files before confirming a move to the system trash. Zero keeps everything. Protected, missing or changed files are skipped. Cleanup never runs in the background.

Select an indexed recording and **Archive copy…** to save a verified copy in a chosen local or mounted directory. Review the destination first. The app copies in the background, verifies the SHA-256 digest and refuses to overwrite an existing archive. The recording and index stay in place. Archive permissions, encryption and retention are managed separately by the storage owner.

Signed in to a workspace with a [recording archive](teams.md#recording-archive), **Archive to workspace** uploads a copy of the selected recording after you confirm. When the workspace collects your group's recordings, **Recordings** also offers **Upload each new recording to the … archive**. With it on, or set by your workspace's settings profile, each AVI, APNG and WAV recording saved while you are signed in is uploaded. The **Capture** tab of the session tools and the message when a recording starts say so. Uploads wait in a list that survives a restart, continue where they stopped and try again after a failure, at most 12 times within a week. The line below the option shows what waits. Turning it off stops the current upload and keeps the files on this computer only. Uploads skip a file that changed or moved.

Check both app versions, the host’s permissions and team policy when a tool is unavailable. Confirm consent before recording. A recording notice cannot prevent other capture software.

### Camera marks

When both computers have this version, the Camera tab offers **Point**, **Arrow**, **Circle** and **Draw**. Choose one and click or drag on the other person's camera video. Drag an arrow from its tail to its tip, and a circle from its middle outward. The mark stays on the object under it while the camera or the object moves. The computer with the camera follows the details around the mark in its own uncompressed video and sends where the mark is with each frame. A mark lands where you placed it on the frame you saw, even with network delay. The person with the camera sees the marks on their preview.

A mark that loses its object, for example under a hand or outside the picture, is hidden and shows **Lost**. If the object comes back near where it was within 10 seconds, the mark returns by itself. Otherwise place it again. A new mark replaces lost ones. A plain surface has too little detail to follow, so place marks on an edge or a corner. On repeated patterns such as keys, a lost mark does not return by itself, because it could land on the wrong key.

Right-click a mark to remove it, or choose **Clear marks**. There can be 8 marks at a time, each up to 240 pixels of the video across. After 6 quick marks, you can place 3 a second. Marks need the camera tool and a running camera. Stopping the camera, leaving the tab or revoking session tools removes every mark on both sides. With an earlier version on the other side, a click shows a pointer for about 2 seconds, as before.

Following 8 marks takes about 2 ms of processor time per frame on an Apple silicon Mac, and frames come every 125 ms. Marks follow moves, turns and zoom of rigid objects. There is no depth sensing and no AR headset support, so marks drift on an object that turns away from the camera. Fast moves and motion blur at 8 fps can lose a mark. This has been tested with generated video, not yet with real cameras.

## Work with several computers

Use **Sessions → New connection** and type the code of each additional computer, or choose its card on **Home**. The other computers stay connected meanwhile. Use **Sessions** to switch computers, tile all sessions on one monitor or spread them across monitors. Use **Displays → Move this window to** to place one window independently. **Displays → Show or hide displays** lets you work with any subset of one computer’s screens.

By default, click in a remote window to type there. For simultaneous control, enable **Sessions → Mirror keyboard and mouse**. This sends input once per computer with control permission. Pointer coordinates scale to the corresponding numbered display on each computer, falling back to the active display or the first display. Check the window layouts before typing or clicking. Minimized computers still receive mirrored input. Use the red **Input** button to stop. Connecting, disconnecting or revoking control also turns mirroring off and releases held inputs.

Closing one display hides it when another display of the same session remains open. Close the last window, select **Disconnect** or use **Stop sharing** on that host to end just that session. You cannot share this computer while you use another one.

**Viewers** lets the host invite up to two more people during an attended share. Each gets a separate invitation, approval and encoder capped at 30 fps. Chat and drawing can be enabled, and a viewer with control shares the clipboard. Keyboard and mouse access starts off for each extra viewer and requires **Allow control**. The host can use **Revoke control** or **Remove** for an individual viewer. Opening the panel or leaving an invitation pending pauses remote input for everyone. Close the panel after settling pending invitations to resume. Everyone sees the shared displays, including any approval dialogs on them.

**One code or link for several people.** A code or link made with **Any network (recommended)**, **Only over the internet** or **Same network only** admits up to three more people after the first viewer, so four in all, while the first viewer's session lasts. Only the first viewer is approved with the six digits. The others join without a prompt, with the same keyboard and mouse permission as the first viewer and the limits of other extra viewers: no sound, microphones or file sharing, at most 30 fps. Anyone who uses the code or link before you approve the first viewer waits and joins right after. You see a notice for each person who joins, and they appear under **Viewers**, where **Remove** and **Revoke control** work as for anyone else. Revoking control from the first viewer also revokes it from everyone who joined this way, and later arrivals join view only. Anyone who has the code or link can join while sharing is on, so give it only to people you trust. A fifth person is told that the session is full, and someone who arrives at the very moment the first viewer connects is asked to try again. People who joined this way connect through the first viewer's session: they cannot receive **Hand off**, and they are disconnected when the first viewer leaves. Codes and links made with **Only through** one adapter, and team invitations, still admit one viewer.

**Who uses a display.** Each display is used by one person at a time: whoever last moved, clicked, scrolled or typed there. Using it takes it over at once, and whatever the person before was holding, such as a drag, is let go. Different people can use different displays at the same time. The computer still has one pointer and one keyboard focus, so typing goes to the window of the last click; if someone else clicked last on another display, your keys wait until you click your own display. While someone holds a mouse button or a modifier key such as Shift, input on the other displays waits until they let go. Current viewers show a badge such as "Viewer 2 is using this display" while someone else uses it.

**Hand off** transfers the lead once to an active additional viewer and disconnects the original viewer. The new lead keeps existing permissions and time limits. Remaining viewers stay connected. When the lead leaves or the host stops sharing, the group session ends.

**The keyboard sets itself up.** FluxDesk knows which kind of keyboard and computer is on each side, and the host does what you mean:

| You press | It does |
|---|---|
| Ctrl+C, Ctrl+V and other Ctrl shortcuts on a PC, with a Mac | Command+C, Command+V and so on |
| Ctrl+Left, Ctrl+Backspace, Ctrl+Tab, Ctrl+Y, Alt+Tab, Alt+F4 on a PC, with a Mac | The same action there, such as Option+Left. Alt+F4 closes one window or tab, not the whole app |
| Home and End on a PC, with a Mac | The start and end of the line while you edit text |
| Ctrl+letter on a PC, in a terminal on a Mac | Control+letter. Ctrl+C copies when text is selected and stops the program when not. Ctrl+Shift+C and Ctrl+V copy and paste |
| Command, Option and Control on a Mac, with Windows or Linux | The same action there, such as Command+Left for Home, Option+Left for Ctrl+Left and Command+Tab for Alt+Tab. Control+letter stays Ctrl+letter |
| A letter or sign that the host's layout has elsewhere or not at all | That character, also with AltGr, with accents and in other scripts |

Caps Lock and Num Lock follow your keyboard when you click into a remote window. The wheel and touchpads scroll sideways too. All of this needs this version on both computers. With an older one, Ctrl and Command shortcuts are still matched.

**Alt+Tab, the Windows key and Command+Tab** go to the remote computer in full screen and stay on yours in a window. **Sessions → Keyboard → Alt+Tab, Windows key and Command+Tab** changes that. F11 leaves full screen, and the session menu stays at the top edge. Ctrl+Alt+Del and Windows+L always act on your own PC. On a Mac this needs Accessibility access for FluxDesk, and without it only Command+Tab and the like stay local. Wayland desktops keep their own shortcuts.

**Sessions → Keyboard** also has **PC keyboard** and **Apple keyboard**, for an external keyboard with different modifier keys. FluxDesk remembers the choice for all sessions on this computer. Reset defaults restores Automatic. Mirrored input uses the same logical shortcuts across computers. Hardware-specific Fn keys may stay local.

**Sessions → Use local keyboard layout for text** sends everything you type as text, to a Windows, macOS or Linux X11 host that granted control. Characters that the host's layout lacks go as text anyway, so you need this only for an input method editor on your computer, such as for Japanese or Chinese. Enable it per display. Shortcuts still use key events. Turn it off in applications that need physical key codes. Control revocation also stops text entry.

On X11, FluxDesk types each character on a spare key code that it maps to that character for a moment, as xdotool does. Every new character changes the keyboard layout for all programs there, so typing is limited to 40 characters at once and 30 a second after that. Spare key codes get their empty mapping back after a second without typing. Wayland sharing stays view only, so it has no text entry. Linux text entry has not been tested on a real X11 desktop yet.

**Sessions → Keyboard → Swap keys on this display** exchanges two modifiers, navigation or editing keys for that viewer window. Use **Reset all mappings** to clear the swaps. Local menu shortcuts still take precedence.

## Play games, draw and use HDR

Use this build on both computers.

**The pointer of a Mac**  With keyboard and mouse control, the viewer draws the pointer of a Mac itself, so it moves with your mouse at once. Both computers need this version. Otherwise, and in view-only sessions, the pointer is part of the picture and follows a moment later. Recordings and snapshots show it either way.

**Games that hold the mouse**  When a program hides its pointer to turn the view, the mouse stays in the viewer’s window and sends how far it moves. **Ctrl+Alt+G** holds or releases it by hand, and so does **Sessions → Hold the mouse now**. Turn off **Hold the mouse in games** to stop this from happening by itself. The back and forward buttons of a mouse work too. Choose **Settings → Picture → Smooth** on the host for games.

**Gamepads**  On the host, choose **Share → More → Gamepads** before you show the code. Up to four gamepads of the viewing computer appear there as Xbox 360 gamepads, including vibration, while a viewer window is in front. Xbox and compatible gamepads, DualShock 4 and DualSense work on a Windows viewer, gamepads that your account can open in `/dev/input` on a Linux viewer, and the gamepads macOS knows on a Mac viewer. This permission works without keyboard and mouse control.

- A Windows host uses the signed ViGEmBus driver, which comes with FluxDesk. Windows asks for an administrator the first time. The driver runs only while a session can use gamepads. Its project has ended, so it gets no further updates.
- A Linux host needs access to `/dev/uinput` for your account.
- A Mac viewer reads its gamepads with Apple's Game Controller framework and passes on vibration where macOS can play it. The Home button stays with macOS. This has not yet been tested with a physical gamepad.
- A Mac cannot receive gamepads. macOS lets only apps with a special permission from Apple add game controllers, and FluxDesk does not have it. **Share → More** says so.

**Pens**  Pressure, tilt, rotation, the barrel button and the eraser of a pen on the viewing computer reach drawing programs on a Windows host with Windows Ink. A Mac gets them as tablet events, and a touch with the barrel button held is a right click there. An X11 host with access to `/dev/uinput` gets a virtual tablet named **FluxDesk pen** with pressure, tilt, the barrel button and the eraser, but not rotation. X takes a moment to add it, so the first movement of the pen can be lost. It leaves the list of devices after a minute without use. Other hosts get an ordinary mouse. Keyboard and mouse permission is enough. The Mac and Linux pens have been checked with generated events only, not yet with drawing programs.

**HDR and 10-bit color**  If a Windows host or a Mac host shows HDR, the **Smooth** mode sends 10-bit video with H.265. The viewer shows it as HDR on a Windows display in HDR mode and as matching ordinary color everywhere else. Programs keep their usual brightness on both sides. Turn off **Sessions → HDR color** on the viewer to save processing power. This needs the full edition and a graphics card that encodes 10-bit H.265, as most recent ones do. It was tested with an NVIDIA RTX 4050 and an AMD Radeon 740M, but not yet with Intel graphics. All other modes, and viewers without H.265, get the same picture in ordinary color.

Windows can turn HDR off on battery power. Linux hosts send ordinary color.

A Mac sends HDR with Apple silicon and macOS 15 or newer, when its display can show more than ordinary white, such as the built-in display of a MacBook Pro or an external display with **High Dynamic Range** turned on in **System Settings → Displays**. The Mac captures in HDR only while a viewer wants it, and goes back to ordinary color when the viewer turns it off or the display stops showing HDR. It sends the picture as it would look on a typical HDR display, not on its own. Converting the picture takes about 0.7 ms at 1080p and 2.5 ms at 4K on an Apple M4, and encoding with it takes about as long as ordinary **Smooth** video. This was tested with synthetic HDR pictures and with ScreenCaptureKit on an ordinary display, but not yet with a display that shows HDR. Intel Macs send ordinary color.

**Calibrated and wide-gamut displays**  Turn on **Sessions → Match host colors** on the viewer to see the colors of the other computer the way its displays show them, for example photos on a wide-gamut or calibrated display. The host then sends the color profile of each shared display: the ColorSync profile on a Mac, the default color profile of the display on Windows, sRGB for a Windows display in HDR mode, and the `_ICC_PROFILE` of an X11 desktop. The viewer converts each picture to the profile of the display its window is on and follows the window to another display. Where the system has no profile, as on Wayland, it assumes sRGB. A display without a usable profile on the host keeps its colors, and the viewer says so. Only RGB display profiles of up to 1 MB are accepted.

Matching is off by default because every picture costs processor time. On an Apple M4 with 10 cores, a full 1080p picture takes 2 to 4 ms and 13 to 19 ms of processor time, a full 4K picture 7 to 12 ms and 50 to 60 ms of processor time. Small changes, such as typing, cost much less. With the full edition, **Smooth** video then goes through the processor instead of the graphics card. HDR pictures keep their own conversion. Profiles are read when matching starts. Turn it off and on to read changed ones. Both computers need this version. This was tested on a Mac with Apple's profiles and generated calibration profiles, but not yet with a hardware-calibrated display, and not with Windows or Linux on either side.

## Privacy mode

The viewer can darken the displays of a Windows host or a Mac and block its keyboard, mouse, touch screen and pen while working there.

1. On the host, turn on **Share → Mouse and keyboard**, then **More → Privacy mode**. On Windows, the first time, FluxDesk adds the same Windows service as [access before sign-in](#access-before-sign-in) and Windows asks for an administrator. Without allowed devices it only covers the displays. A Mac needs nothing more than the Screen Recording and Accessibility permissions that sharing with control already asks for. Without them privacy mode does not start, and the viewer is told.
2. On the viewer, choose **Sessions → Privacy mode**. Choose it again to end it.

The dark screen names the connected device. Anyone there can hold **Esc** for three seconds to end the session and lock the computer. **If a session ends or the connection is lost while the displays are dark, the computer locks before they come back.** Turning privacy mode off from the viewer does not lock.

Privacy mode needs Windows 10 version 2004 or newer. Ctrl+Alt+Del still works at the host. With access before sign-in, the screen it opens is covered as well. Otherwise that screen ends the session and locks Windows. The power button, other ports and games in exclusive full screen are not covered.

On a Mac, each display gets a black window above everything else, the menu bar and the Dock included. FluxDesk's own capture leaves these windows out, so the viewer still sees the desktop. If a display is added, its window goes dark once the capture leaves it out too. macOS has no public way to lock the screen. FluxDesk uses the function behind **Lock Screen** in the Apple menu and presses Control-Command-Q if that is missing. If the Mac still is not locked after three seconds, the displays come back anyway. While a password field has focus, macOS hands keystrokes straight to it, so the cover cannot hold them back and **Esc** does not end the session. Moving the mouse there can move the pointer for a moment. The power button is not covered. If Accessibility permission is taken away during the session, privacy mode ends. The Mac cover is part of FluxDesk itself, so if FluxDesk stops unexpectedly, the displays come back without locking. The Mac cover has been checked with simulated windows and input only, not yet on real displays.

Linux hosts do not offer privacy mode. X11 capture reads the screen itself, so the viewer would see the dark cover too, and Wayland sharing is view only.

## Administrator access on a Windows host

Windows keeps the keyboard and mouse that FluxDesk passes on away from programs that run as administrator, such as installers, Device Manager or an administrator command prompt. [Access before sign-in](#access-before-sign-in) reaches them. Without it, the viewer can ask for administrator access for one session.

1. On the host, share **Mouse and keyboard**. Keep **FluxScreen.exe** beside FluxDesk.
2. On the viewer, choose **Sessions → Request administrator access…**.
3. The host shows a question that names the viewer. **Don’t allow** is the default, and no answer within 30 seconds means no. Remote input waits while the question is open.
4. After **Allow**, Windows asks for an administrator itself. Once someone there approves that prompt, **FluxScreen.exe** runs as administrator for this session and passes on the viewer’s keyboard, mouse, text and pen. Approve a Windows prompt for **FluxScreen.exe** only right after you chose **Allow** in FluxDesk.

A notice in front of other windows on the host says that administrator access is on. **End administrator access**, or closing the notice, ends it. The viewer ends it with **Sessions → End administrator access**. It also ends when the host switches the viewer to view only, when another viewer joins, when you give a [browser guest](teams.md#external-browser-viewing) control, when the session ends or FluxDesk quits, and when the helper stops. The helper would pass on a browser guest's input too, so FluxDesk refuses the request while a browser guest may control this computer. Input then goes the ordinary way again, and the helper lets go of any key or button it still held. Every request asks again. The approval that FluxDesk remembers for virtual screens never starts it.

The helper only injects input. It takes it through a channel that only your Windows account can open, only from the FluxDesk process that started it, and only in the forms FluxDesk itself sends. The Windows administrator prompt, the lock screen and the sign-in screen stay out of reach, because Windows shows them on a separate secure desktop. Use access before sign-in for those. A FluxDesk that already runs as administrator reaches these programs anyway, so it does not offer the request. Visits through access before sign-in don't need it either. Both computers need this version. This has not been tested on real Windows computers yet.

## Add a virtual screen

During a Personal session, open **Displays → Add virtual screen** on the viewing computer or choose **Add virtual screen** in the host sharing window. If the viewer has keyboard and mouse control, the screen opens without a question on the host, so this also works with an unattended computer. For a view-only session the host confirms with **Add screen**. FluxDesk opens a second window and keeps the original display connected. With several monitors on the viewing computer, **Add virtual screen** asks where the window opens: **A monitor with room**, which picks the one with the fewest FluxDesk windows, or a monitor you choose. On a monitor of its own it opens in full screen if the window you asked from is in full screen. Open windows keep their place and full screen when a screen is added or removed. The new screen is 1920 × 1080 on Windows, macOS and X11. On Wayland, the compositor decides. On Windows, if the driver refuses that size, FluxDesk tries 1280 × 720 and then keeps the size Windows chose. You can drag windows between the two displays on the remote desktop if you have control. View-only sessions stay view only.

Both computers need this build. The host and primary viewer can request a screen. A session can have up to four. Each one opens to the right of the others in its own window. Either side can remove any of them under **Displays**, or with **Virtual screens** in the host’s sharing window, and the rest move up to close the gap. Disconnecting removes them all. Closing a viewer window only hides it while another window is open. A computer with an earlier version can have one at a time.

A new screen has as many pixels as the monitor that shows it, so the picture is sharp and neither computer has to scale it. On a monitor at 200 % it has half as many in each direction. More than 2560 × 1600 would only slow both computers down, so larger monitors get a smaller screen of the same shape. Turn off **Displays → New virtual screens fit your monitor** to always get 1920 × 1080, which is less work for a slow computer. The other computer has to offer the size. If it does not, or has an earlier version, the screen is 1920 × 1080.

- Windows includes the signed Virtual Display Driver. Keep **FluxScreen.exe** with the app. Windows asks for an administrator on the host the first time. FluxDesk remembers that approval for your account, so later screens open without a prompt. To prepare a computer before leaving it, open **Settings → Access → Startup and sign-in → Set up…** there and choose **Set up virtual screens**. The same button withdraws the approval. It adds the scheduled task **FluxDesk virtual screen** and a protected copy of the helper in Program Files. Windows retains the driver package for future sessions. FluxDesk leaves separately configured installations alone.
- macOS requires Screen Recording permission and a system version that offers the virtual display interface. A Mac without a monitor has only a placeholder display, which macOS removes as soon as any other display arrives. FluxDesk first puts a display of the same size in its place, so the shared display pauses for under a second and goes on. That display stays until a few seconds after the session ends. These displays run at 120 Hz.
- X11 needs RandR 1.5 and space for an extended desktop. On Wayland, the screen picker must support virtual monitors. Choose a virtual monitor when prompted. Wayland sharing stays view only.

**When a virtual screen goes away**, because you remove it, the session ends or the connection is lost, the windows on it move to the main display of that computer at once, also those in full screen. If the screen comes back, they return to it, unless someone has moved them meanwhile. A Mac may show a window there in its normal size that was in full screen before. Windows of programs that run as administrator are moved by Windows itself. On a Mac this needs the **Accessibility** permission, which a Mac you control has anyway.

## Arrange the host's displays

With keyboard and mouse control and at least two displays on the host, open **Displays → Arrange displays…** in the viewer. Drag the displays to where you want them. They snap to each other when you let go. **Use as main display** picks the one with the menu bar or the taskbar. **Apply** moves them on the host. With the keyboard, Tab goes from one display to the next, and an arrow key moves the selected one to that side of the others. A display that is not shared appears as **Not shared**, because it takes up room too. Both computers need this build, and the host must run Windows or macOS.

You can also arrange the displays in the settings of the host, during a session too. FluxDesk follows either way, so clicks keep landing where you see them. It remembers an arrangement with a virtual screen and puts the displays back when the same virtual screen returns.

To move a window to another display, drag it there:

- Displays in two viewer windows: drag from one window into the other.
- The other display is hidden, or behind this window: drag past the side where it is.
- In full screen: hold the drag against that edge of the monitor for half a second.

## Arrange the screens of all computers

With several screens open here, whether of one computer or of several, open **Sessions → Arrange all screens…** in a viewer, or the list of open windows in the main window. It shows the screens of every computer on one board, with Windows, macOS and Linux side by side. Drag a screen to where you want it, or a whole computer by its name. With the keyboard, an arrow key moves the selected screen, and Shift with an arrow key moves its computer. **Like my monitors** puts the screens where their windows are on your monitors, and **Side by side** puts them in a row.

In full screen, the pointer then goes from one screen to the next at the edge where they meet, also from one computer to another, and the keyboard goes along. Move over the edge at normal speed, or rest there for a moment. If the next screen is not in view, it takes the place of the one you leave. Screens that are completely behind another one pause and take neither processor time nor bandwidth. The switch for this is on the board.

**Apply** also moves the displays of Windows and macOS hosts, as far as you control them, so that windows there move the same way. A Linux host keeps its own arrangement, and the pointer follows the board all the same. FluxDesk remembers the board for saved computers.

## Change the host's resolution

During a Personal session, open **Displays → Resolution** in the window of a display. It lists the modes the host offers for that display, with the refresh rate and the HiDPI variants of a Mac. **Match this window** picks the mode that fills the window without scaling. The person at the host sees which device asks and for which mode, and chooses **Change resolution** or **Don’t allow**. Without an answer within 30 seconds, the change is not allowed. Remote input waits while the question is open, so the viewer cannot answer it.

The window follows the new size. The original mode comes back when the session ends, when the viewer chooses **Restore original**, or when the host chooses **Restore display** or **Switch to only watching**. FluxDesk writes the original mode down before it changes anything, so the next start puts it back if the app ended first. macOS keeps a change for the current sign-in only. Windows does not save it in its settings, so a restart forgets it.

A saved device can change modes without a question only if you turn on **Settings → Access → Change → Allow display changes** beside it. It is off by default. While other viewers are connected, the host refuses changes. Both computers need this build. Teams sessions, Wayland, the Wayland screen picker and virtual screens have no modes to offer. Windows scaling settings stay as they are. The macOS part was tested with made-up displays only. The Windows and Linux X11 parts compile in a cross-check but have not run yet.

## Restart or shut down the host

During a Personal session, open **Sessions → Power** on the viewer and choose **Restart**, **Shut down**, or on a Windows host **Restart in Safe Mode with Networking**. The viewer confirms, then the person at the host has to allow it. Without an answer within 30 seconds, nothing happens. Programs at the host may ask to save their work.

The viewer shows **The host is restarting**. A saved computer opens the session again by itself when it is back, for up to 15 minutes. A visit by code or link needs a new code after a restart. A saved device can do this without a question only if you turn on **Settings → Access → Change → Allow power controls** beside it. It is off by default. Access before sign-in uses it after **Update access before sign-in**.

**Restart in safe mode** is not part of the packages from this project, because it changes the boot entries of Windows, and security software stops programs that do. A build of your own has it with `-DFLUX_SAFE_MODE=ON`. There, safe mode is offered only when FluxDesk runs as an administrator or as the [access before sign-in](#access-before-sign-in) service, because only that service starts in safe mode. It is not offered while Windows already runs in safe mode. FluxDesk copies the current Windows boot entry as **FluxDesk safe mode**, turns on safe mode with networking for the copy only and tells Windows to use the copy for the next start only. The entry that Windows normally starts never changes, so the start after safe mode is normal even if the service does not run in safe mode. The service may start in safe mode only while the copy exists. Its next normal start deletes the copy. FluxDesk also deletes it when Windows does not begin the restart, when FluxDesk still runs five minutes after the restart began because someone cancelled it, and when access before sign-in is turned off. A restart that is cancelled after FluxDesk has closed still starts in safe mode once. The safe mode steps were tested against a made-up boot store only and have not run on a real Windows computer yet. On macOS the restart goes through the system’s login window, which may ask to allow FluxDesk under **Privacy & Security → Automation**. On Linux it uses systemd-logind, which may ask the person there to confirm. Builds without D-Bus cannot do it. These parts were tested with a made-up power switch only. They have not restarted real computers yet.

## Continue after a lost connection

If a visit by code or link loses its connection, for example during sleep or a network change, the viewer tries to come back for a short while. The host shows **Waiting for the viewer to come back** with the time left and **Stop waiting**. If the same device returns in time, the visit continues as approved without a new question, and the host shows a notice. Choose how long under **Settings → Connection → After a lost connection**: **Off**, **Within 1 minute**, **Within 2 minutes** or **Within 5 minutes**. The default is 2 minutes.

At approval, the host gives the viewer a random secret for this one device. The secret works once, and a new one follows after each return. There is no way back after either side ends the session, after a restart or shutdown, or after the host takes a permission back, such as with **Switch to only watching**, or session tools or microphones. A new viewer still needs a new code. Both computers need this build and a code or link made with **Any network (recommended)**, **Same network only** or **Only over the internet**. Codes and links made with **Only through** one adapter, Teams sessions and saved computers work as before. It was tested with both ends on one Mac only.

## Use your camera and microphone on the other computer

Programs on the other computer, such as video calls or a browser, can use the camera and microphone of the computer or phone in front of you. Use this version on both.

1. Connect to a computer that lets you use its mouse and keyboard.
2. Open **Camera** in the session's menu and choose **Use my camera there**. To speak there, choose **Microphone → Send my microphone to the host**.
3. In the program there, choose **FluxDesk Camera** as the camera.

FluxDesk remembers both choices for each saved computer. Your camera is only on while a program there takes pictures from it. A **Camera on · Stop** badge shows it, and a click turns it off. The picture is 1280 × 720 at up to 30 pictures a second, and gets smaller on a slow connection. If you have several cameras, choose one in the same menu.

The other computer needs a setup once. It starts by itself the first time you share your camera, or in advance under **Settings → Camera** there:

| Other computer | Camera | Microphone |
| --- | --- | --- |
| Windows 11 and 10 | An administrator approves it once. | Needs a virtual audio cable, such as VB-CABLE. FluxDesk finds it by itself. |
| Linux | An administrator approves it once, and FluxDesk loads the `v4l2loopback` module. Without that, programs that ask PipeWire for cameras see it at once. | Nothing to do with PulseAudio or PipeWire. |
| Mac | Allow the camera extension in System Settings. This needs a FluxDesk that is signed for camera extensions and is in Applications. The project's own packages are not signed for it yet. | Click **Set up** once. |

On Windows 10, 32-bit programs don't see the camera. The Flatpak offers the camera through PipeWire only.

Whoever sits at the other computer sees **A program here uses their camera** in FluxDesk and can stop it. To leave this off for everyone, turn off **Let them use their camera and microphone here** under **Settings → Camera**. For one share, turn off **More → Camera and microphone** before you show the code. Computers of a workspace don't have it.

## Share a microphone

Use this build on both computers. Microphones start off and use the default recording input. Open **Share → Microphones off** before you show the code to choose which directions to permit.

- To send your voice from the viewing computer, the host selects an output under **Receive viewer microphone on**. Once connected, choose **Microphone → Send my microphone to the host** on the viewer. Repeat for each computer that needs your microphone.
- To hear the sharing computer, the host enables **Offer my microphone to the viewer**. The viewer selects an output under **Microphone → Receive host microphone on**.
- The receiving side can choose speakers or headphones. Avoid routing microphone playback into a shared system-audio loop.
- To let other apps on the receiving computer use the stream as a microphone:
  - On Linux with PulseAudio or PipeWire, choose **FluxDesk microphone for other apps**. While the other side's microphone plays, FluxDesk adds an input called **FluxDesk microphone** with `pactl` and removes it when the microphone stops. An input that a crash left behind is removed at the next start. Without `pactl`, the menu says what to install. This was tested with a simulated `pactl` only.
  - On a Mac, an administrator can install the **FluxDesk Microphone** driver that comes inside the app. The menu then offers **For other apps, as “FluxDesk Microphone”**. Choose **FluxDesk Microphone** as the input in the other app. The driver adds that input and a **FluxDesk Microphone Feed** output that FluxDesk plays into. The feed never becomes your speakers and the Sound settings don't list it. Both run at 48 kHz in mono, record silence while nothing plays, and keep nothing. If **FluxDesk Microphone** is the default input, FluxDesk refuses to send it back to the other side. To install it, choose **Set up** beside **Microphone for programs here** under **Settings → Camera**. The [distribution guide](distribution.md) has the commands for it. The driver was tested in this process, not yet inside Core Audio.
  - Windows needs a virtual audio cable, such as VB-CABLE, and so does a Mac without the driver, for example with BlackHole. Once a cable is installed, the menu offers **For other apps, as “CABLE Output …”**. Choose that name as the input in the other app. Without a cable, the menu says one is needed.
- **Cancel echo** is on by default. When the other side's voice plays on your speakers, it removes that voice from your microphone, so the other side does not hear itself. It starts when the other side's microphone plays here and adds about 21 ms of delay. It finds delays of up to half a second and follows sound cards whose clocks drift apart. In the first seconds the other side talks, while it learns the room, it also lowers your voice if you talk at the same time. With headphones there is no echo, and you can turn it off in the same menu. It does not remove the echo of shared system audio. It has been measured in simulated rooms, not yet with real speakers and microphones.
- On Mac, allow the microphone permission when prompted. Click **Mic on** to stop sending from a viewer, or choose **Off** to stop receiving. The sharing computer can revoke both directions for the rest of the session. Minimizing video and muting system audio leave microphone sharing active.

## Controls during a session

Use 0.3 or later on both computers for live frame limits, automatic suspension, audio bandwidth savings and LAN frame timing. A 0.2 peer can still stream using the earlier controls.

| Goal | Action |
| --- | --- |
| Work on one display | Open **Displays** and choose a display, or use **Ctrl+Alt+1** through **9**. The other windows in that session hide. |
| Bring every display back | Choose **Tile on this screen** or press **Ctrl+Alt+0**. Choose **Spread across monitors** to distribute the windows again. |
| Save bandwidth and CPU | Minimize a display or switch to another one. Its video stops after pending frames drain. Restoring the window resumes updates. Audio continues until you select **Mute**. |
| Change one frame limit | Select **Frame rate**. The host sets the maximum. Limits stay with each display for the session. |
| Fit the viewer | Open **Video settings**. Choose **Fit entire display**, **Fill window** or **Actual pixels**. For cropped images enable **Drag to pan**, then drag locally. Turn it off to send input again. |
| Check latency | Select **Performance** or press **Ctrl+Alt+S**. The graph shows recent frame acknowledgment p95 with a dashed 20 ms target. Gaps indicate no submitted updates or no timing sample. |
| Stop remote input | For the first viewer, select **Switch to only watching** on the host. Manage other viewers individually under **Viewers**. This releases held inputs and blocks further control until a new connection is approved. A 0.2 viewer may still show the previous permission. |

On macOS use Command+Option for the shortcuts above. Hiding a window controls resource use. The host still authorizes all displays selected at connection time. To remove one of the original displays from the share, stop sharing and show a new code.

## Touch screens

On a touch screen the viewer turns touches into a mouse for the other computer. A touch pad stays an ordinary mouse.

| Gesture | Result |
| --- | --- |
| Tap | Left click. Two quick taps a few points apart are a double click in one place. |
| Tap with two fingers | Right click. |
| Hold one finger still | A ring appears. Lift the finger for a right click, or move it to drag with the left button. |
| Drag one finger | **Direct touch** drags with the left button where you touch. **Trackpad** moves the pointer, and a tap clicks where the pointer is. |
| Drag two fingers up or down | Scroll. |
| Pinch | Zoom and move the picture in this window only. The other computer sees no change. **Video settings → Fit entire display** undoes it. |

Switch between the two modes with **Sessions → Touch moves the pointer** (**Options** on a phone) or with the mode key of the touch keys. Desktops start with direct touch and phones with the trackpad. A zoomed picture follows the trackpad pointer. In view only, one finger moves a zoomed picture. While marking a display, touches draw where they land.

**Sessions → Touch keys** shows Ctrl, Alt, Win (Cmd on a Mac host, Super on Linux), Shift, Esc, Tab and the arrows at the bottom of the window, with a button for the on-screen keyboard. A modifier stays down until the next key or until you tap it again, so Ctrl and then C sends Ctrl+C. **Fn** shows F1 to F12, Delete, Home, End, Page Up, Page Down and Insert instead of the arrows. A Windows host that offers it also gets a Ctrl+Alt+Del key, which asks first. Phones show the keys by default and desktops hide them. Text from the on-screen keyboard goes to the other computer as you type, without suggestions. A host that cannot take text, such as an earlier version, gets keys instead, and symbols then assume a US keyboard layout.

The phone app opens on the saved computers. The one you used last comes first, with its screen as you last saw it, and one tap connects. That picture is at most 640 pixels wide, too small for ordinary text, and stays in the app's private storage on the phone. It goes when you forget the computer. The app keeps none of team computers or while privacy mode is on, and **Settings → Show screens** turns the pictures off and deletes them. **+** opens **New connection**, where you type the 12 digits from the other computer or paste an invitation link, and the dots beside a computer, or holding it, show what else you can do.

In a session the app icon opens a menu with **Copy**, **Paste**, **Cut**, **Undo**, **Select all**, Esc, Enter, Delete and the usual keys of the other computer's system, such as **Start** or **Spotlight**. **Write text** opens a field for longer text with suggestions and dictation, and types it there in one go. **Paste** sends what was copied on the phone. If the host shares no clipboard, it types the text instead. A submenu, such as **Displays**, opens in the same panel. The Back key of Android goes back from there, opens and closes the menu, and never ends a session. Drag the icon to either side of the screen to move it out of the way.

Limits: scrolling is vertical only and stops with the fingers. Touch was tested with simulated touch events, not on a real touch screen, phone or tablet.

## Internet performance

Use the new build on both computers. The session menu shows the route at the top, and the host shows it beside **Connected**. **Direct** means the selected route is peer to peer. **Via server** means encrypted traffic is passing through a relay and may be slower. You can keep using the app as it switches routes. For moving content, try **Settings → Picture → Smooth** in the full edition on both PCs. Select one display first and use a wired connection where possible.

A relay is the last choice. FluxDesk connects over it only until there is a direct route, and keeps looking for one. If two attempts fail, it asks the router of each network to open one port for this session, by UPnP, PCP or NAT-PMP. The port closes again when the session ends. If your router does not allow that, or you turned it off there, the session stays on the relay, still end-to-end encrypted.

**20 ms is a target.** The timer starts once the host has acquired a frame. It stops when the host receives confirmation of viewer submission. This includes encoding, both network directions, decoding and queueing. It excludes capture wait, final painting, display refresh and physical input latency. **Performance** shows the median and p95 for up to 64 recent acknowledgments, with one graph point per active second. Orange means p95 is over budget. A network round trip of 20 ms or more already consumes this entire budget.

Internet sessions use independently encrypted QUIC connections between peers via iroh. Behind a code or link is an invitation. With a code, the host sends it over an encrypted connection of its own, only to a computer that proves it knows the code. The invitation carries an ephemeral host public key, a random 128-bit secret and an index into a local relay allowlist. Invitations for any network may also disclose up to four private IPv4 addresses and UDP ports to the recipient. The viewer only tries candidates within active local subnets. **Only over the internet** omits these extra addresses from the invitation. A direct connection can still reveal peer addresses. The viewer checks the host key during the handshake. Both ends derive the six digits from the TLS session. A new code or link requires approval. Saved access uses a separate authenticated connection. No public DNS discovery record is published by the app. The relay operator can observe connection metadata such as addresses, timing and traffic volume. Peers can learn each other's IP addresses during connection setup.

Desktop builds use the [n0 public test service](https://docs.iroh.computer/add-a-relay) unless the distributor supplies a service. Public test relays are rate-limited. For a production distribution, supply an ordered list of compatible HTTPS relay origins in `FLUXDESK_BUNDLED_RELAYS` when compiling the Rust adapter. `FLUXDESK_RELAY_URL` replaces this list at launch. Private lists stay exclusive, even on failure. Saved connections use the first origin as their meeting point. `FLUXDESK_PUBLIC_RELAYS=0` or `1` locks the user preference when no runtime private list is set. An explicit local choice overrides all services. For a custom list, use up to eight origins in the same order on both PCs.

```powershell
$env:FLUXDESK_RELAY_URL = 'https://relay1.example.org,https://relay2.example.org'
./FluxDesk.exe
```

The setting applies to applications launched from that shell. A Teams workspace URL is separate from a relay URL. For diagnostics only, `FLUXDESK_RELAY_ONLY=1` disables direct UDP. Leave it unset in normal use. Restrictive firewalls may block a relay or UDP.

## Choose a mode on the host

**Settings → Picture → What matters most?** offers four modes. The names in brackets are the technical ones. The tips of these choices, the [log](#log-files) and diagnostics use them.

| Mode | Best use | Color and processing |
| --- | --- | --- |
| **Balanced** (Weave, the default) | Sharp text and everyday work on any connection | Original CPU codec. Text and interface elements arrive exact. On a slow connection, photographs and video, with anything drawn over them, appear coarser first and become exact once they stop changing. |
| **Smooth** (Motion) | Video, fast motion, games, HDR | Low-delay H.264 4:2:0, or 10-bit H.265 for [HDR displays](#play-games-draw-and-use-hdr). Tries NVENC, AMD AMF, Quick Sync or macOS VideoToolbox. Falls back to Balanced. |
| **Fine detail** (Studio) | Design work and fine text with movement | Full color for every pixel (4:4:4). H.264 on compatible NVIDIA hardware, otherwise H.265 with Intel Quick Sync (Ice Lake and newer) or NVIDIA for current Full viewers, which decode it on the processor. Earlier viewers get what they got before. AMD and Mac hosts, and hosts without such an encoder, switch to Balanced. H.265 4:4:4 is untested on Intel and NVIDIA hardware. Video compression is lossy. |
| **Exact colors** (Lossless) | Exact pixels at every moment, on fast networks | Like Balanced, but photographs and video are exact as soon as they appear, however long that takes. Viewers with an earlier version get changed 64-pixel tiles with LZ4. |

**On a slow connection** Balanced sends text first, exactly as it is. Photographs and film start rough, follow motion and sharpen when there is room. They wait while you type. This needs version 1.0.0 or later on both computers, because development versions get pictures and text in an older, larger form. It was tested with two copies on one Mac over an emulated connection. At 1 Mbit/s with 2% packet loss a web page scrolled within about 0.1 seconds, and at 256 kbit/s within about half a second.

**Lite** removes FFmpeg and the OpenGL viewer. It keeps Balanced, Exact colors, input, multi-display, encryption and optional stereo audio. A Full host switches to Balanced when a viewer lacks an H.264 decoder, including Lite viewers. Start with Lite on modest machines. For full-screen motion on capable computers, use the full build on both ends and select Smooth.

**Settings → Picture** also sets the next share’s **Picture size**, **Pictures per second** (30, 60, 90 or 120) and **Speed limit for each screen** in Mbps. Balanced uses the limit to pace large updates. Exact colors has no limit. Static images may produce no new frames. The **Performance** panel reports submitted updates, compressed video payload rate, recent encode and decode times and application round-trip time. It excludes protocol and audio bandwidth.

**Native** preserves the source resolution and allows direct GPU texture input on compatible Windows systems. Other choices are 540p, 720p, 1080p, 1440p and 2160p. For a constrained connection try **720p** or **1080p** at **30 fps** first. Resolution limits fit the image inside a 16:9 box, rotated for portrait screens, with even output dimensions. They never enlarge the source or change the host's desktop settings. Extremely narrow images that would fall below 64 pixels on one side stay native. Scaling discards source detail. Balanced and Exact colors preserve RGB at the resulting stream resolution. On Windows, Balanced and Exact colors can update just the affected samples when the capture adapter reports changed areas. Scaling hardware video on Windows may require GPU readback and extra CPU work.

## Let AI agents operate FluxDesk

AI agents such as Claude Code, Codex, Cursor, VS Code, Gemini CLI or Claude Desktop can operate FluxDesk through the Model Context Protocol (MCP). They connect to computers, see and control their screens, share this computer, answer viewers and change settings, as you can. It is off until you turn it on.

1. Under **Settings → Access → AI agents**, choose **Set up…**, or press **Ctrl+K** (**Command+K** on Mac) and type *AI agents*. Turn on **Allow AI agents**.
2. Choose your agent under **Connect an agent** and click **Copy**. Run the command once in a terminal. VS Code and Cursor also have a button, **Install in VS Code** or **Install in Cursor**. Claude Desktop, Windsurf, Zed and GitHub Copilot CLI get a snippet for their configuration file, and the window says where it goes.
3. Ask the agent, for example: *Connect to Office PC in FluxDesk and open the Downloads folder there.*

**How it works**

- FluxDesk serves MCP's Streamable HTTP transport at `http://127.0.0.1:23589/mcp`. Port 23589 is outside every system's range of automatically assigned ports and is not registered to other software. FluxDesk listens only on this computer's loopback address. Every request needs the key from the setup command (`Authorization: Bearer fdk_…`), and requests whose `Host` or `Origin` names another site are refused, so web pages cannot reach it. It speaks MCP 2026-07-28 and the earlier revisions back to 2024-11-05.
- `FluxDesk --mcp` is the same server over stdin and stdout, for agents that start a command. Codex and opencode use it. It reads the key from your settings, so its setup holds no key and survives **New key**. It answers the agent at once and starts FluxDesk when a tool is first used. It never turns AI agents on.
- While AI agents are on, the toolbar shows **AI agents on**, and the agent's name while it works. Agents act through FluxDesk's own windows, so you see each step. Turn the switch off to stop every agent at once. **New key** shuts out agents that were set up before. If another program uses the port, choose another under **Port** and click **Use this port**. That also makes a new key.
- The tools are `get_status`, `list_computers`, `connect`, `share_screen`, `approve_connection`, `stop_sharing`, `disconnect`, `screenshot`, `mouse`, `type_text`, `press_keys`, `send_files`, `clipboard`, `session_control`, `settings`, `allowed_devices`, `wait_for`, `search_help` and `read_log`. `ui_snapshot`, `ui_act` and `ui_screenshot` reach every other window, button, menu and dialog, such as Teams, history, recordings and chat. Mouse coordinates are pixels of the latest screenshot of that display. In key names, `ctrl` is the Control key, and `cmd` is Command on a Mac and the Windows key elsewhere.
- An agent can do what you can, including approving a viewer and sending files. It should approve a viewer only after the person you expect confirms the six digits. The log notes which agent connected and which actions that change something it used, never what it typed or saw.

The `ai-agents` test runs the server's checks, both kinds of protocol revision, the tools and a whole session with a synthetic host on one Mac. The setup commands follow each agent's documentation of December 2026. Not every agent has been tried.

## Limits and troubleshooting

- When Windows takes a display away for a moment, for example because a game turns HDR on, FluxDesk waits up to eight seconds for the same monitor, position and resolution. The first recovered image refreshes all pixels. Without access before sign-in, a locked desktop or a changed display ends the session. Show a new code after unlocking or reconfiguring the display.

- Use this build at both ends for 5K and the new session tools. Each share supports up to 31 physical or OS-provided virtual displays with a combined limit of 75,497,472 source pixels. Each screen must be within 14,745,600 pixels and 8,192 pixels per axis, including 5120 × 2880 and portrait 5K. High-detail synthetic 5K frames have been tested with both lossless codecs. Physical 5K hardware and sustained frame rates are unverified. HDR was measured on a virtual HDR monitor. Physical HDR displays still need testing.
- There is no fixed limit on outgoing sessions. Each has its own transport thread. Active windows share the viewer’s CPU, GPU, memory and network bandwidth. If frame timing rises, hide unused displays or lower individual frame limits. Each active microphone direction adds about 0.77 Mbps of 48 kHz mono PCM.
- A specific local adapter uses TCP 43132 or an OS-selected fallback port on the selected adapter. Both ends check the local subnet. Use **Any network (recommended)** across networks. While a code is on the screen, UDP port 43134 answers computers on the same network that know it. These clients check an ephemeral TLS 1.3 certificate pin before sending the invitation secret. Clipboard managers may retain copied codes and links. Closing the app stops listening.
- A specific local adapter allows two outstanding frames per display. Every other choice under **How they connect** adapts the window between one and ten and applies a byte budget. Each display, system sound and microphones have independent streams. With 0.7 or newer at both ends, camera video and file or clipboard image traffic use separate streams as well. Input, revocation and feedback receive higher priority. Updated file transfers adapt between 64 and 768 KiB of unacknowledged file data. Older windowed transfers use up to 512 KiB. A pause allows outstanding packets to drain. System sound uses 48 kHz stereo PCM, about 1.54 Mbps. Between two Full versions on a connection below 15 Mbps it uses Opus instead, about 0.1 Mbps. Silence is not sent. Audio and real input injection need separate-device verification.
- Display changes, locking the desktop or GPU resets can end a share. Show a new code after the desktop stabilizes. Hardware session capacity depends on drivers. Neither 120 fps at 4K nor sub-3 ms end-to-end latency is guaranteed.

### If a code does not work

| FluxDesk says | What to do |
| --- | --- |
| **This code has a typo.** | Compare it with the other screen. |
| **No computer shows that code right now.** | Check that the code is still on the screen of the other computer, or choose **Show code** there again. A code ends when its time is over or someone chooses **Cancel**. |
| **Nothing on this network shows that code.** | Both computers must be on the same network, because **Connect over the internet** is off or not allowed here. |
| **This computer has no internet connection** | Connect to a network, then choose **Try again**. |

If the code is right, [check the connection](#check-your-connection) on both computers.

### Log files

FluxDesk keeps a diagnostic log, so that a failure can be explained after the fact. **Help → Show log files** opens its folder.

| Where | File |
| --- | --- |
| macOS | `~/Library/Logs/FluxDesk/FluxDesk.log` |
| Windows | `%LOCALAPPDATA%\FluxDesk\FluxDesk\logs\FluxDesk.log`, and `FluxDesk-companion.log` for the window shown during a visit before sign-in |
| Linux | `~/.local/state/FluxDesk/FluxDesk/logs/FluxDesk.log`, or under `$XDG_STATE_HOME` when it is set |
| Access before sign-in on Windows | `C:\Windows\System32\config\systemprofile\AppData\Local\FluxDesk\FluxDesk\logs\FluxDesk-agent.log`, readable by administrators only |
| Access at the login window on a Mac | `/Library/Logs/io.github.fluxdeskk.FluxDesk.loginwindow.log` |

The Lite edition and renamed clients use their own names, such as `FluxDesk Lite`. A file grows to 4 MiB, and the four before it stay as `FluxDesk.1.log` to `FluxDesk.4.log`. Each line has the local time with its offset from UTC, the level, the part of FluxDesk, the thread and the message. Each start notes the version, the system, the displays and the network. Each session has its own number, as in `Host session 3f9a2c1b`, from its first step to its end and the reason for it. Failures carry what the system said, such as a Windows error code. A message that repeats is counted instead of written again. A crash leaves a last line, and the next start notes a run that did not exit normally.

The log never holds invitations, keys, passwords, tokens or verification codes, nor what people type, copy, say, show or send. It does hold the names of computers, displays, devices and files, and IP addresses. Look through it before you share it. For more detail, start FluxDesk with `QT_LOGGING_RULES="flux.*.debug=true"` set, or with one part only, such as `flux.net.debug=true`. The parts are `flux.app`, `session`, `net`, `capture`, `video`, `audio`, `input`, `files`, `print`, `usb`, `recording`, `team`, `access` and `remote`.

## Updates

FluxDesk looks for a new version on its GitHub releases page a few times a day. When there is one, **Update available** appears at the top of the window, and in the tray menu.

1. Click **Update available**, or **Settings → Updates** at any time. The window shows what is new.
2. Choose **Update now**. FluxDesk downloads the new version, compares it with the checksum of the release, unpacks it and tries whether it starts on this computer. You can keep working, stay connected and close the window. The badge shows the progress and opens the window again.
3. FluxDesk restarts once at the end, as soon as no session, invitation or question is open. **Restart now** doesn’t wait. Computers with saved access connect again by themselves after a few seconds. Someone who came with a code or link needs a new one.

**What stays**  Your settings, saved devices, keys, startup entry and recordings are not in the program’s folder, so an update doesn’t touch them. Other files you keep beside the program stay too.

**If something goes wrong**  A download that stops continues where it was. A file that doesn’t match its checksum, or a version that can’t run on this computer, is never installed. If the new version doesn’t start after the change, the earlier one comes back by itself and tells you. In a folder that only an administrator can change, the earlier version keeps running from a folder beside it until an administrator chooses **Restore version**.

| Your copy | What happens |
|---|---|
| Windows installer or ZIP, Linux tarball | The files change in the same folder. If only an administrator can change that folder, your system asks for one once. During a session FluxDesk waits with that question until you choose **Restart now**. |
| Mac app | The app changes in place. A copy in Downloads, on the Desktop, in Documents or on a disk image moves to **Applications** with its first update, because macOS protects those folders. Open it from there afterwards. |
| Flatpak | FluxDesk downloads and checks the bundle and opens it in your software center, which installs it. |
| MSIX, system packages, builds from source | FluxDesk tells you about the new version and opens its page. Update it the way you installed it. |

[Access before sign-in](#access-before-sign-in) and [at the login window](#access-at-the-login-window-on-a-mac) use a copy that only administrators can change. It keeps working with the earlier version. **Finish update** then opens **Startup and sign-in**, where an administrator updates it.

To stop looking, clear **Check automatically** in the updates window. FluxDesk also doesn’t look by itself while **Connect over the internet** is off. GitHub sees your IP address and the version you have, as with any download. If **Settings** has no **Updates**, you have one of the first packages, which can’t update themselves. Download FluxDesk once more from the website.

## Anonymous usage statistics

The first time you open its window, a FluxDesk release asks whether it may share anonymous usage statistics. They show the developers how many people use FluxDesk and on which systems. Nothing is sent unless you choose **Share statistics**. Change your answer at any time with **Settings → General → Share anonymous usage statistics**. Turning it off stops reports immediately, including one on its way.

| Report | When |
| --- | --- |
| `first_run` | Once, after you agree |
| `active_month` | Once in each month in which FluxDesk runs |
| `active_day` | Once on each day you use one of its windows. A computer that only waits in the background sends none. |

Each report contains the FluxDesk version and edition, the name and version of the operating system and the processor type. FluxDesk remembers on your computer what it already reported, so it needs no device ID, and nothing in reports from different days links them.

It never sends names, email addresses, device or computer IDs, invitations, saved computers, files, or whether, when or with whom you had a session.

Reports go over HTTPS to a small relay of the project on Cloudflare. It sees your IP address like any website, uses it to limit how many reports come from one address, and adds your country. It keeps and logs nothing, and passes the report without the address to [Aptabase](https://aptabase.com/legal/privacy), an open-source analytics service that counts them on servers in the United States. The relay's code is in `packaging/stats-relay`.

**On Android**  The app asks the same question on its first page and sends the same reports, only after you choose **Share statistics**. A tap beside the question or the Back key counts as no. The switch **Share anonymous usage statistics** is in the app under **Settings → Privacy**. These reports name the system as Android and the edition as Lite.

On a computer, FluxDesk doesn't ask or report when **Connect over the internet** is off, when a Windows administrator allows only local connections, or when a workspace manages it. Builds from source and renamed clients have no statistics at all. The [log](#log-files) notes each report.

## Build from source

Clone the repository and run the platform-specific commands below from its root.

```sh
git clone --branch main --single-branch https://github.com/Fluxdeskk/FluxDesk.git
cd FluxDesk
```

Use CMake 3.24+, C++20, stable Rust 1.91+ with Cargo, Qt 6.6+ including Multimedia and the OpenSSL backend, and OpenSSL 3. Rust dependencies are pinned in `net/Cargo.lock`. See the [platform guide](distribution.md) for specific packages and native architectures.

**Windows x64 and ARM64**  In the matching Visual Studio developer PowerShell, set `QT_DIR` to the Qt kit. Set `-OpenSslRoot` if OpenSSL is outside the default vcpkg installation. Run each build in a separate process.

```powershell
powershell.exe -NoProfile -File packaging/windows.ps1 -VersionedArchive -Lite
powershell.exe -NoProfile -File packaging/windows.ps1 -VersionedArchive
```

The scripts put versioned folders and ZIPs in `dist/1.0.1` for x64 or `dist/1.0.1/arm64` for ARM64. Omitting `-VersionedArchive` writes the ZIP to `dist`.

For the installer, run `powershell.exe -NoProfile -File packaging/setup.ps1` after packaging, with `-Lite` for Lite. It needs [Inno Setup](https://jrsoftware.org/isinfo.php). For an optional MSIX package, run `powershell.exe -NoProfile -File packaging/msix.ps1` in the same developer shell. Use `-Lite` for Lite. Set `-DisplayName`, `-PublisherName` and `-Publisher` to match your deployment and certificate. Microsoft documents [MSIX packaging](https://learn.microsoft.com/en-us/windows/msix/package/create-app-package-with-makeappx-tool) and [package signing](https://learn.microsoft.com/en-us/windows/msix/package/sign-app-package-using-signtool). By default, the script produces unsigned MSIX files. Use the ZIPs for local testing.

Python 3.11+, the OpenSSL command line and Node.js enable the additional CTest fixtures. The Teams tests use generated displays, a temporary server and local certificates. The console tests use in-memory fixtures. Client machines need none of these development tools.

Run `python -B packaging/source-archives.py` to create the source and server ZIPs. After building both versioned portable archives and MSIX packages, run `python -B packaging/verify-release.py` from the developer shell. This verifies the files against the workspace and writes `build-info.json`, `SHA256SUMS.txt` and an unsigned `release.json` under `dist/1.0.1`.

For a rebuild comparison use the same x64 developer environment, SDKs, Qt kit, OpenSSL, FFmpeg, Rust dependencies and MSVC 19.44 or later. Run `python -B packaging/rebuild-windows.py --work build-compare` with a new directory. It extracts the source archive twice, builds both editions and compares the unsigned project binaries of each edition against each other and the workspace. See `comparison.json` in that directory. To verify the comparison against the exact source ZIP and staged binaries and include its checksum, run `python -B packaging/verify-release.py --comparison build-compare/comparison.json`. This check covers unsigned project binaries only. Third-party builds and MSIX container bytes need separate verification.

**Signing and update checks** are manual. For a signed MSIX, pass `-CertificateThumbprint` and an HTTPS `-TimestampUrl` to the MSIX script with a matching publisher and an authorized signing certificate. Verify the resulting file with `signtool.exe verify /pa package.msix` before distribution. To issue an update manifest, verify the final packages, then use `openssl dgst -sha256 -sign private.pem -out release.json.sig release.json` in a controlled signing environment. Keep the private key outside the release. Distribute the trusted public key independently.

`python -B packaging/check-update.py --manifest release.json --public-key trusted-public.pem --current 1.0.1 --package FluxDesk-win64.zip` verifies a detached signature and the selected package. Use the installed version for `--current`. The manifest can also be a direct HTTPS URL with its `.sig` alongside it. The script never installs anything. The app itself uses the checksums of the GitHub release, see [updates](#updates). Local builds have no trusted publisher signature by default.

The launcher, viewer and tests share the native Qt interface. Its theme and artwork are built from `src/design.qrc`. Run `cmake --build build --target FluxIcons` and then `build/FluxIcons.exe` from the project root to rebuild the platform icon files after changing `src/brand.h`. The launcher test uses temporary settings and never connects to another device. `build/FluxLauncherCheck.exe --preview` saves local screenshots with a sample device name.

Windows Full verifies the pinned shared LGPL FFmpeg 8.1 archive before extraction. If the upstream file is unavailable, supply the matching shared 8.1 SDK via `-FFmpegRoot`. Lite does not link to FFmpeg directly.

**Checks on real hardware**  These are never part of CTest. `FluxServiceCheck --real` needs an administrator. Run it from a complete folder, such as an extracted package. It installs the Windows service with throwaway keys for two minutes, switches the desktop and removes everything again. `FluxColorCheck --real` needs a display that shows HDR, and so does `FluxMacHdrCheck --real` on a Mac, with Screen Recording for that program. `FluxAbilityCheck --real-input` and `--real-pads`, both with `-platform offscreen`, send a pen, mouse and gamepad to Windows itself. `FluxColorMatchCheck --measure -platform offscreen` shows what matching colors costs on this computer. On a Mac, `FLUX_REAL_COVER=1 FluxHostInputCheck --real-cover` darkens the displays and holds back the keyboard and mouse for five seconds, or until someone holds Esc, and checks that a capture of the main display still shows the desktop. It needs Screen Recording and Accessibility for that program. `FLUXDESK_USB_REAL=1 FluxUsbCheck -platform offscreen` lists the USB devices this computer could lend and why others cannot be lent, without claiming any. Configure with `-DFLUX_LIBUSB=ON` to lend devices through libusb, which must be a shared library.

**Live network checks**  Configure with `-DFLUX_NETWORK_TESTS=ON` to include external relay tests in CTest. They use generated displays, simulated audio and input, dummy transfers, temporary user settings and a loopback workspace. Supply a private relay list or set `FLUXDESK_PUBLIC_RELAYS=1` before running those tests. Check interoperability with `build/FluxPath.exe --relay --pair build-lite/FluxPath.exe`. Never publish invitations or post them in bug reports.

**Linux**  Run `bash packaging/linux.sh` or `bash packaging/linux.sh --lite` for a native tarball. Run `bash packaging/flatpak.sh` for a direct-install Flatpak. X11 supports control with XTEST. Native Wayland sharing is experimental and view only.

**macOS**  Run `bash packaging/mac.sh` or `bash packaging/mac.sh --lite` separately on Intel and Apple silicon. See [distribution](distribution.md) for system requirements, signing and notarization. A build that finds its libraries only through `DYLD_*` paths from your shell does not add itself to sign-in, because it could not start from there. Open the packaged app once instead.

**Source layout**  The dependency-free codec is in lib/weave. Native capture and input are in src/windows.cpp, src/mac.mm, src/linux.cpp and src/portal.cpp. Gamepads are in src/winpad.cpp, src/linuxpad.cpp and src/macpad.mm, HDR color in src/colorpass.cpp and src/machdr.mm, and color profiles in src/colorprofile.cpp, src/profilelink.cpp and src/maccolor.mm. The Windows service for access before sign-in and privacy mode is in packaging/service.cpp and the process it runs in src/agent.cpp. Administrator access for one session is in src/elevationlink.cpp and src/winadmin.cpp, with its helper in packaging/screeninput.cpp. Privacy mode on a Mac is in src/macprivacy.mm, access at its login window in src/loginwindow.cpp, its microphone driver in packaging/microphone, Mac pens in src/macpen.cpp, and Linux text and pens in src/linuxinput.cpp. The session lives in src/link.cpp. Internet transport and adaptive pacing are in net/src/lib.rs and src/delay.h. The workers, codec adapters and rendering are in src/stream.cpp, src/media.cpp and src/viewer.cpp. FluxDesk is licensed under the AGPL 3.0, with the additional terms in NOTICE. The Windows packages include dependency notices under licenses. Keep third-party notices and review applicable source distribution obligations before redistributing a build.
