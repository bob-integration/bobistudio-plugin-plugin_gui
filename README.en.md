# Bobi.Studio native plugin interfaces

*[Version française](README.md)*

Shows the plugin's own graphical interface — LV2, VST3 or CLAP — of the [audio console](https://github.com/bob-integration/bobistudio-plugin-audio_console), in the console's page.
Submodule of [bobi.studio](https://github.com/bob-integration/bobistudio), mounted on `plugins/plugin_gui/`.

## What it does

- **One container serves every console** that reaches it; one interface open at a time per console.
- The interface runs in a sandbox with its own instance of the plugin, without audio. Every setting
  goes through the console's control API, never through its audio thread.
- Mouse or finger: tap = click, drag = turn a knob or push a fader, two fingers to zoom.
- It ships no plugin: it shows those of the library installed in Settings › Signal › Audio plugins.

## Deploying

`bobi-gui` image, built on the node that carries it ("gui" capability). Deployed from the palette,
Composition section.

## License

GNU GPL v3 or later — see `LICENSE`.
