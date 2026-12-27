# Multiplayer development loop

Testing a multiplayer game means running a server and several clients at once, giving each the network it will meet in
the wild, and seeing what goes over the wire. plasma.networking does this with separate processes: a dedicated server
(PlasmaServer) or a listen server, windowed clients and headless clients, all started from the editor or from a script.

- [Sessions from the command line](#sessions-from-the-command-line)
- [Play Scenarios in the editor](#play-scenarios-in-the-editor)
- [The admin console](#the-admin-console)
- [The network profiler](#the-network-profiler)
- [Testing without the editor](#testing-without-the-editor)

The engine side (headless runs, PlasmaServer, the admin console, status files and the dedicated server export) is
described in the engine manual, *Dedicated servers and headless runs*.

## Sessions from the command line

Any game application that loads plasma.networking starts or joins a session from its command line once its scene is up.

| Option | What it does |
| --- | --- |
| `-net.host [port]` | Hosts a session on the main world: a dedicated server on PlasmaServer, a listen server elsewhere. Port 7777 by default. |
| `-net.dedicated` | Makes a Player that runs with `-headless` a dedicated server, as PlasmaServer is: it has no local player and loads no `ClientOnly` content. |
| `-net.connect <address[:port]>` | Joins a session as a client. The process then loads no `ServerOnly` content. |
| `-net.maxplayers <n>` | The connection limit of a hosted session. |
| `-net.public` | A host listens on every network. Without it a development build only accepts connections from this machine. |
| `-net.profile <file.plNetCapture>` | Records the network profile and writes it, with a JSON summary beside it, when the session ends. |
| `-net_sim_preset <preset>` | Simulated conditions from the start: `lan`, `broadband`, `mobile4g`, `mobile3g`, `satellite`, `bad` or `none`. |
| `-Networking.Driver <name>` | The network driver to use, for example `ENet` or a driver another package registers. |

A server and two headless clients on one machine:

```
PlasmaServer -project <project> -scene <scene> -instance srv -net.host 7777 -statusfile srv.json
Player -project <project> -scene <scene> -headless -instance cl1 -net.connect 127.0.0.1:7777
Player -project <project> -scene <scene> -headless -instance cl2 -net.connect 127.0.0.1:7777
```

An engine without PlasmaServer runs the server with the Player:

```
Player -headless -net.dedicated -project <project> -scene <scene> -instance srv -net.host 7777 -statusfile srv.json
```

`-instance` names a process so its log, crash dumps and user data do not collide with its siblings', and so its saved
CVars are read but never written.

## Play Scenarios in the editor

A Play Scenario describes a session: which processes to start, in which role, under which network conditions. The
scene toolbar's **Play Scenario** button (Ctrl+Shift+F5) starts the current scenario on the open scene and stops it
again. Its menu chooses what the button starts next, without starting it, and opens the **Play Scenario** and
**Network Profiler** panels; neither panel opens on its own.

Three modes are built in. **Number of Clients** in the same menu sets, apart from the mode, how many players join:
each client is its own game window that connects to the server. The prompt explains this for the mode chosen.

| Mode | Processes |
| --- | --- |
| Solo | One windowed listen server and nobody else. |
| Listen server | A windowed listen server and the chosen number of windowed clients. |
| Dedicated server | PlasmaServer and the chosen number of windowed clients. The server has no window. |

An engine that has no PlasmaServer runs the dedicated server with the Player (`-headless -net.dedicated`). If a program
that the scenario needs is missing, a message says which one and nothing starts.

The client count stays when the mode changes. The windows are tiled in the smallest near-square grid that holds them
all (2x2 for four, 3x3 for nine), so they shrink as the count grows. A scenario opens at most 64 windows, the listen
server's own included; the limit only stops a typo from starting hundreds of Players. The button shows what it starts,
for example *Dedicated server + 2 clients*.

Anything else is a **Play Scenario** asset (*New Asset > Play Scenario*), which shows up in the button's menu.

| Property | Meaning |
| --- | --- |
| Port | The port the server hosts on (7777). |
| MaxPlayers | The server's connection limit; 0 leaves the default. |
| Driver | The network driver; empty for the project's default. |
| TileWindows | Arranges the windowed instances in a grid on one monitor. |
| Monitor | Which monitor the windows are tiled on. |
| Instances | The processes, each with a Name, a Role, Conditions, extra Arguments and an optional WindowSlot (0 to 63). |

Roles are **Dedicated Server** (PlasmaServer, no window), **Listen Server** (a windowed Player that hosts),
**Client** (a windowed Player) and **Headless Client** (a Player with `-headless`, no window, GPU or audio). A scenario
has at most one server, 64 windows and sixteen headless clients. Instance names may use letters, digits, `-` and `_`;
they name each instance's files.

For example, a load test that plays one client yourself while eight bots and a player on a bad connection join:

| Name | Role | Conditions | Arguments | WindowSlot |
| --- | --- | --- | --- | --- |
| srv | Dedicated Server | None | `-tickrate 30` | -1 |
| me | Client | Broadband | | 0 |
| far | Client | Bad | | 1 |
| bot1 ... bot8 | Headless Client | Mobile 4G | | -1 |

With Port 7790 the server listens on 7790 and the admin consoles use 7890 to 7900.

When it starts, the editor:

1. exports the open scene and transforms what it needs, as Play the Game does;
2. starts the server first and the clients once it listens (it gives up after a minute);
3. gives every instance its own admin port (the scenario's port + 100 + its index) and a fresh token, written to
   `PlayScenario/admin.token` in the project's user preferences and never into the project;
4. writes every instance's status file, network profile and summary to the same folder;
5. copies each instance's console output into the editor log, prefixed with its name (`[srv]`, `[cl1]`).

The **Play Scenario** panel lists the instances with their role, state, players, tick time and round trip. Each row
stops its own instance; **Stop all** ends the session. An instance that quits or crashes ends alone: the others keep
running, and the log names a crashed instance's exit code and where its dump went.

## The admin console

A headless process reads commands from its console. With `-admin.port <port> -admin.tokenfile <file>` it also accepts
them over TCP (see the engine manual). plasma.networking adds:

| Command | What it does |
| --- | --- |
| `net.status` | The session: role, address, driver, connections. |
| `net.players` | Every connection: client id, round trip, loss, bytes sent and received. |
| `net.kick <client id>` | Disconnects a client. |
| `net.sim [preset\|off]` | Shows or sets the simulated conditions. |
| `net.spike <ms> [seconds]` | Adds up to 10 s of delay for up to 60 s, then restores the conditions. |
| `net.disconnect` | A client leaves the session, as if its network dropped. |
| `net.profile [on\|off\|save <file>\|reset]` | Without arguments, the profiler's summary of the last minute; otherwise controls it. |

Every status file the process writes also carries a `netProfile` block: bytes sent and received per second, the top
senders and receivers, the transport's overhead, the updates the bandwidth budget held back, and packets lost.

## The network profiler

The profiler counts every message a peer sends and receives, sorted by category (protocol, time, level, spawn,
replication, transform, prediction, RPC, game) and by what it is about: the replicated component type and its object,
the RPC as `Type.Function`, or the game message. It keeps the last 60 seconds; while it is off, it does no work beyond
one check per message.

It is on when a process is started with `-net.profile`, when `Networking.Profiler.Enabled` is set, or after
`net.profile on`. Every Play Scenario instance runs with it.

### The Network Profiler panel

The panel lists the scenario's instances on the left. For the one you select it shows that instance's whole capture.
While the instance runs, the capture is refreshed four times a second: the panel asks the instance to save it over
the admin console. Once the instance has ended, the panel shows the final capture the instance wrote. **Open capture…** under the
list shows any saved `.plNetCapture`.

The toolbar:

| Control | What it does |
|---|---|
| **Live** / **Paused** | Live fetches the capture four times a second; Paused keeps what the panel shows, so you can study it. |
| **10 s**, **30 s**, **60 s** | Shows the capture's last seconds. A range you drag in the timeline replaces this. |
| **Ideal**, **LAN**, **Broadband**, **Mobile 4G**, **Bad** | Sets the instance's network conditions while it runs. |
| **Lag spike** | Adds 500 ms of delay to everything the instance sends and receives, for two seconds. |
| **Disconnect** | Drops a client's connection to its server. |
| **Save capture…** | Saves the capture shown as a `.plNetCapture`, with its `.json` summary beside it. |

Below the toolbar:

- **The summary** gives the range's rates (sent, received, messages per second), the average message size, the round
  trip (average and worst), the worst connection's packet loss, the transport's overhead and the updates the bandwidth
  budget held back. A figure past its threshold is tinted.
- **The timeline** shows the last 60 seconds in quarter-second steps, the newest at the right (a saved capture that is
  longer fits into it whole), in two lanes:
  - **Bandwidth** shows what the instance sends or receives, picked with the **Sent** and **Received** buttons in its
    title row, stacked by category. The white line is the total. Every point is the rate over the second up to it.
    Amber marks along the bottom show where the bandwidth budget held updates back.
  - **Round trip** shows the worst connection's round trip, with red marks where packets were lost.

  The title rows name the values at the newest point, or at the point under the pointer, and hovering shows that
  point's numbers. Drag across the timeline to select a range: the summary, the findings and the tables then cover only
  that range. Double-click clears the selection. Time outside the range is dimmed.
- **The tabs** below the timeline:
  - **Findings** lists what stands out in the range, with problems first. **Show** opens the table and row a finding
    is about, and selects its time range when it has one.
  - **Objects**: traffic by object and component.
  - **Components**: traffic by component type or message, summed over its objects.
  - **RPCs**: calls per second by function and object.
  - **Connections**: the round trip (average, median, worst), jitter, loss and overhead of each connection.
  - **Categories**: traffic by category.

  Every table can be sorted by any column and filtered by name. Column widths are remembered.

| Finding | When |
|---|---|
| *X on Y is N% of the traffic* | One object's component or message carries a quarter of the traffic or more. |
| *X on N objects is N% of the traffic* | One component type carries 40% of the traffic or more. |
| *The bandwidth budget held back N updates* | The budget deferred updates. Show selects the seconds in which it did. |
| *X lost N% of its packets* | A connection lost 1% of its packets or more. |
| *The round trip of X reached N ms* | A round trip of 150 ms or more that is at least twice the connection's median. |
| *X is called N times a second* | One RPC on one object is called 30 times a second or more. |
| *Transport overhead is N%* | Headers, acknowledgements and resends make up 40% of the bytes on the wire or more. |

The share findings ignore ranges with less than 256 bytes of traffic per second. A `.plNetCapture` holds the
capture's samples. The `.json` beside it is a summary for scripts and CI: totals, the top entries and the connection
statistics.

In the game, the bandwidth overlay (`Networking.DrawBandwidthStats`) lists the top senders of the last second too.

Round trips come from the transport. ENet starts each connection at 500 ms and refines the figure with every reliable
acknowledgement, so a connection that sends very little (an empty scene) reports a high round trip for a while.

## Testing without the editor

`Tests/Scripts/multiplayer_smoke.py` starts PlasmaServer and two headless Players on one machine, waits until both
join, runs `net.status`, `net.players` and `net.profile` on the server, quits every process through its console and
checks that each wrote its profile. The package's CI runs it on Windows and Linux against the project in
`Tests/MultiplayerSmoke`, which only needs the runtime plugins:

```
python Tests/Scripts/multiplayer_smoke.py --server <PlasmaServer> --player <Player> --project <project> --out <folder>
```
