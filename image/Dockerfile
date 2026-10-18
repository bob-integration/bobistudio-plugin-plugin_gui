# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 BOBI SAS, France
# Image « bobi-gui » — interfaces NATIVES des plugins LV2, VST3 et CLAP de la console audio (plugin plugin_gui).
#
# FINE COUCHE par-dessus l'image compute EXACTE (FROM bobi-compute:<ver>), comme compute-gpu :
#   · bobi-compute et la console n'en reçoivent RIEN (la pile graphique n'alourdit aucun autre conteneur) ;
#   · sur le nœud, seule la DIFFÉRENCE est stockée et transférée (les couches compute y sont déjà) ;
#   · parité garantie avec le chemin DSP : les mêmes bibliothèques que lient les plugins côté console
#     (cairo, pango, fftw3f, sndfile…, cf. _compute_runtime 0.63) sont déjà là pour leurs interfaces.
#
# AUCUN plugin dans l'image (décision du 2026-10-18) : ils viennent de la bibliothèque distribuée par
# l'orchestrateur (app/lv2_plugins.py), montée en lecture seule sous /usr/local/lib/lv2 (`lv2_volume`).
#
# Contenu : Xvfb + x11vnc (affichage virtuel et capture), libsuil (chargeur d'interfaces), Mesa llvmpipe
# (OpenGL logiciel : DPF / robtk / LSP), et l'hôte d'interface bobi_ui_host compilé ici (étage builder :
# les paquets -dev ne vont pas dans l'image). VST3 et CLAP (0.1.3) : aucun paquet de plus — leurs API sont écrites
# à la main dans vst3_gui.h / clap_gui.h (comme l'hôte de la console), les plugins sont chargés par dlopen.
#
# Build (contexte = racine du dépôt, comme les autres _IMAGES ; node_only : construite sur le nœud qui
# portera le conteneur, l'image de base bobi-compute:<ver> y est déjà) :
#   docker build -t bobi-gui:0.1.0 -f plugins/plugin_gui/image/Dockerfile .
ARG BASE_IMAGE=bobi-compute:0.63
FROM debian:trixie-slim AS ui-builder
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
      gcc libc6-dev pkg-config liblilv-dev libsuil-dev libx11-dev lv2-dev linux-libc-dev \
 && rm -rf /var/lib/apt/lists/*
COPY plugins/plugin_gui/image/uihost.c plugins/plugin_gui/image/sandbox.h plugins/plugin_gui/image/atom_wire.h plugins/plugin_gui/image/native_fmt.h plugins/plugin_gui/image/vst3_gui.h plugins/plugin_gui/image/clap_gui.h /src/
RUN gcc -O2 -Wall -o /src/bobi_ui_host /src/uihost.c $(pkg-config --cflags --libs lilv-0 suil-0 x11) -lm \
 && strip /src/bobi_ui_host

FROM ${BASE_IMAGE}
ENV DEBIAN_FRONTEND=noninteractive
# --no-install-recommends : ni xauth, ni xfonts, ni serveur de polices. libgl1-mesa-dri = llvmpipe (aucun
# GPU monté) ; libglu1-mesa : x42 robtk. xkb-data + x11-xkb-utils : Xvfb compile son clavier au démarrage.
RUN apt-get update && apt-get install -y --no-install-recommends \
      xvfb x11vnc x11-xkb-utils xkb-data libsuil-0-0 \
      libgl1 libglx-mesa0 libgl1-mesa-dri libglu1-mesa \
      libx11-6 libxext6 libxrandr2 libxcursor1 libxi6 libxinerama1 \
 && rm -rf /var/lib/apt/lists/* /usr/share/doc/* /usr/share/man/* \
 && mkdir -p /usr/local/lib/lv2
COPY --from=ui-builder /src/bobi_ui_host /usr/local/bin/bobi_ui_host
