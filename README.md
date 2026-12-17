# Interfaces natives des plugins audio de Bobi.Studio

*[English version](README.en.md)*

Affiche l'interface graphique propre d'un plugin LV2, VST3 ou CLAP de la [console audio](https://github.com/bob-integration/bobistudio-plugin-audio_console), dans la page de la console.
Sous-module de [bobi.studio](https://github.com/bob-integration/bobistudio), monté sur `plugins/plugin_gui/`.

## Ce que ça fait

- **Un conteneur sert toutes les consoles** qui l'atteignent ; une seule interface ouverte à la fois par console.
- L'interface tourne dans un bac à sable, avec sa propre instance du plugin, sans audio. Tout réglage
  passe par l'API de contrôle de la console, jamais par son fil audio.
- Souris ou doigt : toucher = clic, glisser = tourner un bouton ou pousser un fader, deux doigts pour
  zoomer.
- Il ne fournit aucun plugin : il montre ceux de la bibliothèque installée dans Réglages › Signal ›
  Plugins audio.

## Déploiement

Image `bobi-gui`, construite sur le nœud qui la porte (capacité « gui »). Se déploie depuis la palette,
rubrique Composition.

## Licence

GNU GPL v3 ou ultérieure — voir `LICENSE`.
