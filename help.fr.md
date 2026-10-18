# Interfaces natives LV2

Ce plugin montre l'**interface graphique fournie par un plugin LV2 lui-même** (x42, LSP, ZamComp…) dans la
page d'une console audio, à la demande. Il ne livre aucun plugin : il affiche ceux de la bibliothèque
installée par **Réglages → Signal → Plugins audio**.

## Déployer

Un conteneur suffit pour toutes les consoles qui l'atteignent. Il tourne sur l'image **bobi-gui**, à
construire sur le nœud qui le portera (Réglages → Images ; le nœud doit déclarer la capacité « gui »).
Il se déploie par la palette, rubrique Composition.

Réglages du conteneur :

- **Interfaces ouvertes à la fois** (4 par défaut) : toutes consoles confondues. Une console n'en ouvre
  jamais plus d'une.
- **Relecture des valeurs** (25 par seconde) : fréquence à laquelle la valeur des ports est relue dans la
  console (aiguilles, réglages faits ailleurs).

## Utiliser

Dans la fiche d'un plugin de la console, **Interface native** ouvre le panneau. Le bouton n'apparaît que si
un conteneur de ce plugin est joignable et sait afficher ce plugin. Droit requis : exploiter les plugins.

- **Une seule interface native par console.** En ouvrir une autre ferme la précédente : la fiche demande
  d'abord (« Ouvrir quand même » / « Annuler ») quand la précédente est dans votre page ; un message dit qui
  l'a fermée quand c'était celle d'un autre opérateur.
- **Au doigt** : toucher = clic, glisser un doigt = tourner un bouton ou pousser un curseur ; deux doigts
  déplacent le panneau et le zooment. À la souris : la molette agit sur le plugin, Ctrl + molette zoome.
  Boutons − / + / ajuster, et agrandir le panneau.
- **Fermer** arrête tout. Sans fermeture, l'interface s'arrête seule 15 s après que la page a disparu
  (onglet fermé, iPad en veille).
- Les réglages faits dans l'interface native passent par la console au même titre que ceux de la fiche.
- Les **messages** qu'un plugin échange avec son interface (courbes et spectres des LSP, mesures de l'EBU R128
  de x42, remise à zéro) circulent aussi, dans les deux sens. Quand un plugin en envoie plus que le débit
  prévu (1 Mio/s par interface), seuls les plus récents de chaque sorte sont montrés : un spectre peut sauter
  des images, jamais la console.

## Ce qui ne marche pas

- Une interface qui exige l'accès direct au plugin (instance-access) n'est pas proposée.
- Les LSP affichent leur fenêtre de dons à l'ouverture (« Greetings! ») : la fermer d'un toucher sur CLOSE.

## Sécurité

Aucune page sans connexion : image, gestes, ouverture et battement de cœur passent par l'orchestrateur avec
votre session ; aucun port d'affichage n'est ouvert sur le réseau. L'interface tourne confinée comme
l'hôte de plugins de la console (utilisateur dédié, lecture seule sauf un dossier, pas de réseau, ni exec
ni fork) ; l'affichage virtuel et sa capture tournent sous un autre utilisateur, confinés aussi.
