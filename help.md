# Native plugin interfaces

This plugin shows the **graphical interface supplied by a plugin itself** — LV2 (x42, LSP, ZamComp…), VST3 or CLAP
(Surge XT, Dragonfly…) — in an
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
- **By touch**: tap = click, one-finger drag = turn a knob or push a fader; two fingers scroll and zoom the
  picture. With a mouse: the wheel acts on the plugin, Ctrl + wheel zooms.
- **Size**: the panel takes the interface's real size (the one it asks for, else the one of its window) and
  follows it when it changes (a larger tab). The picture is shown 1:1 when it fits, reduced proportionally
  otherwise (**Fit**); **1:1** shows it at its real size with scrolling; − / + zoom. Clicks stay exact at any
  scale. The panel's footer gives the size, the scale and where the size comes from.
- **Move**: drag the title bar (by touch: long press, then drag). **Resize**: the grip at the bottom right
  (double tap: back to the interface's size). The position, and the size chosen for each plugin, are kept by
  this browser; the panel comes back on screen when the window shrinks. ⤢ enlarges it to the whole window.
- **Close** stops everything. Without it, the interface stops by itself 15 s after the page went away (tab
  closed, iPad asleep).
- Settings made in the native interface go through the console like those of the fiche.
- The **messages** a plugin exchanges with its interface (LSP curves and spectra, x42 EBU R128 readings, reset)
  flow too, both ways. When a plugin sends more than the planned rate (1 MiB/s per interface), only the newest
  of each kind are shown: a spectrum may skip frames, the console never does.

## VST3 and CLAP

The editor of a VST3 or a CLAP plugin is part of the plugin: the container therefore creates its **own instance** of
the plugin, without audio, starting from the **state** of the console's instance at opening time. The sound stays the
console's; both instances are kept in step through the parameters, both ways (a setting made in the fiche, a recalled
scene show in the interface; a gesture in the interface goes to the console and its journal).

- What the plugin changes by itself follows too: an **effect-type change** (Surge XT) resets the effect's settings,
  and the fiche takes them — whether the type was changed in the interface or in the fiche.
- What the plugin keeps outside its parameters (an internal setting, a loaded file) is not carried over: the
  console's instance is the reference. A preset chosen in the interface goes through its parameters.
- A drop-down menu larger than the interface is cut at the panel's edge.

## What does not work

- An interface that requires direct access to the plugin (instance-access) is not offered.
- LSP plugins show their donation window when opened ("Greetings!"): close it with a tap on CLOSE.

## Security

No page without a login: picture, gestures, opening and heartbeat go through the orchestrator with your
session; no display port is open on the network. The interface runs confined like the console's plugin host
(dedicated user, read-only but one folder, no network, no exec nor fork); the virtual display and its
capture run under another user, confined too.
