# Native LV2 interfaces

This plugin shows the **graphical interface supplied by an LV2 plugin itself** (x42, LSP, ZamComp…) in an
audio console's page, on demand. It ships no plugin: it shows those of the library installed through
**Settings → Signal → Audio plugins**.

## Deploying

One container serves every console that reaches it. It runs on the **bobi-gui** image, built on the node
that will carry it (Settings → Images; the node must declare the "gui" capability). It is deployed from the
palette, Composition section.

Container settings:

- **Interfaces open at once** (4 by default): all consoles together. A console never opens more than one.
- **Value refresh** (25 per second): how often the port values are read back from the console (needles,
  settings made elsewhere).

## Using it

In the fiche of a console plugin, **Native interface** opens the panel. The button only shows when a
container of this plugin is reachable and can show that plugin. Right needed: operate plugins.

- **One native interface per console.** Opening another one closes the previous one: the fiche asks first
  ("Open anyway" / "Cancel") when the previous one is in your page; a message says who closed it when it was
  another operator's.
- **By touch**: tap = click, one-finger drag = turn a knob or push a fader; two fingers pan and zoom the
  panel. With a mouse: the wheel acts on the plugin, Ctrl + wheel zooms. − / + / fit buttons, and enlarge.
- **Close** stops everything. Without it, the interface stops by itself 15 s after the page went away (tab
  closed, iPad asleep).
- Settings made in the native interface go through the console like those of the fiche.
- The **messages** a plugin exchanges with its interface (LSP curves and spectra, x42 EBU R128 readings, reset)
  flow too, both ways. When a plugin sends more than the planned rate (1 MiB/s per interface), only the newest
  of each kind are shown: a spectrum may skip frames, the console never does.

## What does not work

- An interface that requires direct access to the plugin (instance-access) is not offered.
- LSP plugins show their donation window when opened ("Greetings!"): close it with a tap on CLOSE.

## Security

No page without a login: picture, gestures, opening and heartbeat go through the orchestrator with your
session; no display port is open on the network. The interface runs confined like the console's plugin host
(dedicated user, read-only but one folder, no network, no exec nor fork); the virtual display and its
capture run under another user, confined too.
