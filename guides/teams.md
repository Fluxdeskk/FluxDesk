# FluxDesk Teams 1.0.3

Teams is an optional, self-hosted component of FluxDesk. Both Full and Lite can join the same workspace. Use 1.0.3 on both ends for the new tools. A person at the host approves every share, unless the workspace allows [unattended support](#unattended-support) and the person at that computer turned it on. Optional advance approval is limited to a single view-only visit. Optional server features add a credential vault, a recording archive, mail, calendar and service desk connections, device reports, managed settings, background jobs, directory sign-in and branding. Features that contact other services stay off until the operator configures them.

## Who operates each service

FluxDesk maintainers provide the software. They do not run accounts, connection brokers, relays, customer workspaces or monitoring services. You can use **Personal** without ever deploying Teams or creating an account. For an offline Personal connection, choose **Share → How they connect → Same network only** on the host.

| Component | Who selects or operates it | Connection and data flow in 1.0.3 |
|---|---|---|
| Workspace | The user or organization deploying Teams | The Python service manages identities, policies, invitations, leases and workspace records. The operator controls HTTPS, storage, backups, access and recovery. |
| Native sessions | The host and viewer | Media and collaboration travel over the encrypted peer connection. A configured relay may carry that traffic. The workspace must remain reachable for authorization checks. |
| Internet rendezvous and relay | **Any network (recommended)** is the default choice under **Share → How they connect**. Distributors and administrators can supply private servers. | A relay can see connection metadata during setup even if the final path is direct. The workspace and relay remain separate. |
| Browser guest viewing | A workspace administrator explicitly enables this option | The workspace serves the browser client and forwards encrypted frames for an approved guest. The host can also allow control, sound and files, each on its own and only where policy permits. |
| Identity and reporting | The operator chooses any identity provider, directory, SAML provider and webhook receiver | Key-based sign-in and local reports work without these integrations. Enabling them allows requests to the configured destinations. |
| Mail, calendars and service desks | The operator chooses the mail servers, CalDAV calendars and ITSM or PSA service | The service sends and reads mail, writes calendar events and copies tickets only to the configured servers. Nothing is contacted while these settings are unset. |
| Language model | The operator runs an OpenAI-compatible model, normally on the server or its private network | Ticket text and guide passages go only to that endpoint. Generated text is never posted or sent automatically. |

**Control external connections.** For a LAN-only deployment, keep the workspace on a reachable private HTTPS origin, require LAN invitations, turn off **Settings → Connection → Connect over the internet** on the desktops and leave external integrations disabled. The service contacts other services only for features that you configure: identity providers and directories, mail, calendars, service desks, webhooks, audit witnesses, vulnerability feeds, domain checks and a language model. For Internet sessions using your own relays, configure `FLUXDESK_RELAY_URL` on both desktops before launch. Some networks require a relay. A LAN-only policy cannot make the workspace available offline if its own server is unreachable.

## Start a local workspace

Use Python 3.11 or later. Key-based sign-in uses the standard library. The optional OIDC path requires additional packages described below. Other optional features name their packages in their sections. Run these examples from the extracted package or source root. Create the database in a private directory outside the distributed app. Limit access to the service account and the administrators responsible for recovery. Never package the database, its journals or its backups.

```powershell
$db = Join-Path $env:LOCALAPPDATA 'fluxdesk-team.sqlite'
python -B team/service.py --db $db --init "Studio" --owner "Studio Owner"
```

Initialization prints the **owner key once**. Store it privately in a password manager. The command refuses to overwrite an initialized workspace. The next command serves the workspace on this computer only. Stop it with Ctrl+C. This built-in server handles at most 64 connections at once. Further connections wait until one closes. It closes a connection without an answer if the whole request has not arrived within 60 seconds. It ends a reply, such as a download, if the client accepts no data for 60 seconds. A slow download that keeps moving is not cut off.

```powershell
python -B team/service.py --db $db --port 8745
```

1. In FluxDesk select **Teams** in the sidebar. After you join, the same entry is called **Team inbox**. Enter `http://127.0.0.1:8745` and your key. Select **Join workspace**. The plain HTTP exception is limited to 127.0.0.1. That address always means the current computer.
2. Under **Members**, select **Add member**. Choose a unique name, access group, role and expiry. The form suggests 30 days, and zero means no expiry. The name of a member whose key was revoked or has expired can be used again. The new member gets nothing of the former one, and records show the former name with its number. The new key is shown once. Deliver it privately to the intended recipient. Never send it in a support topic. Use separate identities for separate stations when attribution matters.
3. Set the workspace policy under **Policy**. The default allows chat and the whiteboard, requires a named watermark, caps a share at four displays and 60 minutes, and permits all hours. Every allowed tool still requires host selection in **Share → Session options**. Saving the policy ends open shares and withdraws invitations.
4. On the host, select the recipient in **Members → Share with selected**. The **Share** page opens. Choose **Screens**, **How they connect**, permissions and **Session options**. In a team every share starts with **Only watch**. Select **Send invitation**. This delivers an invitation to that identity through the service. Teams use no codes with 12 digits.
5. On the recipient's device, sign in with its own key. Open **Teams → Sessions**, refresh, select the invitation and choose **Connect**. Check the host, access and route. Compare the six digits over a trusted channel. For a specific local adapter the host verifies the viewer address. The host then chooses **Allow** or **Decline**.
6. **Sessions → End selected session** withdraws authorization. **Support** is a separate queue. Requesting or taking a ticket grants no desktop access. **Audit** lets administrators search and export recent events and run a usage report.
7. Disconnect active sessions before choosing **Use Personal**. This clears the in-memory credential and requests sign-out. The saved server origin contains no user information, path, query or fragment. Use **Local history** to disable future local logging or clear the local copy.

Use the included web console at the workspace origin, for example [the local console](http://127.0.0.1:8745/). Owners and admins can inspect members and policy, end sessions, triage the queue and review usage and audit data. Select a summary count to open the corresponding section. The browser keeps its bearer in memory. Sign out when done. [External browser viewing](#external-browser-viewing) uses a separate one-use link created on the desktop.

The console, support portal and guest viewer start with your system theme. Choose **Dark theme** for Carbon or **Light theme** to switch back. If local storage is available, it saves just the theme choice for this workspace in this browser.

Members can use [the local support portal](http://127.0.0.1:8745/support) or the same `/support` path on their HTTPS workspace. They can request help, read and write replies, see appointments, close requests and rate resolved cases once. **Sign-ins** displays logins and expiration times. Members can terminate their own other logins. Admins can also terminate sign-ins of lower roles from the main console. A terminated login loses its invitations and leases. The sign-in view is limited to 1,000 entries. In longer threads, **Show highlights** extracts the first and last entries plus up to two replies with additional vocabulary. Open the full conversation for context. The selection runs locally on the workspace server.

Desktop **Support → Conversation** includes assignment, a 30-minute booking in the technician's local time and a persistent message thread with up to 100 single-line replies. Reassignment clears an existing booking. Times are stored as Unix seconds. The server checks conflicts for the technician and requester, without reserving desktop access. First reply targets are 15 minutes for Urgent, 1 hour for High, 4 hours for Normal and 24 hours for Low. An admin reply stops that timer. These indicators do not imply an SLA. Refresh to see changes.

**Devices** allows voluntary enrollment. A random installation identifier per workspace origin stays in local settings. Enrollment sends a device alias, platform, architecture, logical processor count, app version and screen count. Check-ins run once a minute during that sign-in until stopped or a heartbeat fails. Recent means a check-in within 150 seconds. Each account can have up to 20 listings. The device owner or an administrator responsible for that member can remove a listing. Use **Enroll this device** again to resume check-ins. Details are self-reported and cannot authenticate a device.

**Optional health reporting** adds the latest home volume capacity and free space in MiB, kernel version, Qt version, edition and sample time. Enable the separate checkbox when enrolling. The device owner and administrators responsible for that member can see the extra data. Less than 10% free raises a low-space warning. Transitions into and out of that state are audited. Device reports also flag check-ins at least 150 seconds old. Stopping check-ins leaves the last sample in place. Re-enroll without health to clear it or remove the listing. No background agent runs after sign-out.

## Working across networks

Use the same HTTPS workspace origin and 1.0.3 release on both PCs and the server. Under **Share → How they connect**, **Any network (recommended)** tries matching private addresses first and can connect across networks without manual setup. **Only over the internet** omits private addresses. Local-only invitations are marked as such in the inbox. A LAN-only workspace policy requires an explicit local adapter, shown as **Only through** and its name. Saved access in Personal is unavailable in Teams, which has its own [unattended support](#unattended-support).

During an attended session, open **Viewers** to invite more recipients. Each needs a separate claim, host decision and active authorization. The host can allow chat, drawing, file sharing and control within each recipient’s limits. Pending invitations or an open Viewers panel pause remote input for everyone. The host can revoke control, remove a viewer or use **Hand off** once to disconnect the first viewer and make an approved participant the lead. Existing permissions and deadlines stay in effect. Ending the lead’s session closes the group.

**Messages** in Members opens a conversation with a visible contact if Chat is enabled by policy. The latest 100 messages per pair are kept in the workspace database. The service rechecks membership and group access on read and send. Message contents stay out of the audit events. Refresh to see replies.

**Diagnostics** in an open ticket drafts OS, architecture, processor count, screen count, application version and free system volume space. Review and edit before selecting Reply. This workflow grants no desktop access. A technician can book 1–12 weekly appointments. The first time is entered locally. Repeats are seven days apart in UTC and may shift local time across daylight saving transitions. Conflicts reject the entire series. **Calendar** saves a local ICS file.

An owner or admin can use **Import calendar edits…** on the same open ticket after changing the exported times. Keep every original event UID, use UTC start and end times, and keep each visit 30 minutes long. Import accepts a single file up to 64 KiB with up to 12 events. It rejects cancellations, recurrence rules, added or missing events and overlapping visits. Review the proposed times before applying them. The server checks for changes since export and conflicts with other tickets. Export again after saving. The import contacts no calendar provider. For automatic updates see [Calendar synchronization](#calendar-synchronization).

**File recovery** requires a new authorized session and a fresh offer. With file sharing allowed, the receiver turns on **Session tools → Files → Ask where to save each file**, then chooses **More options** in the Save window, checks **Keep a .fluxpart file on disconnect** and saves to a new path. Use **Resume from partial…** after reconnecting. Keep unverified partials private and remove them after success. Recording archives and partial files live on the selected storage. The workspace database has no copy of their content. The optional server [recording archive](#recording-archive) keeps uploaded copies in its own directory.

### External browser viewing

Off by default. Set `FLUX_BROWSER_GUESTS=1` only if the workspace permits an owner or administrator to share one screen with a guest who has no account. LAN-only and mandatory claim MFA disable it. On the native desktop, choose **Teams → Sessions → Share with browser guest**, select a display and create the link. The guest opens the complete private link in a modern HTTPS browser, selects **Request viewing**, and reads the six digits to the host. Approve a match only. Closing the host dialog stops sharing. Administrators can also end the session from the console.

The link expires after five minutes and allows one claim. Approval expires in 60 seconds. Viewing ends within 30 minutes, or earlier at applicable account, idle, workspace or duration limits. The client needs Web Crypto, a canvas and JPEG decoding. It offers fit and actual size, including on touch screens. The host adds a visible watermark before encrypting each frame. It sends up to 1600 × 900 pixels with a minimum 170 ms gap after each upload.

The guest only views until the host allows more. The host dialog has three separate checkboxes, all off: **Control**, **Sound** and **Files**. They take effect after approval. Clear one at any time to stop it. The host stops it first, then the server drops what it still holds of that kind and refuses more. Each grant needs its bit in the workspace policy: Control, Audio or Files. Copied text goes along with control if the policy allows Clipboard too. Group limits and custom roles of the host apply too. A policy change ends every share.

- **Control.** The guest clicks the screen, then uses the pointer, buttons, wheel and keys. Keys are physical places named by `KeyboardEvent.code`, sent as the keys the desktop viewer sends. Command on a Mac guest acts as Ctrl does on a PC, like the viewer's **Automatic** keyboard. The host checks every batch before anything reaches the same input path as native sessions: positions inside the shown display, known keys, at most 64 events per batch and about 120 per second. A malformed or too fast batch, a gap in the numbering, clearing **Control** and the end of the session release every key and button. Three malformed batches turn control off. If the display changes its resolution or place, input follows it or stops. Browsers keep some shortcuts, such as closing the tab, and input methods for other scripts do not work.
- **Copied text.** While the guest has control and the workspace policy allows Clipboard, copied text goes both ways without any setup, up to 64 KB at a time. When the guest pastes with Ctrl+V, Cmd+V or Shift+Insert, the text of the guest's own clipboard reaches the host together with the key and is on the host's clipboard before the key is pressed. The text that was copied last counts, so a guest who copies a picture or a file on the host pastes that. Text that someone copies on the host while control is allowed goes to the guest's clipboard. If the browser refuses that at the moment, the page copies it with the guest's next key or click. What was on the host's clipboard before is never sent. Invitations, text that a password manager marks as private, pictures and files stay on the host. Longer text is refused with a note on the page. Clearing **Control** ends it at once. A settings profile with a locked `clipboardSync` of false turns it off.
- **Sound.** The guest selects **Play sound** first, because browsers start sound only after a click. The host captures sound only while the guest listens, with the capture native sessions use: ScreenCaptureKit on macOS, WASAPI loopback on Windows and PulseAudio or PipeWire on Linux. The full edition sends Opus at 64 kbit/s when the browser decodes it with WebCodecs. Otherwise, and always in the Lite edition, the host sends 16 kHz mono PCM, about 0.35 Mbit/s including encoding. Sound travels in 200 ms pieces, so expect a delay of about half a second. Long silence is not sent.
- **Files.** One file at a time in each direction, up to 64 MiB each and 256 MiB per session. To send, the host selects **Send a file…**. The guest selects **Receive**, and the page checks the SHA-256 before it offers **Save**. To receive, the guest selects **Send a file**. The host accepts each file and chooses a folder the first time. FluxDesk writes to a hidden partial file and names it only after size and SHA-256 match, without replacing an existing file. Names that are not portable are refused.

Each message uses the session key. The first nonce byte names the sender, and the associated data names the session, the kind of message and its number. The server cannot read, replay, reorder or swap messages, but it can drop them or end the session. With control the guest can do anything the host's account can do, including using the FluxDesk window. Allow it only for people you would let use the computer in person.

The host generates a per-session AES-256-GCM key. The URL fragment carries this key and a one-use claim token. The viewer clears the fragment when it opens the page. Share the URL privately and protect clipboard and browser history. The server supplies the viewer code, so use a trusted workspace. The relay path keeps in memory the latest encrypted frame, at most 64 input batches, four of them with text to paste, the latest text copied on the host, the latest 16 sound pieces and four file pieces in each direction per active guest. Expired shares are pruned on subsequent service activity. At most 32 browser shares are allowed within the workspace concurrency limit. Allow requests up to 394240 bytes for `/v1/web-frame`, 88064 bytes for `/v1/web-chunk`, `/v1/web-part`, `/v1/web-clip` and `/v1/web-paste` and 16384 bytes for `/v1/web-sound`. Keep normal API limits elsewhere. Avoid proxy caching and request logging.

Each session may make 30 polls and 30 reads, 40 input batches, 4 pastes with text, 20 sound pieces and 32 file pieces per second. The audit records grants, file offers, decisions and delivered sizes with their direction. It never records names, keys, copied text, sound or file contents. Usage reports count a browser session with control like a desktop session with control.

The host prepares at most one frame at a time. When the visible pixels and watermark are unchanged it sends a heartbeat without another JPEG. While control or files are allowed, the host polls every 80 ms instead of 170 ms so input and files arrive sooner. Guest polling checks live authorization on each request. Headless Chrome on macOS passed viewing, input, copied text, sound decoding, files in both directions and revocation against the reference server, with the host's own checks. Safari, Firefox, phones, audible sound and input on Windows and Linux hosts have not been tested yet.

### Wake a computer from another network

Set `FLUX_WAKE_TARGETS` on a team server connected to the sleeping PC’s local network, for example `{"Studio":"020000000001"}` with a real adapter address replacing the example. Only configured aliases are shown to workspace administrators. Use **Teams → Devices → Wake via team server**. The server sends a single Wake-on-LAN broadcast to UDP port 9 with a one-minute cooldown per target. This requires Wake-on-LAN hardware setup and local broadcast delivery. It cannot confirm startup. The operation is audited and limited to team access hours. The audit log records `wake requested` before the packet leaves and `wake failed` when the server cannot send it. A failed attempt does not start the cooldown. No client-supplied network destination or arbitrary packet is accepted.

## Multi-computer deployment

For separate computers using Teams, serve one workspace on a dedicated HTTPS origin. The test server binds only to loopback. Do not expose the [Python reference server](https://docs.python.org/3/library/wsgiref.html) directly to a network. Install a maintained WSGI server such as [Waitress](https://werkzeug.palletsprojects.com/en/stable/deployment/waitress/) in a private Python environment and use a TLS reverse proxy. The examples assume an initialized database, Waitress installed, and DNS and certificates you control. No server, certificate, firewall rule or relay is installed automatically.

The example below uses a 32 KiB request limit with browser guests disabled. If you enable guest viewing, raise the Waitress `max_request_body_size` to at least `394240` bytes and allow that size on the proxy for `/v1/web-frame`. Browser guest files need 88064 bytes on `/v1/web-chunk` and `/v1/web-part`, and sound needs 16384 bytes on `/v1/web-sound`. The application enforces the smaller limits on other operations. Some optional features also need larger bodies. Raise the Waitress limit to the largest size you use and allow each size on the proxy only for its path. Other operations fit within 32 KiB.

| Path | Largest request body |
|---|---|
| `/v1/fleet-report` | 2097152 bytes (2 MiB) |
| `/v1/archive-chunk` | 1399128 bytes, about 1.4 MB |
| `/device/v1/result`, `/saml/acs` | 524288 bytes (512 KiB) |
| `/scim/v2/Groups`, `/v1/patch-catalog` | 262144 bytes (256 KiB) |
| `/v1/jobs-run` | 131072 bytes (128 KiB) |
| `/v1/fleet-policy` | 65536 bytes (64 KiB) |

Start the [background worker](#background-worker) in the same process, as the example does. `team/service.py` starts it itself.

```powershell
$env:FLUXDESK_DB = $db
python -B -c "import os,waitress; from team.service import Workspace; from team.extensions import Background; app=Workspace(os.environ['FLUXDESK_DB']); Background(app).start(); waitress.serve(app.application,host='127.0.0.1',port=8745,threads=4,max_request_body_size=32768)"
```

Example [Caddy reverse proxy](https://caddyserver.com/docs/quick-starts/reverse-proxy) configuration. Replace the example hostname.

```caddyfile
team.example.com {
    reverse_proxy 127.0.0.1:8745
}
```

Use **one service process per database**. A lock serializes changes. Multiple workers or replicas would have separate login sessions and invitations. Serve only the console, support portal, API, enabled identity routes and the [routes of enabled features](#other-routes) through the proxy. Never log callback or download query strings or cookies. Preserve authorization headers. Use trusted certificates, reject unexpected hostnames, limit request rates, and avoid logging authorization headers, payloads or responses. Keep all service files together. The proxy and service see team invitations and credentials, so operators of both are trusted. Use the same HTTPS origin in each desktop client. Do not disable certificate verification.

The workspace service is separate from the media relay. For an Internet share both peers still need connectivity to a compatible relay. With a private list, use the same origins on both desktops. Team LAN mode accepts private addresses, those of [Tailscale](tailscale.md) and loopback for tests, and no relay. It does not attest that two devices are on a particular VLAN or VPN.

## Roles and enforcement

| Role | Host | Receive | Administration |
|---|---|---|---|
| Owner | Yes | Policy limits | Policy, keys, administrators, all sessions, support, audit and usage |
| Admin | Yes | Policy limits | Manage lower roles, end sessions, see audit, usage and support. A [department](#departments) limits this to its groups |
| Member | Yes | Policy limits | Own requests and shares |
| Viewer | No | View, system sound, chat and board when allowed | Own requests and shares |
| Guest | No | Same as viewer for 1–30 days | Own requests and shares |

By default, members can address people in the same case-sensitive group or an owner or administrator. Group parents and routes can expand visibility. Administrators without a department can address any group. Viewer and guest roles cannot receive control, microphone, camera, clipboard, file or in-app recording permissions. Live tools require endpoint negotiation and host consent. The host can revoke control, microphone directions or all collaboration tools during the session. Role, group or key changes withdraw the affected shares. Use **Rotate** if someone loses their key. Names stay reserved after expiry or revocation so audit identities remain distinct.

The server checks access when publishing, claiming and approving. The host refreshes authorization about every 4.5 seconds. Each successful response grants at most 15 seconds, capped by the schedule and applicable expiry. A failed refresh ends the session. The transport checks deadlines on a one-second tick. End commands can therefore take time to propagate. A service restart invalidates outstanding invitations, sign-ins and leases. The host may still show a waiting link until a timeout if it was withdrawn before pairing.

A team invitation is a short-lived bearer secret. Claiming it once verifies the workspace identity at the service. It does not bind the desktop connection to an attested device or prevent an authorized recipient from forwarding a secret. Compare codes or LAN addresses before approval. The server checks the submitted permissions. The host application enforces the actual media and input path. Team rules do not control independent personal sessions, modified clients or capture with another program. Administrators should account for these boundaries before deploying to sensitive workstations.

### Departments

The owner can limit an administrator to a department: one group and every group below it in `FLUX_GROUP_PARENTS`. Send `scope` with that group name in `issue` or `update` for the admin role. Only the owner sets or removes a department. An `update` without `scope` keeps the current one, and an empty `scope` removes it. This guide calls the owner and administrators without a department workspace administrators.

A department administrator issues and changes members only in the groups of its department and manages only their keys, sign-ins and device listings. Sessions, the support queue, device health, audit events and usage show only its department. Its queue also shows tickets assigned to it, and automatic assignment chooses among the administrators responsible for the requester. It still sees administrators and anyone its own group reaches. Administrators and the owner never count as part of a department, even inside one of its groups. Their sign-ins, devices, requests, recordings, job runs, vault requests and audit events stay hidden from department administrators. It cannot see wake targets or wake computers. Workspace-wide settings of optional features, such as vault entries, the fleet policy, settings profiles, legal holds and mail and service desk status, need a workspace administrator. Within those features a department administrator handles its department's vault approvals, recordings, devices, alerts, job runs and calendar conflicts. Requests from people without an account belong to no department.

## Unattended support

Unattended support lets a member start a session to a computer when nobody there approves it. It is off by default, and three things must agree:

1. **The workspace allows it.** The owner or a workspace administrator turns it on under **Teams → Unattended** or with `unattended-policy`, and can require a fresh authenticator code from whoever connects. A policy change ends unattended visits in progress.
2. **The person signed in on the computer opts it in there.** Under **Teams → Unattended** they choose **Allow unattended support from my workspace**, name the computer, choose the groups whose members may connect and, optionally, the only people from those groups who may. They also choose whether keyboard and mouse control is allowed and, with it, the clipboard and copying files, each on its own. **Let them record what they see** is a choice of its own and off until someone checks it, also on computers that were opted in before this choice existed. Their own other computers can connect without being in a group. Owners, administrators and members can opt in their own computers.
3. **The member who connects is on that list** and is someone the computer's person can share with, as for any share. Guests cannot connect.

The computer keeps its list in its own settings, signed with the key that protects Personal saved access, so a list changed outside FluxDesk counts as off. It reports a copy so that members can find it. The workspace refuses requests outside that copy, and the computer refuses any request and any claim outside its own list, even when the workspace allows it. Groups match exactly: a parent in `FLUX_GROUP_PARENTS` does not cover the groups below it. Named people must also be in a chosen group.

A member picks a computer under **Computers you can support** and chooses **Connect**. The workspace lists a computer as online while FluxDesk or its access before sign-in answers there. It checks for requests every five seconds. When it is idle, it reads the current policy, creates an invitation for that member alone and starts without a prompt once the lease names an allowed person. Only the sign-in that asked can claim it, within two minutes. Every team rule still applies: access hours, duration, idle limit, watermark, display count, the local network rule, `FLUX_CLAIM_MFA`, claim admission and device certificates. The visit shows the displays the policy allows, with view or control as permitted, and chat and the board when the policy allows them. The clipboard, files and recording need the computer’s consent and the policy, so the policy alone turns none of them on. Sound, microphones, the camera and additional viewers stay off.

While a visit runs, a notice in front of other windows names the person. **End**, or closing the notice, ends the visit. **Turn off unattended support** on the notice, or clearing the setting under **Teams → Unattended**, ends a visit in progress at once, before the workspace hears of it, and removes the computer from the list. A narrower list ends the visits it no longer covers, on the computer and at the service. Without the consent to recording, a visit goes on and the recording in it ends. **Session tools → Capture → Allow no more recording** does the same during a visit and also clears that consent, so the next visit cannot record either. Revoking the member who opted in removes their computers.

The audit log records `unattended policy`, `unattended opt-in` with the groups, named member IDs and control choice, `unattended opt-out`, `unattended requested`, `unattended refused`, `unattended started` and `unattended ended`. It never records invitations or keys. Online computers and requests stay in memory and end with the service.

**Enrolled computers.** When someone opts a computer in, the workspace gives it a key of its own. With that key the computer answers for itself, also after a restart when nobody is signed in to the workspace there. The key can only ask for requests, answer them and take the computer off the list. It cannot read the directory, connect anywhere or act for its owner. It does not expire. Revoking or rotating the member's key, unlinking their identity, changing their two-factor authentication, removing the computer and turning it off there end it. The next time the person signs in there, the computer gets a new one. The console shows it under **Sign-ins** as a computer. With `FLUX_DEVICE_CERTS` a computer gets no such key and answers only while its person is signed in.

To reach the sign-in and lock screen, the person also sets up [access before sign-in](desktop.md#access-before-sign-in) on the computer, which takes an administrator there. On Windows it covers the lock screen, on a Mac the login window and on Linux the sign-in screen and Wayland desktops, there without clipboard and files. After a restart or a sign-in during a visit, the visitor's FluxDesk asks again every 15 seconds for up to 15 minutes and opens the session again. With a required authenticator code it does not, as someone has to type one.

The computer must stay on and awake. Without access before sign-in, someone has to be signed in to it with FluxDesk open, and a desktop with Wayland has to [remember the screen](desktop.md#share-a-linux-desktop-with-wayland) that it shares. On a Mac, grant Screen Recording and, for control, Accessibility when you turn it on. The workspace still vouches for who people are: a compromised workspace could pretend to be someone on a computer's list, but not someone outside it. This was tested with generated displays on one Mac and a loopback workspace, not across networks or on Windows and Linux hardware.

## Optional two-factor authentication and recovery

Stop the service before offline administration. Run these commands only on the trusted server. Enabling an authenticator replaces any previous seed. The first command prints a Base32 seed for secure enrollment in an authenticator configured for a six-digit SHA-1 TOTP with 30-second steps. Treat the seed like a password and keep it separate from the workspace key. The following commands are alternatives.

```powershell
python -B team/service.py --db $db --enable-totp "Studio Owner"
python -B team/service.py --db $db --disable-totp "Studio Owner"
python -B team/service.py --db $db --reset-owner
```

Restart the service after the selected operation. Owner key recovery does not disable an existing authenticator. The implementation follows [RFC 6238](https://www.rfc-editor.org/rfc/rfc6238.html) using the current step and the adjacent steps, rejecting a previously accepted or earlier step. Five failed code checks per identity within one minute trigger temporary throttling. Keep clocks synchronized. Use rate limits at the proxy as well. Team keys are random 256-bit values stored as SHA-256 digests. Authenticator seeds must be available to the verifier and are stored in the database. Protect the database and backups accordingly.

A sign-in lasts 12 hours, or 30 days on a device where the person checked **Stay signed in on this computer**. `FLUX_SIGNIN_HOURS`, `FLUX_REMEMBER_DAYS` and `FLUX_SIGNIN_LIMIT` [change that](#deployment-controls). Sign-ins survive a restart of the service, which keeps only a digest of each. A shorter time counts for existing sign-ins after the next restart. Beyond the limit, the oldest sign-in of that person ends. Signing out on one client invalidates its token when the server receives the request. Closing the app alone leaves it valid until it expires. Key rotation, revocation, unlinking an identity and changing two-factor authentication invalidate all tokens and enrolled computers of that person.

## Optional identity provider

Leave these settings unset for key-based workspaces. Use an isolated Python environment. OIDC login uses PyJWT with cryptography, tested with PyJWT 2.15.1 and cryptography 50.0.2. For example, install with `python -m pip install "PyJWT[crypto]==2.15.1"`. Team service core, native keys and TOTP work without these libraries.

Configure one confidential OpenID Connect client for [authorization code flow](https://openid.net/specs/openid-connect-core-1_0.html#CodeFlowAuth), [S256 PKCE](https://www.rfc-editor.org/rfc/rfc7636.html) and `client_secret_post`. Register the exact public callback, such as `https://team.example.org/sso/callback`. Use your provider's **tenant-specific** HTTPS endpoints. The issuer must exactly match the token claim. Endpoints with queries or fragments are unsupported. Set the variables for both the service process and offline membership commands, using a secret manager for credentials.

| Variable | Value |
|---|---|
| `FLUX_PUBLIC_ORIGIN` | HTTPS workspace origin |
| `FLUX_OIDC_ISSUER` | Exact identity issuer |
| `FLUX_OIDC_AUTHORIZE`, `FLUX_OIDC_TOKEN`, `FLUX_OIDC_JWKS` | Authorization, token and signing key URLs from the identity provider |
| `FLUX_OIDC_CLIENT`, `FLUX_OIDC_SECRET` | Confidential client ID and secret |
| `FLUX_SCIM_TOKEN` | Optional independent provisioning bearer, 43 to 128 URL-safe alphanumeric, underscore or hyphen characters. Generate with `python -c "import secrets; print(secrets.token_urlsafe(32))"` |
| `FLUX_SCIM_GROUPS=1` | Also accepts [SCIM Groups](#provisioning). Off by default |
| `FLUX_OIDC_PROVIDERS` | Optional JSON file with [more identity providers](#several-identity-providers) |

With the service stopped, use `python -B team/service.py --db $db --bind-sso "Member name" "immutable-subject"` for a local account. To remove that link use `--unbind-sso "Member name"`. Verify the subject with the identity administrator. A local account retains its key sign-in. A SCIM-created account only has SSO. The service checks an RS256 signature with the configured key set, issuer, audience, times, nonce and subject. It binds the browser response to a five-minute state and secure cookie. Each client address can have 32 unfinished sign-ins and the whole service 512. Further starts are refused with 429 until one finishes or expires. Addresses come from WSGI `REMOTE_ADDR`, so behind a proxy that does not replace it all clients share one budget. Identity comparison uses issuer and exact subject. Email addresses are never matched automatically.

Open **Single sign-on** in the app or browser console. Follow the provider's prompts. Paste the resulting one-use key into the workspace key field within 90 seconds. If enabled, supply a fresh workspace authenticator code too. Protect the transient key like a password. Closing the browser tab does not revoke it. Restrict callback logs and apply request limits.

### Several identity providers

Set `FLUX_OIDC_PROVIDERS` to the path of a JSON file that lists up to 20 more OpenID Connect issuers, for example a staff tenant and a partner organization. Make the file readable only by the service account and restart to apply changes. The single issuer above keeps working unchanged next to the list. Register a confidential client at each provider with the callback `https://<origin>/sso/<id>/callback`.

```json
[{"id": "staff", "name": "Staff account", "issuer": "https://login.example.com/tenant/v2.0",
  "authorize": "https://login.example.com/tenant/oauth2/v2.0/authorize",
  "token": "https://login.example.com/tenant/oauth2/v2.0/token",
  "jwks": "https://login.example.com/tenant/discovery/v2.0/keys",
  "client": "fluxdesk", "secretEnv": "FLUX_OIDC_STAFF_SECRET", "domains": ["example.com"], "jit": true,
  "scopes": ["groups"], "groupClaim": "groups",
  "groups": {"desk-support": {"role": "member", "team": "Support"}, "desk-all": {"role": "viewer", "team": "Staff"}}}]
```

| Field | Value |
|---|---|
| `id` | 1–32 lowercase letters, digits or hyphens. `default` is reserved for the single issuer |
| `name` | Label on the sign-in page. Defaults to the id |
| `issuer`, `authorize`, `token`, `jwks` | Exact issuer and HTTPS endpoints without queries. Each issuer differs from the others, from `FLUX_OIDC_ISSUER` and from the SAML entity ID |
| `client`, `secretEnv` | Client ID and the name of the environment variable that holds the client secret |
| `scopes` | Optional extra scopes. `openid` is always requested, and `email` with `jit` |
| `domains` | Lowercase email domains this provider serves. Each domain belongs to one provider |
| `jit` | Creates an account at the first sign-in. Needs `domains` |
| `groupClaim`, `groups` | The claim that lists groups, `groups` by default, and a mapping from up to 100 of its values to a member or viewer role and a workspace group. The first listed match applies |
| `scim` | Lets [SCIM](#provisioning) provision this issuer's accounts when `FLUX_OIDC_ISSUER` is unset. One provider at most, without `jit` or `groups` |

Unknown fields and invalid values prevent startup. When more than one provider is available, or a listed provider and [SAML](#saml-single-sign-on), `/sso/start` shows a page where members enter their work email address or choose a provider. An address leads to the provider that lists its domain only after the owner [verified that domain](#directory-sign-in-ldap-and-verified-domains). Otherwise the page asks for a choice. `/sso/start?provider=<id>` skips the page. With only the single issuer, `/sso/start` still goes straight to it.

Each provider has its own callback. A state that returns to another provider's callback is rejected and cannot be used again. When the provider sends the `iss` response parameter it must match. The ID token must name that provider's issuer and client and verify with that provider's key set. Identities are kept by issuer and subject, so a subject from one issuer never signs in to an account linked at another.

A new account needs `jit`, an `email` claim with `email_verified` set to true, a domain that the provider lists and the owner verified, and a mapped group when `groups` is set. It receives the mapped role and group, or viewer in Directory without a mapping, and has no workspace key. Each later sign-in applies the claim again and withdraws the account's shares when its role or group changes. Without a mapped group the sign-in fails and the account's sign-ins end. There is no background check, so a change at the provider takes effect at the next sign-in. Use `directory-disable` to block an account at once. Group claims that point to a separate lookup, such as the Microsoft Entra overage claim, are not followed. The owner links an existing member with `oidc-bind`, sending `member`, `provider` and the exact `subject`, and removes the link with `oidc-unbind`. A linked member keeps its key, role and group. `python -B tests/interop/run.py oidc` signs in through two [Dex](https://dexidp.io/) issuers on loopback with PKCE, group claims, accounts on first sign-in and callbacks at the wrong issuer. Microsoft Entra ID, Okta and Google have not been tested.

### Provisioning

Point your [SCIM 2.0](https://www.rfc-editor.org/rfc/rfc7644.html) integration at `/scim/v2`. Use a dedicated bearer token. Map [User](https://www.rfc-editor.org/rfc/rfc7643.html) `externalId` to the exact immutable OIDC `sub` for this client. Pairwise subjects can differ from a directory object ID. Verify a test identity before syncing. Incorrect mappings can grant access to the wrong person.

- `POST /scim/v2/Users` takes `userName`, `externalId` and a boolean `active`. Use a unique username of up to 48 letters, digits, dots, underscores, hyphens, parentheses, plus or @. New users have viewer access in the Directory group. Admins can assign the member role or another group through the app.
- GET by ID or list with `startIndex`, `count` up to 200 and one equality filter on userName, externalId or id. PUT and PATCH support username and activation changes. PATCH accepts add or replace. The immutable externalId cannot change. Deactivate with `{"Operations":[{"op":"replace","path":"active","value":false}]}`.
- Deactivation or deletion withdraws active shares, outstanding sign-in keys and sessions. Like a revoke, it also removes the account's devices, opted-in computers and confirmed email address. Reactivation resets the role to viewer and the group to Directory, or to its oldest SCIM group. Local accounts are outside the SCIM collection.
- `GET /scim/v2/ServiceProviderConfig`, `/scim/v2/ResourceTypes` and `/scim/v2/Schemas` describe what the service supports. They need the same bearer.
- With `FLUX_SCIM_GROUPS=1`, `/scim/v2/Groups` maps [Groups](https://www.rfc-editor.org/rfc/rfc7643.html#section-4.2) onto workspace groups. Without it the endpoint answers 404, as before. A `displayName` is a workspace group name: 1–48 letters, digits, spaces or `. @ ( ) + - _`, unique and case-sensitive. Members are users of this SCIM collection, given by their id in `value`. POST creates a group. GET reads one or lists them with `startIndex`, `count` up to 200, `excludedAttributes=members` and a filter of one or two `eq` comparisons on displayName, externalId, id or members, joined by `and`. PUT replaces the name, externalId and members. PATCH accepts add, remove and replace on `members`, `members[value eq "<id>"]`, `displayName` and `externalId`, with or without a path. DELETE removes the group. Group requests can be up to 256 KiB.
- A provisioned user's workspace group is its oldest SCIM group, or Directory without one. It replaces a group chosen in the app and withdraws the user's shares when it changes. The audit log records each group change with counts of added and removed members, and each user's new group.
- Bulk requests, sorting, ETags, nested groups and directory-supplied administrative roles are unsupported. Server testing used generated RSA keys and an isolated provider fixture. Real SCIM clients have not been tested. Confirm provider-specific mappings and sign-in in staging.

## Directory sign-in (LDAP) and verified domains

Set `FLUX_LDAP_URL` to let members sign in with a directory username and password. Install `ldap3` in the service environment. The service finds the account with a read-only service account, binds as that account to check the password and issues a single-use key for 90 seconds. The key is redeemed with the normal `login` operation, so workspace authenticators and device certificates still apply. Directory passwords are never stored. In FluxDesk, enter the workspace origin and choose **Directory sign-in**. Other clients send `username` and `password` to `POST /ldap/login` and use the returned `key` for `login`.

| Variable | Value |
|---|---|
| `FLUX_LDAP_URL` | `ldaps://host[:port]`, or `ldap://host[:port]` with `FLUX_LDAP_STARTTLS=1`. Ports default to 636 and 389. The server certificate is always verified |
| `FLUX_LDAP_CA` | Optional CA certificate file for the directory |
| `FLUX_LDAP_BASE`, `FLUX_LDAP_FILTER` | Search base and filter. The filter defaults to `(&(objectClass=person)(uid={username}))` and must contain `{username}`, which is escaped. Exactly one entry must match |
| `FLUX_LDAP_BIND_DN`, `FLUX_LDAP_BIND_PASSWORD_ENV` | Service account and the name of the variable that holds its password |
| `FLUX_LDAP_ID_ATTRIBUTE` | Immutable account identifier. Default `entryUUID`. Active Directory can use `objectGUID` |
| `FLUX_LDAP_GROUPS` | JSON mapping from 1–100 group DNs to `{"role":"member","team":"Studio"}`. Roles are member or viewer. The first listed match applies |
| `FLUX_LDAP_GROUP_BASE` | Optional base for groups that list the account as `member` or `uniqueMember`, in addition to `memberOf` |
| `FLUX_LDAP_JIT=1` | Creates an account at the first successful sign-in |
| `FLUX_LDAP_SYNC_MINUTES` | Minutes between background checks of created accounts, 0–10080. Default 60 with JIT, otherwise 0 (off) |

A sign-in needs a mapped group, an enabled account and the right password. Five attempts per username and 20 per client address within a minute trigger throttling. Successful sign-ins and directory outages do not count. Directory accounts get member or viewer access only. Administrators stay local, as with SCIM. A created account has no workspace key, takes its name from the username and follows the directory at each sign-in and check. A role or group change withdraws its shares. When the account is disabled in Active Directory, leaves every mapped group or disappears, its sign-ins end. It stays listed and counts as a seat until an administrator who manages it runs `directory-disable`. `directory-enable` restores it. `directory-disable` removes the account's devices, opted-in computers and confirmed email address, as a revoke does. Without JIT, only accounts created earlier and members that the owner linked with `ldap-bind` can sign in this way. A linked member keeps its key, role and group. `ldap-unbind` removes the link.

[GLAuth](https://glauth.github.io/) has neither `entryUUID` nor the `person` object class, so set `FLUX_LDAP_ID_ATTRIBUTE=uidNumber` and `FLUX_LDAP_FILTER=(&(objectClass=posixAccount)(uid={username}))`. Its disabled flag does not refuse the bind, so withdraw access through the mapped groups. `python -B tests/interop/run.py ldap` checks LDAPS, StartTLS, accounts on first sign-in, group changes and outages against GLAuth. Active Directory has not been tested.

The owner can verify control of an email domain with `domain-add` and `domain-verify`. Publish the returned value as a TXT record at `_fluxdesk.<domain>` or as the content of `https://<domain>/.well-known/fluxdesk-domain.txt`. The DNS check needs the `dnspython` package. Otherwise only the HTTPS file is tried, without redirects. Each check records its result, so a failed check also withdraws the verification. SAML account creation requires a verified domain listed in `FLUX_SAML_DOMAINS`. Up to 100 domains are allowed.

## SAML single sign-on

Set `FLUX_SAML_IDP_ENTITY` to accept SAML 2.0 sign-in from one identity provider. Install `signxml`, which also installs `lxml`. Register the service provider from `https://<origin>/saml/metadata`. Its entity ID is that URL, and assertions go to `<origin>/saml/acs` with the HTTP-POST binding and a persistent NameID. Members open `<origin>/saml/start` in a browser, sign in at the provider and paste the single-use key into the workspace key field within 90 seconds, as with OIDC. Workspace authenticators and device certificates still apply at `login`.

| Variable | Value |
|---|---|
| `FLUX_PUBLIC_ORIGIN` | HTTPS workspace origin |
| `FLUX_SAML_IDP_ENTITY` | Exact provider entity ID. It must match the assertion issuer |
| `FLUX_SAML_IDP_SSO_URL` | HTTPS sign-in URL of the provider for the HTTP-Redirect binding. A query is allowed |
| `FLUX_SAML_IDP_CERT` | File with exactly one PEM signing certificate of the provider |
| `FLUX_SAML_NAMEID_FORMAT` | Optional additional NameID format. Persistent is always accepted |
| `FLUX_SAML_DOMAINS` | Comma-separated lowercase email domains this provider serves, up to 50. A domain that an OpenID Connect provider lists prevents startup |
| `FLUX_SAML_JIT=1` | Creates a viewer account in the Directory group at the first sign-in when the email attribute has a domain from `FLUX_SAML_DOMAINS` that the owner verified. Needs `FLUX_SAML_DOMAINS` |
| `FLUX_SAML_EMAIL_ATTRIBUTE` | Attribute that holds that email. Default `email` |

The service checks the signature of the response or of its assertion with the pinned certificate and reads only the signed XML. It requires exactly one assertion, rejects encrypted assertions and document type declarations, and checks issuer, audience, validity times with two minutes of tolerance and a bearer confirmation for the consumer URL and its own request. The answer must return within five minutes to the browser that started the sign-in, which holds a `__Host-FluxSAML` cookie. As with OpenID Connect, each client address can have 32 unanswered requests and the whole service 512, and further starts are refused with 429. Provider-initiated sign-in is unsupported. An assertion is accepted once while the service runs. Requests to the provider are not signed.

Identity comparison uses the entity ID and the exact NameID. The email attribute decides whether a new account may be created. An account created this way signs in only while that attribute names a verified domain from `FLUX_SAML_DOMAINS`, so the provider cannot create or keep accounts in another provider's domains. Otherwise the sign-in is refused with 403. The owner links an existing member with `saml-bind` and its exact NameID and removes the link with `saml-unbind`. A linked member keeps its key and does not depend on the email attribute. A created account has no key. Administrators can change its role between viewer and member and its group, and block it with `directory-disable`. SAML has no background synchronization.

`python -B tests/interop/run.py saml` signs in through the example identity provider of the [crewjam/saml](https://github.com/crewjam/saml) library, which names users by email address, so it needs `FLUX_SAML_NAMEID_FORMAT=urn:oasis:names:tc:SAML:1.1:nameid-format:emailAddress`. Production providers such as Entra ID, Okta and AD FS have not been tested.

## Deployment controls

Set environment variables before starting the workspace. Restart it to apply changes. These settings apply to the workspace using this database.

| Setting | Behavior |
|---|---|
| `FLUX_SIGNIN_HOURS` | How long a sign-in lasts, up to 8784. Default 12. `0` means until someone signs out or an administrator ends it |
| `FLUX_REMEMBER_DAYS` | How long it lasts on a device where the person stays signed in, up to 3660. Default 30. `0` means without an end, `off` gives nobody longer than `FLUX_SIGNIN_HOURS` |
| `FLUX_SIGNIN_LIMIT` | Sign-ins of one person at the same time, 1–256. Default 32. Enrolled computers don't count |
| `FLUX_BROWSER_GUESTS` | Set to 1 to let owners and administrators create [browser guest](#external-browser-viewing) links where policy permits. Guests only view until the host allows more |
| `FLUX_WAKE_TARGETS` | JSON object with up to 100 aliases and 12-digit hexadecimal MAC addresses, disabled by default |
| `FLUX_SUPPORT_GROUPS`, `FLUX_OPEN_CASES` | Optional comma-separated group names for opening new tickets. Administrators remain eligible. Up to 1–50 simultaneous open requests per member, default 5 |
| `FLUX_SEATS`, `FLUX_DEVICES`, `FLUX_CONCURRENCY` | Defaults of 1,000 each. Maximum 1,000 active identities, 2,000 enrolled devices and 3,000 shares including pending invitations. Lowering limits prevents new allocations. Existing rows remain. |
| `FLUX_GROUP_ROUTES` | JSON list of additional two-way group pairs, such as `[["Support","Design"]]`. Also expands member and device visibility. |
| `FLUX_GROUP_PARENTS` | JSON mapping from child to parent, such as `{"Video":"Studio","Sound":"Studio"}`. The maximum depth is 16 including the child. Cycles are rejected. |
| `FLUX_GROUP_LIMITS` | JSON mapping from group to a permission mask, such as `{"Studio":9}` for chat and board. |
| `FLUX_CUSTOM_ROLES` | JSON mapping from name to a base role and a mask, such as `{"Assistant":{"base":"member","allow":9}}`. Only member and viewer bases are supported. |
| `FLUX_DEVICE_CERTS` | Optional JSON map from member ID strings to lists of 1–20 authorized SHA-256 certificate fingerprints. Requires verified client TLS. |
| `FLUX_AUDIT_SECRET` or `FLUX_AUDIT_KEY_FILE`, `FLUX_AUDIT_DAYS` | Optional independent key, or a private file that holds it, for audit integrity and retention period in days. Default retention is indefinite. |
| `FLUX_AUDIT_WITNESS_FILE`, `FLUX_AUDIT_WITNESS_URL`, `FLUX_AUDIT_WITNESS_TOKEN`, `FLUX_AUDIT_WITNESS_NAME`, `FLUX_AUDIT_CHECKPOINT_MINUTES` | [Audit checkpoints](#audit-checkpoints) kept outside the database. Off by default |
| `FLUX_NETWORKS` | Comma-separated network CIDRs. Restricts the entire service by WSGI `REMOTE_ADDR`. No raw forwarding headers are parsed. With a loopback proxy, restrict clients at the edge or use a WSGI server configured to trust only that proxy and replace the remote address. Otherwise only the proxy address is checked. |
| `FLUX_CLAIM_MFA=1` | Every claim needs a fresh workspace TOTP. Enroll recipients before enabling this setting. Wait for a new code if you just used one to sign in. |
| `FLUX_PREAPPROVAL=1` | Requires claim MFA too. Enables the optional advance approval checkbox for a single member, admin or owner with a workspace authenticator. |
| `FLUX_AUTO_ASSIGN=1` | Assigns each new ticket to the active administrator or owner responsible for the requester with the fewest open assignments, excluding the requester. Public requests go to workspace administrators. |
| `FLUX_PUBLIC_ORIGIN` | HTTPS origin that desktops use. Required for OIDC, SAML and calendar synchronization. Mail links use it when set |
| `FLUX_VAULT_KEY`, `FLUX_VAULT_OLD_KEYS` | Enable the [credential vault](#credential-vault). Off by default |
| `FLUX_ARCHIVE_DIR`, `FLUX_ARCHIVE_DAYS`, `FLUX_ARCHIVE_QUOTA_GB`, `FLUX_ARCHIVE_COLLECT` | Directory, retention, quota and collection flag of the [recording archive](#recording-archive). Off by default |
| `FLUX_CALDAV` | Calendars for [calendar synchronization](#calendar-synchronization). Off by default |
| `FLUX_SMTP_*`, `FLUX_MAIL_*`, `FLUX_IMAP_*` | Outgoing and incoming [mail](#email-public-requests-and-the-help-widget). Off by default |
| `FLUX_PUBLIC_SUPPORT`, `FLUX_PUBLIC_VERIFY`, `FLUX_PUBLIC_WORK`, `FLUX_WIDGET_ORIGINS` | The [public help form and widget](#public-help-form-and-widget). Off by default |
| `FLUX_ITSM` | JSON settings for a [service desk or PSA tool](#service-desk-integrations-itsm). Off by default |
| `FLUX_VPN_NETWORKS`, `FLUX_REQUIRE_COMPLIANT`, `FLUX_FLEET_ALERTS`, `FLUX_ALERT_WEBHOOK`, `FLUX_ALERT_SECRET` | Claim admission, alerts and alert delivery for the [device fleet](#device-fleet-compliance-and-alerts). Off by default. Fleet reports need no setting |
| `FLUX_JOBS`, `FLUX_JOB_APPROVAL`, `FLUX_JOB_LIBRARY`, `FLUX_JOB_PUBLIC_KEY` | [Background jobs](#background-jobs). Off by default |
| `FLUX_VULNS`, `FLUX_VULN_FEEDS`, `FLUX_VULN_REFRESH_HOURS`, `FLUX_VULN_MAX_MB`, `FLUX_VULN_ALERT_SEVERITY` | [Vulnerability reports and patches](#vulnerability-reports-and-patches). Off by default |
| `FLUX_AI_*` | The [optional language model](#optional-language-model). Guide search works without it |
| `FLUX_LDAP_*` | [Directory sign-in](#directory-sign-in-ldap-and-verified-domains). Off by default |
| `FLUX_SAML_*` | [SAML single sign-on](#saml-single-sign-on). Off by default |
| `FLUX_BRAND_NAME`, `FLUX_BRAND_ACCENT`, `FLUX_BRAND_LOGO` | [Workspace branding](#workspace-branding) of the browser pages |

**Advance approval** is off by default. Hosts must turn off all tools, audio, microphones and control, choose a recipient, check the box and explicitly confirm the visit. The token can be claimed only once during the invitation lifetime. The app stays open with a stop button. The session has a watermark and a 15-minute maximum, with shorter team or local limits taking precedence. No other viewers can join this visit. There is no boot service, unlock path or background agent. This skips the live comparison of a connection code. A recipient could forward a claimed invitation, so keep advance approval disabled where physical verification or device attestation is needed.

**Managed Windows workstations** can use the supplied `PolicyDefinitions/FluxDesk.admx` and `en-US/FluxDesk.adml` with an administrator-managed [Group Policy template store](https://learn.microsoft.com/en-us/windows/client-management/understanding-admx-backed-policies). The machine policy **Require a team workspace** sets the 64-bit registry string `HKLM\SOFTWARE\Policies\FluxDesk\WorkspaceOrigin`. Set an HTTPS origin and restart FluxDesk. The normal desktop client locks the server field and disables Personal connections, and [access before sign-in](desktop.md#access-before-sign-in) doesn’t start. A malformed value blocks login. Remove the value and restart the app to restore Personal mode. These controls apply to this client. A modified binary or another remote desktop application needs separate endpoint controls.

The Windows machine policy **Disable public and private media relays** sets the 64-bit registry DWORD `HKLM\SOFTWARE\Policies\FluxDesk\DirectOnly` to 1. Restart the app and FluxPath after changing it. A nonzero or malformed value blocks relay configuration, including built-in services, custom relay URLs and relay-only diagnostics. An explicit LAN adapter or a matching local Automatic candidate can still work. This policy governs the native desktop transport. Workspace HTTPS, the separately enabled browser guest feature and administrator integrations are independent. Use the workspace LAN restriction if only explicit LAN invitations are allowed.

### Background worker

Optional features deliver mail, calendar, service desk and alert updates, evaluate fleet alerts, check directory accounts, record audit checkpoints and apply expiry and retention in a background worker that runs every 30 seconds. `team/service.py` starts it. A WSGI deployment must start `team.extensions.Background` in the service process, as the [Waitress example](#multi-computer-deployment) does. Without it these tasks never run. Run one worker per process. Each feature runs in its own thread, so a slow service delays only that feature. Each HTTPS request and mail session also has a total time limit, so a server that answers a byte at a time cannot hold it: 10 seconds for OpenID Connect, domain checks and webhooks, 20 seconds for service desks, 30 seconds for calendars, 60 seconds for sending mail and for vulnerability feeds, 120 seconds for reading mail over IMAP and twice `FLUX_AI_TIMEOUT` for the assistant. LDAP connections only have a timeout for each read. Some features also need [larger request bodies](#multi-computer-deployment) at the proxy.

### Group visibility and custom roles

A child and its ancestors can see each other. Siblings need a separate route. Members inherit routes and support eligibility from their ancestors. Permissions are the intersection of the workspace policy, both members’ base roles, profiles and all applicable group limits. See the permission bits below. Assign a custom role by name in Members or through the administration API. Directory entries return the base `role`, optional `profile` and effective member `allow`. Reassign active users before removing a profile definition. A missing active profile prevents startup. SCIM still provisions base roles.

### Require a device certificate

1. Configure a trusted TLS server to verify client certificates against your CA and enforce your expiry and revocation policy. Pass `wsgi.url_scheme=https`, `SSL_CLIENT_VERIFY=SUCCESS` and the verified PEM leaf in `SSL_CLIENT_CERT` directly through the trusted WSGI integration. Keep the application inaccessible through alternate routes. HTTP headers are ignored for this check. The simple loopback proxy example above does not provide this integration.
2. Set `FLUX_DEVICE_CERTS` before starting the service. Use the SHA-256 digest of the DER leaf, 64 hexadecimal digits without separators. For example, use the value from `openssl x509 -in device.pem -noout -fingerprint -sha256` after removing the label and separators. Include the owner and every permitted identity. Missing entries deny access. Restart after changing a pin.
3. On the desktop, enter the trusted HTTPS origin and workspace credentials, check **Use a device certificate**, and select the password-protected PKCS #12 file at sign-in. FluxDesk keeps the imported identity for this sign-in and does not save the file or password in settings. The web console requires a browser configured with the corresponding certificate.

The policy binds each authenticated `/v1/` session to the same verified leaf. Network restrictions and existing identity checks still apply. Browser guest links are disabled. Background job device routes check the same pins. The public help routes and one-use archive download links do not require a certificate. Protect SCIM and the identity provider routes separately. This gate does not bind a forwarded desktop invitation to a physical device.

### Audit integrity and retention

For a new database, set `FLUX_AUDIT_SECRET` or `FLUX_AUDIT_KEY_FILE` before initialization. Use a separate random secret of at least 32 bytes stored outside the database. For an existing database, stop the service, back up the database, review its history and then run `python -B team/service.py --db $db --seal-audit` with the secret configured. This trusts the existing history as the starting point. Keep the same key on subsequent service and administration runs. A missing or incorrect key prevents startup.

The service authenticates the event chain with HMAC-SHA256. It checks the whole chain on startup and before pruning. Before returning audit history it checks only the events added since its last check and the newest event that check covered, so a long history does not hold up the workspace. When another program has written to the database in the meantime, it checks the whole chain instead. Only a whole-chain check finds every change to older events. Run the following read-only check, which reads the whole chain, and save a successful checkpoint separately from the database. It reads the events in batches, so the service keeps working while it runs.

```powershell
$checkpoint = python -B team/audit.py --db $db
if ($LASTEXITCODE -eq 0) { $checkpoint | Set-Content -Encoding Ascii previous.txt }
python -B team/audit.py --db $db --checkpoint previous.txt
```

Without an independent checkpoint or [witness](#audit-checkpoints), restoring an entire older database can pass verification. This mechanism cannot protect against someone with the signing secret. Keep current checkpoints and retain backups. A checkpoint older than the retained chain can no longer be verified.

`FLUX_AUDIT_DAYS=0` keeps all events. Set 1–3650 only with protection enabled. The first audited write of a UTC day prunes the oldest consecutive expired events, including any still awaiting webhook delivery. Shorter history also limits reports. Other database tables and exported files have their own lifetimes.

The key never lives in the database. `audit_seal` holds only the chain's nonce, event numbers and HMAC values, and no release stored the key there, so there is nothing to move out of a database. `FLUX_AUDIT_KEY_FILE` names a file that holds the key on one line instead of the environment, which child processes and crash reports can see. On Linux and macOS the file must belong to the service account or root and allow no access to others, as with `chmod 600`. Set only one of the two. To move a key from the environment into a file:

1. Stop the service and any `team/audit.py` or administration task.
2. Write the exact value of `FLUX_AUDIT_SECRET` into a new file on storage that is not part of the database's directory or backups, and restrict it to the service account.
3. Remove `FLUX_AUDIT_SECRET` from the service environment and set `FLUX_AUDIT_KEY_FILE` to the file. Do the same for offline administration.
4. Start the service. A different key stops it with an integrity error, and the previous setting still works if you need to go back.
5. Keep a copy of the key in your secret manager. Without it the history can no longer be verified.

### Audit checkpoints

A database restored from an older backup passes the chain check on its own. Witnesses outside the database reveal it. With audit protection on, set `FLUX_AUDIT_WITNESS_FILE` to an absolute path on other storage, such as a network share or a file with append-only protection, `FLUX_AUDIT_WITNESS_URL` to an HTTPS endpoint that stores what it receives, or both. The background worker records a checkpoint on its first run, at most every `FLUX_AUDIT_CHECKPOINT_MINUTES` (1–1440, default 60) while the chain changes, and at least once a day. A checkpoint is one JSON line with the chain nonce, the newest event number, the chain head, the time and an HMAC signature from the audit key. The file is created with mode 600 and only appended to. The endpoint receives the same JSON in a POST with a five-second timeout and no redirects, with `Authorization: Bearer <FLUX_AUDIT_WITNESS_TOKEN>` when that is set (16–512 characters), and must answer 2xx. A failed delivery is tried again every 30 seconds and never holds up the workspace. Checkpoints contain no event details, but they show how many events the workspace recorded and when.

Compare the database with each witness log after a restore and regularly from another computer. Export the endpoint's records to a file with one checkpoint per line first. `python -B -m team.audit` works too.

```powershell
python -B team/audit.py --db $db --key-file $keyFile --witness D:\witness\audit.jsonl
```

The command verifies the chain and each checkpoint's signature and reports:

- **Rollback or truncation** when the database ends before an event that a witness saw.
- **Fork** when a witnessed event differs from the database, when two checkpoints of one event differ, or when a checkpoint belongs to another chain because the database was replaced.
- **Rollback** when the witness saw the event number go down between two checkpoints.
- Lines that are malformed or signed with another key, and a witness without any checkpoint for this database.

It exits with 1 when it finds a problem. Checkpoints older than the retained events are counted but cannot be checked. Databases that share a witness need distinct names: set `FLUX_AUDIT_WITNESS_NAME` to up to 64 letters, digits, dots, underscores or hyphens and pass the same `--name`. Hosted workspaces use their slug and the provider log uses `provider`. Someone with the audit key can still sign false checkpoints, and someone who can rewrite a witness can remove lines from it, so keep the key and at least one witness out of reach of the workspace's operators. Tests used local files and an offline endpoint.

## Reports and webhooks

Run `python -B team/reports.py --db $db --out <private-directory> --days 30` with a dedicated folder per workspace. It opens the workspace database read-only and writes a dated JSON report with usage, support response times, ratings, device check-ins and event counts. Use `--watch` for a report on startup and at the next UTC day change. Set `--keep 90` only if you want matching dated report files deleted after 90 days. The default retains all exports. This setting leaves the database untouched.

Optional `--webhook` sends audit events, including details, to the configured `FLUX_WEBHOOK` HTTPS endpoint. Set an independent `FLUX_WEBHOOK_SECRET` of at least 32 random characters. Verify the `X-Flux-Signature` value as `sha256=` plus hex HMAC-SHA256 over the ASCII `X-Flux-Time`, a dot and the exact body bytes. Check timestamp freshness and deduplicate by workspace and event ID. The first run sends existing history. A private cursor advances only after a 2xx response. Use one worker per directory. Watch mode checks every 30 seconds and retries failed delivery. Test with a development receiver before enabling. No external receiver is configured in this release.

## Credential vault

Set `FLUX_VAULT_KEY` to keep shared passwords, SSH keys, API tokens and notes in the workspace for audited checkout. Install `cryptography` in the service environment. Without it, vault operations return 503. Each secret is sealed with AES-256-GCM and bound to its workspace, entry, version and key, so a value copied into the database of another workspace with the same key does not open there. Entries sealed before this binding existed are sealed again once at the next start, and the audit log records `vault entries resealed` with counts only. A value that fails its integrity check stays unreadable. Copies made before then, such as older backups, stay unbound until you replace the key. Names, usernames, targets and notes are stored unencrypted. The key stays outside the database. Store it in a secret manager and back it up separately, because the entries cannot be read without it. The vault changes passwords on other systems only for the [directory accounts](#directory-accounts) you configure.

| Variable | Value |
|---|---|
| `FLUX_VAULT_KEY` | Base64url encoding of 32 random bytes. Generate with `python -c "import secrets; print(secrets.token_urlsafe(32))"` |
| `FLUX_VAULT_OLD_KEYS` | Comma-separated earlier keys. Startup fails while an entry uses a key that is not configured |
| `FLUX_VAULT_LDAP` | Optional JSON object of up to 20 [directories](#directory-accounts) where the service can change passwords. Needs `ldap3` |
| `FLUX_VAULT_LDAP_BASES` | JSON object from directory names to lists of 1–20 base DNs. The service changes only accounts at or below them. Unset, it changes none |

Workspace administrators create and edit entries with `vault-save`. An entry has a name of up to 80 characters, optional username, target and notes of up to 128, 200 and 500 characters, and lists up to 100 members and 50 groups. Workspace administrators, listed members and members of a listed group or a group below it can check it out. Others get the same answer as for a missing entry. A checkout returns the secret for 5–480 minutes, default 60, and records a reason of up to 200 characters and an optional ticket. Exclusive entries, the default, have one holder at a time. With `approval`, the first checkout creates a request that another administrator responsible for the member decides with `vault-approve`. The member then has 15 minutes to check out. Undecided requests lapse after a day. Checkouts with their reasons, decisions, check-ins and expiry are audited without the secret. The vault holds up to 5,000 entries. A secret has 1–16384 bytes, and passwords and API tokens are a single line.

`vault-rotate` stores a new version, either supplied or, for passwords and API tokens, generated with 16–128 characters (default 32) from lower case, upper case, digits and symbols. A generated value is returned once. The earlier version stays sealed and available to workspace administrators until someone confirms with `vault-confirm` that the target system uses the new value. `rotateDays` and `rotateOnCheckin` mark an entry as due. Due is only an indicator. To replace the key, move the current key to `FLUX_VAULT_OLD_KEYS`, set the new one, restart and have the owner run `vault-rekey`, then remove the old key. While the vault is configured the service turns on SQLite secure delete.

The desktop can type a checked-out secret into a remote session with **Type into session…**. It sends the characters as Unicode text input, the same path as typing with the local keyboard layout, and never uses the clipboard. It works only for a single line of up to 1,024 characters, and only in a session with control whose host allows text input, which Windows, macOS and Linux X11 hosts do. With several sessions, the person chooses one. Before anything is typed, `vault-type` checks that the caller still holds the checkout and may see the entry, and records `vault secret typed` with the entry and checkout, without the value. The text goes wherever the cursor is on the other computer.

### Directory accounts

With `FLUX_VAULT_LDAP` the service can change the password of an LDAP or Active Directory account itself. Each directory has a `url`, `ldaps://host` or `ldap://host` with `"starttls": true`, a `kind`, and an optional `ca` file. The server certificate is always verified. `"kind": "ad"` writes `unicodePwd`. `"kind": "ldap"` uses the RFC 3062 password modify operation. With `bindDn` and `passwordEnv`, naming the variable that holds its password, a service account resets the password. Without them, the account changes its own password with the value the vault holds, which follows the directory's password age and history rules. For example `{"corp":{"url":"ldaps://dc1.example.com","kind":"ad","bindDn":"CN=FluxDesk rotation,OU=Service,DC=example,DC=com","passwordEnv":"FLUX_ROTATION_PASSWORD"}}`.

A service account can often reset every password in the directory, a domain administrator's too. So the service changes only accounts that `FLUX_VAULT_LDAP_BASES` allows. It maps directory names to lists of up to 20 base DNs, for example `{"corp":["OU=Service Accounts,DC=example,DC=com"]}`. An account must be one of the bases or lie below one. Names are compared RDN by RDN, without case and without spaces around separators. Names with hex values, quotes, semicolons or angle brackets are refused. Without the setting, or for a directory it does not list, no account can be linked or changed. Saving an entry and each rotation check the account, so narrowing the bases stops rotations of entries that are now outside them. Workspaces hosted by a [provider](#hosting-several-workspaces) cannot change directory passwords. Such a workspace does not start with `FLUX_VAULT_LDAP`.

A password entry names its account with `account`, an object with the `directory` name and the account's `dn`. A workspace administrator runs `vault-rotate-target` with the entry `id` and optional `generate` options, or **Change in directory** under **Vault → Entries** in the console. The service generates the password, seals it in the database, and only then contacts the directory, after releasing the workspace lock. When the directory accepts, the new value becomes the current version in one transaction and the rotation counts as confirmed. When it refuses or cannot be reached, the old password stays current and the sealed value is discarded. If the connection drops after the request was sent, the service tries to sign in with the new password. When that fails too, the old value stays current and the sealed one is kept for the next rotation, which tries both in self-service mode. A failed sign-in counts toward the account's lockout threshold. The audit log records `vault target rotated`, `vault target rotation failed` or `vault target rotation unconfirmed` with the entry and directory, never a password. While a rotation waits for the directory, for up to five minutes, the entry cannot be rotated, deleted or rekeyed. Rotations happen only on request. Due entries are not rotated automatically. `python -B tests/interop/run.py ldap` changes passwords on OpenLDAP 2.6 over LDAPS and StartTLS, by the account itself and by a service account, also when the connection drops during the change. It also checks that accounts outside the base DNs are refused although the service account could reset them. GLAuth has no password modify operation and refuses, and Active Directory has not been tested.

## Recording archive

Set `FLUX_ARCHIVE_DIR` to keep finished recordings on the server. Owners, administrators and members can upload MP4, WebM, AVI, APNG or WAV files up to 64 GiB. Viewers and guests cannot. A client sends `archive-begin`, then sequential `archive-chunk` requests with up to 1 MiB of base64-encoded data each, then `archive-finish`. A chunk can be resent after a lost response. Before keeping a file, the service compares its SHA-256 on disk with the declared digest. It stores the file under a random name in year and month folders. Names, notes and peer labels are search text and never become paths. Each member can have 4 uploads in progress and the workspace 64. An upload needs room in the quota and 64 MiB of free disk space beyond its size and what other open uploads still have to write. Each upload's partial file in the `staging` folder names its declared size, so every workspace and service process that shares the folder counts it. When two uploads begin at the same moment, both may be refused, but not both accepted. An upload idle for an hour is discarded.

| Variable | Value |
|---|---|
| `FLUX_ARCHIVE_DIR` | Existing, writable absolute directory outside the FluxDesk team folder |
| `FLUX_ARCHIVE_DAYS` | Days to keep a recording after archiving, 0–3650. Default 0 keeps everything |
| `FLUX_ARCHIVE_QUOTA_GB` | GiB for stored and in-progress recordings, 1–1048576. Default 100 |
| `FLUX_ARCHIVE_COLLECT=1` | Lets workspace administrators turn on [automatic collection](#automatic-collection) for chosen groups. Off by default |

`archive-search` returns up to 100 recordings by name, notes, peer or owner name. Members see their own, department administrators their department's and workspace administrators all. `archive-link` returns a one-use link to `/archive/download` that expires after five minutes and is lost on restart. Never log its query string. The owner of a recording, a workspace administrator or an administrator who manages the owner can delete it. Administrators can recheck a stored file's digest with `archive-verify`. Workspace administrators place and release a legal hold with a reason. A held recording is exempt from retention and cannot be deleted. Retention runs in the background worker and audits each deletion.

The team console plays recordings with **Play**. It spends one download link, reads the file into the browser's memory, up to 1 GiB, and compares its SHA-256 with the archive record before showing anything. The browser itself plays MP4 and WebM from memory. For AVI, APNG and WAV a small player in `player.js` checks the file's structure strictly and refuses anything it does not expect. Every Motion JPEG picture needs one baseline frame header with the recording's size before the browser decodes it, so a picture cannot claim a larger size than the recording. It draws the Motion JPEG or PNG pictures on a canvas and plays the 16-bit PCM sound with Web Audio, so the console's content security policy only had to allow media from the page's own memory (`media-src blob:`). Only APNG files with whole-picture frames, as FluxDesk writes them, play. Recordings over 1 GiB play only after download. The player was tested with generated recordings and simulated browser objects, and headless Chrome played an AVI written by FluxDesk and refused damaged copies. Other browsers have not been tested yet.

### Automatic collection

With `FLUX_ARCHIVE_COLLECT=1`, a workspace administrator turns collection on or off for a group with `archive-collect`, in the console under **Archive → Collection** or through the API. It covers members of that group and the groups below it whose role can upload. `directory` then reports `collect` for those members. Nothing changes on a desktop until its person turns on **Upload each new recording** under **Recordings**, or a [settings profile](#managed-settings) sets `archiveRecordings`. From then on, the desktop shows the person recording that the workspace keeps recordings, uploads each file it saves while signed in, and marks the upload as automatic. The service refuses automatic uploads from members outside a collected group. Uploads wait in a list that survives restarts. After a failure the desktop waits one minute, doubling up to an hour, and gives up after 12 attempts or a week. `archive-resume` reports how much of an upload arrived, so an interrupted upload continues from there while the service keeps it, for up to an hour without activity. Turning off uploads on the desktop, or collection in the workspace, ends the list, and the files stay on the device. A changed or moved file is not uploaded.

## Calendar synchronization

Set `FLUX_CALDAV` to keep support appointments in CalDAV calendars that you choose. It maps a technician's member ID, or `*` for one shared team calendar, to a collection, for example `{"2":{"url":"https://dav.example.com/calendars/sam/support/","user":"sam","passwordEnv":"FLUX_CALDAV_SAM"}}`. Use up to 100 entries and a separate collection for each. The password stays in the named environment variable and is sent with HTTP Basic authentication over HTTPS. Set `FLUX_PUBLIC_ORIGIN` to the origin that desktops use, because event UIDs match the desktop calendar export. A technician calendar holds the open, assigned tickets of that member, who must be an active owner or administrator. The shared calendar holds every open, assigned ticket.

Each visit becomes a 30-minute UTC event named `FluxDesk support #<ticket>`. Workspace changes are written on the next background run. Each calendar is read every five minutes, and up to 200 events are written per calendar and run. The service sends ETag preconditions, never follows redirects, waits up to 15 seconds and accepts responses up to 2 MiB. After a failure it waits from 2 minutes up to an hour before trying again.

An edit made in a calendar app is applied only when the event stays a single 30-minute visit in UTC, moves to a future time within one year and overlaps no other visit of the technician or requester. Deletions, cancellations, recurrence, other lengths, local time zones, unreadable events and changes on both sides wait in `calsync-conflicts`. An administrator responsible for the ticket keeps the workspace or the calendar version with `calsync-resolve`. A booking is never removed without that decision. `calsync-status` shows each calendar's last run, error and counts, and `calsync-now` runs one calendar at once.

`python -B tests/interop/run.py caldav` checks synchronization against [Radicale](https://radicale.org/) with edits made over plain CalDAV, conflicts, outages and restarts. Other servers have not been tested. Google Calendar needs OAuth, which is not supported.

## Email, public requests and the help widget

Set `FLUX_SMTP_HOST` and `FLUX_SMTP_FROM` to send ticket notifications. Connections always use TLS with certificate verification. Members add an address with `mail-address` and confirm the six-digit code with `mail-verify` within 15 minutes. A code allows five attempts, and a member can request one code a minute and five an hour. Codes are kept only as keyed digests, and the message that carries a code is never written to the database. Only confirmed addresses receive mail. An address can belong to one active member. Revoking a member deletes its address.

| Variable | Value |
|---|---|
| `FLUX_SMTP_HOST`, `FLUX_SMTP_PORT` | Outgoing mail server. Port 587 by default, or 465 with `tls` |
| `FLUX_SMTP_SECURITY` | `starttls` (default) or `tls` |
| `FLUX_SMTP_USER`, `FLUX_SMTP_PASSWORD` | Optional sign-in. Set both or neither |
| `FLUX_SMTP_FROM` | Sender address |
| `FLUX_MAIL_BRAND` | Sender name and subject tag, up to 48 characters without brackets, `#`, `<`, `>` or quotes. Default FluxDesk |
| `FLUX_MAIL_SECRET` | 32 or more characters. Signs the ticket tag in subjects. Required for incoming mail |
| `FLUX_MAIL_TEMPLATES` | Folder with replacement templates |
| `FLUX_IMAP_HOST`, `FLUX_IMAP_PORT`, `FLUX_IMAP_USER`, `FLUX_IMAP_PASSWORD`, `FLUX_IMAP_FOLDER` | IMAPS mailbox for incoming mail. Port 993 and folder INBOX by default. A folder name has ASCII letters, digits, spaces, dots, slashes, hyphens and underscores |
| `FLUX_IMAP_REQUIRE_DMARC=1`, `FLUX_IMAP_AUTHSERV` | Accept only mail that the receiving server, named by its authserv-id, recorded as `dmarc=pass` |

Notifications cover new requests, replies, assignment, appointments with an ICS file that uses the desktop export UIDs, and closure. Depending on the event they go to the requester, the assignee or, without one, up to 10 administrators responsible for the requester. Nobody is notified about their own action. Links use `FLUX_PUBLIC_ORIGIN` when it is an HTTPS origin. Messages wait in an outbox and leave from the background worker, 20 per run. A failed message is retried after one minute, then after doubling delays up to an hour. After 8 failures it is dropped and audited. To change the wording, put `<template>.txt` files of up to 16 KiB in `FLUX_MAIL_TEMPLATES`, with the subject on the first line. The templates are `verify-address`, `public-verify`, `ticket-created`, `ticket-reply`, `ticket-assigned`, `ticket-scheduled`, `ticket-closed` and `test`. They can use `$workspace`, `$ticket`, `$subject`, `$priority`, `$author`, `$message`, `$code`, `$token`, `$when`, `$link` and `$respond`. Check them with `mail-preview` and `mail-test`.

### Incoming mail

With `FLUX_IMAP_HOST`, the background worker reads up to 50 unseen messages per run and marks them as seen. It skips messages over 256 KiB, automatic replies, mailing lists and bulk mail. A message becomes a reply only when its subject carries a valid ticket tag or it answers one of the service's messages from the last 180 days, and only when it comes from the requester, the assignee or another administrator responsible for the ticket. Closed tickets are not reopened. Other mail from a confirmed member address opens a request in that member's name. Mail from unknown senders opens a public request when the help form is enabled and is ignored otherwise. Only the visible text before quoted history or a signature is kept, up to 500 characters. Attachments are not imported.

A From address is easy to forge. Without the DMARC requirement, anyone who forges a confirmed member's address can open requests or post replies in that member's name. Set `FLUX_IMAP_REQUIRE_DMARC=1` and make sure the receiving server removes Authentication-Results headers that arrive with incoming mail.

`python -B tests/interop/run.py mail` checks notifications, templates, replies by email, forged senders and TLS against [GreenMail](https://greenmail-mail-test.github.io/greenmail/). Postfix and Dovecot, Microsoft 365 and Gmail have not been tested. They may require OAuth for IMAP and SMTP, which is not supported.

### Public help form and widget

With `FLUX_PUBLIC_SUPPORT=1`, people without an account can use `/help` at the workspace origin. They send a name and a topic of up to 48 characters each, an email address, a message of up to 500 characters and Normal, High or Low priority. The browser first solves a SHA-256 proof of work. The request becomes an ordinary ticket, shown as Requester in the queue. The requester gets a private link with a bearer that reads and answers only that ticket. The database keeps its SHA-256 digest. Anyone with the link can read and reply, so keep it private. Requesters can reply, see appointments and rate a resolved request once. `FLUX_OPEN_CASES` applies per email address. Workspace administrators and the assignee see the requester's name and address with `intake-requesters`.

| Variable | Value |
|---|---|
| `FLUX_PUBLIC_SUPPORT=1` | Enables `/help` and `/public/v1/` |
| `FLUX_PUBLIC_VERIFY=1` | Opens the ticket only after the emailed code is entered within 15 minutes. Needs outgoing mail |
| `FLUX_PUBLIC_WORK` | Proof-of-work difficulty in bits, 12–24. Default 16 |
| `FLUX_WIDGET_ORIGINS` | Up to 20 comma-separated HTTPS origins that may embed the form. Enables `/widget.js` |

Each client address can fetch 30 challenges and read threads 60 times a minute, send 5 requests an hour and send 10 confirmations, 20 replies and 5 ratings per 10 minutes. The workspace accepts at most 100 public requests an hour. A request counts toward these limits only after its proof of work checks out, so requests without one cannot use them up. Addresses come from WSGI `REMOTE_ADDR`, so behind a proxy that does not replace it all clients share one budget. To embed the form, list your website's origin in `FLUX_WIDGET_ORIGINS` and add the script below to its pages. It adds a button that opens `/help?embed=1` in a sandboxed frame. Only listed origins can frame the form. The form needs an HTTPS origin and Web Crypto.

```html
<script src="https://team.example.com/widget.js" data-label="Get help"></script>
```

## Service desk integrations (ITSM)

Set `FLUX_ITSM` to copy support tickets to ServiceNow, Jira, Zendesk, Freshservice, the professional services automation (PSA) tools ConnectWise PSA, Autotask PSA and HaloPSA, or a signed webhook. Each ticket event queues ordered steps: create the record, add replies as comments, add notes for assignment, appointment times in UTC and ratings, and close it. A ticket without a record gets one at its next event, so earlier tickets are copied when they change. Records carry the subject, priority, requester name, workspace title and messages with author names, up to 4,000 characters per comment. Requester email addresses are not sent.

```json
{"kind":"jira","url":"https://example.atlassian.net","user":"desk@example.com","secretEnv":"FLUX_ITSM_TOKEN","project":"SUP"}
{"kind":"connectwise","url":"https://api-na.myconnectwise.net","user":"example+PublicKey","secretEnv":"FLUX_ITSM_KEY","clientId":"<client ID>","company":"Example","group":"Help Desk","closeStatus":42}
```

| Field | Value |
|---|---|
| `kind` | `servicenow`, `jira`, `zendesk`, `freshservice`, `connectwise`, `autotask`, `halopsa` or `webhook` |
| `url` | HTTPS origin of the service. For ConnectWise PSA, the API host of your site, such as `https://api-na.myconnectwise.net`. For Autotask, the host of the API user's zone, such as `https://webservices2.autotask.net`. For a webhook, the full HTTPS URL without a query |
| `secretEnv` | Name of the variable that holds the password, API token, API key, ConnectWise private key, Autotask API secret or HaloPSA client secret. A webhook secret needs 32 or more characters. An Autotask secret cannot contain spaces |
| `user` | Account for Basic authentication. Required for Jira. Zendesk uses it as `user/token`. Without it ServiceNow and Zendesk send the secret as a bearer token. Freshservice uses the API key alone. ConnectWise PSA takes `companyId+publicKey`, Autotask the API user name and HaloPSA the client ID |
| `project`, `issueType`, `transition` | Jira project key, issue type name or ID (default Task) and an optional numeric transition for closing. Without one, closure is recorded as a comment |
| `group` | ServiceNow assignment group, a numeric Zendesk group, a ConnectWise board, a numeric Autotask queue or a HaloPSA team. For ConnectWise and HaloPSA a number selects by ID and text by name |
| `company` | ConnectWise company ID or identifier, required. Numeric Autotask company ID, required. Numeric HaloPSA client ID, optional |
| `clientId` | ConnectWise client ID from the ConnectWise developer site. Required for ConnectWise |
| `integrationCode` | Autotask API tracking identifier of the API user. Required for Autotask |
| `status`, `noteType`, `publish` | Autotask picklist values for the status of new tickets, the note type and the note visibility. Required for Autotask |
| `closeStatus` | Numeric status set when a ticket closes in FluxDesk: a ConnectWise board status ID, the Autotask value of Complete or a HaloPSA status ID. Without it, closure is recorded as a note |
| `dueHours` | Hours from delivery until a new Autotask ticket is due. Default 24. `0` leaves the due date to the ticket category |
| `ticketType`, `outcome` | Numeric HaloPSA ticket type of new tickets and the outcome name of HaloPSA notes. Both optional |
| `auth`, `tenant`, `scope` | HaloPSA authorisation server, default `url` with `/auth`, the tenant of a hosted instance and the requested scopes, default `all` |
| `requester` | Freshservice requester email for new tickets. Required for Freshservice |
| `public` | `true` makes comments public. Default internal notes. ConnectWise then writes discussion notes instead of internal analysis notes, and HaloPSA notes are not hidden from the user. Autotask uses `publish` instead |
| `closeCode` | ServiceNow close code. Default `Solved (Permanently)` |
| `priorities` | Map from Urgent, High, Normal and Low to service values. ServiceNow takes `urgency/impact`, default `1/1`, `1/2`, `2/2` and `3/3`. Zendesk and Freshservice have defaults. Jira, ConnectWise and HaloPSA set a priority only when mapped. ConnectWise, Autotask and HaloPSA take numeric priority IDs, and Autotask needs all four |
| `poll` | `true` checks linked records and closes the FluxDesk ticket when the record is resolved there. Not for webhooks. Autotask and HaloPSA need `closeStatus` |

The background worker delivers steps for up to 20 tickets per run, in order per ticket. A failed step holds back that ticket's later steps and is retried after 30 seconds, then after doubling delays up to an hour, until it succeeds. Requests never follow redirects, wait up to 15 seconds and read at most 1 MiB. Polling checks up to 20 open records per run, each at most every five minutes. Resolved means ServiceNow state 6, 7 or 8, a Jira status in the done category, Zendesk solved or closed, Freshservice status 4 or 5, a ConnectWise ticket with `closedFlag` set, or an Autotask or HaloPSA ticket in `closeStatus`. Such a ticket closes in FluxDesk, is audited as closed in ITSM and is not sent back. A webhook receives a JSON object with `workspace`, `event`, `ticket` and `data`, signed like [report webhooks](#reports-and-webhooks). Workspace administrators see the queue, recent links and last error with `itsm-status` and make waiting steps due now with `itsm-retry`. A workspace administrator links a ticket to an existing record with `itsm-link`, which skips creation. FluxDesk writes to linked records with its own credential. So only records that FluxDesk created for this workspace at the configured URL can be linked, such as the record of a duplicate ticket. For ConnectWise, Autotask and a HaloPSA tenant, the record must also come from the same company, API user or tenant, because one API host serves many accounts. Records made in the service by other means cannot be linked, and department administrators cannot link at all. A link made while delivery creates a record for the same ticket is kept. The adapters were tested with recorded requests and answers, not against the services themselves.

The PSA adapters use the vendors' REST APIs. ConnectWise PSA is reached at `/v4_6_release/apis/3.0` with Basic authentication and a `clientId` header. Autotask is reached at `/ATServicesRest/V1.0` with the `ApiIntegrationCode`, `UserName` and `Secret` headers. HaloPSA is reached at `/api` with a bearer token from the OAuth client credentials grant at the `auth` URL. FluxDesk keeps that token in memory until shortly before it expires and replaces a refused token once. New tickets get the subject as summary or title and the request text as initial description, description or details. Replies, assignments, appointments and ratings become ConnectWise ticket notes, Autotask ticket notes titled FluxDesk or HaloPSA actions. Closing sets the ticket to `closeStatus`. Statuses, note types and priorities are picklists that differ between accounts, so the settings take their numeric values from your account. ConnectWise lists them at `/service/boards/{id}/statuses` and `/service/priorities`. Autotask lists them at `/ATServicesRest/V1.0/Tickets/entityInformation/fields` and `/ATServicesRest/V1.0/TicketNotes/entityInformation/fields`, and `https://webservices.autotask.net/ATServicesRest/V1.0/ZoneInformation?user=` with the API user name returns the zone host. FluxDesk shows PSA records by ticket ID, without a link to their web page. Every answer is checked: a new ticket needs a numeric ID, a polled ticket must be the one asked for, and a token must be printable ASCII with a positive lifetime. The PSA adapters ran only against a local test server with answers built from the vendors' published API schemas, never against ConnectWise, Autotask or HaloPSA.

## Device fleet, compliance and alerts

Enrolled devices can send detailed reports with `fleet-report`: hardware, update status, security settings and installed software. The signed-in owner of the enrolled device sends them, so they are self-reported and cannot attest a device. A report replaces the sections it contains and counts as a check-in. Each device can report once every 10 seconds, with up to 2 MiB and 3,000 software entries. A section older than seven days counts as missing. Members see their own devices with `fleet-devices` and `fleet-device`. Administrators see the devices of members they oversee and search installed software with `fleet-software`, up to 500 matches. Reports and the fleet policy need no setting. Removing a device or revoking its owner deletes its reports, software list and alerts.

Workspace administrators replace the policy with `fleet-policy`. Omitted fields take their defaults, which check only staleness and, with `FLUX_VPN_NETWORKS`, the reported VPN state.

| Field | Check |
|---|---|
| `minimumVersions` | Up to 32 platform prefixes with a dotted minimum version, such as `{"Windows":"10.0.22631"}`. The longest prefix of the device platform or reported OS applies |
| `requireFirewall`, `requireEncryption`, `requireScreenLock`, `requireAntivirus` | The feature must be reported as on |
| `maxUpdateAgeDays` | Days since the last installed update. 0 turns it off |
| `maxPending` | Pending updates allowed. -1 turns it off |
| `blockedSoftware`, `requiredSoftware` | Up to 100 names each, matched without case within installed names |
| `vpnNetworks` | Up to 32 CIDRs. A device that reports its VPN as off is flagged |
| `staleMinutes` | Minutes without a check-in before a device is stale, 1–10080. Default 10 |

Two settings check the recipient when it claims a share. `FLUX_VPN_NETWORKS` lists up to 64 CIDRs, and the claim must come from one of them by WSGI `REMOTE_ADDR`. `FLUX_REQUIRE_COMPLIANT=1` requires the claim to name the `installation` of the recipient's enrolled device, which must have sent a report and show no compliance issue. It also applies the policy's `vpnNetworks` when `FLUX_VPN_NETWORKS` is unset. A refusal names up to three issues. These checks use self-reported data and the request address. They do not attest a device and do not apply to hosts or browser guests.

Alerts are off until `FLUX_FLEET_ALERTS=1` is set. Then the background worker opens one alert per device and condition for each compliance issue of a reporting device and for low disk space from health reporting. It resolves the alert when the condition clears. Openings and resolutions are audited. An administrator can resolve an alert with `fleet-resolve` and a note. It then stays quiet until the condition clears and returns. To deliver alerts, set `FLUX_ALERT_WEBHOOK` to an HTTPS URL and `FLUX_ALERT_SECRET` to 32 or more random characters. Openings and resolutions go out in batches of up to 100, signed like report webhooks, without redirects. Delivery resumes after the last acknowledged event. A new URL first receives the existing alert history.

### Vulnerability reports and patches

Set `FLUX_VULNS=1` to match the software and system versions that devices report against vulnerability advisories. List up to eight sources in `FLUX_VULN_FEEDS`, separated by commas: local files or HTTPS URLs without a query. The background worker reads them outside the workspace lock. It checks a file every 30 seconds and reads it again when it changes. It fetches a URL every `FLUX_VULN_REFRESH_HOURS` (1–168, default 24) with `If-None-Match`, a 20-second network timeout, 60 seconds in total, no redirects and at most `FLUX_VULN_MAX_MB` (1–256, default 32). A failed read keeps the previous advisories, shows the error with the feed and is retried with growing delays. Workspace administrators can ask for an early check with `vuln-refresh`, at most once a minute. Feed status shows only the host of a URL or the name of a file.

A source holds OSV JSON, as one entry, a list or `{"vulns":[...]}`, or a simple advisory list:

```json
{"advisories":[{"id":"ACME-2026-01","software":"Example Viewer","introduced":"4.0","fixed":"4.2.1","severity":"high",
  "summary":"Remote code execution in the viewer","aliases":["CVE-2026-0001"],"url":"https://vendor.example/advisory"},
 {"id":"ACME-2026-02","os":"macOS","fixed":"14.6.1","severity":"critical"}]}
```

A simple advisory names `software` or `os`, and `fixed`, `lastAffected`, `introduced` or a list of `versions`. A source holds up to 20,000 advisories and 200,000 affected packages. Malformed and withdrawn advisories are skipped and counted. OSV `GIT` ranges are ignored because commits cannot be compared with installed versions. `SEMVER` ranges use Semantic Versioning precedence. `ECOSYSTEM` ranges and the simple list compare dotted versions: numbers numerically, a Debian epoch first, `~` and words such as `alpha`, `beta` or `rc` before the release, and a trailing letter such as `1.1.1w` after it. An OSV package of the ecosystem `OS`, or a simple advisory with `os`, matches the reported operating system name and version. Other names match an installed program of the same name, or one whose name continues with a space or punctuation, without case, so `Mozilla Firefox` matches `Mozilla Firefox (x64 en-US)`. Severity comes from a CVSS 3 vector, a database severity label or the simple list. An advisory without one is `unknown`.

Findings follow a report or a feed change within about 30 seconds, up to 2,000 per device. `vuln-findings` lists them, optionally for one `device` or from a minimum `severity`: administrators see the devices they oversee and members their own. With `FLUX_FLEET_ALERTS=1`, each device opens one `vulnerability` alert per affected program at or above `FLUX_VULN_ALERT_SEVERITY` (`low`, `medium`, `high` or `critical`, default `high`). Unknown severity counts as high. A finding is only as good as the advisory and the self-reported inventory. Vendors name products and number versions differently, so expect missed and extra matches and check a finding before acting on it.

Limits keep a large or hostile feed from exhausting memory or stalling the workspace. The matching index takes at most twice `FLUX_VULN_MAX_MB` of memory. One product name keeps advisories worth up to 50,000 comparisons for each installed program: one for each affected entry and one for each range bound. Listed versions are stored as hashes and cost one lookup per entry. Advisories beyond these limits are left out of matching. `vuln-status` shows how many in `dropped` and names up to 20 products in `droppedProducts`. Matching runs outside the workspace lock. A device takes at most 2,000,000 comparisons. A device that needs more keeps the findings found so far and counts in `incomplete`. Each background run stops after 2,000,000 comparisons, and the next run continues with the remaining devices.

The patch catalogue maps software to a minimum version. Workspace administrators replace it with `patch-catalog` and a `catalog` of up to 500 entries:

```json
{"catalog":[{"id":"viewer-windows","software":"Example Viewer","minimum":"4.2.1","platforms":["windows"],
  "fix":"viewer-upgrade","severity":"high"}]}
```

`platforms` defaults to all three and `severity` to `medium`. A device with that software below the minimum gets a finding and, with alerts on, an `outdated` alert, whatever its severity. `fix` names a script, package or workflow of the [signed job library](#background-jobs). With `FLUX_JOBS=1`, `patch-run` with the entry `id` queues the fix like `jobs-run` for the devices below the minimum that the administrator oversees, or for the chosen `devices`. Only devices whose owners allow maintenance receive it, approval rules apply, and each device checks the library signature before it installs anything. To act on a feed finding, add a catalogue entry with the fixed version as its minimum. The console shows findings, the catalogue and the feeds under **Fleet**.

Mobile device management is out of scope. FluxDesk does not enroll phones or tablets, push configuration profiles, lock or wipe devices, and findings cover only desktops that send fleet reports.

## Managed settings

Workspace administrators define up to 200 settings profiles with `rollout-save` and assign them to groups or enrolled devices with `rollout-assign`. A device assignment wins over the nearest group of its owner, then a profile named Default. A desktop that supports profiles reads its effective profile with `rollout-settings` and reports the applied version with `rollout-applied`. Administrators compare expected and applied versions with `rollout-status`. The version is the SHA-256 of the profile's canonical JSON. Unknown keys are refused. A modified client can ignore a profile, so treat profiles as configuration management, not as a security boundary. For machine policy on Windows, use the Group Policy template under [Deployment controls](#deployment-controls).

| Key | Value | On the desktop |
|---|---|---|
| `allowInternet` | `true` or `false` | **Settings → Connection → Connect over the internet** |
| `history` | `true` or `false` | **Save the last 500 events** in **History** |
| `recordingIndex` | `true` or `false` | **Index the last 500 new recordings** in **Recordings** |
| `recordSessions` | `true` or `false` | **Record every session** in **Settings → Recording**, where the other computer allows it |
| `archiveRecordings` | `true` or `false` | Agreement to upload new recordings when the workspace [collects them](#recording-archive) |
| `fleetReports` | `true` or `false` | Hardware, software, update and security reports in **Teams → Devices** |
| `savedAccess` | `true` or `false` | A locked `false` turns off **Always let this computer in** and stops answering saved devices, also before sign-in on Windows |
| `fileSharing` | `true` or `false` | A locked `false` turns off file sharing and folder drives in sessions, as host and as viewer |
| `clipboardSync` | `true` or `false` | A locked `false` turns off the clipboard tools in sessions and clipboard sharing in the VNC viewer |
| `personal` | `true` or `false` | A locked `false` removes the Personal workspace. The desktop then signs in only to this workspace, like the `WorkspaceOrigin` policy |
| `relays` | Up to eight HTTPS relay origins without a path | Relays for internet connections, from the next start of the app |
| `invitationMinutes` | 1–10 | Invitation lifetime in **Session options** |
| `watermark` | Up to 48 characters | Watermark in **Session options** |
| `jobs` | `off`, `diagnostics` or `maintenance` | The kinds of job the device runs. The server also caps [background jobs](#background-jobs) with it |
| `locked` | Keys of this profile | Disabled on the desktop with the tip **Set by your workspace.** |

The desktop applies its profile when the device is enrolled and checks again every 15 minutes while it checks in. It checks each value again and reports what it cannot use as an error with the applied version. Unlocked values are defaults. They apply once per profile version, and people can change them afterwards. Locked values are applied at every check. `savedAccess`, `fileSharing`, `clipboardSync` and `personal` only permit what a person still chooses for each share or device, so only a locked `false` changes them. Changes reach open windows without a restart and apply to the next share or connection. An open session keeps what was allowed when it started. Relays are the exception: the transport reads them when the app starts, and a relay list set on the computer with `FLUXDESK_RELAY_URL` wins and is reported. The profile and its locks stay after sign-out, so a locked `personal` keeps applying. Removing the device's own listing in **Teams → Devices** while it checks in ends the profile on that device. That view also shows the profile name, version and locked keys.

## Background jobs

Set `FLUX_JOBS=1` to let administrators run diagnostics, maintenance scripts, [software packages and workflows](#software-packages-and-workflows) on enrolled devices whose owners opt in. The owner enrolls from that device with `jobs-enroll` and chooses `diagnostics` or `maintenance`. The response contains a device key, shown once and stored as a SHA-256 digest, and the library public key. The desktop keeps the device key in the [operating system's credential store](desktop.md#personal-and-teams). Device routes accept `Authorization: Device <key>` without a workspace sign-in. The key stops working when the device listing is removed, the owner's membership ends or the owner's workspace key is rotated or revoked. Pinned device certificates apply to these routes too. A device can lower its consent or leave at any time. The service validates and records jobs. It never runs them itself.

Administrators queue a job for up to 500 devices, or for the devices of a group and the groups below it, with `jobs-run`, optionally up to 30 days later. A device is skipped when it lacks job enrollment, its owner is inactive, its consent or the `jobs` value of its [settings profile](#managed-settings) is too low, the platform does not match or 50 runs already wait. With `FLUX_JOB_APPROVAL=1`, maintenance jobs wait until another administrator approves them with `jobs-approve`. At delivery the service checks again that the creator and approver still oversee the owner, that consent allows the job and that the library entry is unchanged. Undelivered runs expire after seven days. A delivered run fails if no result arrives within its timeout plus 10 minutes. Results keep up to 64 KiB of output and 2 KiB of error text for 90 days. Six built-in diagnostics run code that ships with FluxDesk: `builtin:system`, `builtin:disks`, `builtin:network`, `builtin:software`, `builtin:processes` and `builtin:updates`.

Other scripts come from a library folder. Set `FLUX_JOB_LIBRARY` to the folder and `FLUX_JOB_PUBLIC_KEY` to an Ed25519 public key file in PEM form. Devices receive the public key when they enroll. The folder holds `manifest.json`, its detached signature `manifest.json.sig` and the payload files. Devices fetch them from `/device/v1/library`, `/device/v1/library.sig` and `/device/v1/file?name=<file>`, check the signature over the exact manifest bytes and each payload digest, and refuse an unsigned library. The service checks the manifest format and payload digests and rereads the folder when it changes, but it does not check the signature. Keep the private key offline.

```json
{"entries":[{"id":"clear-spooler","title":"Clear the print spooler","kind":"maintenance","platforms":["windows"],
  "file":"clear-spooler.ps1","sha256":"<64 lowercase hex digits>","interpreter":"powershell","timeout":120,
  "args":{"printer":{"type":"string","max":64}}}]}
```

The manifest lists up to 500 entries. An `id` has 1–64 lowercase letters, digits, dots, underscores or hyphens and starts with a letter or digit. `kind` is `diagnostic` or `maintenance`, `platforms` lists `windows`, `macos` or `linux`, `interpreter` is `powershell`, `sh`, `zsh` or `bash` and `timeout` is 1–3600 seconds. Up to 16 `args` have a `type` of `string`, `integer` or `boolean`, an optional `max` and, for strings, up to 32 `choices`. String values are limited to 256 characters unless `max` sets up to 4096. A payload is at most 16 MiB, all payloads together 256 MiB and the manifest 1 MiB. Sign with OpenSSL 3.0 or later. The last command verifies the signature.

```powershell
openssl genpkey -algorithm ed25519 -out library-signing.pem
openssl pkey -in library-signing.pem -pubout -out library-public.pem
openssl pkeyutl -sign -inkey library-signing.pem -rawin -in manifest.json -out manifest.json.sig
openssl pkeyutl -verify -pubin -inkey library-public.pem -rawin -in manifest.json -sigfile manifest.json.sig
```

The signature is the raw 64-byte Ed25519 signature. Sign again after every manifest change. Take each `sha256` from `openssl dgst -sha256 <file>`.

### Software packages and workflows

The same signed manifest can list up to 500 `packages` and 500 `workflows` next to `entries`. Their IDs share one namespace with the scripts. A library with only packages or workflows can leave out `entries`.

```json
{"packages":[{"id":"firefox","title":"Firefox","manager":"winget","package":"Mozilla.Firefox","action":"upgrade","timeout":900},
   {"id":"agent","title":"Agent","manager":"pkg","file":"agent.pkg","sha256":"<64 lowercase hex digits>","timeout":900,"approval":true}],
 "workflows":[{"id":"onboard","title":"Set up a new PC","onFailure":"stop",
   "steps":[{"job":"builtin:system"},{"job":"clear-spooler","args":{"printer":"Office"}},{"job":"firefox"}]}]}
```

| `manager` | Platform | Runs |
|---|---|---|
| `winget` | Windows | `winget install` or `upgrade --id <package> --exact --silent`, with an optional `source` of `winget` or `msstore` |
| `msi` | Windows | `msiexec /i <file> /qn /norestart` for an `.msi` `file` with its `sha256` |
| `pkg` | macOS | `installer -pkg <file> -target /` for a `.pkg` `file` with its `sha256` |
| `brew` | macOS | `brew install` or `upgrade` of a formula, or of a cask with `"cask":true` |
| `apt` | Linux | `apt-get update`, then `apt-get install -y`, with `--only-upgrade` for `upgrade` |
| `dnf` | Linux | `dnf install` or `upgrade -y` |
| `flatpak` | Linux | `flatpak install` of an application ID from `remote`, or `flatpak update` |

`action` is `install`, the default, or `upgrade`. `msi` and `pkg` only install. Package names start with a letter or digit and follow each manager's naming rules, so a name can never become an option. `timeout` is 1–7200 seconds and covers the download and every command. Installer files may be up to 2 GiB each and 16 GiB together. Requests never read payload files. The service hashes the library on startup, and afterwards the background worker hashes new and changed files outside the workspace lock. A file is hashed again only when it changes. Until the worker has hashed a file, entries that use it are not offered and `jobs-catalog` reports them as not hashed yet. Queued runs of them stay in the queue and are delivered once the file is hashed, if the job is unchanged. Otherwise they are cancelled, and runs that keep waiting expire after seven days like any other. A file that changes while it is read, such as an installer still being copied, is read again on the next run. A package always counts as maintenance. It installs the newest version that the device's manager offers, or the signed file. `"approval":true` on a script, package or workflow requires another administrator's approval even without `FLUX_JOB_APPROVAL`.

A workflow runs 1–20 steps in order on one device. A step names a built-in diagnostic, a script with fixed `args` or a package, never another workflow. All steps must share a platform. A workflow of diagnostics is a diagnostic, any other is maintenance. Its timeout is the sum of its steps, at most four hours. With `onFailure` `stop`, the default, the steps after a failure are reported as `skipped`. With `continue` they still run. The result keeps each step's status, exit code, times, up to 16 KiB of output and 2 KiB of error text. `jobs-output` returns the steps and `jobs-runs` lists their status. A changed step changes the workflow, so runs queued before the change are not delivered.

The device takes a package or workflow only from the verified manifest. It checks each package name, file and digest again, streams installer files into a private temporary folder while hashing them, and runs every command without a shell. On macOS and Linux, `pkg`, `apt` and `dnf` need root. When FluxDesk runs as a normal user they run through `sudo -n`, which never asks for a password and fails unless an administrator allowed exactly those commands in sudoers. Keep `DEBIAN_FRONTEND` in sudo's `env_keep` for `apt`. Homebrew refuses to run as root. Flatpak installs for the current user, or for the system when FluxDesk runs as root. FluxDesk does not elevate Windows installers, so one that needs administrator rights fails unless FluxDesk already has them. Earlier desktop versions refuse packages and workflows. Packaging has been tested with fake package tools on macOS only. Real package managers and the Windows and Linux runners still need testing.

## Optional language model

Set `FLUX_AI_URL` to the base URL of an OpenAI-compatible API that you run, such as `http://127.0.0.1:8080/v1`, and `FLUX_AI_MODEL` to the model name. The service posts to `<url>/chat/completions` without redirects, and never through a proxy for local addresses. The host must be loopback, a private address or `localhost` unless `FLUX_AI_ALLOW_REMOTE=1` permits an HTTPS endpoint elsewhere. Ticket text goes only to that endpoint. Nothing generated is posted or sent automatically.

| Variable | Value |
|---|---|
| `FLUX_AI_URL`, `FLUX_AI_MODEL` | API base URL of up to 512 characters and model name |
| `FLUX_AI_KEY_ENV` | Name of the variable that holds a bearer key, if the API needs one |
| `FLUX_AI_ALLOW_REMOTE=1` | Allows an HTTPS endpoint outside this computer and the private network |
| `FLUX_AI_TIMEOUT` | Seconds per request, 5–300. Default 60 |
| `FLUX_AI_MAX_TOKENS` | Tokens per answer, 50–4000. Default 400 |
| `FLUX_AI_GUIDES` | Folder with `desktop.md` and `teams.md`. Defaults to the bundled guides |

`assistant-summary` summarizes a ticket for its requester or a responsible administrator, using the first message and the newest ones within 24,000 characters. Results are cached per ticket and reply count while the service runs. `assistant-draft` writes one reply of up to 500 characters for a responsible administrator, following an optional note of up to 200 characters. The administrator edits it and sends it with `reply`. `assistant-ask` answers a question of up to 300 characters from guide passages and names the sections. Without a model, or when it fails, it returns the three most relevant passages. The desktop's Help window offers **Ask the workspace assistant** while it is signed in to a workspace with a model. It sends only the question in the search field, and only on that click, and shows the answer as text with links to the cited sections of the bundled guides. Each member can make 10 model requests a minute. The audit log records each use without the text. The prompts tell the model to treat ticket text as data, but text in a ticket can still mislead it. Review every summary and draft.

## Workspace branding

Set `FLUX_BRAND_NAME`, `FLUX_BRAND_ACCENT` and `FLUX_BRAND_LOGO` to show your name, color and logo on the console, support portal, help form and guest viewer. The name has 1–40 characters without `<`, `>`, `&`, quotes, backticks or backslashes. The accent is a `#rrggbb` color, and text on it switches between dark and white for contrast. The logo is an absolute path to a PNG or SVG of at most 256 KiB. An SVG must not contain a document type declaration and is served with a sandboxing Content-Security-Policy. The pages read `/brand.css`, `/brand.json`, `/brand-logo` and `/brand.js` and keep the FluxDesk defaults when these settings are unset. The AGPL notice and the source link in the page footers stay. Restart to apply changes. Mail uses `FLUX_MAIL_BRAND` instead.

## Hosting several workspaces

`team/provider.py` serves several workspaces from one process. Each has its own SQLite database in a private provider directory, its own keys, sign-ins and audit log, and its own background worker. The Host header selects the workspace: `<slug>.<FLUX_PROVIDER_DOMAIN>` or a host listed in `FLUX_PROVIDER_HOSTS`. Provider operators use the bare domain. Each workspace needs its own host name because desktops need an origin without a path. Forward the original Host header from the proxy and serve a certificate for every name.

```powershell
$root = Join-Path $env:LOCALAPPDATA 'fluxdesk-provider'
$env:FLUX_PROVIDER_DOMAIN = 'desk.example.com'
python -B team/provider.py --root $root --init "Hosting" --owner "Operator"
python -B team/provider.py --root $root --serve --port 8746
```

Initialization prints the operator key once. `--enable-totp`, `--disable-totp` and `--seal-audit` work as for a workspace. Like the workspace test server, `--serve` binds only to loopback and has the same connection limits. For Waitress, construct `Provider(root)`, call its `serve()` method to open the active workspaces and start their workers, and serve its `application`.

Operators call `POST /provider/v1/<operation>` on the bare domain with a bearer, as in the workspace API: `login`, `logout`, `tenants` for usage, `events` for the 500 newest provider events, `tenant-create` with a `slug` of 3–32 lowercase letters, digits or hyphens, a `title` and an `owner`, which returns the owner key once, `tenant-limits` with `seats` (1–1000), `devices` (1–2000) and `concurrency` (1–3000), `tenant-suspend` with boolean `suspended` and `tenant-export` for a 30-day report. Suspension ends shares and sign-ins, stops background work and answers requests with 503. `tenants` also returns the provider `title`, the `operator` name, open requests and the time of the last event of each workspace, and any running inspection.

The operator console at `https://<FLUX_PROVIDER_DOMAIN>/` uses this API with the same content security policy as the workspace console. It lists every workspace with its state, address, limits, members, devices, shares, approvals in 30 days, open requests and last activity, shows the newest provider events and lets operators suspend, resume and change limits. Operator keys and sessions are separate from workspace identities. They never sign in to a workspace, and workspace keys and sessions never work on the provider domain. `FLUX_PROVIDER_NETWORKS` restricts the console as well as the API. Shares are counted only for workspaces opened since the provider started.

`FLUX_PROVIDER_INSPECT_MINUTES` (1–240, off by default) lets an operator look at one workspace's support queue and devices for that many minutes, read-only. `tenant-inspect` takes the `slug` and a `reason` of up to 200 characters. The inspection belongs to that operator sign-in. It ends when the time runs out, with `tenant-inspect-end` or at sign-out, and a new one ends the previous one. While it runs, `tenant-support` returns the 100 newest open requests without conversations or the addresses of public requesters, and `tenant-devices` returns the 500 most recently seen devices. The workspace's own audit log records the start with the operator's name, end time and reason, each view and an early end, as system events that its owner and workspace administrators see. It records them before the provider log does, and if it cannot, nothing is shown. Suspended workspaces can be inspected. An inspection cannot change a workspace.

| Variable | Value |
|---|---|
| `FLUX_PROVIDER_DIR` | Directory for `provider.sqlite` and each `<slug>.sqlite` when `--root` is not given |
| `FLUX_PROVIDER_DOMAIN` | DNS name of the provider. Required to serve |
| `FLUX_PROVIDER_HOSTS` | JSON mapping from up to 1,000 custom host names to slugs |
| `FLUX_PROVIDER_NETWORKS` | Comma-separated CIDRs allowed to reach the provider API by WSGI `REMOTE_ADDR` |
| `FLUX_PROVIDER_AUDIT_SECRET` or `FLUX_PROVIDER_AUDIT_KEY_FILE`, `FLUX_PROVIDER_AUDIT_DAYS` | Audit integrity and retention for `provider.sqlite` |
| `FLUX_PROVIDER_AUDIT_WITNESS_FILE`, `FLUX_PROVIDER_AUDIT_WITNESS_URL`, `FLUX_PROVIDER_AUDIT_WITNESS_TOKEN`, `FLUX_PROVIDER_AUDIT_CHECKPOINT_MINUTES` | [Checkpoints](#audit-checkpoints) of the provider log, named `provider`. `serve()` starts their worker |
| `FLUX_PROVIDER_INSPECT_MINUTES` | Length of a read-only inspection, 1–240 minutes. Unset or 0 turns inspection off |
| `FLUX_PROVIDER_TENANT_SETTINGS` | JSON object from slugs to the sign-in and directory settings of that workspace alone |

Workspaces share every other environment setting, except those for sign-in and directories. Each gets its own `FLUX_PUBLIC_ORIGIN` and its own seat, device and concurrency limits, with `FLUX_SEATS`, `FLUX_DEVICES` and `FLUX_CONCURRENCY` as defaults for new workspaces. Settings that name member IDs, hardware, a mailbox or an external record space, such as `FLUX_CALDAV`, `FLUX_DEVICE_CERTS`, `FLUX_WAKE_TARGETS`, `FLUX_IMAP_HOST` and `FLUX_ITSM`, would apply to every workspace. Leave them unset here. `FLUX_ARCHIVE_DIR` and `FLUX_VAULT_KEY` are shared too. So are `FLUX_AUDIT_SECRET` and the audit witness settings, and each workspace names its checkpoints with its slug. Free space for recordings counts the open uploads of every workspace. A vault value copied into another workspace's database does not open there. Operators of the host and the proxy can read every workspace.

Sign-in and directory settings name the operator's own accounts, and with JIT they would let those accounts into every workspace. So no workspace gets `FLUX_OIDC_*`, `FLUX_SCIM_*`, `FLUX_SAML_*`, `FLUX_LDAP_*` or `FLUX_VAULT_LDAP*` settings from the environment. `FLUX_PROVIDER_TENANT_SETTINGS` gives one workspace its own `FLUX_OIDC_*`, `FLUX_SCIM_*`, `FLUX_SAML_*` and `FLUX_LDAP_*` settings, for example `{"alpha":{"FLUX_OIDC_PROVIDERS":"/etc/fluxdesk/alpha-oidc.json"}}`. Values are strings, as in the environment. A variable that such a setting names, such as the one in `FLUX_LDAP_BIND_PASSWORD_ENV`, comes from the shared environment. Any other setting, or an invalid slug, prevents startup. Hosted workspaces cannot change directory passwords, so `FLUX_VAULT_LDAP` is not allowed there.

## Version 1 JSON API

Use `POST /v1/<operation>`, `Content-Type: application/json` and `Authorization: Bearer <credential>`. Send an object, at most 4096 bytes except for `web-frame`, `web-chunk`, `web-part`, `web-clip`, `web-paste` and `web-sound` of [browser guests](#external-browser-viewing), `rollout-save` and `rollout-assign` (16 KiB) and the [larger operations](#multi-computer-deployment) of optional features. Use the private workspace key only for login. Desktop operations require the returned session token. Browser guests have separate one-use and viewing credentials. Failures include an `error` string, with 400 for malformed requests, 401 for expired credentials, 403 for forbidden actions, 409 for conflicting state, 410 for withdrawn sessions and 429 for throttling. Optional features also answer 404 when they are off or a record is outside your view, 413 for oversized requests, 502 when a test message fails, 503 when a package or another service is unavailable and 507 when the archive disk lacks space. Avoid blind retries of write operations.

| Operation | Request and result |
|---|---|
| `login`, `logout` | Supply optional string `code` to login, receive `session`. Logout takes an empty object |
| `directory` | Returns workspace title, current ID, visible members, policy, sessions, inbox and up to 100 open and 100 closed requests. Also updates the last check-in. `department` names the caller's department and `features` reports each enabled optional feature |
| `issue` | Send `name`, `team`, `role` and integer `days`. Zero means no expiry for non-guests. Returns `id` and `key` once. The owner can add `scope` for an administrator's [department](#departments) |
| `update`, `rotate`, `revoke` | Supply numeric member `id`. Update also needs role, team and days and accepts `scope`. Rotation returns a new key |
| `policy` | Owner sends the complete policy object. Fields are `allow`, `watermark`, `lan`, `duration`, `idle`, `displays`, `start`, `end`. Times are minutes for duration and idle and hours UTC for the daily half-open window. For overnight access a single wrapping window is unsupported |
| `publish` | Host sends viewer ID, one-use `link`, permission `flags`, `displays`, `ttl` in seconds and current `policy`. Receives a session ID. Use the desktop for this workflow. An answer to an [unattended](#unattended-support) request adds its ID as `unattended`, with a `ttl` of at most 120 |
| `claim`, `approve`, `lease`, `end` | Require session `id`. Only the recipient can claim once. If stepUp is true supply a fresh code. A claim names the device `installation` when [admission](#device-fleet-compliance-and-alerts) requires a compliant device. Host approval and refresh return lease `seconds`. For an unattended share they also return `claimer` with its `id`, `name` and `team`, and the claim needs a code when the unattended policy requires one. A participant or admin may end the share |
| `web-create`, `web-poll`, `web-approve`, `web-frame` | Host controls for browser guest viewing. The host retains the encryption key locally. Poll and frame replies carry the granted `allow` bits, queued guest `input`, the `listen` codec and `incoming` and `outgoing` file states |
| `web-allow`, `web-clip`, `web-sound`, `web-offer`, `web-chunk`, `web-accept` | Host grants and data after approval. `web-allow` takes booleans `control`, `sound` and `files`. `web-clip` has a growing `seq` and sealed `data` on what was copied at the host. The next `web-read` returns the latest as `clip`. A sound piece has a growing `seq` and sealed `data`. A file offer has the next `file` number, its `size` and sealed `meta`, or `cancel`. A chunk has `file`, `index` and sealed `data`. `web-accept` decides on the guest's `file` with boolean `accept` |
| `web-claim`, `web-read`, `web-leave` | One-use guest token for claim. The returned viewing credential reads or leaves this guest session. `web-read` takes `after` and, while listening, `heard` and `codec` (`opus` or `pcm`) |
| `web-input`, `web-paste`, `web-upload`, `web-part`, `web-receive` | Guest data where the host allows it: sealed input batches with a growing `seq`, `web-paste` for one key with the text it pastes in the same numbering, and files the same way as the host's offers, chunks and decisions |
| `messages`, `message` | Numeric `member` and, when sending, a single-line `message` of at most 500 characters |
| `wake` | Configured `target` alias. A success response indicates packet transmission |
| `request`, `take`, `assign`, `close` | Supply a short `subject` and optional `priority` for requests. Other operations require ticket `id`. Assign also needs the administrator's `member` ID |
| `conversation`, `reply`, `schedule`, `survey` | Send ticket `id`. Reply needs `message`, schedule needs Unix `when`, optional integer `weeks` (1–12), or 0 for `when` to clear, survey needs integer `rating` from 1 to 5. For reviewed calendar edits send `schedule` with only `id`, `previous` and `bookings`. Both arrays contain 1–12 ascending Unix timestamps with equal counts. The original times must match the current ticket. |
| `enroll`, `heartbeat`, `devices`, `forget` | Enrollment takes `installation` (32 lowercase hex digits), `name`, `platform`, `arch`, `version`, `cores`, `screens`. Heartbeat needs installation. Optional `health` on enrollment and subsequent heartbeats contains `kernel`, `qt`, `edition`, `totalMiB` and `freeMiB`. Forget needs listing ID |
| `logins`, `terminate` | List sign-ins or end another permitted login by its public `id` |
| `audit`, `usage` | Audit returns up to 500 newest events before an optional numeric `before` ID. Usage accepts `days` from 1 to 365. Seconds are estimates from approval to the most recent successful check, unsuitable for billing |
| `vault-list`, `vault-save`, `vault-delete`, `vault-checkout`, `vault-approve`, `vault-checkin`, `vault-rotate`, `vault-confirm`, `vault-history`, `vault-rekey`, `vault-rotate-target`, `vault-type` | [Credential vault](#credential-vault). Save takes `name`, `kind` (`password`, `ssh-key`, `api-token` or `note`), optional `username`, `target`, `notes`, `members`, `groups`, `minutes`, `exclusive`, `approval`, `rotateDays`, `rotateOnCheckin` and, for passwords, `account` with `directory` and `dn`, and either `secret` for a new entry or `id` for an edit. Checkout takes `id`, `reason` and optional `ticket` and returns `state`, plus `secret` and `until` once released. Approve takes `request` and boolean `approve`. Check-in takes `checkout` or the entry `id`. Rotate takes `id` and `secret` or `generate` with `length` and `classes`. Rotate-target takes `id` and optional `generate` and returns `version`. Type takes the `checkout` ID. History returns up to 200 checkouts and rotations |
| `archive-begin`, `archive-chunk`, `archive-finish`, `archive-abort`, `archive-resume`, `archive-collect`, `archive-search`, `archive-hold`, `archive-delete`, `archive-link`, `archive-verify` | [Recording archive](#recording-archive). Begin takes `name`, `size`, `sha256`, `kind`, Unix `recorded` and optional `notes`, `peer` and boolean `automatic`, and returns the upload `id` and `chunk` size. Chunk takes `id`, `offset` and base64 `data` and returns `received`. Finish, abort and resume take the upload `id`. Resume returns `received`, `size`, `sha256` and `chunk`. Collect takes a `group` and boolean `collect` and returns the collected `groups`. Search filters by `query`, `kind`, `since`, `until`, `owner`, `held` and `before`. The other operations take the recording `id`. Hold adds boolean `held` and a `reason`. Link returns a one-use `url` |
| `calsync-status`, `calsync-conflicts`, `calsync-resolve`, `calsync-now` | [Calendar synchronization](#calendar-synchronization). Resolve takes conflict `id` and `keep` as `workspace` or `calendar`. Now takes an optional `calendar` key, a member ID string or `*` |
| `mail-address`, `mail-verify`, `mail-status`, `mail-test`, `mail-preview`, `intake-requesters` | [Mail and public requests](#email-public-requests-and-the-help-widget). Address takes `address`, or an empty value to remove it. Verify takes `code`. Test takes `address`. Preview takes `template`. Requesters takes up to 100 `tickets` |
| `itsm-status`, `itsm-link`, `itsm-retry` | [Service desk](#service-desk-integrations-itsm). Link takes `ticket` and the `external` identifier of a record FluxDesk created: a ServiceNow sys_id, a Jira issue key, a Zendesk or Freshservice ticket number, or a ConnectWise, Autotask or HaloPSA ticket ID. Retry takes an optional `ticket` |
| `fleet-report`, `fleet-policy`, `fleet-devices`, `fleet-device`, `fleet-software`, `fleet-alerts`, `fleet-resolve` | [Device fleet](#device-fleet-compliance-and-alerts). Report takes `installation` and any of `hardware` (`cpu`, `cores`, `memoryMiB`, `gpus`, `disks`, `displays`), `updates` (`os`, `version`, `build`, `lastInstalled`, `pending`, `automatic`), `posture` (`firewall`, `diskEncryption`, `screenLock`, `antivirus`, `antivirusName`, `vpn`) and `software` (`name`, `version`, `publisher`), and returns `compliance`. Policy reads with an empty object and replaces with `policy`. Device takes `id`, software `query`, alerts an optional boolean `open` and resolve `id` and `note` |
| `rollout-profiles`, `rollout-save`, `rollout-delete`, `rollout-assign`, `rollout-settings`, `rollout-applied`, `rollout-status` | [Managed settings](#managed-settings). Save takes `name` and `settings`. Delete takes `name`. Assign takes `profile`, or null to clear, with up to 100 `groups` and 500 `devices`. Settings takes `installation`. Applied takes `installation`, `version`, boolean `ok` and up to 20 `errors` |
| `unattended-policy` | [Unattended support](#unattended-support). Administrators read it with an empty object. Workspace administrators replace it with booleans `enabled` and `mfa`. The directory reports it under `features.unattended` with the `computers` the caller may connect to |
| `unattended-report`, `unattended-poll`, `unattended-refuse` | Sent by an opted-in computer. Report takes `installation` and boolean `enabled`, and to turn it on also `name`, 1–32 `groups`, up to 64 `members` IDs and boolean `control`. Poll takes `installation` and returns waiting `requests`. Refuse takes a request `id` and `installation` |
| `unattended-connect`, `unattended-status`, `unattended-cancel` | Connect takes a `computer` ID from the directory and boolean `control`, and returns a request `id` and whether the claim needs a `code`. Status takes the `id` and returns `state`: `waiting`, `ready` with the share `session` to claim, `refused` or `ended`. Cancel withdraws the request and ends its share |
| `jobs-enroll`, `jobs-revoke`, `jobs-run`, `jobs-approve`, `jobs-cancel`, `jobs-runs`, `jobs-output`, `jobs-catalog`, `jobs-devices` | [Background jobs](#background-jobs). Enroll takes `installation` and `consent`. Revoke takes `device`. Run takes `job`, `devices` or `group`, optional `args` and Unix `notBefore`, and returns the `batch`, `runs` and `skipped` devices. Approve and cancel take a `run` or `batch`. Runs filters by `device`, `state` and `batch` and returns up to 500 with their `type` and workflow `steps`. Output takes `run` and returns workflow `steps` with their output. Catalog lists each item's `type` with its package or steps |
| `vuln-status`, `vuln-findings`, `vuln-refresh`, `patch-catalog`, `patch-run` | [Vulnerability reports and patches](#vulnerability-reports-and-patches). Findings take an optional `device` and minimum `severity` and return up to 1,000. The catalogue reads with an empty object and replaces with `catalog`. Run takes the catalogue `id`, optional `devices` and Unix `notBefore` and returns what `jobs-run` returns with the `patch` and `fix` |
| `assistant-summary`, `assistant-draft`, `assistant-ask` | [Language model](#optional-language-model). Summary takes ticket `id`. Draft takes `id` and optional `instruction`. Ask takes `question` |
| `domain-add`, `domain-verify`, `domain-list`, `domain-remove`, `ldap-bind`, `ldap-unbind`, `saml-bind`, `saml-unbind`, `oidc-bind`, `oidc-unbind`, `directory-disable`, `directory-enable` | [Verified domains](#directory-sign-in-ldap-and-verified-domains) and directory accounts. Domain operations take `domain`. The others take a `member` ID. LDAP binding adds the directory `username`, SAML binding the exact `nameId` and [OIDC binding](#several-identity-providers) the `provider` id and exact `subject` |

Permission bits are chat 1, clipboard text and images 2, files and PDF previews 4, whiteboard and live marks 8, capture including shared system sound 16, remote control 32, system audio 64, microphones 128 and camera assistance 256. The policy permits a maximum set. The user must still select each tool. Time values returned by the service are Unix seconds.

### Other routes

Enabled features also answer these routes outside `/v1/`. Request bodies are limited to 4096 bytes except for SCIM, which takes up to 32 KiB for users, and `/device/v1/result`, `/saml/acs` and `/scim/v2/Groups`, [listed above](#multi-computer-deployment).

| Route | Use |
|---|---|
| `GET /help`, `/help.js`, `/help.css`, `/widget.js` and `/public/v1/challenge`, `POST /public/v1/request`, `/confirm`, `/thread`, `/reply` and `/survey` | [Public help form and widget](#public-help-form-and-widget). Thread, reply and survey take `ticket` and its bearer `token` |
| `POST /device/v1/poll` and `/device/v1/result`, `GET /device/v1/library`, `/device/v1/library.sig` and `/device/v1/file?name=<file>` | [Background jobs](#background-jobs) with `Authorization: Device <key>` |
| `POST /ldap/login` | [Directory sign-in](#directory-sign-in-ldap-and-verified-domains). Returns a single-use `key` for `login` |
| `GET /saml/start` and `/saml/metadata`, `POST /saml/acs` | [SAML single sign-on](#saml-single-sign-on) |
| `GET /sso/start`, `/sso/callback` and `/sso/<id>/callback` | [OpenID Connect sign-in](#optional-identity-provider). `/sso/start` takes an optional `provider` or `email` |
| `/scim/v2/Users`, `/scim/v2/Groups`, `GET /scim/v2/ServiceProviderConfig`, `/scim/v2/ResourceTypes` and `/scim/v2/Schemas` | [SCIM provisioning](#provisioning) with the SCIM bearer |
| `GET /archive/download?token=<token>` | One-use download from the [recording archive](#recording-archive) |
| `GET /brand.css`, `/brand.json`, `/brand-logo` and `/brand.js` | [Workspace branding](#workspace-branding). Without branding they return empty values and `/brand-logo` returns 404 |
| `POST /provider/v1/<operation>` and `GET /` | Provider API and operator console on the bare domain when [hosting several workspaces](#hosting-several-workspaces) |

## Storage and rollback

The SQLite file holds identities, key digests, optional authenticator seeds, event records, identity bindings, device reports, support subjects, replies, contact messages, appointments, ratings and usage metadata. The service keeps unclaimed desktop links in memory. Of sign-ins and the keys of enrolled computers, the file has a digest, the person and the end. Expired records are discarded on subsequent activity or process exit. The service does not capture desktop frames, files, microphone streams or in-session peer chat. It keeps a recording only when a member uploads one to the [recording archive](#recording-archive). By default the audit log is unsealed and retained indefinitely. Review the optional integrity and retention settings above. The desktop's local history and notes are separate and may be cleared. Never put secrets in names, support topics or notes.

Optional features keep their records in the same database: department assignments, vault ciphertext and checkout history, archive metadata and digests, calendar event state and conflicts, confirmed mail addresses and the mail outbox, public requester names and email addresses, service desk queues and links, fleet reports, software lists and alerts, settings profiles, job device key digests, runs and output, the unattended support policy and the reported lists of opted-in computers, vulnerability advisories and findings, the patch catalogue, verified domains, and SCIM groups with their members. Archived recordings live only in `FLUX_ARCHIVE_DIR` and job scripts and package files in `FLUX_JOB_LIBRARY`. The vault key, the audit key and the passwords for mail, calendars, service desks, directories and models stay in the environment or in files outside the database. Audit witnesses keep their checkpoints outside it too. Archive download links, single-use sign-in keys, proof-of-work challenges, confirmation messages and rate counters stay in memory and end with the process.

Back up the database with the process stopped before upgrading. Back up `FLUX_ARCHIVE_DIR` at the same time, and keep `FLUX_VAULT_KEY` and any earlier vault keys with your other secrets. On its first start with a database from a development version, the 1.0.3 service adds the missing columns and indexes and the tables of every optional feature, even while the features are off. It adds audit state when protection is enabled. For rollback, stop it, restore the backup and use the matching older service and desktop. Never run the older service on a migrated database with SCIM or policy changes. Never run a service older than 1.0.1 on a database that 1.0.1 has opened. It would ignore departments and give every department administrator workspace-wide rights. No production deployment, HA, load validation or independent security assessment is part of this release. The 1.0.1 service tests ran on one Mac.
